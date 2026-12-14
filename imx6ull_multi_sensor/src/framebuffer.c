#include "framebuffer.h"
#include "font.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

/* 面板在普通内存中用 RGB565 排版，提交到显存时才做颜色转换。 */
enum {
    NAVY = 0x08e4, WHITE = 0xf7de, ICE = 0x963f, MINT = 0x57b8,
    GREEN = 0x5f8d, YELLOW = 0xfe45, RED = 0xfb0c, DIM = 0x9d15
};

static bool byte_field(struct fb_bitfield field)
{
    return field.length == 8 && field.offset <= 24 &&
           field.offset % 8 == 0 && !field.msb_right;
}

static bool configure_color(Framebuffer *fb, const struct fb_var_screeninfo *v)
{
    struct fb_bitfield r = v->red, g = v->green, b = v->blue, a = v->transp;
    fb->bytes_per_pixel = v->bits_per_pixel / 8;
    if (v->bits_per_pixel == 16)
        return r.offset == 11 && g.offset == 5 && b.offset == 0 &&
               r.length == 5 && g.length == 6 && b.length == 5 &&
               !r.msb_right && !g.msb_right && !b.msb_right && !a.length;

    if (v->bits_per_pixel != 32 || !byte_field(r) || !byte_field(g) ||
        !byte_field(b) || r.offset == g.offset || g.offset == b.offset || r.offset == b.offset)
        return false;
    if (a.length && (!byte_field(a) || a.offset == r.offset ||
                     a.offset == g.offset || a.offset == b.offset))
        return false;

    /* 支持 RGB / BGR 各种字节排列，若有 alpha 通道则设为不透明。 */
    uint32_t alpha = a.length ? (0xffu << a.offset) : 0;
    for (unsigned i = 0; i < 32; ++i) {
        uint32_t c = (i << 3) | (i >> 2);
        fb->red[i] = (c << r.offset) | alpha;
        fb->blue[i] = c << b.offset;
    }
    for (unsigned i = 0; i < 64; ++i)
        fb->green[i] = ((i << 2) | (i >> 4)) << g.offset;
    return true;
}

void fb_close(Framebuffer *fb)
{
    if (fb->fd >= 0 && fb->map) {
        munmap(fb->map, fb->map_size);
        close(fb->fd);
    }
    free(fb->panel);
    free(fb->xmap);
    *fb = (Framebuffer){ .fd = -1 };
}

int fb_attach(Framebuffer *fb, void *memory,
              const struct fb_var_screeninfo *v, const struct fb_fix_screeninfo *f)
{
    *fb = (Framebuffer){ .fd = -1 };
    if (!memory || f->type != FB_TYPE_PACKED_PIXELS || f->visual != FB_VISUAL_TRUECOLOR ||
        v->nonstd || v->grayscale || !configure_color(fb, v)) {
        errno = ENOTSUP;
        return -1;
    }
    /* 验证窗口末尾和行跨度，包含双缓冲情况下已平移的显示窗口。 */
    uint64_t right = (uint64_t)v->xoffset + v->xres;
    uint64_t bottom = (uint64_t)v->yoffset + v->yres;
    if (v->xres < 240 || v->yres < 128 ||
        right > v->xres_virtual || bottom > v->yres_virtual ||
        right * fb->bytes_per_pixel > f->line_length ||
        bottom * f->line_length > f->smem_len ||
        (fb->bytes_per_pixel == 4 && (f->line_length % 4 || (uintptr_t)memory % 4))) {
        errno = EINVAL;
        return -1;
    }
    fb->width = v->xres;
    fb->height = v->yres;
    fb->map = memory;
    fb->map_size = f->smem_len;
    fb->stride = f->line_length;
    fb->origin = fb->map + v->yoffset * fb->stride + v->xoffset * fb->bytes_per_pixel;

    /* 每行容纳约 40 个字符，四行信息占屏高不超过约 1/3。 */
    fb->scale = fb->width / 240;
    if (fb->scale > fb->height / 128)
        fb->scale = fb->height / 128;
    fb->panel_height = 42 * fb->scale;
    fb->panel = calloc((size_t)(fb->panel_height + 1) * fb->width, sizeof(*fb->panel));
    fb->xmap = calloc(fb->width, sizeof(*fb->xmap));
    if (!fb->panel || !fb->xmap) {
        fb_close(fb);
        errno = ENOMEM;
        return -1;
    }
    fb->row = fb->panel + (size_t)fb->width * fb->panel_height;
    return 0;
}

int fb_open(Framebuffer *fb, const char *path)
{
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    *fb = (Framebuffer){ .fd = -1 };
    int fd = open(path, O_RDWR);
    if (fd < 0)
        return -1;
    if (ioctl(fd, FBIOGET_VSCREENINFO, &v) < 0 ||
        ioctl(fd, FBIOGET_FSCREENINFO, &f) < 0)
        goto fail;
    void *map = mmap(NULL, f.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED)
        goto fail;
    if (fb_attach(fb, map, &v, &f) < 0) {
        int error = errno;
        fprintf(stderr, "%s: unsupported LCD layout %ux%u, %u bpp, stride %u\n",
                path, v.xres, v.yres, v.bits_per_pixel, f.line_length);
        munmap(map, f.smem_len);
        errno = error;
        goto fail;
    }
    fb->fd = fd;
    fprintf(stderr, "LCD %ux%u, %u bpp, stride %u, offset %u,%u\n",
            v.xres, v.yres, v.bits_per_pixel, f.line_length, v.xoffset, v.yoffset);
    return 0;
fail:
    {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
}

/* 仅写可见像素，行末填充及虚拟屏的其他页面保持不变。 */
static void put_row(Framebuffer *fb, unsigned x, unsigned y,
                    const uint16_t *line, unsigned count)
{
    uint8_t *dst = fb->origin + y * fb->stride + x * fb->bytes_per_pixel;
    if (fb->bytes_per_pixel == 2) {
        memcpy(dst, line, count * 2);
        return;
    }
    uint32_t *out = (uint32_t *)dst;
    for (unsigned i = 0; i < count; ++i) {
        uint16_t p = line[i];
        out[i] = fb->red[p >> 11] | fb->green[(p >> 5) & 63] | fb->blue[p & 31];
    }
}

/* 尺寸变化才清黑边和计算最近邻横坐标表。上方按原比例居中显示完整图像。 */
static void layout(Framebuffer *fb, unsigned w, unsigned h)
{
    unsigned available = fb->height - fb->panel_height;
    fb->source_w = w;
    fb->source_h = h;
    fb->image_w = fb->width;
    fb->image_h = available;
    if ((uint64_t)w * available > (uint64_t)h * fb->width)
        fb->image_h = (uint64_t)h * fb->width / w;
    else
        fb->image_w = (uint64_t)w * available / h;
    if (!fb->image_w)
        fb->image_w = 1;
    if (!fb->image_h)
        fb->image_h = 1;
    for (unsigned i = 0; i < fb->image_w; ++i)
        fb->xmap[i] = (uint64_t)i * w / fb->image_w;
    memset(fb->row, 0, fb->width * sizeof(*fb->row));
    for (unsigned y = 0; y < available; ++y)
        put_row(fb, 0, y, fb->row, fb->width);
}

typedef struct {
    const char *text;
    uint16_t color;
} Field;

/* 字段间均分剩余宽度，长时间运行导致数字变长时只缩小当前行。 */
static void draw_fields(Framebuffer *fb, unsigned row, const Field *fields, unsigned n)
{
    unsigned chars = 0;
    for (unsigned i = 0; i < n; ++i)
        chars += strlen(fields[i].text);
    unsigned scale = fb->scale;
    while (scale > 1 && (chars + n + 1) * FONT_ADVANCE * scale > fb->width)
        --scale;
    unsigned step = FONT_ADVANCE * scale;
    unsigned gap = fb->width > (chars + 2) * step
                   ? (fb->width - (chars + 2) * step) / (n - 1) : 0;
    unsigned x = step;
    unsigned y = (3 + 10 * row) * fb->scale + FONT_HEIGHT * (fb->scale - scale) / 2;
    for (unsigned i = 0; i < n; ++i) {
        font_draw(fb->panel, fb->width, fb->panel_height, x, y,
                  scale, fields[i].color, fields[i].text);
        x += strlen(fields[i].text) * step + gap;
    }
}

static void format_ms(char *dst, size_t size, const char *name, uint64_t ns)
{
    snprintf(dst, size, "%s %" PRIu64 ".%03u MS", name,
             ns / UINT64_C(1000000), (unsigned)(ns / 1000 % 1000));
}

static void draw_panel(Framebuffer *fb, const FrameRecord *fr, uint64_t start,
                       double fps, uint64_t drops, bool rec)
{
    char id[32], rate[32], drop[32], als[16], ps[16], ir[16];
    char cam[40], ap[40], delta[40];
    const SensorSample *s = &fr->sample;
    Field state = { "N/A", DIM };
    switch (fr->status) {
    case MATCH_OK:    state = (Field){ "OK", GREEN };    break;
    case MATCH_LATE:  state = (Field){ "LATE", YELLOW }; break;
    case MATCH_STALE: state = (Field){ "STALE", RED };   break;
    case MATCH_NONE:  break;
    }
    snprintf(id, sizeof(id), "#%06" PRIu64, fr->id);
    snprintf(rate, sizeof(rate), "%.1f FPS", fps);
    snprintf(drop, sizeof(drop), "DROP %" PRIu64, drops);
    format_ms(cam, sizeof(cam), "CAM", fr->ts_ns >= start ? fr->ts_ns - start : 0);
    if (fr->status == MATCH_NONE) {
        strcpy(als, "ALS N/A");
        strcpy(ps, "PS N/A");
        strcpy(ir, "IR N/A");
        strcpy(ap, "AP N/A");
        strcpy(delta, "DELTA N/A");
    } else {
        snprintf(als, sizeof(als), "ALS %u", (unsigned)s->als);
        snprintf(ps, sizeof(ps), "PS %u", (unsigned)s->ps);
        snprintf(ir, sizeof(ir), "IR %u", (unsigned)s->ir);
        format_ms(ap, sizeof(ap), "AP", s->ts_ns >= start ? s->ts_ns - start : 0);
        format_ms(delta, sizeof(delta), "DELTA", fr->delta_ns);
    }
    Field top[] = { { rec ? "REC" : "LIVE", rec ? RED : MINT }, { id, WHITE },
                    { rate, WHITE }, { drop, drops ? YELLOW : DIM } };
    Field sensor[] = { { als, MINT }, { ps, MINT }, { ir, MINT } };
    if (fr->status == MATCH_NONE || fr->status == MATCH_STALE)
        sensor[0].color = sensor[1].color = sensor[2].color = state.color;
    Field times[] = { { cam, ICE }, { ap, ICE } };
    Field bottom[] = { { fr->driver_ts ? "DRV" : "APP", DIM },
                       { delta, state.color }, state };
    for (size_t i = 0; i < (size_t)fb->panel_height * fb->width; ++i)
        fb->panel[i] = i < fb->width * fb->scale ? state.color : NAVY;
    draw_fields(fb, 0, top, 4);
    draw_fields(fb, 1, sensor, 3);
    draw_fields(fb, 2, times, 2);
    draw_fields(fb, 3, bottom, 3);
    for (unsigned y = 0; y < fb->panel_height; ++y)
        put_row(fb, 0, fb->height - fb->panel_height + y,
                fb->panel + y * fb->width, fb->width);
}

void fb_draw(Framebuffer *fb, const uint16_t *pixels, unsigned w, unsigned h,
             const FrameRecord *frame, uint64_t start_ns, double fps,
             uint64_t drops, bool recording)
{
    if (!fb->origin || !pixels || !w || !h || (uint64_t)w * h > SIZE_MAX / sizeof(*pixels))
        return;
    if (w != fb->source_w || h != fb->source_h)
        layout(fb, w, h);
    unsigned left = (fb->width - fb->image_w) / 2;
    unsigned top = (fb->height - fb->panel_height - fb->image_h) / 2;
    for (unsigned y = 0; y < fb->image_h; ++y) {
        size_t src_y = (uint64_t)y * h / fb->image_h;
        const uint16_t *src = pixels + src_y * w;
        if (w != fb->image_w) {
            for (unsigned x = 0; x < fb->image_w; ++x)
                fb->row[x] = src[fb->xmap[x]];
            src = fb->row;
        }
        put_row(fb, left, top + y, src, fb->image_w);
    }
    draw_panel(fb, frame, start_ns, fps, drops, recording);
}
