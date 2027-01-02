/*
 * terminal.c — Userspace framebuffer terminal for ShedKernel
 *
 * Renders an 80x30 text terminal directly to the framebuffer via
 * syscalls. 8x8 bitmap font baked in. Black bg, white text, blinking
 * block cursor. Shell commands run inside the same process.
 */

#include "shed.h"
#include <stdint.h>
#include <string.h>
#include "font8x8.h"

/* =========================================================
 * Config
 * ========================================================= */

#define FB_WIDTH      640
#define FB_HEIGHT     480
#define FB_WIDTH	  400
#define FB_HEIGHT	  240
#define FONT_W        8
#define FONT_H        8
#define TERM_COLS     (FB_WIDTH  / FONT_W)   /* 80 */
#define TERM_ROWS     (FB_HEIGHT / FONT_H)   /* 60 */
#define SCROLLBACK    4                       /* rows kept above on scroll */


#define COL_BG        0x00000000U
#define COL_FG        0x00FFFFFFU
#define COL_PROMPT    0x0055FF55U   /* bright green */
#define COL_CURSOR    0x00FFFFFFU


/* =========================================================
 * Framebuffer syscall (new syscall 17)
 * Kernel: sys_fb_blit(uint32_t *pixels, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
 * For now we use put_pixel (syscall 18) per pixel — fast enough at 8x8
 * ========================================================= */

static inline void sys_fb_fill_rect(int x, int y, int w, int h, uint32_t colour)
{
    uint32_t ret;
    asm volatile("int $0x80"
        : "=a"(ret)
        : "a"(17U), "b"((uint32_t)x), "c"((uint32_t)y), "d"((uint32_t)((w << 16) | (uint16_t)h))
    );
    (void)colour; /* colour passed via shared mem below */
}

static inline void sys_fb_put_pixel(int x, int y, uint32_t colour)
{
    if (x < 0 || y < 0 || x >= FB_WIDTH || y >= FB_HEIGHT) return;
    ((uint32_t *)0x52000000)[y * FB_WIDTH + x] = colour;
}

/* =========================================================
 * Terminal state
 * ========================================================= */

static int  cur_row = 0;
static int  cur_col = 0;
static int  cursor_visible = 1;

/* =========================================================
 * Draw a single glyph at pixel coords (px, py)
 * ========================================================= */

static void draw_char(int col, int row, char c, uint32_t fg, uint32_t bg)
{
    int px = col * FONT_W;
    int py = row * FONT_H;

    const uint8_t *glyph;
    if (c >= 0x20 && c <= 0x7E)
        glyph = font8x8[(uint8_t)c - 0x20];
    else
        glyph = font8x8[0]; /* space for unknown */

    for (int row_i = 0; row_i < FONT_H; row_i++) {
        uint8_t bits = glyph[row_i];
        for (int col_i = 0; col_i < FONT_W; col_i++) {
            uint32_t colour = (bits & (0x80 >> col_i)) ? fg : bg;
            sys_fb_put_pixel(px + col_i, py + row_i, colour);
        }
    }
}

static void draw_cursor(int col, int row, int on)
{
    int px = col * FONT_W;
    int py = row * FONT_H;
    uint32_t colour = on ? COL_CURSOR : COL_BG;
    for (int row_i = 6; row_i < FONT_H; row_i++)
        for (int col_i = 0; col_i < FONT_W; col_i++)
            sys_fb_put_pixel(px + col_i, py + row_i, colour);
}

/* =========================================================
 * Terminal operations
 * ========================================================= */

static void term_scroll(void)
{
    /* Blit rows 1..TERM_ROWS-1 up by one — done via redraw from a
     * screen buffer. For now just clear and redraw prompt.
     * A proper implementation would keep a char buffer and redraw. */
    /* Clear screen */
    for (int r = 0; r < TERM_ROWS; r++)
        for (int c = 0; c < TERM_COLS; c++)
            draw_char(c, r, ' ', COL_FG, COL_BG);
    cur_row = 0;
    cur_col = 0;
}

static void term_newline(void)
{
    cur_col = 0;
    cur_row++;
    if (cur_row >= TERM_ROWS)
        term_scroll();
}

static void term_putchar(char c)
{
    if (c == '\n') {
        term_newline();
        return;
    }
    if (c == '\r') {
        cur_col = 0;
        return;
    }
    if (c == '\b') {
        if (cur_col > 0) {
            cur_col--;
            draw_char(cur_col, cur_row, ' ', COL_FG, COL_BG);
        }
        return;
    }
    draw_char(cur_col, cur_row, c, COL_FG, COL_BG);
    cur_col++;
    if (cur_col >= TERM_COLS)
        term_newline();
}

static void term_print(const char *s)
{
    while (*s)
        term_putchar(*s++);
}

static void term_print_col(const char *s, uint32_t fg)
{
    while (*s) {
        char c = *s++;
        if (c == '\n') { term_newline(); continue; }
        draw_char(cur_col, cur_row, c, fg, COL_BG);
        cur_col++;
        if (cur_col >= TERM_COLS) term_newline();
    }
}

/* =========================================================
 * Simple itoa for terminal output
 * ========================================================= */

static void term_print_int(int n)
{
    if (n < 0) { term_putchar('-'); n = -n; }
    if (n >= 10) term_print_int(n / 10);
    term_putchar('0' + (n % 10));
}

/* =========================================================
 * Line reader — echoes to terminal, handles backspace
 * ========================================================= */

#define INPUT_BUF 256

static int read_line(char *buf, int max)
{
    int pos = 0;
    while (1) {
        draw_cursor(cur_col, cur_row, cursor_visible);
		sys_present();
        char c = sys_getchar();
        draw_cursor(cur_col, cur_row, 0); /* erase cursor before moving */

        if (c == '\n' || c == '\r') {
            buf[pos] = '\0';
            term_putchar('\n');
            return pos;
        }
        if (c == '\b' || c == 127) {
            if (pos > 0) {
                pos--;
                term_putchar('\b');
            }
            continue;
        }
        if (pos < max - 1) {
            buf[pos++] = c;
            term_putchar(c);
        }
    }
}

/* =========================================================
 * Tokeniser
 * ========================================================= */

#define MAX_ARGS 16

static int tokenise(char *line, char **argv)
{
    int argc = 0;
    char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
        if (argc >= MAX_ARGS - 1) break;
    }
    argv[argc] = 0;
    return argc;
}

/* =========================================================
 * Built-in commands
 * ========================================================= */

static void cmd_help(void)
{
    term_print("ShedKernel Terminal\n");
    term_print("Commands: help  ls  touch <f>  del <f>  cat <f>  clear  exit  edit\n");
}

static void cmd_ls(void)
{
    static char buf[2560];
    int n;
    asm volatile("int $0x80" : "=a"(n)
        : "a"(19U), "b"(buf), "c"(sizeof(buf)): "memory");
    term_print(n ? buf : " (empty)\n");
}

static void cmd_clear(void)
{
    for (int r = 0; r < TERM_ROWS; r++)
        for (int c = 0; c < TERM_COLS; c++)
            draw_char(c, r, ' ', COL_FG, COL_BG);
    cur_row = 0;
    cur_col = 0;
}

static void cmd_cat(const char *filename)
{
    static char buf[512];
    int n = sys_read_file(filename, buf, sizeof(buf) - 1);
    if (n <= 0) {
        term_print("cat: file not found or empty\n");
        return;
    }
    buf[n] = '\0';
    term_print(buf);
    term_putchar('\n');
}

static void cmd_touch(const char *filename)
{
    sys_touch(filename);
    term_print("created: ");
    term_print(filename);
    term_putchar('\n');
}

static void cmd_del(const char *filename)
{
    sys_del(filename);
    term_print("deleted: ");
    term_print(filename);
    term_putchar('\n');
}

static void cmd_launch(const char *name) {
    if (sys_spawn_app(name) < 0) term_print("launch: no such app\n");
}

/* =========================================================
 * Shell loop
 * ========================================================= */

static void shell_loop(void)
{
    char line[INPUT_BUF];
    char *argv[MAX_ARGS];

    while (1) {
        /* prompt */
        term_print_col("shed", COL_PROMPT);
        term_print_col("> ", COL_FG);

        int n = read_line(line, INPUT_BUF);
        if (n == 0) continue;

        int argc = tokenise(line, argv);
        if (argc == 0) continue;

        if (strcmp(argv[0], "help")  == 0) { cmd_help(); }
        else if (strcmp(argv[0], "ls")    == 0) { cmd_ls(); }
        else if (strcmp(argv[0], "clear") == 0) { cmd_clear(); }
        else if (strcmp(argv[0], "exit")  == 0) { sys_exit(); }
        else if (strcmp(argv[0], "touch") == 0) {
            if (argc < 2) term_print("usage: touch <filename>\n");
            else cmd_touch(argv[1]);
        }
        else if (strcmp(argv[0], "del")   == 0) {
            if (argc < 2) term_print("usage: del <filename>\n");
            else cmd_del(argv[1]);
        }
        else if (strcmp(argv[0], "cat")   == 0) {
            if (argc < 2) term_print("usage: cat <filename>\n");
            else cmd_cat(argv[1]);
        }
        else if (strcmp(argv[0], "edit") == 0) {
            if (argc < 2) term_print("usage: edit <file>\n");
            else {
                int r;
                asm volatile("int $0x80" : "=a"(r) : "a"(20U), "b"(argv[1]) : "memory");
                cmd_clear();
            }
        }
		else if(strcmp(argv[0], "run") == 0) {
			asm volatile("int $0x80" : : "a"(13U) : "memory");
		}
        else if (strcmp(argv[0], "launch") == 0) {
    		if (argc < 2) term_print("usage: launch <app>\n");
    		else cmd_launch(argv[1]);
		}
        else {
            term_print("unknown command: ");
            term_print(argv[0]);
            term_putchar('\n');
        }
    }
}

/* =========================================================
 * Entry point
 * ========================================================= */

__attribute__((section(".text._start"))) void _start(void)
{
    /* Clear screen to black */
    for (int r = 0; r < TERM_ROWS; r++)
        for (int c = 0; c < TERM_COLS; c++)
            draw_char(c, r, ' ', COL_FG, COL_BG);
	sys_present();

    term_print_col("ShedKernel", COL_PROMPT);
    term_print(" — type 'help' for commands\n\n");

    shell_loop();

    sys_exit();
    while (1);
}
