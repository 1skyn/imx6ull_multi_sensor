#ifndef MULTI_SENSOR_FONT_H
#define MULTI_SENSOR_FONT_H

#include <stdint.h>

/* 5×7 点阵，字符之间留一列空白，scale 为整数放大倍数。 */
enum { FONT_ADVANCE = 6, FONT_HEIGHT = 7 };
void font_draw(uint16_t *pixels, unsigned width, unsigned height,
               unsigned x, unsigned y, unsigned scale, uint16_t color,
               const char *text);

#endif
