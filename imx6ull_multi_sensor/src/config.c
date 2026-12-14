#include "config.h"
#include <getopt.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

const char *mode_name(CaptureMode mode)
{
    return mode == MODE_PREVIEW ? "preview" : mode == MODE_FULL ? "full" : "record";
}

static void usage(FILE *out, const char *prog)
{
    fprintf(out,
        "Usage: %s [options]\n"
        "  --mode preview|record|full  LCD only / periodic BMP + CSV (default) / every BMP + CSV\n"
        "  --camera PATH              /dev/video0\n"
        "  --sensor PATH              /dev/ap3216c\n"
        "  --fb PATH                  /dev/fb0\n"
        "  --no-lcd                   run without opening framebuffer\n"
        "  --size WxH                 request camera size (default LCD size or 640x480)\n"
        "  --fps 15|30                requested OV5640 frame rate (default 30)\n"
        "  --interval MS              AP3216C period, 113..60000 (default 125)\n"
        "  --output DIR               storage root (default ./data)\n"
        "  --image-interval MS        record mode BMP period (default 1000, 0 CSV only)\n"
        "  --duration SECONDS         0 for continuous capture (default)\n"
        "  --help                     print this message\n", prog);
}

static bool number(const char *s, unsigned min, unsigned max, unsigned *out)
{
    char *end;
    if (*s < '0' || *s > '9') return false;
    errno = 0;
    unsigned long v = strtoul(s, &end, 10);
    if (errno || *end || v < min || v > max) return false;
    *out = (unsigned)v;
    return true;
}

static bool parse_size(const char *s, Config *cfg)
{
    char *p;
    if (*s < '0' || *s > '9') return false;
    unsigned long w = strtoul(s, &p, 10);
    if (*p != 'x' || w < 1 || w > 8192 ||
        !number(p + 1, 1, 8192, &cfg->height))
        return false;
    cfg->width = (unsigned)w;
    return true;
}

int config_parse(Config *cfg, int argc, char **argv)
{
    static const struct option options[] = {
        { "mode", required_argument, 0, 'm' },
        { "camera", required_argument, 0, 'c' },
        { "sensor", required_argument, 0, 's' },
        { "fb", required_argument, 0, 'b' },
        { "no-lcd", no_argument, 0, 'n' },
        { "size", required_argument, 0, 'z' },
        { "fps", required_argument, 0, 'f' },
        { "interval", required_argument, 0, 'i' },
        { "output", required_argument, 0, 'o' },
        { "image-interval", required_argument, 0, 'p' },
        { "duration", required_argument, 0, 'd' },
        { "help", no_argument, 0, 'h' },
        { 0, 0, 0, 0 }
    };
    *cfg = (Config) {
        .camera = "/dev/video0", .sensor = "/dev/ap3216c", .fb = "/dev/fb0",
        .output = "data", .fps = 30, .interval_ms = 125, .image_ms = 1000,
        .mode = MODE_RECORD, .lcd = true
    };
    int c;
    while ((c = getopt_long(argc, argv, "h", options, NULL)) != -1) {
        if (optarg && !*optarg) goto invalid;
        switch (c) {
        case 'm':
            if (!strcmp(optarg, "preview")) cfg->mode = MODE_PREVIEW;
            else if (!strcmp(optarg, "record")) cfg->mode = MODE_RECORD;
            else if (!strcmp(optarg, "full")) cfg->mode = MODE_FULL;
            else goto invalid;
            break;
        case 'c': cfg->camera = optarg; break;
        case 's': cfg->sensor = optarg; break;
        case 'b': cfg->fb = optarg; break;
        case 'o': cfg->output = optarg; break;
        case 'n': cfg->lcd = false; break;
        case 'z': if (!parse_size(optarg, cfg)) goto invalid; break;
        case 'f':
            if (!number(optarg, 15, 30, &cfg->fps) ||
                (cfg->fps != 15 && cfg->fps != 30)) goto invalid;
            break;
        case 'i': if (!number(optarg, 113, 60000, &cfg->interval_ms)) goto invalid; break;
        case 'p': if (!number(optarg, 0, 86400000, &cfg->image_ms)) goto invalid; break;
        case 'd': if (!number(optarg, 0, 31536000, &cfg->duration_s)) goto invalid; break;
        case 'h': usage(stdout, argv[0]); return 1;
        default: goto invalid;
        }
    }
    if (optind == argc) return 0;
invalid:
    fprintf(stderr, "Invalid option or value near '%s'\n",
            argv[optind < argc ? optind : argc - 1]);
    usage(stderr, argv[0]);
    return -1;
}
