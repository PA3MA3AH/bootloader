#include "userelf.h"
#include "kheap.h"
#include "vfs.h"
#include "storage.h"

#define FILE_LIMIT (8U << 20)
#define IMAGE_PAGES ((32U << 20) / USER_PAGE)
#define PT_LOAD 1
#define PF_X 1
#define PF_W 2
#define PF_R 4

typedef struct __attribute__((packed)) {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version;
    uint64_t entry, phoff, shoff;
    uint32_t flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} elf_header_t;

typedef struct __attribute__((packed)) {
    uint32_t type, flags;
    uint64_t offset, va, pa, filesz, memsz, align;
} program_header_t;

_Static_assert(sizeof(elf_header_t) == 64 && sizeof(program_header_t) == 56, "ELF64");

static int segment(address_space_t *s, const uint8_t *image, size_t size,
                   const program_header_t *p, uint64_t *remaining) {
    if (p->offset > size || p->filesz > size - p->offset || p->filesz > p->memsz ||
        p->va < USER_BASE || p->va >= USER_HEAP_BASE || p->memsz > USER_HEAP_BASE - p->va)
        return 0;
    if (p->align > 1 && ((p->align & (p->align-1)) ||
        ((p->va ^ p->offset) & (p->align-1)))) return 0;
    if (p->flags != PF_R && p->flags != (PF_R | PF_W) && p->flags != (PF_R | PF_X))
        return 0;
    if (!p->memsz) return 1;
    uint64_t perm = p->flags & PF_X ? USER_RX : p->flags & PF_W ? USER_RW : USER_RO;
    uint64_t end = p->va + p->memsz;
    for (uint64_t va = p->va & ~(USER_PAGE-1); va < end; va += USER_PAGE) {
        /* Reject overlapping pages, even if the byte ranges are disjoint. */
        if (!*remaining || !space_map(s, va, perm)) return 0;
        --*remaining;
        uint8_t *dst = space_alias(s, va, NULL);
        uint64_t start = va < p->va ? p->va : va;
        for (uint64_t i = start; i < va + USER_PAGE && i < p->va + p->filesz; ++i)
            dst[i - va] = image[p->offset + (i - p->va)];
        /* space_map zeroes BSS and page padding before publishing a page. */
    }
    return 1;
}

address_space_t *elf_prepare(const void *image, size_t size, uint64_t *entry) {
    const elf_header_t *h = image;
    const uint8_t magic[] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
    if (!h || !entry || size < sizeof(*h) || size > FILE_LIMIT) return NULL;
    for (unsigned i = 0; i < sizeof(magic); ++i) if (h->ident[i] != magic[i]) return NULL;
    if (h->type != 2 || h->machine != 62 || h->version != 1 || h->ehsize != sizeof(*h) ||
        h->phentsize != sizeof(program_header_t) || !h->phnum || h->phnum > 64 ||
        h->phoff < sizeof(*h) || h->phoff > size ||
        h->phnum > (size - h->phoff) / sizeof(program_header_t)) return NULL;
    const program_header_t *ph = (const void *)((const uint8_t *)image + h->phoff);
    address_space_t *s = space_create();
    if (!s) return NULL;
    int executable = 0;
    uint64_t remaining = IMAGE_PAGES;
    for (unsigned i = 0; i < h->phnum; ++i) {
        const program_header_t *p = &ph[i];
        switch (p->type) {
        case PT_LOAD:
            if (!segment(s, image, size, p, &remaining)) goto fail;
            if ((p->flags & PF_X) && h->entry >= p->va && h->entry - p->va < p->filesz)
                executable = 1;
            break;
        case 0: case 4: case 6: /* NULL, NOTE, PHDR */
            break;
        case 0x6474e551: /* GNU_STACK */
            if (p->flags & PF_X) goto fail;
            break;
        default: /* Includes INTERP, DYNAMIC and TLS. */
            goto fail;
        }
    }
    if (!executable || !space_stack(s)) goto fail;
    *entry = h->entry;
    return s;
fail:
    space_destroy(s);
    return NULL;
}

static void *read_image(const char *path, size_t *size, int *root_helper) {
    STORAGE_GUARD(NULL);
    vfs_stat_t st;
    if (!vfs_stat(path, &st) || st.type != VFS_TYPE_FILE ||
        st.size < sizeof(elf_header_t) || st.size > FILE_LIMIT) return NULL;
    if (root_helper) *root_helper = st.uid == 0 && st.gid == 0 && st.mode == 04755;
    int fd = vfs_open(path, VFS_O_EXEC);
    if (fd < 0) return NULL;
    void *buf = kmalloc(st.size);
    int ok = buf && vfs_read(fd, buf, st.size) == (int64_t)st.size;
    if (!vfs_close(fd) || !ok) {
        kfree(buf);
        return NULL;
    }
    *size = st.size;
    return buf;
}

address_space_t *elf_load_exec(const char *path, uint64_t *entry, int *root_helper) {
    size_t size;
    void *image = read_image(path, &size, root_helper);
    if (!image) return NULL;
    address_space_t *s = elf_prepare(image, size, entry);
    kfree(image);
    return s;
}
address_space_t *elf_load(const char *path, uint64_t *entry) {
    return elf_load_exec(path,entry,NULL);
}
