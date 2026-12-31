#ifndef CFOS_ROTATION_H
#define CFOS_ROTATION_H
#include <stdint.h>

#define ROTATE_TOGGLE UINT32_MAX
#define ROTATE_USAGE "rotate [0|90|180|240|270|360]"

static inline int parse_rotation(const char *arg, uint32_t *angle) {
    if (!arg) { *angle = ROTATE_TOGGLE; return 1; }
    if (!*arg) return 0;
    unsigned n = 0;
    while (*arg) {
        if (*arg < '0' || *arg > '9' || n > 36) return 0;
        n = n*10 + (*arg++ - '0');
    }
    *angle = n;
    return n == 0 || n == 90 || n == 180 || n == 240 || n == 270 || n == 360;
}
#endif
