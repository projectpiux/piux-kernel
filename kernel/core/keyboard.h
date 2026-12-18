#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>

#define KEY_ARROW_UP    0x100
#define KEY_ARROW_DOWN  0x101
#define KEY_ARROW_LEFT  0x102
#define KEY_ARROW_RIGHT 0x103
#define KEY_DELETE      0x104
#define KEY_HOME        0x105
#define KEY_END         0x106
#define KEY_PAGE_UP     0x107
#define KEY_PAGE_DOWN   0x108
#define KEY_INSERT      0x109
/* F1 to F12 are KEY_F1 + n for n from 0 to 11. */
#define KEY_F1          0x110

typedef enum {
    KEYBOARD_LAYOUT_US = 0,
    KEYBOARD_LAYOUT_IT = 1
} keyboard_layout_t;

/* Lets the keyboard interrupt through; needs the IDT and the 8259 ready. */
void keyboard_init(void);

/* Waits for a key with the processor halted. */
int keyboard_read_char(void);
int keyboard_try_read_char(void);
int keyboard_is_shift_pressed(void);
int keyboard_is_ctrl_pressed(void);
int keyboard_is_alt_pressed(void);
uint8_t keyboard_get_last_scancode(void);
void keyboard_set_layout(keyboard_layout_t layout);
keyboard_layout_t keyboard_get_layout(void);
void keyboard_load_layout_from_config(void);
void keyboard_load_user_layout(void);

#endif
