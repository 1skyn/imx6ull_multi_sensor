#ifndef MS_AP3216C_H
#define MS_AP3216C_H

#include "common.h"

int ap_open(const char *path);
int ap_read(int fd, SensorSample *sample);

#endif
