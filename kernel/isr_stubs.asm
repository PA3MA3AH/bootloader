BITS 64
default rel

section .text

extern interrupt_dispatch

global isr_stub_table

%macro PUSH_REGS 0
    push r15
    push r14
    push r13
    push r12
    push r11
    push r10
    push r9
    push r8
    push rsi
    push rdi
    push rbp
    push rdx
    push rcx
    push rbx
    push rax
%endmacro

%macro POP_REGS 0
    pop rax
    pop rbx
    pop rcx
    pop rdx
    pop rbp
    pop rdi
    pop rsi
    pop r8
    pop r9
    pop r10
    pop r11
    pop r12
    pop r13
    pop r14
    pop r15
%endmacro

%macro ISR_NOERR 1
global isr_stub_%1
isr_stub_%1:
    push qword 0
    push qword %1
    jmp isr_common_stub
%endmacro

%macro ISR_ERR 1
global isr_stub_%1
isr_stub_%1:
    push qword %1
    jmp isr_common_stub
%endmacro

isr_common_stub:
    cld
    PUSH_REGS

    mov rdi, rsp
    ; Long mode aligns the hardware frame. With vector/error and 15 GPRs
    ; saved, RSP is 16-byte aligned. C may use SSE before sched_tick runs.
    sub rsp, 512
    fxsave64 [rsp]
    ; Kernel arithmetic must not inherit user exception masks or rounding.
    fninit
    ldmxcsr [rel kernel_mxcsr]
    call interrupt_dispatch
    fxrstor64 [rsp]
    add rsp, 512

    POP_REGS
    add rsp, 16
    iretq

; Exceptions without CPU-pushed error code
ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7

; Exceptions with CPU-pushed error code
ISR_ERR   8

ISR_NOERR 9

ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14

ISR_NOERR 15
ISR_NOERR 16

ISR_ERR   17

ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20

ISR_ERR   21

ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28

ISR_ERR   29
ISR_ERR   30

ISR_NOERR 31

; IRQs and all other vectors without error code
%assign i 32
%rep 224
    ISR_NOERR i
%assign i i + 1
%endrep

section .rodata
kernel_mxcsr: dd 0x1f80
align 8

isr_stub_table:
%assign j 0
%rep 256
    dq isr_stub_%+j
%assign j j + 1
%endrep
