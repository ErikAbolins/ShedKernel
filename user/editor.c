#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include "shed.h"

#define W 320
#define H 240



static inline void px(int x, int y, uint32_t c) {
    if (x < 0 || y < 0 || x >= W || y >= H) return;
    ((uint32_t *)0x42000000)[y * W + x] = c;
}

int draw_square(int x0, int y0, uint32_t color)
{
    for (int y = y0; y < y0 + 50; y++) {
        for (int x = x0; x < x0 + 50; x++) {
            px(x, y, color);
        }
    }

    return 0;
}


__attribute__((section(".text._start"))) void _start(void) {
    printf("shed editor\n");

    unsigned int next_tick = sys_ticks();

    int sx = 100, sy = 100;
    int fx = W - 50, fy = H - 50;
    int dx = 0, dy = 0;

    while (1)
    {
        int key = sys_poll_key();

        if (key == 'q') break;
        if (key == 'd') { dx = 2;  dy = 0; }
        if (key == 'a') { dx = -2; dy = 0; }
        if (key == 'w') { dx = 0;  dy = -2; }
        if (key == 's') { dx = 0;  dy = 2; }

        do{
			sys_yield();
        } while (sys_ticks() < next_tick);
        next_tick += 3;

        sx += dx;
        sy += dy;

        if (sx < 0) sx = 0;
        if (sx > W - 50) sx = W - 50;
        if (sy < 0) sy = 0;
        if (sy > H - 50) sy = H - 50;

        if (sx < fx + 50 && sx + 50 > fx &&
            sy < fy + 50 && sy + 50 > fy) {
            fx = (fx + 230) % (W - 50);
            fy = (fy + 170) % (H - 50);
        }

		uint32_t *s = (uint32_t*)0x42000000;
        for (int i = 0; i < W * H; i++) s[i] = 0;

        draw_square(sx, sy, 0x00FF00FF);
        draw_square(fx, fy, 0xFFFF0000);

        sys_present();
    }

    sys_exit();
}
