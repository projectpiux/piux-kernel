#ifndef PIUX_USER_API_H
#define PIUX_USER_API_H

#include <stdint.h>
#include "../../kernel/core/syscall.h"

#define PIUX_IPC_MAGIC 0x50495058U
#define PIUX_IPC_VERSION 1
#define PIUX_EXIT_TO_RECOVERY_SHELL 0x504958U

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
#define MOUSE_BUTTON_LEFT 0x01

#define PIXFONT_WIDTH  6
#define PIXFONT_HEIGHT 16
#define PIXFONT_SCALE  1
int pixfont_pixel(char character, int x, int y);

typedef syscall_mouse_event_t mouse_event_t;

extern int video_framebuffer_ready;
extern int video_columns;
extern int video_rows;
extern int video_pixel_width;
extern int video_pixel_height;

void user_api_init(void);
int user_get_system_info(syscall_system_info_t *info);
int user_display_query(syscall_display_info_t *info);
int user_display_set(const syscall_display_request_t *request);
int user_get_auth_info(syscall_auth_info_t *info);
int user_shell_execute(const char *command, char *output, uint32_t capacity);

int user_spawn(const char *path, const char *args);
int user_wait(int pid, int *status);
int user_wait_nonblocking(int *status);
int user_getpid(void);
int user_ipc_recv(void *message);
int user_ipc_try_recv(void *message);
int user_ipc_send(int target_pid, const void *message);
void user_getargs(char *buffer, uint32_t capacity);
void user_exit(int status) __attribute__((noreturn));
int user_write(const char *buffer, int length);
int user_write_fd(int fd, const char *buffer, int length);
int user_open(const char *path, int flags);
int user_read(int fd, void *buffer, int length);
int user_close(int fd);
int user_listdir(const char *path, char *buffer, uint32_t capacity);
int user_mkdir(const char *path);
int user_unlink(const char *path);
int user_rmdir(const char *path);
int user_rename(const char *from, const char *to);
int user_getenv(const char *name, char *buffer, uint32_t capacity);
int user_job_poll(uint32_t token, syscall_job_poll_t *poll);
int user_setenv(const char *name, const char *value);

/* Process heap. user_brk() moves the end of the heap and returns the resulting
   one (compare it with the request; 0 only asks). user_sbrk() moves it by an
   amount and returns the previous end, or USER_SBRK_FAILED. */
#define USER_SBRK_FAILED ((void *)-1)
uint32_t user_brk(uint32_t address);
void *user_sbrk(int increment);

/* Blocks for at least the given time, and little more if the CPU is free.
   Returns 0, or the time left if the sleep was cut short. */
int user_sleep_ms(uint32_t milliseconds);
unsigned int user_sleep(unsigned int seconds);
int user_usleep(unsigned int microseconds);

void video_clear(void);
void video_put_cell(int column, int row, char character, uint8_t color);
void video_put_pixel(int x, int y, uint32_t color, uint8_t alpha);
void video_fill_rect(int x, int y, int width, int height, uint32_t color, uint8_t alpha);
void pixel_draw_text(int x, int y, const char *text, uint32_t color);
void pixel_draw_text_scaled(int x, int y, const char *text, uint32_t color, int scale);
int pixel_text_width(const char *text);
int pixel_text_width_scaled(const char *text, int scale);
static inline void pixel_fill_rect(int x, int y, int w, int h, uint32_t color) {
    video_fill_rect(x, y, w, h, color, 255);
}
void video_capture_region(int x, int y, int width, int height, uint8_t *buffer);
void video_restore_region(int x, int y, int width, int height, const uint8_t *buffer);
int video_begin_frame(void);
int video_begin_region_frame(int x, int y, int width, int height);
void video_present(void);
void video_present_region(void);

int keyboard_try_read_char(void);
int keyboard_is_ctrl_pressed(void);
int keyboard_is_alt_pressed(void);
void mouse_init(void);
int mouse_poll(mouse_event_t *event);

void vga_clear(void);

#endif