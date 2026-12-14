#define _POSIX_C_SOURCE 200809L
#include "storage.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { QUEUE_SIZE = 512, IMAGE_SLOTS = 3, BMP_HEADER = 66 };

typedef struct {
    bool is_sample;
    int slot;                       /* -1 表示不写图像 */
    union {
        SensorSample sample;
        FrameRecord frame;
    } data;
} Record;

struct Storage {
    char dir[PATH_MAX];
    FILE *frames, *samples;
    unsigned width, height;
    uint16_t *pixels[IMAGE_SLOTS];
    bool busy[IMAGE_SLOTS];
    Record queue[QUEUE_SIZE];
    unsigned head, count;
    bool stopping;
    pthread_mutex_t lock;
    pthread_cond_t ready;
    pthread_t worker;
    StorageStats stats;
};

static int make_path(char *path, const char *dir, const char *name)
{
    int n = snprintf(path, PATH_MAX, "%s/%s", dir, name);
    if (n >= 0 && n < PATH_MAX)
        return 0;
    errno = ENAMETOOLONG;
    return -1;
}

static int make_session(Storage *s, const char *root)
{
    char path[PATH_MAX], date[32], name[64];
    time_t now = time(NULL);
    struct tm tm;
    if (!localtime_r(&now, &tm) || !strftime(date, sizeof(date), "%Y%m%d_%H%M%S", &tm))
        return -1;

    /* 连同上级目录一起创建，已有的目录不受影响。 */
    if (strlen(root) >= sizeof(path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    strcpy(path, root);
    for (char *p = path + 1; ; ++p) {
        if (*p != '/' && *p != '\0')
            continue;
        char saved = *p;
        *p = '\0';
        if (mkdir(path, 0755) < 0 && errno != EEXIST)
            return -1;
        if (!saved)
            break;
        *p = saved;
    }

    /* 板子可能没有校准 RTC，依赖 mkdir 排他创建，避免同名覆盖。 */
    for (unsigned i = 0; ; ++i) {
        snprintf(name, sizeof(name), "session_%s_%03u", date, i);
        if (make_path(s->dir, root, name) < 0)
            return -1;
        if (mkdir(s->dir, 0755) == 0)
            break;
        if (errno != EEXIST || i == UINT_MAX)
            return -1;
    }
    if (make_path(path, s->dir, "images") < 0)
        return -1;
    return mkdir(path, 0755);
}

static FILE *create_csv(const char *dir, const char *file, const char *header)
{
    char path[PATH_MAX];
    if (make_path(path, dir, file) < 0)
        return NULL;
    FILE *fp = fopen(path, "w");
    if (fp && (fputs(header, fp) < 0 || fflush(fp) < 0)) {
        int saved = errno;
        fclose(fp);
        errno = saved;
        return NULL;
    }
    return fp;
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/* BMP 的 14 字节文件头、40 字节信息头及三个 RGB565 位掩码。 */
static int save_bmp(Storage *s, int slot, const char *name)
{
    char path[PATH_MAX];
    uint8_t header[BMP_HEADER] = { 'B', 'M' };
    const size_t row = (size_t)s->width * 2;
    const size_t pad = (4 - row % 4) % 4;
    const uint32_t bytes = (uint32_t)((row + pad) * s->height);
    put32(header + 2, BMP_HEADER + bytes);
    put32(header + 10, BMP_HEADER);
    put32(header + 14, 40);
    put32(header + 18, s->width);
    put32(header + 22, s->height);  /* 正高度，文件第一行是图像底行 */
    header[26] = 1;
    header[28] = 16;
    put32(header + 30, 3);          /* BI_BITFIELDS */
    put32(header + 34, bytes);
    put32(header + 54, 0xf800);
    put32(header + 58, 0x07e0);
    put32(header + 62, 0x001f);

    if (make_path(path, s->dir, name) < 0)
        return -1;
    FILE *fp = fopen(path, "wb");
    if (!fp)
        return -1;
    bool ok = fwrite(header, 1, sizeof(header), fp) == sizeof(header);
    for (unsigned y = s->height; ok && y > 0; --y) {
        uint16_t *line = s->pixels[slot] + (size_t)(y - 1) * s->width;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        for (unsigned x = 0; x < s->width; ++x)
            line[x] = __builtin_bswap16(line[x]);
#endif
        ok = fwrite(line, 1, row, fp) == row &&
             (!pad || fwrite("\0\0", 1, pad, fp) == pad);
    }
    if (fclose(fp) != 0)
        ok = false;
    if (!ok) {
        int saved = errno;
        unlink(path);
        errno = saved;
        return -1;
    }
    return 0;
}

static bool write_sample(FILE *fp, const SensorSample *a)
{
    return fprintf(fp, "%" PRIu64 ",%" PRIu64 ",%u,%u,%u\n",
                   a->id, a->ts_ns, (unsigned)a->ir, (unsigned)a->als,
                   (unsigned)a->ps) >= 0 && fflush(fp) == 0;
}

static bool write_frame(FILE *fp, const FrameRecord *f, const char *image)
{
    char fields[160] = ",,,,,";    /* 没有对应样本时六列全部留空 */
    if (f->status != MATCH_NONE) {
        const SensorSample *a = &f->sample;
        snprintf(fields, sizeof(fields),
                 "%" PRIu64 ",%" PRIu64 ",%u,%u,%u,%" PRIu64 ".%06" PRIu64,
                 a->id, a->ts_ns, (unsigned)a->ir, (unsigned)a->als,
                 (unsigned)a->ps, f->delta_ns / NS_PER_MS, f->delta_ns % NS_PER_MS);
    }
    return fprintf(fp, "%" PRIu64 ",%" PRIu32 ",%" PRIu64 ",%s,%s,%s,%s\n",
                   f->id, f->sequence, f->ts_ns,
                   f->driver_ts ? "v4l2_monotonic" : "dqbuf",
                   fields, match_name(f->status), image) >= 0 && fflush(fp) == 0;
}

static void *writer(void *arg)
{
    Storage *s = arg;
    pthread_mutex_lock(&s->lock);
    for (;;) {
        while (!s->count && !s->stopping)
            pthread_cond_wait(&s->ready, &s->lock);
        if (!s->count)
            break;
        Record r = s->queue[s->head];
        s->head = (s->head + 1) % QUEUE_SIZE;
        --s->count;
        bool allow_image = s->stats.errors == 0;
        pthread_mutex_unlock(&s->lock);

        /* 慢速文件操作全部在锁外进行。图像写入失败仍尝试保留 CSV。 */
        char image[64] = "";
        unsigned errors = 0;
        if (r.slot >= 0 && allow_image) {
            snprintf(image, sizeof(image), "images/frame_%06" PRIu64 ".bmp", r.data.frame.id);
            if (save_bmp(s, r.slot, image) < 0) {
                perror(image);
                image[0] = '\0';
                ++errors;
            }
        }
        FILE *fp = r.is_sample ? s->samples : s->frames;
        bool written = false;
        if (!ferror(fp)) {
            written = r.is_sample ? write_sample(fp, &r.data.sample)
                                  : write_frame(fp, &r.data.frame, image);
            if (!written) {
                perror(r.is_sample ? "sensor.csv" : "frames.csv");
                ++errors;
            }
        }

        pthread_mutex_lock(&s->lock);
        s->stats.errors += errors;
        if (r.slot >= 0) {
            s->busy[r.slot] = false;
            if (image[0]) ++s->stats.images_written;
            else ++s->stats.images_dropped;
        }
        if (r.is_sample) {
            if (written) ++s->stats.samples_written;
            else ++s->stats.samples_dropped;
        } else {
            if (written) ++s->stats.frames_written;
            else ++s->stats.frames_dropped;
        }
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

static void submit(Storage *s, Record r, const uint16_t *pixels)
{
    pthread_mutex_lock(&s->lock);
    if (pixels && s->count < QUEUE_SIZE && !s->stats.errors) {
        for (int i = 0; i < IMAGE_SLOTS; ++i) {
            if (s->busy[i])
                continue;
            s->busy[i] = true;
            r.slot = i;
            pthread_mutex_unlock(&s->lock);
            memcpy(s->pixels[i], pixels, (size_t)s->width * s->height * 2);
            pthread_mutex_lock(&s->lock);
            break;
        }
    }
    /* 拷贝期间传感器线程也可能入队，必须重新检查队列容量。 */
    if (s->count == QUEUE_SIZE || s->stats.errors) {
        if (r.is_sample) ++s->stats.samples_dropped;
        else ++s->stats.frames_dropped;
        if (r.slot >= 0)
            s->busy[r.slot] = false;
        if (pixels) ++s->stats.images_dropped;
    } else {
        if (pixels && r.slot < 0) ++s->stats.images_dropped;
        s->queue[(s->head + s->count) % QUEUE_SIZE] = r;
        ++s->count;
        pthread_cond_signal(&s->ready);
    }
    pthread_mutex_unlock(&s->lock);
}

void storage_sample(Storage *s, const SensorSample *sample)
{
    Record r = { .is_sample = true, .slot = -1, .data.sample = *sample };
    submit(s, r, NULL);
}

void storage_frame(Storage *s, const FrameRecord *frame, const uint16_t *pixels)
{
    Record r = { .slot = -1, .data.frame = *frame };
    submit(s, r, pixels);
}

static void release_storage(Storage *s, StorageStats *stats)
{
    if (s->frames && fclose(s->frames) != 0) ++s->stats.errors;
    if (s->samples && fclose(s->samples) != 0) ++s->stats.errors;
    if (stats) *stats = s->stats;
    for (int i = 0; i < IMAGE_SLOTS; ++i)
        free(s->pixels[i]);
    pthread_cond_destroy(&s->ready);
    pthread_mutex_destroy(&s->lock);
    free(s);
}

Storage *storage_open(const char *root, unsigned width, unsigned height)
{
    uint64_t stride = ((uint64_t)width * 2 + 3) & ~UINT64_C(3);
    if (!root || !*root || !width || !height || width > INT32_MAX ||
        height > INT32_MAX || stride * height > UINT32_MAX - BMP_HEADER) {
        errno = EINVAL;
        return NULL;
    }
    Storage *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    int rc = pthread_mutex_init(&s->lock, NULL);
    if (!rc) {
        rc = pthread_cond_init(&s->ready, NULL);
        if (rc) pthread_mutex_destroy(&s->lock);
    }
    if (rc) {
        free(s);
        errno = rc;
        return NULL;
    }
    s->width = width;
    s->height = height;
    for (int i = 0; i < IMAGE_SLOTS; ++i) {
        s->pixels[i] = malloc((size_t)width * height * 2);
        if (!s->pixels[i]) goto fail;
    }
    if (make_session(s, root) < 0) goto fail;
    s->frames = create_csv(s->dir, "frames.csv",
        "frame_id,sequence,frame_ts_ns,ts_source,sample_id,sample_ts_ns,ir,als,ps,delta_ms,match,image\n");
    if (!s->frames) goto fail;
    s->samples = create_csv(s->dir, "sensor.csv", "sample_id,sample_ts_ns,ir,als,ps\n");
    if (!s->samples) goto fail;
    rc = pthread_create(&s->worker, NULL, writer, s);
    if (rc) {
        errno = rc;
        goto fail;
    }
    return s;

fail:
    rc = errno;
    release_storage(s, NULL);
    errno = rc;
    return NULL;
}

const char *storage_dir(const Storage *s)
{
    return s->dir;
}

bool storage_failed(Storage *s)
{
    pthread_mutex_lock(&s->lock);
    bool failed = s->stats.errors != 0;
    pthread_mutex_unlock(&s->lock);
    return failed;
}

void storage_close(Storage *s, StorageStats *stats)
{
    if (!s) return;
    pthread_mutex_lock(&s->lock);
    s->stopping = true;
    pthread_cond_signal(&s->ready);
    pthread_mutex_unlock(&s->lock);
    pthread_join(s->worker, NULL);
    release_storage(s, stats);
}
