bits 64
default rel
global _start
section .text
_start:
    cmp dword [value], 123
    jne .bad
    cmp byte [zeros + 8191], 0
    jne .bad
    mov byte [zeros], 1
    ; Grow across a page boundary. Both new pages must be zeroed.
    mov eax, 9
    mov edi, 4097
    int 0x80
    cmp rax, -1
    je .bad
    mov rbx, rax
    cmp byte [rbx + 4096], 0
    jne .bad
    mov byte [rbx + 4096], 1
    mov byte [rbx + 1], 2
    mov eax, 9
    mov rdi, -4096
    int 0x80
    sub rax, rbx
    cmp rax, 4097
    jne .bad
    mov eax, 9
    mov rdi, 0x8000000000000000
    int 0x80
    cmp rax, -1
    jne .bad
    mov eax, 9
    mov edi, 4096
    int 0x80
    sub rax, rbx
    cmp rax, 1
    jne .bad
    cmp byte [rbx + 1], 0
    jne .bad
    cmp byte [rbx + 4096], 0
    jne .bad
    mov edi, 37
    xor eax, eax
    int 0x80
.bad:
    ud2
section .data
value: dd 123
section .bss
zeros: resb 8192
