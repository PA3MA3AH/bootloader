/*
 * Windows x64 __chkstk: the caller passes the frame size in RAX and
 * subtracts it from RSP after we return. Only R10, R11 and flags may change.
 * Keep the return address at [RSP] and probe from the caller's pre-call RSP.
 */
__attribute__((naked)) void __chkstk(void) {
    __asm__(
        "lea 8(%rsp), %r10\n"
        "mov %rax, %r11\n"
        "test %r11, %r11\n"
        "jz 3f\n"
        "1:\n"
        "cmp $4096, %r11\n"
        "jbe 2f\n"
        "sub $4096, %r10\n"
        "testb $0, (%r10)\n"
        "sub $4096, %r11\n"
        "jmp 1b\n"
        "2:\n"
        "sub %r11, %r10\n"
        "testb $0, (%r10)\n"
        "3:\n"
        "ret\n"
    );
}
