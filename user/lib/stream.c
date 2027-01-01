#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>

enum { READABLE = 1, WRITABLE = 2, APPEND = 4 };
struct cfos_stream {
    int fd, flags, error, eof, pushed, buffering, writing;
    unsigned char *buf;
    size_t cap, pos, len;
    FILE *next;
    unsigned char storage[BUFSIZ];
};
static FILE standard[] = {
    {.fd=0, .flags=READABLE, .pushed=EOF},
    {.fd=1, .flags=WRITABLE, .pushed=EOF},
    {.fd=2, .flags=WRITABLE, .pushed=EOF}
};
FILE *stdin = standard, *stdout = standard+1, *stderr = standard+2;
static FILE *opened;
extern void (*__cfos_flush_streams)(void);
static void flush_all(void) { fflush(NULL); }

static int fail(FILE *f, int error) {
    f->error = 1;
    if (error) errno = error;
    return EOF;
}

static int parse_mode(const char *mode) {
    if (!mode || !*mode || !strchr("rwa", *mode)) return -1;
    char kind = *mode++;
    int plus = 0, binary = 0, excl = 0;
    while (*mode) {
        switch (*mode++) {
        case '+': if (plus++) return -1; break;
        case 'b': if (binary++) return -1; break;
        case 'x': if (kind != 'w' || excl++) return -1; break;
        default: return -1;
        }
    }
    return (plus ? O_RDWR : kind == 'r' ? O_RDONLY : O_WRONLY) |
           (kind == 'r' ? 0 : O_CREAT | (kind == 'w' ? O_TRUNC : O_APPEND)) |
           (excl ? O_EXCL : 0);
}

static FILE *attach(int fd, const char *path, const char *mode) {
    int flags = parse_mode(mode);
    if (flags < 0 || (!path && (flags & O_EXCL))) { errno = EINVAL; return NULL; }
    /* isatty() folds an invalid descriptor and a non-terminal into 0.
     * The raw call distinguishes them, including pipes without fstat. */
    int tty = 0;
    if (!path && (tty = __cfos_syscall(SYS_ISATTY, fd, 0, 0, 0, 0, 0)) < 0) return NULL;
    FILE *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    if (path) fd = open(path, flags);
    if (fd < 0) { free(f); return NULL; }
    if (path) tty = isatty(fd);
    struct stat st;
    int saved = errno;
    int info = fstat(fd, &st);
    if (info && !path) errno = saved;
    if ((info && path) || (!info && st.st_type == CFOS_TYPE_DIR)) {
        if (path) close(fd);
        free(f);
        if (!info) errno = EISDIR;
        return NULL;
    }
    f->fd = fd;
    f->flags = (flags & O_RDWR) ? READABLE | WRITABLE :
               (flags & O_RDONLY) ? READABLE : WRITABLE;
    if (flags & O_APPEND) f->flags |= APPEND;
    f->pushed = EOF;
    f->buf = f->storage;
    f->cap = BUFSIZ;
    f->buffering = tty ? _IONBF : _IOFBF;
    f->next = opened;
    opened = f;
    __cfos_flush_streams = flush_all;
    return f;
}

FILE *fopen(const char *path, const char *mode) {
    if (!path) { errno = EINVAL; return NULL; }
    return attach(-1, path, mode);
}
FILE *fdopen(int fd, const char *mode) { return attach(fd, NULL, mode); }
int fileno(FILE *f) { return f->fd; }
int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->error; }
void clearerr(FILE *f) { f->eof = f->error = 0; }

static size_t pending(FILE *f) { return f->len - f->pos + (f->pushed != EOF); }
static void reset(FILE *f) {
    f->pos = f->len = f->writing = 0;
    f->pushed = EOF;
}

static int drain(FILE *f) {
    size_t done = 0;
    while (done < f->len) {
        ssize_t n = write(f->fd, f->buf + done, f->len - done);
        if (n <= 0) {
            f->len -= done;
            memmove(f->buf, f->buf + done, f->len);
            return fail(f, n ? 0 : EIO);
        }
        done += n;
    }
    f->len = 0;
    return 0;
}

int fflush(FILE *f) {
    if (!f) {
        int result = 0;
        for (unsigned i = 0; i < 3; ++i)
            if (standard[i].writing && drain(standard+i)) result = EOF;
        for (FILE *it = opened; it; it = it->next)
            if (it->writing && drain(it)) result = EOF;
        return result;
    }
    if (f->fd < 0) return fail(f, EBADF);
    if (f->writing) return drain(f);
    if (pending(f) && cfos_seek(f->fd, -(long)pending(f), SEEK_CUR) < 0) return fail(f, 0);
    reset(f);
    return 0;
}

int fclose(FILE *f) {
    int result = f->writing ? drain(f) : 0;
    if (close(f->fd)) result = EOF;
    f->fd = -1;
    reset(f);
    FILE **p = &opened;
    while (*p && *p != f) p = &(*p)->next;
    if (*p) { *p = f->next; free(f); }
    return result;
}

int setvbuf(FILE *f, char *buf, int mode, size_t size) {
    if (mode < _IONBF || mode > _IOLBF || (mode && buf && (!size || size > INT64_MAX))) {
        errno = EINVAL; return -1;
    }
    if (fflush(f)) return -1;
    f->buffering = mode;
    f->buf = buf ? (unsigned char *)buf : f->storage;
    f->cap = buf ? size : BUFSIZ;
    __cfos_flush_streams = flush_all;
    return 0;
}
void setbuf(FILE *f, char *buf) { setvbuf(f, buf, buf ? _IOFBF : _IONBF, BUFSIZ); }

size_t fwrite(const void *src, size_t size, size_t count, FILE *f) {
    if (!size || !count) return 0;
    if (count > SIZE_MAX / size) { fail(f, ERANGE); return 0; }
    if (f->fd < 0 || !(f->flags & WRITABLE)) { fail(f, EBADF); return 0; }
    if (!f->writing) {
        if (fflush(f)) return 0;
        if ((f->flags & APPEND) && cfos_seek(f->fd, 0, SEEK_END) < 0) {
            fail(f, 0); return 0;
        }
        f->writing = 1;
    }
    const unsigned char *s = src;
    size_t done = 0, total = size * count;
    while (done < total) {
        if (!f->buffering) {
            ssize_t n = write(f->fd, s + done, total - done);
            if (n <= 0) { fail(f, n ? 0 : EIO); break; }
            done += n;
            continue;
        }
        if (f->len == f->cap && drain(f)) break;
        size_t n = f->cap - f->len;
        if (n > total - done) n = total - done;
        const unsigned char *newline = f->buffering == _IOLBF ? memchr(s+done, '\n', n) : NULL;
        if (newline) n = (size_t)(newline - (s+done)) + 1;
        memcpy(f->buf + f->len, s+done, n);
        f->len += n;
        if ((newline || f->len == f->cap) && drain(f)) break;
        done += n;
    }
    return done / size;
}

size_t fread(void *dst, size_t size, size_t count, FILE *f) {
    if (!size || !count) return 0;
    if (count > SIZE_MAX / size) { fail(f, ERANGE); return 0; }
    if (f->fd < 0 || !(f->flags & READABLE)) { fail(f, EBADF); return 0; }
    if (f->writing) {
        if (drain(f)) return 0;
        reset(f);
    }
    unsigned char *s = dst;
    size_t done = 0, total = size * count;
    if (f->pushed != EOF) { s[done++] = f->pushed; f->pushed = EOF; }
    while (done < total && !f->eof) {
        if (f->pos == f->len) {
            int direct = !f->buffering || total-done >= f->cap;
            ssize_t got = read(f->fd, direct ? s+done : f->buf, direct ? total-done : f->cap);
            if (got < 0) { fail(f, 0); break; }
            if (!got) { f->eof = 1; break; }
            if (direct) { done += got; continue; }
            f->pos = 0;
            f->len = got;
        }
        size_t n = f->len - f->pos;
        if (n > total-done) n = total-done;
        memcpy(s+done, f->buf + f->pos, n);
        f->pos += n;
        done += n;
    }
    return done / size;
}

int fseek(FILE *f, long offset, int whence) {
    if (f->writing && drain(f)) return -1;
    if (!f->writing && whence == SEEK_CUR &&
        __builtin_sub_overflow(offset, (long)pending(f), &offset)) return fail(f, ERANGE);
    if (cfos_seek(f->fd, offset, whence) < 0) return -1;
    reset(f);
    f->eof = 0;
    return 0;
}
long ftell(FILE *f) {
    long pos = cfos_seek(f->fd, 0, SEEK_CUR);
    if (pos < 0) return -1;
    long adjust = f->writing ? (long)f->len : -(long)pending(f);
    if (__builtin_add_overflow(pos, adjust, &pos) || pos < 0) { errno = ERANGE; return -1; }
    return pos;
}
int fgetpos(FILE *f, fpos_t *pos) { *pos = ftell(f); return *pos < 0 ? -1 : 0; }
int fsetpos(FILE *f, const fpos_t *pos) { return fseek(f, *pos, SEEK_SET); }
void rewind(FILE *f) { fseek(f, 0, SEEK_SET); clearerr(f); }

int fgetc(FILE *f) {
    unsigned char c;
    return fread(&c, 1, 1, f) ? c : EOF;
}
int getc(FILE *f) { return fgetc(f); }
int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *f) {
    if (c == EOF || f->pushed != EOF || !(f->flags & READABLE) || f->fd < 0) return EOF;
    if (f->writing) { if (drain(f)) return EOF; reset(f); }
    f->eof = 0;
    return f->pushed = (unsigned char)c;
}
char *fgets(char *s, int cap, FILE *f) {
    if (cap <= 0) return NULL;
    int i = 0;
    while (i < cap-1) {
        int c = fgetc(f);
        if (c == EOF) { if (!i || ferror(f)) return NULL; break; }
        s[i++] = c;
        if (c == '\n') break;
    }
    s[i] = 0;
    return s;
}
int fputc(int c, FILE *f) {
    unsigned char b = c;
    return fwrite(&b, 1, 1, f) ? b : EOF;
}
int putc(int c, FILE *f) { return fputc(c, f); }
int fputs(const char *s, FILE *f) {
    size_t n = strlen(s);
    return fwrite(s, 1, n, f) == n ? 0 : EOF;
}
void perror(const char *s) {
    int saved = errno;
    if (s && *s) { fputs(s, stderr); fputs(": ", stderr); }
    fputs(strerror(saved), stderr);
    fputc('\n', stderr);
    errno = saved;
}
int remove(const char *path) {
    /* unlink also handles dangling links and links to directories. */
    if (!unlink(path)) return 0;
    int error = errno;
    struct stat st;
    if (stat(path, &st)) return -1;
    if (st.st_type == CFOS_TYPE_DIR) return rmdir(path);
    errno = error;
    return -1;
}
