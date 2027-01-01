#include <stdint.h>

/* TinyCC emits a call to __va_arg for the SysV x86-64 va_list declared in
 * tccdefs.h. Its prologue saves six integer and eight vector registers. */
typedef struct {
    unsigned gp_offset, fp_offset;
    char *overflow, *registers;
} tcc_va_list;

#ifdef __TINYC__
void *__va_arg(__builtin_va_list list, int kind, int size, int align) {
#else
void *__va_arg(void *list, int kind, int size, int align) {
#endif
    tcc_va_list *ap = (tcc_va_list *)list;
    unsigned bytes = ((unsigned)size + 7) & ~7U;
    if (kind == 0 && bytes <= 48 && ap->gp_offset <= 48 - bytes) {
        char *p = ap->registers + ap->gp_offset;
        ap->gp_offset += bytes;
        return p;
    }
    if (kind == 1 && ap->fp_offset < 176) {
        char *p = ap->registers + ap->fp_offset;
        ap->fp_offset += 16;
        return p;
    }
    uintptr_t p = (uintptr_t)ap->overflow;
    if (align > 8) p = (p + 15) & ~(uintptr_t)15;
    ap->overflow = (char *)(p + bytes);
    return (void *)p;
}
