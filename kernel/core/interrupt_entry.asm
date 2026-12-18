BITS 32

section .text
extern timer_tick
extern process_timer_tick
extern outb
extern mouse_irq_handler
global timer_entry
global mouse_entry
; Ring 3 may enter with the direction flag set; the C code below relies on it
; being clear (the iret frame gives the flag back to the interrupted code).
timer_entry:
    cld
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
    cld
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

; The keyboard only wakes the processor up. The byte stays in the controller: the
; code that waits for a key reads it, and the port is shared with the mouse.
global keyboard_entry
keyboard_entry:
    push eax
    mov al, 0x20
    out 0x20, al
    pop eax
    iretd

; Spurious interrupts (line 7 of an 8259) are not in service, so they get no end
; of interrupt. The master did see a real request on its line 2 for a spurious
; one of the slave.
global irq_spurious_master_entry
global irq_spurious_slave_entry
irq_spurious_slave_entry:
    push eax
    mov al, 0x20
    out 0x20, al
    pop eax
irq_spurious_master_entry:
    iretd
