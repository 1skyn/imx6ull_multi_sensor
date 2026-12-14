#ifndef MS_TIMESTAMP_H
#define MS_TIMESTAMP_H

#include <time.h>
#include <stdint.h>

uint64_t mono_ns(void);
struct timespec ns_to_timespec(uint64_t ns);

#endif
