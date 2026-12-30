BITS 64
default rel

section .text

global gdt_load

; SysV: RDI = GDTR pointer, RSI = code selector, RDX = data selector, RCX = TSS selector.
gdt_load:
    lgdt [rdi]

    ; Reload CS without disturbing the caller's return address.
    push rsi
    lea rax, [rel .reload_segments]
    push rax
    retfq

.reload_segments:
    mov ss, dx
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx
    ltr cx
    ret
