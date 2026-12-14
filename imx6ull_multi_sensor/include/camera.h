#ifndef IMX6ULL_CAMERA_H
#define IMX6ULL_CAMERA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "common.h"

typedef struct {
    uint8_t *addr;
    size_t length;
} CameraBuffer;

typedef struct {
    int fd;
    bool streaming;
    unsigned width, height;      /* VIDIOC_S_FMT 实际返回的尺寸 */
    uint32_t format;
    size_t stride, min_payload;
    CameraBuffer *buffers;       /* 内核分配、应用 mmap 的采集缓冲区 */
    unsigned count;
    uint16_t *pixels;            /* 应用持有的紧凑 RGB565 图像，逐行无填充 */
    uint64_t last_driver_ns;
} Camera;

int camera_open(Camera *cam, const char *path, unsigned width, unsigned height,
                unsigned fps);

/* 单线程调用。成功时 pixels 有效至下一次采集或关闭。
 * 1 取帧成功，0 暂无帧，2 已归还坏帧，-1 需要停止采集。
 * 返回 1 或 2 时写入 frame 的 sequence、ts_ns 和 driver_ts。 */
int camera_next(Camera *cam, FrameRecord *frame);
void camera_close(Camera *cam);

#endif
