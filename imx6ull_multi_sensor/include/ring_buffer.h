#ifndef MS_RING_BUFFER_H
#define MS_RING_BUFFER_H

#include "common.h"

#define SENSOR_CAPACITY 64

/* 由调用者持锁。零初始化后可用，采样必须按时间递增写入。 */
typedef struct {
    SensorSample slots[SENSOR_CAPACITY];
    unsigned next, count;
} SampleRing;

void ring_push(SampleRing *ring, const SensorSample *sample);
bool ring_before(const SampleRing *ring, uint64_t ts_ns, SensorSample *out);

#endif
