/* i.MX6ULL 用户态应用。摄像头独占显示，AP3216C 独立采样，写盘线程见 storage.c。 */
#include "ap3216c.h"
#include "camera.h"
#include "config.h"
#include "framebuffer.h"
#include "statistics.h"
#include "storage.h"
#include "sync.h"
#include "timestamp.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

typedef struct {
    Config cfg;
    Camera cam;
    Framebuffer fb;
    int sensor_fd;
    Storage *disk;
    uint64_t origin_ns, start_ns, end_ns;
    Statistics stats;

    /* 只在读写环形缓存和停止标志时持有。ioctl、read、绘图、写盘均在锁外。 */
    pthread_mutex_t lock;
    pthread_cond_t wake;
    SampleRing ring;
    bool stop, failed;
} App;

static volatile sig_atomic_t interrupted;

static void on_signal(int signum)
{
    (void)signum;
    interrupted = 1;
}

static int setup_control(App *a)
{
    struct sigaction action = {0};
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) || sigaction(SIGTERM, &action, NULL))
        return -1;

    /* 条件变量的绝对超时也必须是单调时钟，否则校时可能打乱采集节拍。 */
    pthread_condattr_t attr;
    int err = pthread_condattr_init(&attr);
    if (!err) {
        err = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        if (!err) err = pthread_cond_init(&a->wake, &attr);
        pthread_condattr_destroy(&attr);
    }
    if (err) {
        errno = err;
        return -1;
    }
    return 0;
}

static void request_stop(App *a, bool failed)
{
    pthread_mutex_lock(&a->lock);
    a->stop = true;
    if (failed) a->failed = true;
    pthread_cond_broadcast(&a->wake);
    pthread_mutex_unlock(&a->lock);
}

/* deadline=0 仅查询。支持定时结束、Ctrl+C 以及其他线程故障唤醒。 */
static bool running_until(App *a, uint64_t deadline)
{
    pthread_mutex_lock(&a->lock);
    if (a->end_ns && deadline > a->end_ns)
        deadline = a->end_ns;
    while (!a->stop && deadline && mono_ns() < deadline) {
        struct timespec when = ns_to_timespec(deadline);
        int err = pthread_cond_timedwait(&a->wake, &a->lock, &when);
        if (err == ETIMEDOUT) break;
        if (err) {
            fprintf(stderr, "pthread_cond_timedwait: %s\n", strerror(err));
            a->failed = a->stop = true;
            pthread_cond_broadcast(&a->wake);
        }
    }
    bool running = !a->stop && (!a->end_ns || mono_ns() < a->end_ns);
    pthread_mutex_unlock(&a->lock);
    return running;
}

static void *sensor_thread(void *arg)
{
    App *a = arg;
    const uint64_t period = a->cfg.interval_ms * NS_PER_MS;
    /* 初始化后等待第一个转换周期。错过周期时不连续补读。 */
    uint64_t next = a->start_ns + period;
    while (running_until(a, next)) {
        SensorSample sample = {0};
        uint64_t begin = mono_ns();
        if (ap_read(a->sensor_fd, &sample) < 0) {
            if (++a->stats.read_errors == 1 || a->stats.read_errors % 50 == 0)
                perror("read AP3216C");
        } else {
            sample.id = ++a->stats.samples;
            pthread_mutex_lock(&a->lock);
            ring_push(&a->ring, &sample);
            pthread_mutex_unlock(&a->lock);
            if (a->disk) storage_sample(a->disk, &sample);
        }
        next += period;
        if (next < begin + 113 * NS_PER_MS || next <= mono_ns())
            next = mono_ns() + period;
    }
    return NULL;
}

static void *camera_thread(void *arg)
{
    App *a = arg;
    Statistics *s = &a->stats;
    uint64_t window = a->start_ns, last_good = window, next_image = 0;
    unsigned count = 0;
    double fps = 0;

    while (running_until(a, 0)) {
        FrameRecord f = {0};
        int rc = camera_next(&a->cam, &f);
        uint64_t now = mono_ns();
        if (rc < 0) {
            request_stop(a, true);
            break;
        }
        if (!running_until(a, 0)) break;
        if (rc > 0) stats_sequence(s, f.sequence);
        if (rc != 1) {
            if (rc == 2) ++s->damaged;
            if (now - last_good >= 5 * NS_PER_SEC) {
                fprintf(stderr, "No usable frame for 5 s. Check camera format and cable.\n");
                request_stop(a, true);
                break;
            }
            continue;
        }
        last_good = now;
        f.id = s->frames + 1;
        pthread_mutex_lock(&a->lock);
        sync_frame(&a->ring, &f, a->cfg.interval_ms);
        pthread_mutex_unlock(&a->lock);
        stats_frame(s, &f);
        ++count;
        if (now - window >= NS_PER_SEC) {
            fps = count * (double)NS_PER_SEC / (now - window);
            fprintf(stderr, "fps=%.1f frame=%" PRIu64 " gaps=%" PRIu64
                    " match=%s source=%s\n", fps, f.id, s->gaps,
                    match_name(f.status), f.driver_ts ? "driver" : "dqbuf");
            window = now;
            count = 0;
        }

        /* 保存的是未叠字的 RGB565 图像；写盘和显示共用同一份关联结果。 */
        if (a->disk) {
            /* 定时抓图优先等首个样本。连续两周期无数据仍留图，标为 none。 */
            bool warmed_up = f.status != MATCH_NONE ||
                             now - a->start_ns >= 2 * NS_PER_MS * a->cfg.interval_ms;
            bool save = a->cfg.mode == MODE_FULL ||
                        (a->cfg.image_ms && warmed_up && now >= next_image);
            if (save) next_image = now + a->cfg.image_ms * NS_PER_MS;
            storage_frame(a->disk, &f, save ? a->cam.pixels : NULL);
        }
        if (a->cfg.lcd)
            fb_draw(&a->fb, a->cam.pixels, a->cam.width, a->cam.height,
                    &f, a->origin_ns, fps, s->gaps, a->disk != NULL);
    }
    return NULL;
}

static double process_seconds(const struct rusage *u)
{
    return (double)u->ru_utime.tv_sec + u->ru_stime.tv_sec +
           (u->ru_utime.tv_usec + u->ru_stime.tv_usec) / 1e6;
}

static void capture(App *a)
{
    pthread_t sensor, camera;
    struct rusage before = {0}, after = {0};
    getrusage(RUSAGE_SELF, &before);
    a->start_ns = mono_ns();
    if (a->cfg.duration_s)
        a->end_ns = a->start_ns + a->cfg.duration_s * NS_PER_SEC;

    int err = pthread_create(&sensor, NULL, sensor_thread, a);
    bool sensor_started = !err;
    if (!err) err = pthread_create(&camera, NULL, camera_thread, a);
    bool camera_started = !err;
    if (err) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        request_stop(a, true);
    }
    while (!interrupted && running_until(a, mono_ns() + 50 * NS_PER_MS)) {
        if (a->disk && storage_failed(a->disk)) {
            fprintf(stderr, "Recording stopped after a storage error.\n");
            request_stop(a, true);
        }
    }
    uint64_t stopped_ns = mono_ns();
    request_stop(a, false);
    if (camera_started) pthread_join(camera, NULL);
    if (sensor_started) pthread_join(sensor, NULL);
    getrusage(RUSAGE_SELF, &after);
    a->stats.elapsed = (double)(stopped_ns - a->start_ns) / NS_PER_SEC;
    a->stats.peak_kib = after.ru_maxrss;
    if (a->stats.elapsed > 0)
        a->stats.cpu_percent = 100 * (process_seconds(&after) - process_seconds(&before))
                               / a->stats.elapsed;
    if (!interrupted && (!a->stats.frames ||
        (!a->stats.samples && a->stats.read_errors))) {
        fprintf(stderr, "No valid frames or all attempted sensor reads failed.\n");
        a->failed = true;
    }
}

static int write_summary(const char *path, const App *a)
{
    FILE *fp = fopen(path, "w");
    if (!fp) return -1;
    int rc = stats_print(fp, &a->stats, &a->cfg);
    if (fclose(fp) != 0) return -1;
    return rc;
}

int main(int argc, char **argv)
{
    App a = { .lock = PTHREAD_MUTEX_INITIALIZER };
    Config *cfg = &a.cfg;
    char summary[PATH_MAX];
    int result = EXIT_FAILURE;
    int rc = config_parse(cfg, argc, argv);
    if (rc) return rc > 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    if (setup_control(&a)) {
        perror("signal/condition setup");
        return EXIT_FAILURE;
    }

    if (cfg->lcd && fb_open(&a.fb, cfg->fb) < 0) {
        perror(cfg->fb);
        fprintf(stderr, "LCD init failed. Use --no-lcd for headless capture.\n");
        goto done;
    }
    if (!cfg->width) {
        cfg->width = cfg->lcd ? a.fb.width : 640;
        cfg->height = cfg->lcd ? a.fb.height : 480;
    }
    a.sensor_fd = ap_open(cfg->sensor);
    if (a.sensor_fd < 0) {
        perror(cfg->sensor);
        goto close_lcd;
    }
    a.origin_ns = mono_ns();
    if (camera_open(&a.cam, cfg->camera, cfg->width, cfg->height, cfg->fps) < 0)
        goto close_sensor;
    cfg->width = a.cam.width;
    cfg->height = a.cam.height;
    if (cfg->mode != MODE_PREVIEW) {
        a.disk = storage_open(cfg->output, cfg->width, cfg->height);
        if (!a.disk) {
            perror(cfg->output);
            goto close_camera;
        }
        int n = snprintf(summary, sizeof(summary), "%s/statistics.txt", storage_dir(a.disk));
        if (n < 0 || (size_t)n >= sizeof(summary)) {
            fprintf(stderr, "Output path too long\n");
            storage_close(a.disk, NULL);
            goto close_camera;
        }
        fprintf(stderr, "Output: %s\n", storage_dir(a.disk));
    }
    fprintf(stderr, "mode=%s AP3216C=%u ms. Ctrl+C to stop.\n",
            mode_name(cfg->mode), cfg->interval_ms);
    capture(&a);
    camera_close(&a.cam);
    if (a.disk) {
        storage_close(a.disk, &a.stats.disk);
        if (a.stats.disk.errors) a.failed = true;
        if (write_summary(summary, &a) < 0) {
            perror(summary);
            a.failed = true;
        }
    }
    stats_print(stdout, &a.stats, cfg);
    result = a.failed ? EXIT_FAILURE : EXIT_SUCCESS;
    goto close_sensor;

close_camera:
    camera_close(&a.cam);
close_sensor:
    close(a.sensor_fd);
close_lcd:
    if (cfg->lcd) fb_close(&a.fb);
done:
    pthread_cond_destroy(&a.wake);
    pthread_mutex_destroy(&a.lock);
    return result;
}
