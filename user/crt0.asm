bits 64
global _start
extern main
extern exit

section .text.start
_start:
    xor ebp, ebp
    mov rdi, [rsp]          ; argc
    lea rsi, [rsp + 8]      ; argv
    lea rdx, [rsi + rdi*8 + 8] ; envp after argv NULL
    and rsp, -16
    call main
    mov edi, eax
    call exit
    hlt
    jmp $
