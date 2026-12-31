; The Makefile supplies the same program list as the standalone FAT32 image.
; Keep intact ELF files: the normal Ring 3 loader validates and maps them.
section .rodata.index align=8
global boot_programs
boot_programs:

%macro program 1
    %defstr name %1
    %strcat path "build/user/", name, ".elf"
    section .rodata.files
    %%path: db "/system/", name, ".elf", 0
    %%data: incbin path
    %%end:
    section .rodata.index
    dq %%path, %%data, %%end - %%data
%endmacro

%macro bundle 1-*
    %rep %0
        program %1
        %rotate 1
    %endrep
%endmacro
bundle PROGRAMS
dq 0, 0, 0
