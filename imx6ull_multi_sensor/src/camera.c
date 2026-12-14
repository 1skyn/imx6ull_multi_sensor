/* 单平面 V4L2 流式采集（i.MX6ULL CSI + OV5640）。 */
#include "camera.h"
#include "timestamp.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <linux/videodev2.h>

/* 初始化、归还缓冲区时，信号打断系统调用可以安全重试。 */
static int xioctl(int fd, unsigned long request, void *arg)
{
    int rc;
    do {
        rc = ioctl(fd, request, arg);
    } while (rc < 0 && errno == EINTR);
    return rc;
}

static int camera_error(const char *operation)
{
    int saved = errno;
    fprintf(stderr, "camera: %s: %s\n", operation, strerror(saved));
    errno = saved;
    return -1;
}

static int check_caps(int fd)
{
    struct v4l2_capability cap = {0};
    uint32_t flags;
    if (xioctl(fd, VIDIOC_QUERYCAP, &cap) < 0)
        return camera_error("VIDIOC_QUERYCAP");
    flags = cap.capabilities;
#ifdef V4L2_CAP_DEVICE_CAPS
    if (flags & V4L2_CAP_DEVICE_CAPS)
        flags = cap.device_caps;
#endif
    if (!(flags & V4L2_CAP_VIDEO_CAPTURE) || !(flags & V4L2_CAP_STREAMING)) {
        errno = ENOTSUP;
        return camera_error("single-plane video capture + streaming required");
    }
    return 0;
}

/* 恢复 G_PARM 返回的其他字段，保留驱动专用的采集模式。 */
static void request_fps(int fd, unsigned fps)
{
    struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
    struct v4l2_fract *period = &parm.parm.capture.timeperframe;
    if (!fps || xioctl(fd, VIDIOC_G_PARM, &parm) < 0 ||
        !(parm.parm.capture.capability & V4L2_CAP_TIMEPERFRAME)) {
        fprintf(stderr, "camera: using driver frame rate\n");
        return;
    }
    period->numerator = 1;
    period->denominator = fps;
    if (xioctl(fd, VIDIOC_S_PARM, &parm) < 0) {
        fprintf(stderr, "camera: cannot set %u fps (%s), keeping driver rate\n",
                fps, strerror(errno));
        return;
    }
    if (period->numerator)
        fprintf(stderr, "camera: negotiated %u/%u fps\n",
                period->denominator, period->numerator);
}

/* 0 表示成功，1 表示此尺寸没有可用格式，-1 表示设备错误。 */
static int select_format(int fd, unsigned width, unsigned height, struct v4l2_format *fmt)
{
    static const uint32_t formats[] = {
        V4L2_PIX_FMT_RGB565, V4L2_PIX_FMT_YUYV, V4L2_PIX_FMT_UYVY
    };
    struct v4l2_pix_format *p = &fmt->fmt.pix;
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        memset(fmt, 0, sizeof(*fmt));
        fmt->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        p->width = width;
        p->height = height;
        p->pixelformat = formats[i];
        p->field = V4L2_FIELD_ANY;
        if (xioctl(fd, VIDIOC_S_FMT, fmt) < 0) {
            if (errno == EINVAL)
                continue;
            return camera_error("VIDIOC_S_FMT");
        }
        if (p->pixelformat == V4L2_PIX_FMT_RGB565 ||
            p->pixelformat == V4L2_PIX_FMT_YUYV ||
            p->pixelformat == V4L2_PIX_FMT_UYVY)
            return 0;
    }
    return 1;
}

static int configure(Camera *cam, unsigned width, unsigned height, unsigned fps)
{
    struct v4l2_format fmt;
    struct v4l2_pix_format *p = &fmt.fmt.pix;
    size_t row;
    /* OV5640 按当前帧率查找尺寸，先选 15/30 fps，以 S_FMT 返回值为准。
     * 部分旧驱动不接受 LCD 的非标准分辨率，尝试 VGA 交给显示模块缩放。 */
    request_fps(cam->fd, fps);
    int rc = select_format(cam->fd, width, height, &fmt);
    if (rc > 0 && (width != 640 || height != 480)) {
        fprintf(stderr, "camera: retrying with 640x480\n");
        rc = select_format(cam->fd, 640, 480, &fmt);
    }
    if (rc < 0) return -1;
    if (rc > 0) {
        errno = ENOTSUP;
        return camera_error("expected RGB565, YUYV or UYVY");
    }

    /* YUV422 两个像素共用一组 U/V。V4L2 缓冲区长度是 32 位字节数。 */
    if (!p->width || !p->height || p->width > UINT32_MAX / 2 ||
        (p->pixelformat != V4L2_PIX_FMT_RGB565 && (p->width & 1))) {
        errno = EINVAL;
        return camera_error("invalid image dimensions");
    }
    row = (size_t)p->width * 2;
    cam->stride = p->bytesperline ? p->bytesperline : row;
    if (cam->stride < row || p->height > UINT32_MAX / cam->stride) {
        errno = EOVERFLOW;
        return camera_error("invalid capture stride or image size");
    }
    cam->width = p->width;
    cam->height = p->height;
    cam->format = p->pixelformat;
    cam->min_payload = cam->stride * (cam->height - 1) + row;
    cam->pixels = malloc(row * cam->height);
    if (!cam->pixels)
        return camera_error("allocate RGB565 image");
    fprintf(stderr, "camera: requested %ux%u, got %ux%u %s, stride=%zu\n",
            width, height, cam->width, cam->height,
            cam->format == V4L2_PIX_FMT_RGB565 ? "RGB565" :
            cam->format == V4L2_PIX_FMT_YUYV ? "YUYV" : "UYVY", cam->stride);
    return 0;
}

static int queue_buffer(Camera *cam, unsigned index)
{
    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
        .index = index
    };
    if (xioctl(cam->fd, VIDIOC_QBUF, &buf) < 0)
        return camera_error("VIDIOC_QBUF");
    return 0;
}

static int prepare_buffers(Camera *cam)
{
    struct v4l2_requestbuffers req = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
        .count = 3
    };
    unsigned i;
    if (xioctl(cam->fd, VIDIOC_REQBUFS, &req) < 0)
        return camera_error("VIDIOC_REQBUFS");
    /* mx6s CSI 至少需要两个 DMA 缓冲区，其余数量以驱动为准。 */
    if (req.count < 2) {
        errno = ENOBUFS;
        return camera_error("need at least 2 capture buffers");
    }
    cam->buffers = calloc(req.count, sizeof(*cam->buffers));
    if (!cam->buffers)
        return camera_error("allocate buffer table");
    for (i = 0; i < req.count; ++i) {
        struct v4l2_buffer buf = {
            .type = req.type, .memory = req.memory, .index = i
        };
        CameraBuffer *b = &cam->buffers[i];
        if (xioctl(cam->fd, VIDIOC_QUERYBUF, &buf) < 0)
            return camera_error("VIDIOC_QUERYBUF");
        if (buf.length < cam->min_payload) {
            errno = EINVAL;
            return camera_error("mapped buffer smaller than capture image");
        }
        b->length = buf.length;
        b->addr = mmap(NULL, b->length, PROT_READ | PROT_WRITE, MAP_SHARED,
                       cam->fd, buf.m.offset);
        if (b->addr == MAP_FAILED)
            return camera_error("mmap");
        ++cam->count; /* 只计已成功映射的缓冲区，便于失败时释放。 */
        if (queue_buffer(cam, i) < 0)
            return -1;
    }
    return 0;
}

int camera_open(Camera *cam, const char *path, unsigned width, unsigned height,
                unsigned fps)
{
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    int saved;
    memset(cam, 0, sizeof(*cam));
    cam->fd = open(path, O_RDWR | O_NONBLOCK);
    if (cam->fd < 0)
        return camera_error(path);
    if (check_caps(cam->fd) < 0 || configure(cam, width, height, fps) < 0 ||
        prepare_buffers(cam) < 0)
        goto fail;
    if (xioctl(cam->fd, VIDIOC_STREAMON, &type) < 0) {
        camera_error("VIDIOC_STREAMON");
        goto fail;
    }
    cam->streaming = true;
    return 0;
fail:
    saved = errno;
    camera_close(cam);
    errno = saved;
    return -1;
}

static inline unsigned clamp8(int x)
{
    return x < 0 ? 0u : x > 255 ? 255u : (unsigned)x;
}

/* YUV422 回退路径采用 BT.601 视频范围整数近似。 */
static inline uint16_t yuv565(int y, int u, int v)
{
    int c = 298 * (y - 16) + 128;
    unsigned r = clamp8((c + 409 * v) >> 8);
    unsigned g = clamp8((c - 100 * u - 208 * v) >> 8);
    unsigned b = clamp8((c + 516 * u) >> 8);
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

static void copy_rgb565(Camera *cam, const uint8_t *src)
{
    unsigned x, y;
    unsigned yi = cam->format == V4L2_PIX_FMT_UYVY ? 1 : 0;
    for (y = 0; y < cam->height; ++y) {
        const uint8_t *s = src + y * cam->stride;
        uint16_t *dst = cam->pixels + y * cam->width;
        if (cam->format == V4L2_PIX_FMT_RGB565) {
            memcpy(dst, s, cam->width * 2);
            continue;
        }
        for (x = 0; x < cam->width; x += 2, s += 4) {
            int u = s[1 - yi] - 128, v = s[3 - yi] - 128;
            dst[x]     = yuv565(s[yi],     u, v);
            dst[x + 1] = yuv565(s[yi + 2], u, v);
        }
    }
}

static void timestamp_frame(Camera *cam, FrameRecord *f,
                            const struct v4l2_buffer *buf, uint64_t now)
{
    f->sequence = buf->sequence;
    f->ts_ns = now;
    f->driver_ts = false;
    /* 未声明时钟、时间异常或旧工具链不提供标志时，统一使用出队时间。 */
#if defined(V4L2_BUF_FLAG_TIMESTAMP_MASK) && defined(V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC)
    if ((buf->flags & V4L2_BUF_FLAG_TIMESTAMP_MASK) == V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC &&
        buf->timestamp.tv_sec >= 0 && (uint64_t)buf->timestamp.tv_sec <= now / 1000000000ULL &&
        buf->timestamp.tv_usec >= 0 && buf->timestamp.tv_usec < 1000000) {
        uint64_t ns = (uint64_t)buf->timestamp.tv_sec * 1000000000ULL +
                      (uint64_t)buf->timestamp.tv_usec * 1000ULL;
        if (ns > cam->last_driver_ns && ns <= now) {
            f->ts_ns = cam->last_driver_ns = ns;
            f->driver_ts = true;
        }
    }
#else
    (void)cam;
#endif
}

int camera_next(Camera *cam, FrameRecord *frame)
{
    struct pollfd pfd = { .fd = cam->fd, .events = POLLIN };
    struct v4l2_buffer buf = {
        .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP
    };
    const CameraBuffer *b;
    int rc = poll(&pfd, 1, 250);
    if (rc < 0)
        return errno == EINTR ? 0 : camera_error("poll");
    if (!rc)
        return 0;
    if (!(pfd.revents & POLLIN)) {
        errno = EIO;
        return camera_error("poll: device not ready");
    }
    if (ioctl(cam->fd, VIDIOC_DQBUF, &buf) < 0)
        return (errno == EAGAIN || errno == EINTR) ? 0 : camera_error("VIDIOC_DQBUF");
    timestamp_frame(cam, frame, &buf, mono_ns());
    if (buf.index >= cam->count) {
        errno = EIO;
        return camera_error("VIDIOC_DQBUF: invalid index");
    }
    b = &cam->buffers[buf.index];
    rc = 2;
    if (!(buf.flags & V4L2_BUF_FLAG_ERROR) && buf.bytesused >= cam->min_payload &&
        buf.bytesused <= b->length) {
        copy_rgb565(cam, b->addr);
        rc = 1;
    }
    /* 无论图像是否损坏，都要归还已出队的缓冲区。此后只能访问私有副本。 */
    return queue_buffer(cam, buf.index) < 0 ? -1 : rc;
}

void camera_close(Camera *cam)
{
    enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    unsigned i;
    if (cam->streaming && xioctl(cam->fd, VIDIOC_STREAMOFF, &type) < 0)
        camera_error("VIDIOC_STREAMOFF");
    for (i = 0; i < cam->count; ++i)
        munmap(cam->buffers[i].addr, cam->buffers[i].length);
    if (cam->fd >= 0)
        close(cam->fd);
    free(cam->buffers);
    free(cam->pixels);
    memset(cam, 0, sizeof(*cam));
    cam->fd = -1;
}
