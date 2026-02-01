#pragma once

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

/* Fixed-bucket HDR histogram over uint64 values (nanoseconds).
 *
 * A value's bucket is (magnitude, sub-bucket): magnitude is floor(log2(v)),
 * and the sub-bucket is the next HDR_SUB_BITS bits below the leading one.
 * That gives constant *relative* precision (~1/HDR_SUB, i.e. ~6%) across
 * ten orders of magnitude at a fixed memory cost, which is the whole point
 * of an HDR histogram: p99.9 of a microsecond distribution and p50 of a
 * second-scale one are both resolved without unbounded storage.
 *
 * Counters are relaxed atomics so a worker can keep recording while the
 * admin thread merges a snapshot: single writer per histogram means plain
 * relaxed load/store is enough (no read-modify-write contention), and it
 * keeps the whole path race-free under ThreadSanitizer without a lock. */

#define HDR_SUB_BITS 4u    /* 16 sub-buckets/magnitude */
#define HDR_MAGNITUDES 40u /* up to ~2^40 ns ~ 18 min */
#define HDR_SUB (1u << HDR_SUB_BITS)
#define HDR_BUCKETS (HDR_MAGNITUDES * HDR_SUB)

typedef struct {
    _Atomic uint64_t counts[HDR_BUCKETS];
    _Atomic uint64_t total; /* number of samples */
    _Atomic uint64_t sum;   /* sum of values (for mean) */
    _Atomic uint64_t max;   /* max value seen */
} hdr_t;

void hdr_reset(hdr_t *h);
void hdr_record(hdr_t *h, uint64_t value);           /* single writer only */
void hdr_merge(hdr_t *dst, const hdr_t *src);        /* dst += src */
uint64_t hdr_percentile(const hdr_t *h, double pct); /* e.g. 99.0 */
uint64_t hdr_count(const hdr_t *h);
uint64_t hdr_max(const hdr_t *h);
double hdr_mean(const hdr_t *h);
