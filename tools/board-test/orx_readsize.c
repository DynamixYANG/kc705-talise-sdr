// SPDX-License-Identifier: MIT
// orx_readsize: ORx C2H read-size experiment. Streams the ORx path for <secs> seconds, reading the XDMA C2H byte
// stream in blocks of <read_kib> KiB, frames the packets and reports throughput, reads, sequence errors and FPGA
// overflows.  Restores the ORx registers it changed.
// usage: orx_readsize <decim_log2> <pkt_bytes> <read_kib> <secs> <xdma_prefix>   e.g. orx_readsize 0 65504 4096 5 /dev/xdma0
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "kc705/kc705_regmap.h"
#define MAGIC 0xC7050002u
static volatile uint32_t *R;
static void rw(uint32_t a, uint32_t v) { R[a / 4] = v; }
static uint32_t rr(uint32_t a) { return R[a / 4]; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv)
{
    if (argc != 6) { fprintf(stderr, "usage: %s decim_log2 pkt_bytes read_kib secs xdma_prefix\n", argv[0]); return 2; }
    const int dec = atoi(argv[1]), pkt = atoi(argv[2]);
    const size_t rd = (size_t)atoi(argv[3]) * 1024;
    const double secs = atof(argv[4]);
    if (dec < 0 || dec > 3 || pkt < 16 || pkt > 65504 || (pkt & 15) || rd < 4096) return 2;
    char up[256], cp[256];
    snprintf(up, sizeof up, "%s_user", argv[5]);
    snprintf(cp, sizeof cp, "%s_c2h_0", argv[5]);
    int ufd = open(up, O_RDWR | O_SYNC);
    if (ufd < 0) { perror(up); return 1; }
    R = mmap(0, 0x20000, PROT_READ | PROT_WRITE, MAP_SHARED, ufd, 0);
    close(ufd);
    if (R == MAP_FAILED) { perror("mmap"); return 1; }
    if (rr(KC705_ORX_CTRL) & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK)) { fprintf(stderr, "ORx already active\n"); return 1; }
    int c2h = open(cp, O_RDONLY);
    if (c2h < 0) { perror(cp); return 1; }
    const size_t CAP = rd + 2 * ((size_t)pkt + 4096) + 65536;
    void *st = NULL;
    if (posix_memalign(&st, 4096, CAP)) return 1;
    uint8_t *buf = st;
    const uint32_t offs[] = { KC705_XPORT_SEL, KC705_ORX_SRC, KC705_ORX_DECIM, KC705_ORX_PKT_BYTES, KC705_ORX_NUM_SAMPS_LO, KC705_ORX_NUM_SAMPS_HI, KC705_ORX_FORMAT };
    const uint32_t vals[] = { 1, 0, (uint32_t)dec, (uint32_t)pkt, 0, 0, KC705_FORMAT_SC16 };
    uint32_t saved[7];
    for (int i = 0; i < 7; i++) { saved[i] = rr(offs[i]); rw(offs[i], vals[i]); }
    rw(KC705_ORX_CTRL, KC705_ORX_CTRL_FLUSH_MASK);
    const uint32_t ovf0 = rr(KC705_ORX_OVF_TOTAL);
    size_t have = 0;
    uint64_t pkts = 0, seqerr = 0, skipped = 0, bytes = 0, reads = 0;
    uint32_t last = 0;
    int has_last = 0;
    const double t0 = now();
    rw(KC705_ORX_CTRL, 1);
    while (now() - t0 < secs) {
        // first packets: one packet per read to get in step with the descriptors, then the requested block size
        const size_t want = (pkts < 50 && !getenv("ORXRS_NOSYNC")) ? (size_t)pkt + 32 : rd;
        ssize_t g = read(c2h, buf + have, want);
        if (g <= 0) { if (g < 0) perror("read"); break; }
        reads++;
        have += (size_t)g;
        bytes += (uint64_t)g;
        size_t i = 0;
        for (;;) {
            if (have - i < 32) break;
            uint32_t h[4];
            memcpy(h, buf + i, 16);
            if (h[0] != MAGIC || h[3] == 0 || h[3] > (uint32_t)pkt || (h[3] & 15)) { i += 16; skipped += 16; continue; }
            if (have - i < 32 + h[3]) break;
            pkts++;
            if (has_last && h[2] != last + 1) seqerr++;
            last = h[2];
            has_last = 1;
            i += 32 + h[3];
        }
        memmove(buf, buf + i, have - i);
        have -= i;
    }
    const double dt = now() - t0;
    rw(KC705_ORX_CTRL, 0);
    const uint32_t ovf = rr(KC705_ORX_OVF_TOTAL) - ovf0;
    for (int i = 0; i < 7; i++) rw(offs[i], saved[i]);
    close(c2h);
    printf("decim %d pkt %d read %zu KiB: %.1f MB/s, %llu reads (avg %.0f KiB), %llu packets, seq errors %llu, skipped bytes %llu, FPGA overflows %u\n",
           dec, pkt, rd / 1024, bytes / dt / 1e6, (unsigned long long)reads, reads ? bytes / (double)reads / 1024 : 0.0,
           (unsigned long long)pkts, (unsigned long long)seqerr, (unsigned long long)skipped, ovf);
    return 0;
}
