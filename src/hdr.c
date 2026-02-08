#include "htn/hdr.h"

/* Relaxed accessors. Every histogram has exactly one writer, so a plain
 * load/store pair is a correct increment, with no atomic RMW needed, which
 * keeps hdr_record at a couple of instructions on the hot path. */
static inline uint64_t ld(const _Atomic uint64_t *p) {
    return atomic_load_explicit(p, memory_order_relaxed);
}
static inline void st(_Atomic uint64_t *p, uint64_t v) {
    atomic_store_explicit(p, v, memory_order_relaxed);
}

/* Bucket index: magnitude = floor(log2(value)); within a magnitude,
 * take the top HDR_SUB_BITS bits below the leading bit as the sub-bucket. */
static unsigned bucket_of(uint64_t v) {
    if (v == 0)
        return 0;
    unsigned magnitude = 63u - (unsigned)__builtin_clzll(v);
    unsigned sub;
    if (magnitude < HDR_SUB_BITS) {
        sub = (unsigned)v & (HDR_SUB - 1u);
        return sub; /* first magnitudes are linear */
    }
    unsigned shift = magnitude - HDR_SUB_BITS;
    sub = (unsigned)((v >> shift) & (HDR_SUB - 1u));
    unsigned idx = magnitude * HDR_SUB + sub;
    return (idx < HDR_BUCKETS) ? idx : HDR_BUCKETS - 1u;
}

/* Representative (lower-bound) value for a bucket, for percentile output. */
static uint64_t value_of(unsigned idx) {
    unsigned magnitude = idx / HDR_SUB;
    unsigned sub = idx % HDR_SUB;
    if (magnitude < HDR_SUB_BITS)
        return sub;
    unsigned shift = magnitude - HDR_SUB_BITS;
    return ((uint64_t)HDR_SUB + sub) << shift;
}

void hdr_reset(hdr_t *h) {
    for (unsigned i = 0; i < HDR_BUCKETS; ++i)
        st(&h->counts[i], 0);
    st(&h->total, 0);
    st(&h->sum, 0);
    st(&h->max, 0);
}

void hdr_record(hdr_t *h, uint64_t value) {
    unsigned i = bucket_of(value);
    st(&h->counts[i], ld(&h->counts[i]) + 1);
    st(&h->total, ld(&h->total) + 1);
    st(&h->sum, ld(&h->sum) + value);
    if (value > ld(&h->max))
        st(&h->max, value);
}

void hdr_merge(hdr_t *dst, const hdr_t *src) {
    for (unsigned i = 0; i < HDR_BUCKETS; ++i)
        st(&dst->counts[i], ld(&dst->counts[i]) + ld(&src->counts[i]));
    st(&dst->total, ld(&dst->total) + ld(&src->total));
    st(&dst->sum, ld(&dst->sum) + ld(&src->sum));
    uint64_t smax = ld(&src->max);
    if (smax > ld(&dst->max))
        st(&dst->max, smax);
}

uint64_t hdr_percentile(const hdr_t *h, double pct) {
    uint64_t total = ld(&h->total);
    if (total == 0)
        return 0;
    uint64_t rank = (uint64_t)((pct / 100.0) * (double)total + 0.5);
    if (rank == 0)
        rank = 1;
    uint64_t cum = 0;
    for (unsigned i = 0; i < HDR_BUCKETS; ++i) {
        cum += ld(&h->counts[i]);
        if (cum >= rank)
            return value_of(i);
    }
    return ld(&h->max);
}

uint64_t hdr_count(const hdr_t *h) {
    return ld(&h->total);
}
uint64_t hdr_max(const hdr_t *h) {
    return ld(&h->max);
}

double hdr_mean(const hdr_t *h) {
    uint64_t total = ld(&h->total);
    return total ? (double)ld(&h->sum) / (double)total : 0.0;
}
