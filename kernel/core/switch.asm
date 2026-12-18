BITS 32

section .text
global process_enter_user_mode

%define PROCESS_USER_STACK_TOP 0x84000000
%define USER_CODE_SELECTOR     0x1b
%define USER_DATA_SELECTOR     0x23
; Reserved bit 1 plus IF: nothing of the kernel's own flags reaches ring 3.
%define USER_INITIAL_EFLAGS    0x202

; void process_enter_user_mode(void *entry): first entry of a process in ring 3.
; Every general register starts at zero, so no kernel value leaks out.
process_enter_user_mode:
    mov ecx, [esp+4]
    mov dx, USER_DATA_SELECTOR
    mov ds, dx
    mov es, dx
    mov fs, dx
    mov gs, dx
    push dword USER_DATA_SELECTOR
    push dword PROCESS_USER_STACK_TOP
    push dword USER_INITIAL_EFLAGS
    push dword USER_CODE_SELECTOR
    push ecx
    xor eax, eax
    xor ebx, ebx
    xor ecx, ecx
    xor edx, edx
    xor esi, esi
    xor edi, edi
    xor ebp, ebp
    iretd
