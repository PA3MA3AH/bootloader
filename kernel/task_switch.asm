BITS 64
default rel

section .text

global task_switch_asm
global task_return_asm
global task_user_asm
global task_fork_asm
extern sys_exit
extern task_destroy

; SysV: rdi = from context, rsi = to context, rdx = &current_task, rcx = next task,
; r8 = exiting task or NULL.
; Cooperative kernel switch. Both contexts and kernel code must stay mapped.
task_switch_asm:
    pushfq
    cli
    pop qword [rdi + 136]

    mov [rdi + 0],  rax
    mov [rdi + 8],  rbx
    mov [rdi + 16], rcx
    mov [rdi + 24], rdx
    mov [rdi + 32], rsi
    mov [rdi + 40], rdi
    mov [rdi + 48], rbp
    ; Save the caller's RSP as it will be after RET, and its RIP separately.
    lea rax, [rsp + 8]
    mov [rdi + 56], rax
    mov [rdi + 64], r8
    mov [rdi + 72], r9
    mov [rdi + 80], r10
    mov [rdi + 88], r11
    mov [rdi + 96], r12
    mov [rdi + 104], r13
    mov [rdi + 112], r14
    mov [rdi + 120], r15

    mov rax, [rsp]
    mov [rdi + 128], rax
    mov rax, cr3
    mov [rdi + 144], rax
    fxsave64 [rdi + 160]

    mov [rdx], rcx
    cmp rax, [rsi + 144]
    je .same_address_space
    mov rax, [rsi + 144]
    mov cr3, rax
.same_address_space:
    ; Only the destination stack is safe for freeing the exiting task.
    ; This also runs when switching to a brand new task or idle. Keep IF
    ; clear and restore the destination FPU state after the C call.
    test r8, r8
    jz .restore
    mov r12, rsi
    mov rsp, [rsi + 56]
    and rsp, -16
    mov rdi, r8
    call task_destroy
    mov rsi, r12
.restore:
    fxrstor64 [rsi + 160]
    ; Construct the return frame on the destination stack only.
    mov rsp, [rsi + 56]
    push qword [rsi + 128]
    push qword [rsi + 136]

    mov rax, [rsi + 0]
    mov rbx, [rsi + 8]
    mov rcx, [rsi + 16]
    mov rdx, [rsi + 24]
    mov rbp, [rsi + 48]
    mov r8,  [rsi + 64]
    mov r9,  [rsi + 72]
    mov r10, [rsi + 80]
    mov r11, [rsi + 88]
    mov r12, [rsi + 96]
    mov r13, [rsi + 104]
    mov r14, [rsi + 112]
    mov r15, [rsi + 120]
    mov rdi, [rsi + 40]
    mov rsi, [rsi + 32]

    ; IRQs may resume only once the destination state is complete.
    popfq
    ret

; Fresh task only. The other GPRs and FXSAVE image were zero-initialized.
; RDI = user PC, RSI = user SP, RDX = CS, RCX = SS.
task_user_asm:
    mov ds, cx
    mov es, cx
    mov fs, cx
    mov gs, cx
    push rcx
    push rsi
    push qword 0x202
    push rdx
    push rdi
    xor edi, edi
    xor esi, esi
    xor edx, edx
    xor ecx, ecx
    iretq

; Forked child only. RSP points to a copied INTERRUPT_FRAME whose RAX is 0.
task_fork_asm:
    mov ax, 0x23
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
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
    add rsp, 16
    iretq

; A new task's entry function returned. Its RSP is now 16-byte aligned.
task_return_asm:
    xor edi, edi
    call sys_exit
    ; No runnable successor. Never return through uninitialized stack data.
.idle:
    sti
    hlt
    jmp .idle
