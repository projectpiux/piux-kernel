#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>

enum {
    SYS_READ = 0,
    SYS_WRITE = 1,
    SYS_OPEN = 2,
    SYS_CLOSE = 3,
    SYS_SEEK = 4,
    SYS_GETPID = 5,
    SYS_GETUID = 6,
    SYS_YIELD = 7,
    SYS_EXIT = 8,
    SYS_VIDEO_INFO = 9,
    SYS_VIDEO_CLEAR = 10,
    SYS_VIDEO_DRAW = 11,
    SYS_VIDEO_CAPTURE = 12,
    SYS_VIDEO_RESTORE = 13,
    SYS_VIDEO_BEGIN_FRAME = 14,
    SYS_VIDEO_BEGIN_REGION = 15,
    SYS_VIDEO_PRESENT = 16,
    SYS_KEYBOARD_POLL = 17,
    SYS_KEYBOARD_MODIFIERS = 18,
    SYS_MOUSE_POLL = 19,
    SYS_SYSTEM_INFO = 20,
    SYS_AUTH_INFO = 21,
    SYS_SHELL_EXEC = 22,
    SYS_MOUSE_INIT = 23,
    SYS_SPAWN = 24,
    SYS_WAIT = 25,
    SYS_IPC = 26,
    /* Copies the arguments into EBX, at most ECX bytes with the final NUL (0
       means 128). With both 0 it returns their length instead. */
    SYS_GETARGS = 27,
    SYS_LISTDIR = 28,
    SYS_MKDIR = 29,
    SYS_GETENV = 30,
    SYS_SETENV = 31,
    SYS_JOB_POLL = 32,
    SYS_DISPLAY_QUERY = 33,
    SYS_DISPLAY_SET = 34,
    SYS_UNLINK = 35,
    SYS_RMDIR = 36,
    SYS_RENAME = 37,
    /* Moves the end of the process heap (the break) to EBX and returns the
       resulting break. A request that cannot be satisfied, 0 included, changes
       nothing and returns the current break: the caller compares. Addresses
       have the top bit set, so the result must not be tested as "negative". */
    SYS_BRK = 38,
    /* Blocks the caller for at least EBX milliseconds. Returns 0, or the
       milliseconds left if something other than the timer ended the sleep. */
    SYS_SLEEP = 39
};

/* SYS_DISPLAY_QUERY fills this structure. Refresh rates are a software present
   cadence: the scan-out rate itself belongs to the display (or emulator). */
#define DISPLAY_MODE_COUNT 3
#define DISPLAY_REFRESH_COUNT 2

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t resolution;            /* 480, 720, 1080 or 0 when not a configured mode */
    uint32_t mode_resolution[DISPLAY_MODE_COUNT]; /* the mode table, shared with setdisplay */
    uint32_t mode_width[DISPLAY_MODE_COUNT];
    uint32_t mode_height[DISPLAY_MODE_COUNT];
    uint32_t refresh_rates[DISPLAY_REFRESH_COUNT];
    uint32_t refresh_rate;          /* current present cadence in Hz */
    uint32_t configured_resolution; /* value stored in /etc/xdg/piux/display */
    uint32_t configured_refresh;
    uint32_t config_source;         /* DISPLAY_SOURCE_* */
    uint32_t supported_resolutions; /* bit i set: display mode table entry i usable */
    uint32_t mode_generation;       /* changes every time the surface is re-created */
    uint32_t ticks;                 /* timer ticks, 100 per second */
    char driver[16];
} syscall_display_info_t;

/* SYS_DISPLAY_SET reads this structure. Zero means "keep the current value". */
typedef struct {
    uint32_t resolution;
    uint32_t refresh_rate;
    uint32_t persist;               /* non-zero: store the result in /etc/xdg/piux/display */
} syscall_display_request_t;

#define DISPLAY_SOURCE_DEFAULT 0
#define DISPLAY_SOURCE_FILE 1
#define DISPLAY_SOURCE_RECOVERED 2
#define DISPLAY_SOURCE_FALLBACK 3

/* SYS_DISPLAY_SET return values (negative on failure). */
#define DISPLAY_OK 0
#define DISPLAY_EINVAL (-1)         /* malformed value, e.g. refresh 45 */
#define DISPLAY_EUNSUPPORTED (-2)   /* resolution not in the mode table */
#define DISPLAY_EUNAVAILABLE (-3)   /* valid mode, but this hardware cannot drive it */
#define DISPLAY_EWRITE (-4)         /* mode applied, /etc/xdg/piux/display not updated */

/* SYS_SHELL_EXEC returns SHELL_JOB_FLAG | token when the line started a
   background job; the output then comes through SYS_JOB_POLL. */
#define SYSCALL_SHELL_JOB_FLAG 0x40000000u

/* Job flags: the owner wants the exit status reported after the output. */
#define SYSCALL_JOB_FLAG_REPORT_STATUS 1u

#define SYSCALL_JOB_RUNNING 0
#define SYSCALL_JOB_EXITED 1

/* SYS_JOB_POLL: copies up to capacity bytes of job output into buffer and
   reports the state of the job. */
typedef struct {
    uint32_t capacity;
    char *buffer;
    int32_t state;
    int32_t exit_status;
    uint32_t length;
    uint32_t flags;
} syscall_job_poll_t;

#define IPC_OP_START 1
#define IPC_OP_STOP 2
#define IPC_OP_RESTART 3
#define IPC_OP_RELOAD 4
#define IPC_OP_RELOAD_CONFIG 5
#define IPC_OP_STATUS 6
#define IPC_OP_PING 7
#define IPC_OP_REPLY 0x80

#define IPC_OK 0
#define IPC_ENOSVC 1
#define IPC_EALREADY 2
#define IPC_EBUSY 3
#define IPC_EINVAL 4
#define IPC_ECONF 5
#define IPC_EIO 6
#define IPC_EVERSION 7

typedef struct {
    uint32_t magic;
    uint8_t version;
    uint8_t op;
    uint8_t flags;
    uint8_t reserved;
    uint32_t seq;
    uint32_t arg_pid;
    char name[32];
    char extra[20];
} piux_ipc_msg_t;

#define PIUX_IPC_MAGIC 0x50495058U
#define PIUX_IPC_VERSION 1

typedef struct {
    int framebuffer_ready;
    int columns;
    int rows;
    int pixel_width;
    int pixel_height;
} syscall_video_info_t;

typedef struct {
    uint32_t type;
    int x;
    int y;
    uint32_t value;
    uint8_t alpha;
    uint8_t color;
    char character;
    uint32_t aux;
    uint32_t aux2;
} syscall_video_op_t;

typedef struct {
    int x;
    int y;
    int width;
    int height;
    uint8_t *buffer;
} syscall_video_region_t;

typedef struct {
    int8_t dx;
    int8_t dy;
    int8_t wheel;
    uint8_t buttons;
} syscall_mouse_event_t;

typedef struct {
    uint32_t memory_total_kb;
    uint32_t memory_used_kb;
    uint32_t memory_free_kb;
    uint32_t filesystem_blocks;
    uint32_t filesystem_free_blocks;
    uint32_t filesystem_block_size;
    int filesystem_mounted;
    int pid;
    int uid;
    char process_name[32];
    char os_name[32];
    char os_version[64];
} syscall_system_info_t;

typedef struct {
    int uid;
    int is_sudoer;
    char username[32];
    char current_path[128];
} syscall_auth_info_t;

typedef struct {
    uint32_t edi;
    uint32_t esi;
    uint32_t ebp;
    uint32_t original_esp;
    uint32_t ebx;
    uint32_t edx;
    uint32_t ecx;
    uint32_t eax;
} syscall_registers_t;

void syscall_init(void);
void syscall_dispatch(syscall_registers_t *registers);

/* The screen: which process drew the last frame, and the end of a frame left
   open by a program that did not get to present it. */
int syscall_owns_screen(int pid);
void syscall_close_frame(void);
void syscall_release_owned_by(int pid);

static inline int syscall_invoke(uint32_t number, uint32_t argument_one,
                                 uint32_t argument_two, uint32_t argument_three) {
    int result;
    asm volatile ("int $0x80"
                  : "=a"(result)
                  : "a"(number), "b"(argument_one), "c"(argument_two), "d"(argument_three)
                  : "memory");
    return result;
}

#endif
