/* TinyCC's private descriptors are independent of the process FD table.
 * Snapshot each input before parsing: the archive reader seeks repeatedly. */
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
    const char *path;
    const char *data;
    size_t size;
} asset_t;
extern const asset_t cc_sdk[];

static const asset_t *asset(const char *path) {
    for (const asset_t *p = cc_sdk; p->path; ++p)
        if (!strcmp(path, p->path)) return p;
    return NULL;
}

static int load(const char *path, char **data, size_t limit) {
    struct stat st;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    char *buf = NULL;
    if (!fstat(fd, &st) && st.st_type == CFOS_TYPE_FILE && st.st_size <= limit)
        buf = malloc(st.st_size + 1);
    size_t n = 0;
    while (buf && n < st.st_size) {
        ssize_t got = read(fd, buf + n, st.st_size - n);
        if (got <= 0) break;
        n += got;
    }
    if (close(fd) || !buf || n != st.st_size) { free(buf); return -1; }
    buf[n] = 0;
    *data = buf;
    return (int)n;
}

int cfos_read_header(const char *path, char **data) {
    const asset_t *a = asset(path);
    if (!a) return load(path, data, 256U << 10);
    *data = malloc(a->size + 1);
    if (!*data) return -1;
    memcpy(*data, a->data, a->size + 1);
    return (int)a->size;
}
void cfos_release_header(char *data) { free(data); }

typedef struct {
    const char *data;
    char *owned;
    size_t size, pos;
} input_t;
static input_t inputs[8];

int cc_open(const char *path, int flags, ...) {
    if (flags) return -1; /* TinyCC O_RDONLY */
    for (unsigned i = 1; i < sizeof(inputs)/sizeof(*inputs); ++i) {
        input_t *p = &inputs[i];
        if (p->data) continue;
        const asset_t *a = asset(path);
        if (a) {
            p->data = a->data;
            p->size = a->size;
        } else {
            const char *ext = strrchr(path, '.');
            size_t limit = ext && (!strcmp(ext, ".o") || !strcmp(ext, ".a"))
                         ? 8U << 20 : 1U << 20;
            int n = load(path, &p->owned, limit);
            if (n <= 0) { free(p->owned); p->owned = NULL; return -1; }
            p->data = p->owned;
            p->size = n;
        }
        return (int)i;
    }
    return -1;
}

static input_t *input(int fd) {
    return fd > 0 && (unsigned)fd < sizeof(inputs)/sizeof(*inputs) && inputs[fd].data
        ? inputs + fd : NULL;
}

size_t cc_size(int fd) {
    input_t *p = input(fd);
    return p ? p->size : 0;
}

ssize_t cc_read(int fd, void *buf, size_t n) {
    input_t *p = input(fd);
    if (!p) return -1;
    if (n > p->size - p->pos) n = p->size - p->pos;
    if (n) memcpy(buf, p->data + p->pos, n);
    p->pos += n;
    return n;
}

long cc_seek(int fd, long off, int whence) {
    input_t *p = input(fd);
    if (!p || whence < 0 || whence > 2) return -1;
    long base = whence == 0 ? 0 : (long)(whence == 1 ? p->pos : p->size);
    if (off < -base || off > (long)p->size - base) return -1;
    return p->pos = base + off;
}

int cc_close(int fd) {
    input_t *p = input(fd);
    if (!p) return -1;
    free(p->owned);
    *p = (input_t){0};
    return 0;
}

/* Do not truncate a source file, even via a FAT case alias or a hard link.
 * Rebuilding an existing ELF of the same kind is allowed. */
int cc_save(const char *path, const void *buf, size_t len, int executable) {
    if (len < 64 || asset(path)) return -1;
    struct stat st;
    int created = stat(path, &st) != 0;
    int fd = open(path, created ? O_WRONLY | O_CREAT | O_EXCL : O_RDWR);
    if (fd < 0) return -1;
    int ok = !fstat(fd, &st) && st.st_type == CFOS_TYPE_FILE && !(st.st_mode & 06000);
    if (ok && !created) {
        unsigned char header[20];
        ok = read(fd, header, sizeof header) == sizeof header &&
             !memcmp(buf, header, sizeof header);
    }
    /* Commit with the same FD we checked, without opening with O_TRUNC. */
    if (ok) ok = !__cfos_syscall(SYS_REPLACE, fd, (uintptr_t)buf, len, 0, 0, 0);
    if (close(fd)) ok = 0;
    if (ok && executable && !(st.st_mode & 0100)) {
        /* FAT32 ignores execute bits and does not implement chmod. */
        unsigned mask = umask(0);
        umask(mask);
        if (chmod(path, (st.st_mode & 0777) | (0111 & ~mask)) && geteuid()) ok = 0;
    }
    if (!ok && created) unlink(path);
    return ok ? 0 : -1;
}
