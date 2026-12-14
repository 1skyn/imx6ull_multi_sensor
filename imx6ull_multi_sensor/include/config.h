#ifndef MS_CONFIG_H
#define MS_CONFIG_H

#include "common.h"

typedef enum { MODE_PREVIEW, MODE_RECORD, MODE_FULL } CaptureMode;

typedef struct {
    const char *camera, *sensor, *fb, *output;
    unsigned width, height, fps;
    unsigned interval_ms, image_ms, duration_s;
    bool lcd;
    CaptureMode mode;
} Config;

/* 返回 0 运行，1 显示了帮助，-1 参数有误。 */
int config_parse(Config *cfg, int argc, char **argv);
const char *mode_name(CaptureMode mode);

#endif
