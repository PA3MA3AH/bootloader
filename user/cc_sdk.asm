; Private virtual files for libtcc. The kernel does not need a separate SDK mount.
section .rodata.sdk align=8
global cc_sdk
cc_sdk:
%macro asset 2
    section .rodata.bytes
    %%path: db "/cfos/", %1, 0
    align 8
    %%data: incbin %2
    %%end: db 0
    section .rodata.sdk
    dq %%path, %%data, %%end - %%data
%endmacro
asset "lib/crt0.o", "build/user/crt0.o"
asset "lib/libc.a", "build/libc.a"
asset "lib/libm.a", "build/libm.a"
asset "include/cfos_abi.h", "common/cfos_abi.h"
%macro headers 1-*
    %rep %0
        %defstr name %1
        %strcat src "user/include/", name
        %strcat dst "include/", name
        asset dst, src
        %rotate 1
    %endrep
%endmacro
headers HEADERS
dq 0, 0, 0
