bits 64
default rel
global _start
section .text
_start:
    mov eax, 2
    mov edi, 1
    lea rsi, [prompt]
    mov edx, length
    int 0x80
    mov eax, 1
    xor edi, edi
    lea rsi, [key]
    mov edx, 1
    int 0x80
    cmp rax, 1
    jne .bad
    mov eax, 2
    mov edi, 1
    mov edx, 2
    int 0x80
    xor edi, edi
    xor eax, eax
    int 0x80
.bad:
    ud2
prompt: db "Ring 3 - press a key: "
length equ $-prompt
section .data
key: db 0, 10
