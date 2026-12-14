#ifndef MS_STATISTICS_H
#define MS_STATISTICS_H

#include <stdio.h>
#include "config.h"
#include "storage.h"

typedef struct {
    /* 图像线程写，主线程仅在 pthread_join 后读取。 */
    uint64_t frames, damaged, gaps, resets, fallback, matched, late, stale;
    uint64_t max_delta_ns;
    double sum_delta_ms;
    uint32_t last_seq;
    bool seq_seen, seq_advanced;
    /* 传感器线程写。 */
    uint64_t samples, read_errors;
    /* 主线程写。 */
    StorageStats disk;
    double elapsed, cpu_percent;
    long peak_kib;
} Statistics;

void stats_sequence(Statistics *s, uint32_t seq);
void stats_frame(Statistics *s, const FrameRecord *frame);
int stats_print(FILE *out, const Statistics *s, const Config *cfg);

#endif
