bits 64
default rel
global _start
section .text
_start:
    mov eax, 13
    xor edi, edi
    int 0x80
    cmp rax, -1
    jne .bad
    mov eax, 13
    lea rdi, [path]
    int 0x80
    test rax, rax
    jle .bad
    mov rdi, rax
    mov eax, 8
    int 0x80
    cmp rax, 37
    jne .bad
    mov eax, 8
    int 0x80
    cmp rax, -1
    jne .bad
    ; Exit without waiting for a second child. It must be detached.
    mov eax, 13
    lea rdi, [path]
    int 0x80
    test rax, rax
    jle .bad
    xor edi, edi
    xor eax, eax
    int 0x80
.bad:
    ud2
section .data
path: db "/sd1p1/child.elf", 0
