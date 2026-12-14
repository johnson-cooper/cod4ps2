/* Bounded flip interval capture, shared with the desktop tests. GPL-3.0-only */
#ifndef COD4PS2_FRAME_STATS_H
#define COD4PS2_FRAME_STATS_H

#include <stdint.h>
#include <stdlib.h>

#define FRAME_SAMPLES 1200u

typedef struct {
    uint32_t cycles[FRAME_SAMPLES];
    unsigned n, fields[4], streak, longest, missed;
    uint64_t total;
} FrameStats;

/* The caller supplies consecutive post-flip Count readings less than one wrap apart.
 * Nearest field is an estimate. A two-field target counts three or more as slow. */
static inline void frame_record(FrameStats *s, uint32_t prev, uint32_t now, uint32_t field)
{
    const uint32_t dt = now - prev;
    if (s->n == FRAME_SAMPLES) return;
    s->cycles[s->n++] = dt;
    s->total += dt;
    unsigned n = dt / field + (dt % field >= field / 2u);
    s->fields[n > 3 ? 3 : n ? n - 1 : 0]++;
    if (n > 2) {
        s->missed++;
        if (++s->streak > s->longest) s->longest = s->streak;
    } else s->streak = 0;
}

static int compare_cycles(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

/* Finalize only after the last measured flip. Percentiles use nearest rank. */
static inline void frame_sort(FrameStats *s)
{
    qsort(s->cycles, s->n, sizeof s->cycles[0], compare_cycles);
}

static inline uint32_t frame_percentile(const FrameStats *s, unsigned pct)
{
    return s->cycles[(s->n * pct - 1u) / 100u];
}

/* Mean time of slowest ceil(n/divisor) frames, inverted. */
static inline float frame_low(const FrameStats *s, unsigned divisor, uint32_t hz)
{
    unsigned n = (s->n + divisor - 1u) / divisor;
    uint64_t sum = 0;
    for (unsigned i = s->n - n; i < s->n; i++) sum += s->cycles[i];
    return sum ? (float)hz * n / (float)sum : 0;
}

#endif
