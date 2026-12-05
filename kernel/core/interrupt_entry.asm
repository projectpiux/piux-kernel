BITS 32

section .text
extern timer_tick
extern process_timer_tick
extern outb
extern mouse_irq_handler
global timer_entry
global mouse_entry
timer_entry:
    pusha
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    ; CPL of the interrupted code: the iret frame sits at [esp+48] (EIP),
    ; [esp+52] (CS) after pusha and the four segment pushes.
    mov eax, [esp+52]
    and eax, 3
    push eax
    call timer_tick
    add esp, 4
    pop gs
    pop fs
    pop es
    pop ds
    popa
    iretd

mouse_entry:
    pusha
    push ds
    push es
    push fs
    push gs
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    call mouse_irq_handler
    mov al, 0x20
    mov dx, 0xa0
    pop gs
    pop fs
    pop es
    pop ds
    out dx, al
    mov dx, 0x20
    out dx, al
    popa
    iretd
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
