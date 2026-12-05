#include <stdint.h>
#include "about.h"
#include "../../lib/api.h"

/*
 * "About Piux": a graphical window with three pages (About, License, Links).
 * Text is word-wrapped to the window and scrolls with the arrow keys or the
 * mouse wheel. Tabs switch with the arrow keys or a click.
 */

#define HEADER_HEIGHT   92
#define TAB_TOP         HEADER_HEIGHT
#define TAB_HEIGHT      28
#define TAB_WIDTH       120
#define TAB_GAP         6
#define TAB_LEFT        12
#define FOOTER_HEIGHT   24
#define TEXT_TOP        (TAB_TOP + TAB_HEIGHT + 10)
#define TEXT_LEFT       18
#define TEXT_SCALE      1
#define HEADING_SCALE   2
#define LINE_GAP        4
#define SCROLL_STEP     24
#define PAGE_COUNT      3
#define LINE_BUFFER     160
#define WORD_LIMIT      48

#define COLOR_HEADER    0x0B60B0u
#define COLOR_TITLE     0xFFFFFFu
#define COLOR_SUBTITLE  0xD0E0F0u
#define COLOR_BACKGROUND 0x14181Fu
#define COLOR_TABBAR    0x1C222Bu
#define COLOR_TAB_ON    0x242830u
#define COLOR_TAB_OFF   0x808890u
#define COLOR_TAB_HOVER 0xC8D0D8u
#define COLOR_TAB_HOVER_BG 0x1F2630u
#define COLOR_TEXT      0xE0E0E0u
#define COLOR_MUTED     0x9098A0u
#define COLOR_HEADING   0x7FBAFFu
#define COLOR_FOOTER    0x606870u

static const char *const page_titles[PAGE_COUNT] = { "About", "License", "Links" };

static int current_page;
static int scroll;
static int max_scroll;
/* Tab under the pointer (-1 for none), and the value last drawn. */
static int hover_tab;
static int drawn_hover_tab;

/* Layout state for one render pass. A pass with draw = 0 only measures. */
typedef struct {
    int draw;
    int cursor;
    int scroll;
    int top;
    int bottom;
    int left;
    int width;
} page_layout_t;

static int line_height(int scale) {
    return PIXFONT_HEIGHT * scale + LINE_GAP;
}

static int characters_fit(int width, int scale) {
    int advance = (PIXFONT_WIDTH + 1) * scale;
    int count = width / advance;
    return count > LINE_BUFFER - 1 ? LINE_BUFFER - 1 : count;
}

/* Draws one line at the current cursor if it is inside the text area. */
static void draw_line(page_layout_t *page, const char *text, int x, int scale, uint32_t color) {
    int screen_y = page->top + page->cursor - page->scroll;
    int height = line_height(scale);
    if (page->draw && screen_y >= page->top && screen_y + height <= page->bottom)
        pixel_draw_text_scaled(x, screen_y, text, color, scale);
    page->cursor += height;
}

static void gap(page_layout_t *page, int pixels) {
    page->cursor += pixels;
}

static void heading(page_layout_t *page, const char *text) {
    gap(page, 6);
    draw_line(page, text, page->left, HEADING_SCALE, COLOR_HEADING);
    gap(page, 2);
}

/* Word-wraps text into the column. The first line starts with prefix. */
static void paragraph(page_layout_t *page, const char *prefix, const char *text, uint32_t color) {
    char line[LINE_BUFFER];
    int limit = characters_fit(page->width, TEXT_SCALE);
    int length = 0;
    int index = 0;
    int first = 1;

    if (limit > LINE_BUFFER - 1) limit = LINE_BUFFER - 1;
    line[0] = '\0';
    for (int i = 0; prefix[i] && length < limit; i++) line[length++] = prefix[i];
    line[length] = '\0';

    while (text[index]) {
        char word[WORD_LIMIT + 1];
        int word_length = 0;
        int space;
        while (text[index] == ' ') index++;
        while (text[index] && text[index] != ' ' && word_length < WORD_LIMIT) word[word_length++] = text[index++];
        while (text[index] && text[index] != ' ') index++;
        word[word_length] = '\0';
        if (word_length == 0) continue;

        space = length > 0 && line[length - 1] != ' ' ? 1 : 0;
        if (length + space + word_length > limit && length > 0) {
            draw_line(page, line, page->left, TEXT_SCALE, color);
            length = 0;
            line[0] = '\0';
            first = 0;
            space = 0;
        }
        if (space) line[length++] = ' ';
        for (int i = 0; i < word_length; i++) line[length++] = word[i];
        line[length] = '\0';
    }
    if (length > 0 || first) draw_line(page, line, page->left, TEXT_SCALE, color);
    gap(page, 4);
}

static void body(page_layout_t *page, const char *text) {
    paragraph(page, "", text, COLOR_TEXT);
}

static void bullet(page_layout_t *page, const char *text) {
    paragraph(page, "- ", text, COLOR_TEXT);
}

static void muted(page_layout_t *page, const char *text) {
    paragraph(page, "", text, COLOR_MUTED);
}

static void page_about(page_layout_t *page) {
    heading(page, "What is Piux");
    body(page, "Piux is an experimental operating system built to be read, "
               "understood and modified. It boots through GRUB, mounts a real "
               "ext2 disk and starts PDE, its desktop environment. It is written "
               "from scratch in freestanding C and NASM.");
    heading(page, "Highlights");
    bullet(page, "32-bit protected mode with paging, interrupts and ring 3 programs.");
    bullet(page, "A Unix-like VFS with file descriptors, device nodes and /proc.");
    bullet(page, "Read and write ext2 filesystem, with a RAM fallback.");
    bullet(page, "Kernel modules for the VFS, the commands, networking and the installer.");
    bullet(page, "A networking stack: ARP, IP, UDP, TCP, HTTP and HTTPS.");
    bullet(page, "Native framebuffer graphics at 480p, 720p or 1080p.");
    bullet(page, "The PDE desktop, the pix package manager and XDG-based configuration.");
    heading(page, "Philosophy");
    body(page, "Small size, simplicity, direct hardware interaction and learning "
               "by implementation.");
    heading(page, "Release");
    body(page, "Piux follows a rolling-release model. Every commit can be built "
               "into a working system. Architecture: x86 (i386), boot with GRUB "
               "Multiboot1.");
}

static void page_license(page_layout_t *page) {
    heading(page, "GNU General Public License v3");
    body(page, "Piux is free software released under the GNU General Public "
               "License, version 3 (GPLv3). The full text is in the LICENSE file "
               "of the repository.");
    heading(page, "What it means for you");
    bullet(page, "You may run, study, change and redistribute Piux.");
    bullet(page, "If you distribute Piux or a modified version, you must give the "
                 "recipients the source code under the same license.");
    bullet(page, "Modified versions must carry notices that you changed the files, with the date.");
    heading(page, "No warranty");
    body(page, "The program is distributed in the hope that it will be useful, "
               "but WITHOUT ANY WARRANTY, without even the implied warranty of "
               "MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.");
    heading(page, "Full text");
    muted(page, "github.com/projectpiux/piux-kernel, file LICENSE");
}

static void page_links(page_layout_t *page) {
    heading(page, "Source code");
    body(page, "github.com/projectpiux/piux-kernel");
    heading(page, "Community");
    body(page, "Chat, questions and build reports: fluxer.gg/grjrqjHM");
    heading(page, "Contributing");
    body(page, "Fork the repository, make a branch, and open a pull request. "
               "Read CONTRIBUTING.md first. Bugs and questions go in an issue, "
               "with your build output, QEMU setup and hardware details.");
    heading(page, "Contributors");
    body(page, "Thank you to everyone who contributed. The list is in "
               "THANK-YOU-CONTRIBUTORS.md.");
    muted(page, "This window shows text only. Open the addresses above in a "
                "browser on another computer.");
}

static void render_text(page_layout_t *page) {
    if (current_page == 0) page_about(page);
    else if (current_page == 1) page_license(page);
    else page_links(page);
}

static int tab_left(int index) {
    return TAB_LEFT + index * (TAB_WIDTH + TAB_GAP);
}

static void render_header(app_context_t *context) {
    int width = context->content.width;
    int x = context->content.x;
    int y = context->content.y;
    pixel_fill_rect(x, y, width, HEADER_HEIGHT, COLOR_HEADER);
    pixel_draw_text_scaled(x + TEXT_LEFT, y + 12, "Piux", COLOR_TITLE, 3);
    pixel_draw_text(x + TEXT_LEFT, y + HEADER_HEIGHT - 24,
                    "About Piux - a small Unix-like OS for 32-bit x86", COLOR_SUBTITLE);
}

/* Index of the tab under a point given in content coordinates, or -1. */
static int tab_at(int x, int y) {
    if (y < TAB_TOP || y >= TAB_TOP + TAB_HEIGHT) return -1;
    for (int index = 0; index < PAGE_COUNT; index++) {
        int left = tab_left(index);
        if (x >= left && x < left + TAB_WIDTH) return index;
    }
    return -1;
}

static void render_tabs(app_context_t *context) {
    int x = context->content.x;
    int y = context->content.y + TAB_TOP;
    pixel_fill_rect(x, y, context->content.width, TAB_HEIGHT, COLOR_TABBAR);
    for (int index = 0; index < PAGE_COUNT; index++) {
        int active = index == current_page;
        int hovered = index == hover_tab && !active;
        int tab_x = x + tab_left(index);
        if (active) {
            pixel_fill_rect(tab_x, y, TAB_WIDTH, TAB_HEIGHT, COLOR_TAB_ON);
            pixel_fill_rect(tab_x, y, TAB_WIDTH, 2, COLOR_HEADER);
        } else if (hovered) {
            pixel_fill_rect(tab_x, y, TAB_WIDTH, TAB_HEIGHT, COLOR_TAB_HOVER_BG);
            pixel_fill_rect(tab_x, y + TAB_HEIGHT - 2, TAB_WIDTH, 2, COLOR_HEADER);
        }
        pixel_draw_text(tab_x + 12, y + (TAB_HEIGHT - PIXFONT_HEIGHT) / 2,
                        page_titles[index],
                        active ? COLOR_TITLE : (hovered ? COLOR_TAB_HOVER : COLOR_TAB_OFF));
    }
    drawn_hover_tab = hover_tab;
}

static void render_footer(app_context_t *context) {
    int y = context->content.y + context->content.height - FOOTER_HEIGHT;
    pixel_fill_rect(context->content.x, y, context->content.width, FOOTER_HEIGHT, COLOR_TABBAR);
    pixel_draw_text(context->content.x + TEXT_LEFT, y + (FOOTER_HEIGHT - PIXFONT_HEIGHT) / 2,
                    "Left/Right: pages   Up/Down or wheel: scroll", COLOR_FOOTER);
}

static void about_render(app_context_t *context) {
    int top = context->content.y + TEXT_TOP;
    int bottom = context->content.y + context->content.height - FOOTER_HEIGHT;
    page_layout_t measure = { 0, 0, 0, top, bottom,
                              context->content.x + TEXT_LEFT,
                              context->content.width - 2 * TEXT_LEFT };
    page_layout_t draw;
    int text_height;

    pixel_fill_rect(context->content.x, context->content.y,
                    context->content.width, context->content.height, COLOR_BACKGROUND);
    render_header(context);
    render_tabs(context);

    /* First pass measures the text to know how far it can scroll. */
    render_text(&measure);
    text_height = measure.cursor;
    max_scroll = text_height > bottom - top ? text_height - (bottom - top) : 0;
    if (scroll > max_scroll) scroll = max_scroll;
    if (scroll < 0) scroll = 0;

    draw = measure;
    draw.draw = 1;
    draw.cursor = 0;
    draw.scroll = scroll;
    render_text(&draw);

    render_footer(context);
}

static void select_page(int page) {
    if (page < 0) page = PAGE_COUNT - 1;
    if (page >= PAGE_COUNT) page = 0;
    if (page != current_page) scroll = 0;
    current_page = page;
}

static void scroll_by(int amount) {
    scroll += amount;
    if (scroll < 0) scroll = 0;
    if (scroll > max_scroll) scroll = max_scroll;
}

static int about_initialize(app_context_t *context) {
    (void)context;
    current_page = 0;
    scroll = 0;
    max_scroll = 0;
    hover_tab = -1;
    drawn_hover_tab = -1;
    return 0;
}

static void about_handle_event(app_context_t *context, const app_event_t *event) {
    (void)context;
    if (event->type == APP_EVENT_KEY) {
        if (event->key == KEY_ARROW_LEFT) select_page(current_page - 1);
        else if (event->key == KEY_ARROW_RIGHT) select_page(current_page + 1);
        else if (event->key == KEY_ARROW_UP) scroll_by(-SCROLL_STEP);
        else if (event->key == KEY_ARROW_DOWN) scroll_by(SCROLL_STEP);
        return;
    }

    /* The desktop sends a press (buttons set) once, and movement without a
       button. A wheel step scrolls: positive moves the text down, as in the
       terminal. */
    if (event->wheel) {
        scroll_by(event->wheel * SCROLL_STEP);
        return;
    }
    if (event->buttons & MOUSE_BUTTON_LEFT) {
        int index = tab_at(event->x, event->y);
        if (index >= 0) select_page(index);
        hover_tab = index;
        return;
    }
    hover_tab = tab_at(event->x, event->y);
}

/* Asks the desktop for a redraw when the tab under the pointer changed. */
static int about_tick(app_context_t *context) {
    (void)context;
    return hover_tab != drawn_hover_tab;
}

static void about_shutdown(app_context_t *context) {
    (void)context;
}

const app_definition_t about_application = {
    "about",
    "About Piux",
    about_initialize,
    about_render,
    about_handle_event,
    about_shutdown,
    about_tick,
    0
};
