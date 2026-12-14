#ifndef MS_COMMON_H
#define MS_COMMON_H

#include <stdint.h>
#include <stdbool.h>

#define NS_PER_MS UINT64_C(1000000)
#define NS_PER_SEC UINT64_C(1000000000)

/* 全程使用 CLOCK_MONOTONIC，传感器时间取 read 完成时刻。 */
typedef struct {
    uint64_t id, ts_ns;
    uint16_t ir, als, ps;
} SensorSample;

typedef enum { MATCH_NONE, MATCH_OK, MATCH_LATE, MATCH_STALE } MatchStatus;

/* 一次关联后按值复制，LCD 和 CSV 看到同一个快照，绝不保存驱动指针。 */
typedef struct {
    uint64_t id, ts_ns, delta_ns;
    uint32_t sequence;
    bool driver_ts;
    SensorSample sample;
    MatchStatus status;
} FrameRecord;

const char *match_name(MatchStatus status);

#endif
