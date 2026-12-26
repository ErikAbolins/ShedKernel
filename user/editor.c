#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include "shed.h"

static const char cursor_bmp[16][12] = {
    "X..........",
    "XX.........",
    "XWX........",
    "XWWX.......",
    "XWWWX......",
    "XWWWWX.....",
    "XWWWWWX....",
    "XWWWWWWX...",
    "XWWWWWWWX..",
    "XWWWWWXXXXX",
    "XWWXWWX....",
    "XWX.XWWX...",
    "XX..XWWX...",
    "X....XWWX..",
    ".....XWWX..",
    "......XX..."
};

static inline void sys_fb_put_pixel(int x, int y, uint32_t colour)
{
    asm volatile("int $0x80"
        : : "a"(18U), "b"((uint32_t)x), "c"((uint32_t)y), "d"(colour)
        : "memory"
    );
}

int draw_square(int x0, int y0, uint32_t color)
{
    for (int y = y0; y < y0 + 50; y++) {
        for (int x = x0; x < x0 + 50; x++) {
            sys_fb_put_pixel(x, y, color);
        }
    }

    return 0;
}

static void draw_cursor(int mx, int my) {
    for (int row = 0; row < 16; row++) {
        for (int col = 0; col < 11; col++) {
            char c = cursor_bmp[row][col];
            if (c == '.') continue;

            unsigned colour = 0xFFFFFF;
            sys_fb_put_pixel(mx + col, my + row, colour);
        }
    }
}


__attribute__((section(".text._start"))) void _start(void) {
    printf("shed editor\n");

    unsigned int next_tick = sys_ticks();

    int px = 100, py = 100;
    int fx = 300, fy = 200;
    int dx = 0, dy = 0;

    int prev_mx = 0, prev_my = 0;
    int have_prev_mouse = 0;

    while (1)
    {
        int key = sys_poll_key();

        if (key == 'q') break;
        if (key == 'd') { dx = 2;  dy = 0; }
        if (key == 'a') { dx = -2; dy = 0; }
        if (key == 'w') { dx = 0;  dy = -2; }
        if (key == 's') { dx = 0;  dy = 2; }

        while (sys_ticks() < next_tick);
        next_tick += 3;

        px += dx;
        py += dy;

        if (px < 0) px = 0;
        if (px > 590) px = 590;
        if (py < 0) py = 0;
        if (py > 430) py = 430;

        if (px < fx + 50 && px + 50 > fx &&
            py < fy + 50 && py + 50 > fy) {
            fx = (fx + 230) % 590;
            fy = (fy + 170) % 430;
        }

        unsigned int v = sys_mouse();
		int mx = v & 0xFFF;
		int my = (v >> 12) & 0xFFF;
		unsigned int btn = v >> 24;

        draw_square(px, py, 0x00FF00FF);
        draw_square(fx, fy, 0xFFFF0000);

        if (have_prev_mouse)
            draw_square(prev_mx, prev_my, 0x00000000);

        draw_cursor(mx, my);

        prev_mx = mx;
        prev_my = my;
        have_prev_mouse = 1;

        (void)btn;
    }

    sys_exit();
}



