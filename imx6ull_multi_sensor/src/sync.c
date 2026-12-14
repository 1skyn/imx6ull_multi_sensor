#include "sync.h"

const char *match_name(MatchStatus status)
{
    switch (status) {
    case MATCH_OK:    return "ok";
    case MATCH_LATE:  return "late";
    case MATCH_STALE: return "stale";
    default:          return "none";
    }
}

void sync_frame(const SampleRing *ring, FrameRecord *frame, unsigned interval_ms)
{
    const uint64_t period = interval_ms * NS_PER_MS;
    frame->sample = (SensorSample){0};
    frame->delta_ns = 0;
    frame->status = MATCH_NONE;
    if (!ring_before(ring, frame->ts_ns, &frame->sample))
        return;

    /* 仅向过去查找，绝不为等下一笔数据而阻塞显示。过期记录也保留时差。 */
    frame->delta_ns = frame->ts_ns - frame->sample.ts_ns;
    if (frame->delta_ns <= period)
        frame->status = MATCH_OK;
    else if (frame->delta_ns <= 2 * period)
        frame->status = MATCH_LATE;
    else
        frame->status = MATCH_STALE;
}
