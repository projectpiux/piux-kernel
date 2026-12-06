/*
 * start.S: entry point and syscall gate for the tools built with gcc (cc
 * itself and the seed compiler). Programs made by cc get an equivalent stub
 * from the code generator, so they do not link this file.
 */

    .section .text
    .globl _start
_start:
    call main
    movl %eax, %ebx
    movl $8, %eax
    int $0x80
1:  jmp 1b

/* int __syscall(int n, int a, int b, int c): the cc intrinsic, as a function. */
    .globl __syscall
__syscall:
    pushl %ebx
    movl 8(%esp), %eax
    movl 12(%esp), %ebx
    movl 16(%esp), %ecx
    movl 20(%esp), %edx
    int $0x80
    popl %ebx
    ret

    .section .note.GNU-stack,"",@progbits
