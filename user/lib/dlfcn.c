/* CFOS self-contained ELF64 modules. Keep the read-only ELF snapshot for
 * symbol lookup, separate from the relocated image. No implicit search path. */
#include <dlfcn.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

enum { PAGE = 4096, LIMIT = 4 << 20, SLOTS = 8, LOAD = 1, X = 1, W = 2 };
typedef struct {
    unsigned char ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, ph, sh;
    uint32_t flags;
    uint16_t size, phsize, phnum, shsize, shnum, names;
} header;
typedef struct {
    uint32_t type, flags;
    uint64_t offset, va, pa, filesz, memsz, align;
} segment;
typedef struct {
    uint32_t name, type;
    uint64_t flags, va, offset, size;
    uint32_t link, info;
    uint64_t align, entsize;
} section;
typedef struct {
    uint32_t name;
    uint8_t info, other;
    uint16_t index;
    uint64_t value, size;
} symbol;
typedef struct { uint64_t offset, info, addend; } relocation;
typedef struct {
    unsigned char *file, *base;
    size_t bytes, span;
    const segment *ph;
    const section *sh, *symbols, *strings;
} module;
static module modules[SLOTS];
static const char *error;

const char *dlerror(void) {
    const char *old = error;
    error = NULL;
    return old;
}

static int within(size_t off, size_t n, size_t size) {
    return off <= size && n <= size-off;
}
static size_t roundup(size_t n) { return (n+PAGE-1) & ~(size_t)(PAGE-1); }
static int mapped(module *m, size_t offset, size_t n, unsigned flags) {
    const header *h = (void *)m->file;
    for (unsigned i = 0; i < h->phnum; ++i) {
        const segment *s = m->ph+i;
        if (s->type == LOAD && (s->flags & flags) == flags && offset >= s->va &&
            within(offset-s->va,n,s->memsz)) return 1;
    }
    return 0;
}

static int layout(module *m) {
    const header *h = (void *)m->file;
    if (memcmp(h->ident,"\177ELF\2\1\1",7) || h->type != 3 || h->machine != 62 ||
        h->version != 1 || h->size != sizeof *h || h->phsize != sizeof(segment) ||
        h->shsize != sizeof(section) || h->phnum > 32 || h->shnum > 512 ||
        (h->ph|h->sh)%8 || !within(h->ph,h->phnum*sizeof(segment),m->bytes) ||
        !within(h->sh,h->shnum*sizeof(section),m->bytes)) return 0;
    m->ph = (void *)(m->file+h->ph);
    m->sh = (void *)(m->file+h->sh);
    for (unsigned i = 0; i < h->phnum; ++i) {
        const segment *s = &m->ph[i];
        if (s->type == 3 || s->type == 7) return 0; /* interpreter, TLS */
        if (s->type != LOAD) continue;
        if (s->filesz > s->memsz || !within(s->offset,s->filesz,m->bytes) ||
            !within(s->va,s->memsz,LIMIT) || s->va < m->span ||
            (s->flags & (W|X)) == (W|X) || (s->va-s->offset)%PAGE) return 0;
        m->span = roundup(s->va+s->memsz);
    }
    for (unsigned i = 0; i < h->shnum; ++i) {
        const section *s = m->sh+i;
        if (s->type != 8 && !within(s->offset,s->size,m->bytes)) return 0;
        if (!(s->flags & 2)) continue;
        if (s->type == 9 || s->type == 14 || s->type == 15 || s->type == 19) return 0;
        if (s->type == 6) { /* SHT_DYNAMIC */
            if (s->offset%8 || s->size%16) return 0;
            const uint64_t *dyn = (void *)(m->file+s->offset);
            for (size_t j = 0; j < s->size/8 && dyn[j]; j += 2)
                if (dyn[j] == 1 || dyn[j] == 12 || dyn[j] == 13) return 0;
        }
        if (s->type != 11) continue; /* SHT_DYNSYM */
        if (m->symbols || s->link >= h->shnum || s->offset%8 ||
            s->entsize != sizeof(symbol) || s->size%sizeof(symbol)) return 0;
        m->symbols = s;
        m->strings = m->sh+s->link;
        if (m->strings->type != 3) return 0;
    }
    return m->span && m->symbols;
}

static const symbol *get_symbol(module *m, size_t index) {
    const symbol *table = (void *)(m->file+m->symbols->offset);
    if (index >= m->symbols->size/sizeof(symbol)) return NULL;
    const symbol *s = table+index;
    if (!s->index || s->index >= ((header *)m->file)->shnum ||
        !mapped(m,s->value,s->size ? s->size : 1,(s->info&15)==2 ? X : 0)) return NULL;
    return s;
}

static int relocate(module *m) {
    const header *h = (void *)m->file;
    for (unsigned i = 0; i < h->shnum; ++i) {
        const section *s = m->sh+i;
        if (s->type != 4 || !(s->flags & 2)) continue;
        if (s->offset%8 || s->size%sizeof(relocation) || s->entsize != sizeof(relocation) ||
            s->link != (size_t)(m->symbols-m->sh)) return 0;
        const relocation *r = (void *)(m->file+s->offset);
        for (size_t j = 0; j < s->size/sizeof(*r); ++j, ++r) {
            unsigned type = r->info;
            if (!type) continue;
            if (!mapped(m,r->offset,8,W)) return 0;
            uint64_t offset = r->addend;
            if (type == 1 || type == 6 || type == 7) { /* 64, GLOB_DAT, JUMP_SLOT */
                const symbol *sym = get_symbol(m,r->info>>32);
                if (!sym) return 0;
                offset = sym->value + (type == 1 ? offset : 0);
            } else if (type != 8 || r->info>>32) return 0; /* RELATIVE */
            if (!mapped(m,offset,1,0)) return 0;
            uintptr_t value = (uintptr_t)m->base+offset;
            memcpy(m->base+r->offset,&value,sizeof value);
        }
    }
    return 1;
}

static int load(module *m) {
    const header *h = (void *)m->file;
    if (!layout(m)) { error = "unsupported ELF64 library"; return 0; }
    m->base = mmap(NULL,m->span,PROT_READ|PROT_WRITE,MAP_ANONYMOUS|MAP_PRIVATE,-1,0);
    if (m->base == MAP_FAILED) { m->base = NULL; error = "cannot map library"; return 0; }
    for (unsigned i = 0; i < h->phnum; ++i) {
        const segment *s = m->ph+i;
        if (s->type == LOAD) memcpy(m->base+s->va,m->file+s->offset,s->filesz);
    }
    if (!relocate(m)) { error = "unsupported relocation or import"; return 0; }
    for (unsigned i = 0; i < h->phnum; ++i) {
        const segment *s = m->ph+i;
        if (s->type != LOAD || !s->memsz || (s->flags&W)) continue;
        size_t start = s->va & ~(size_t)(PAGE-1);
        int op = s->flags & X ? SYS_SEAL_RX : SYS_SEAL_RO;
        if (__cfos_syscall(op,(uintptr_t)m->base+start,roundup(s->va+s->memsz)-start,0,0,0,0)) {
            error = "cannot seal library pages";
            return 0;
        }
    }
    return 1;
}

void *dlopen(const char *path,int mode) {
    if (!path || mode != RTLD_NOW) { error = "expected path and RTLD_NOW"; return NULL; }
    unsigned i = 0;
    while (i < SLOTS && modules[i].file) ++i;
    if (i == SLOTS) { error = "library limit"; return NULL; }
    int fd = open(path,O_RDONLY);
    struct stat st;
    module m = {0};
    if (fd >= 0) {
        if (!fstat(fd,&st) && st.st_type == CFOS_TYPE_FILE &&
            st.st_size >= sizeof(header) && st.st_size <= LIMIT) {
            m.bytes = st.st_size;
            m.file = mmap(NULL,m.bytes,PROT_READ,MAP_PRIVATE,fd,0);
        }
        close(fd);
    }
    if (!m.file || m.file == MAP_FAILED) { error = "cannot read library"; return NULL; }
    if (!load(&m)) {
        if (m.base) munmap(m.base,m.span);
        munmap(m.file,m.bytes);
        return NULL;
    }
    modules[i] = m;
    return &modules[i];
}

static module *lookup(void *handle) {
    for (unsigned i = 0; i < SLOTS; ++i)
        if (&modules[i] == handle && modules[i].file) return modules+i;
    error = "invalid library handle";
    return NULL;
}

void *dlsym(void *handle,const char *name) {
    module *m = lookup(handle);
    if (!m) return NULL;
    for (size_t i = 1; name && i < m->symbols->size/sizeof(symbol); ++i) {
        const symbol *s = get_symbol(m,i);
        if (!s || !(s->info>>4) || (s->other&3) == 2 || s->name >= m->strings->size) continue;
        const char *key = (void *)(m->file+m->strings->offset+s->name);
        if (memchr(key,0,m->strings->size-s->name) && !strcmp(key,name)) return m->base+s->value;
    }
    error = "symbol not found";
    return NULL;
}

int dlclose(void *handle) {
    module *m = lookup(handle);
    if (!m) return -1;
    if (munmap(m->base,m->span) || munmap(m->file,m->bytes)) {
        error = "cannot unmap library";
        return -1;
    }
    *m = (module){0};
    return 0;
}
