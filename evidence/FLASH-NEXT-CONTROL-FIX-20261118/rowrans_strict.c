/* SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 * Measurement instrument: the encoder of ../FLASH-NEXT-WEIGHT-WASTE-20261118/rowrans.c (same model, same streams,
 * same coded byte count) with a decoder that reports WHY a corrupted stream is or is not caught.
 *
 * The historical tool flips bit 4 of stream byte w/2 and calls the flip "detected" only when the decoded bytes
 * differ. It never checks the rANS end conditions, so a flip whose effect stays in the decoder state (and never
 * reaches a decoded symbol before the row ends) is reported as a miss. This tool decodes every row and records:
 *   bytes_equal    decoded bytes identical to the input (the historical verdict)
 *   init_bad       rows whose first 4 bytes are outside the valid state interval [RL, 256*RL)
 *   starved        rows whose decoder wanted a renormalisation byte after the row's last byte
 *   leftover       rows that ended with unread bytes
 *   term_bad       rows whose final state is not RL, the encoder's fixed start state
 * strict_ok = bytes_equal && all four counts are zero. equiv = bytes_equal && strict_ok on a stream that differs
 * from the encoder's own stream: a second valid encoding of the same bytes (expected 0, see README).
 *
 * usage: rowrans_strict RAW ROWS COLS mid         clean decode + the historical flip (byte w/2, mask 0x10)
 *        rowrans_strict RAW ROWS COLS all         clean decode + every single-bit flip of every stream byte
 * Output: key=value lines; exit 0 when the run completed (the verdicts are in the output), 2 on usage/IO error. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#define SB 14
#define RL (1u << 23)

static uint32_t fr[256], cum[257];
static uint8_t slot[1 << SB];

typedef struct { size_t changed; int init_bad, starved, leftover, term_bad; uint32_t term; } rowres;

/* Decode one row with the historical arithmetic; out may be NULL with ref given (count changes only). */
static rowres decode_row(const uint8_t *p, const uint8_t *end, size_t C, const uint8_t *ref, uint8_t *out) {
    rowres q = {0, 0, 0, 0, 0, 0};
    uint32_t x = 0;
    if (end - p < 4) { q.init_bad = 1; q.changed = C; return q; }
    memcpy(&x, p, 4); p += 4;
    q.init_bad = !(x >= RL && (uint64_t)x < ((uint64_t)RL << 8));
    for (size_t i = 0; i < C; i++) {
        uint32_t k = x & ((1u << SB) - 1), s = slot[k];
        if (out) out[i] = (uint8_t)s;
        if (s != ref[i]) q.changed++;
        x = fr[s] * (x >> SB) + k - cum[s];
        while (x < RL && p < end) x = (x << 8) | *p++;
        if (x < RL) q.starved = 1;                 /* wanted a byte past the end of the row */
    }
    q.leftover = p != end;
    q.term_bad = x != RL;
    q.term = x;
    return q;
}

int main(int argc, char **argv) {
    if (argc != 5 || (strcmp(argv[4], "mid") && strcmp(argv[4], "all"))) return 2;
    size_t R = strtoul(argv[2], 0, 10), C = strtoul(argv[3], 0, 10), n = R * C;
    int all_mode = !strcmp(argv[4], "all");
    uint8_t *in = malloc(n), *out = malloc(n), *buf = malloc(n * 2 + 64);
    FILE *f = fopen(argv[1], "rb");
    if (!in || !out || !buf || !f || fread(in, 1, n, f) != n || fgetc(f) != EOF) return 2;
    fclose(f);
    /* ---- encoder: identical to FLASH-NEXT-WEIGHT-WASTE-20261118/rowrans.c ---- */
    uint64_t cnt[256] = {0};
    for (size_t i = 0; i < n; i++) cnt[in[i]]++;
    uint32_t tot = 0;
    for (int s = 0; s < 256; s++) { fr[s] = (uint32_t)((cnt[s] << SB) / n); if (cnt[s] && !fr[s]) fr[s] = 1; tot += fr[s]; }
    while (tot != (1u << SB)) {
        int b = 0; for (int s = 1; s < 256; s++) if (fr[s] > fr[b]) b = s;
        if (tot > (1u << SB)) { fr[b]--; tot--; } else { fr[b]++; tot++; }
    }
    cum[0] = 0; for (int s = 0; s < 256; s++) cum[s + 1] = cum[s] + fr[s];
    for (int s = 0; s < 256; s++) for (uint32_t k = cum[s]; k < cum[s + 1]; k++) slot[k] = (uint8_t)s;
    size_t total = 512 + 4 * R;
    uint32_t *off = malloc(4 * (R + 1)); uint8_t *all = malloc(n * 2 + 8 * R); size_t w = 0;
    if (!off || !all) return 2;
    for (size_t r = 0; r < R; r++) {
        uint8_t *p = buf + 2 * C + 32, *e = p; uint32_t x = RL;
        for (size_t i = C; i-- > 0;) {
            uint32_t s = in[r * C + i], xm = ((RL >> SB) << 8) * fr[s];
            while (x >= xm) { *--p = (uint8_t)x; x >>= 8; }
            x = ((x / fr[s]) << SB) + (x % fr[s]) + cum[s];
        }
        p -= 4; memcpy(p, &x, 4);
        off[r] = (uint32_t)w; memcpy(all + w, p, (size_t)(e - p)); w += (size_t)(e - p);
    }
    off[R] = (uint32_t)w; total += w;
    printf("raw=%zu coded=%zu stream_bytes=%zu rows=%zu cols=%zu\n", n, total, w, R, C);
    /* ---- clean control: the unflipped stream must pass every check ---- */
    size_t c_changed = 0; int c_bad = 0;
    for (size_t r = 0; r < R; r++) {
        rowres q = decode_row(all + off[r], all + off[r + 1], C, in + r * C, out + r * C);
        c_changed += q.changed; c_bad += q.init_bad + q.starved + q.leftover + q.term_bad;
    }
    int clean_ok = c_changed == 0 && c_bad == 0 && memcmp(in, out, n) == 0;
    printf("clean bytes_equal=%d strict_ok=%d\n", memcmp(in, out, n) == 0, clean_ok);
    if (!all_mode) {
        /* ---- the historical flip, decoded in full ---- */
        size_t pos = w / 2, r = 0;
        while (off[r + 1] <= pos) r++;
        all[pos] ^= 0x10;
        size_t changed = 0, rows_changed = 0; int ib = 0, st = 0, lo = 0, tb = 0; uint32_t term = RL;
        for (size_t rr = 0; rr < R; rr++) {
            rowres q = decode_row(all + off[rr], all + off[rr + 1], C, in + rr * C, out + rr * C);
            changed += q.changed; rows_changed += q.changed != 0;
            ib += q.init_bad; st += q.starved; lo += q.leftover; tb += q.term_bad;
            if (rr == r) term = q.term;
        }
        all[pos] ^= 0x10;
        int beq = memcmp(in, out, n) == 0, sok = beq && !ib && !st && !lo && !tb;
        const char *cls = !beq ? "decoded_bytes_changed"
                        : (ib || st || lo || tb) ? "decoded_equal_end_state_invalid" : "equivalent_encoding";
        printf("flip pos=%zu mask=0x10 row=%zu byte_in_row=%zu row_len=%u from_row_end=%zu\n", pos, r,
               pos - off[r], off[r + 1] - off[r], (size_t)off[r + 1] - pos);
        printf("flip bytes_equal=%d changed_bytes=%zu rows_changed=%zu init_bad=%d starved=%d leftover=%d term_bad=%d "
               "term_state=%u hist_detected=%d strict_detected=%d class=%s\n",
               beq, changed, rows_changed, ib, st, lo, tb, term, !beq, !sok, cls);
        return 0;
    }
    /* ---- every single-bit flip of every stream byte; rows are independent, so only the hit row is decoded ---- */
    size_t flips = 0, hist_miss = 0, strict_miss = 0, equiv = 0, k_init = 0, k_starved = 0, k_left = 0, k_term = 0;
    size_t miss_hist_from_end[9] = {0}; /* historical misses by distance from row end: 1..8, >8 */
    for (size_t r = 0; r < R; r++) {
        const uint8_t *in_r = in + r * C;
        for (size_t pos = off[r]; pos < off[r + 1]; pos++) {
            for (int b = 0; b < 8; b++) {
                all[pos] ^= (uint8_t)(1u << b);
                rowres q = decode_row(all + off[r], all + off[r + 1], C, in_r, NULL);
                all[pos] ^= (uint8_t)(1u << b);
                flips++;
                if (q.changed) continue;
                hist_miss++;
                size_t d = off[r + 1] - pos; miss_hist_from_end[d > 8 ? 8 : d - 1]++;
                k_init += q.init_bad; k_starved += q.starved; k_left += q.leftover; k_term += q.term_bad;
                if (!(q.init_bad || q.starved || q.leftover || q.term_bad)) { strict_miss++; equiv++; }
            }
        }
    }
    printf("all flips=%zu hist_missed=%zu strict_missed=%zu equivalent_encoding=%zu\n", flips, hist_miss, strict_miss, equiv);
    printf("all hist_missed_caught_by init_bad=%zu starved=%zu leftover=%zu term_bad=%zu\n", k_init, k_starved, k_left, k_term);
    printf("all hist_missed_by_bytes_from_row_end");
    for (int d = 0; d < 8; d++) printf(" %d:%zu", d + 1, miss_hist_from_end[d]);
    printf(" >8:%zu\n", miss_hist_from_end[8]);
    return 0;
}
