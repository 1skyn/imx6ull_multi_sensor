#include "statistics.h"
#include <inttypes.h>

/* unsigned 减法规避 32 位计数器正常回绕。倒退重置不能算成几十亿丢帧。 */
void stats_sequence(Statistics *s, uint32_t seq)
{
    if (s->seq_seen) {
        uint32_t step = seq - s->last_seq;
        if (step && step < UINT32_C(0x80000000)) {
            s->seq_advanced = true;
            s->gaps += step - 1;
        } else if (step) {
            ++s->resets;
        }
    }
    s->seq_seen = true;
    s->last_seq = seq;
}

void stats_frame(Statistics *s, const FrameRecord *f)
{
    ++s->frames;
    if (!f->driver_ts) ++s->fallback;
    if (f->status == MATCH_NONE) return;
    ++s->matched;
    if (f->status == MATCH_LATE) ++s->late;
    if (f->status == MATCH_STALE) ++s->stale;
    s->sum_delta_ms += (double)f->delta_ns / NS_PER_MS;
    if (s->max_delta_ns < f->delta_ns)
        s->max_delta_ns = f->delta_ns;
}

int stats_print(FILE *out, const Statistics *s, const Config *cfg)
{
    const StorageStats *d = &s->disk;
    uint64_t attempts = s->samples + s->read_errors;
    fprintf(out, "mode=%s\nsize=%ux%u\nsensor_period_ms=%u\n"
            "elapsed_s=%.3f\nframes=%" PRIu64 "\navg_fps=%.3f\n"
            "damaged_frames=%" PRIu64 "\nsequence_gaps=",
            mode_name(cfg->mode), cfg->width, cfg->height, cfg->interval_ms,
            s->elapsed, s->frames, s->elapsed > 0 ? s->frames / s->elapsed : 0,
            s->damaged);
    if (s->seq_advanced) fprintf(out, "%" PRIu64 "\n", s->gaps);
    else fputs("N/A\n", out);
    fprintf(out, "sequence_resets=%" PRIu64 "\ndqbuf_timestamps=%" PRIu64 "\n"
            "samples=%" PRIu64 "\nread_errors=%" PRIu64 "\nuser_read_success_pct=",
            s->resets, s->fallback, s->samples, s->read_errors);
    if (attempts) fprintf(out, "%.3f\n", 100.0 * s->samples / attempts);
    else fputs("N/A\n", out);
    fprintf(out, "unmatched=%" PRIu64 "\nlate=%" PRIu64 "\nstale=%" PRIu64 "\n",
            s->frames - s->matched, s->late, s->stale);
    if (s->matched)
        fprintf(out, "avg_delta_ms=%.6f\nmax_delta_ms=%.6f\n",
                s->sum_delta_ms / s->matched, (double)s->max_delta_ns / NS_PER_MS);
    else fputs("avg_delta_ms=N/A\nmax_delta_ms=N/A\n", out);
    fprintf(out, "process_cpu_pct=%.2f\npeak_rss_kib=%ld\n",
            s->cpu_percent, s->peak_kib);
    if (cfg->mode != MODE_PREVIEW)
        fprintf(out, "frames_written=%" PRIu64 "\nsamples_written=%" PRIu64 "\n"
                "images_written=%" PRIu64 "\nframes_dropped=%" PRIu64 "\n"
                "samples_dropped=%" PRIu64 "\nimages_dropped=%" PRIu64 "\n"
                "storage_errors=%" PRIu64 "\n",
                d->frames_written, d->samples_written, d->images_written,
                d->frames_dropped, d->samples_dropped, d->images_dropped, d->errors);
    return ferror(out) ? -1 : 0;
}
