section .rodata
global cfos_math_header
cfos_math_header:
    incbin "kernel/tcc/math/api.h"
    db 0
