#include "ring_buffer.h"

void ring_push(SampleRing *ring, const SensorSample *sample)
{
    ring->slots[ring->next] = *sample;
    ring->next = (ring->next + 1) % SENSOR_CAPACITY;
    if (ring->count < SENSOR_CAPACITY)
        ++ring->count;
}

/* 驱动可能返回积压的旧帧。倒序查询，跳过所有比图像更新的样本。 */
bool ring_before(const SampleRing *ring, uint64_t ts_ns, SensorSample *out)
{
    unsigned index = ring->next;
    for (unsigned i = 0; i < ring->count; ++i) {
        index = (index + SENSOR_CAPACITY - 1) % SENSOR_CAPACITY;
        if (ring->slots[index].ts_ns <= ts_ns) {
            *out = ring->slots[index];
            return true;
        }
    }
    return false;
}
