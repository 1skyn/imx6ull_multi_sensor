#ifndef MS_SYNC_H
#define MS_SYNC_H

#include "ring_buffer.h"

void sync_frame(const SampleRing *ring, FrameRecord *frame, unsigned interval_ms);

#endif
