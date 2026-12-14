#ifndef MS_STORAGE_H
#define MS_STORAGE_H

#include "common.h"

typedef struct Storage Storage;

typedef struct {
    /* frames/samples 统计 CSV 行，images 统计请求保存的 BMP。 */
    uint64_t frames_written, samples_written, images_written;
    uint64_t frames_dropped, samples_dropped, images_dropped, errors;
} StorageStats;

Storage *storage_open(const char *root, unsigned width, unsigned height);
const char *storage_dir(const Storage *s);

/* 两个采集线程可分别提交。返回时已完成拷贝，调用方可立即复用缓冲区。
 * pixels 为紧密排列的 RGB565，传 NULL 只写元数据，不计作丢图。 */
void storage_sample(Storage *s, const SensorSample *sample);
void storage_frame(Storage *s, const FrameRecord *frame, const uint16_t *pixels);
bool storage_failed(Storage *s);

/* 须在两个生产者都停止提交后调用。排空队列，关闭文件并返回最终统计。 */
void storage_close(Storage *s, StorageStats *stats);

#endif
