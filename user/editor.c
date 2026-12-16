#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include "shed.h"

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


__attribute__((section(".text._start"))) void _start(void) {
    printf("shed editor\n");

	int px = 100, py = 100;

	int fx = 300, fy = 200;

	while (1)
	{
		draw_square(fx, fy, 0x00FFFFFF);
		draw_square(px, py, 0x00FF00FF);

	char c = sys_getchar();
	if(c == 'q') break;

	draw_square(px, py, 0x0000000);

	if (c == 'd') px += 10;
	if (c == 'a') px -= 10;
	if (c == 'w') py -= 10;
	if (c == 's') py += 10;

	if (px < 0) px = 0;
	if (px > 590) px = 590;

	if (py < 0) py = 0;
	if (py > 430) py = 430;

	if (px < fx + 50 && px + 50 > fx && py < fy + 50 && py + 50 > fy) {
		draw_square(fx, fy, 0x0000000);
		fx = (fx + 230) % 590;
		fy = (fy + 170) % 430;
	}

	}
	sys_exit();
}



