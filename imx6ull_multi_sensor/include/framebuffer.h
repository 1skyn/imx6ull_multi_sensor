#ifndef MULTI_SENSOR_FRAMEBUFFER_H
#define MULTI_SENSOR_FRAMEBUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <linux/fb.h>
#include "common.h"

typedef struct {
    unsigned width, height;
    int fd;
    uint8_t *map, *origin;        /* 映射首地址与可见窗口左上角不一定相同 */
    size_t map_size, stride;
    unsigned bytes_per_pixel;
    uint32_t red[32], green[64], blue[32];
    unsigned scale, panel_height;
    uint16_t *panel, *row;
    unsigned *xmap;
    unsigned source_w, source_h, image_w, image_h;
} Framebuffer;

int fb_open(Framebuffer *fb, const char *path);
/* 离屏测试也可使用此入口。memory 由调用者持有，至少有 fix->smem_len 字节。 */
int fb_attach(Framebuffer *fb, void *memory,
              const struct fb_var_screeninfo *var,
              const struct fb_fix_screeninfo *fix);
/* pixels 是紧凑排列的 RGB565 图像，信息栏只写到 LCD，原图保持不变。 */
void fb_draw(Framebuffer *fb, const uint16_t *pixels, unsigned width, unsigned height,
             const FrameRecord *frame, uint64_t start_ns, double fps,
             uint64_t drops, bool recording);
void fb_close(Framebuffer *fb);

#endif
