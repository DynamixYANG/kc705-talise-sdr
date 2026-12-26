// SPDX-License-Identifier: MIT
/* orx_rx <dev> <seconds>: receive the ORx stream on <dev>_c2h_0 for <seconds> and print
 * "packets bytes gaps discont elapsed". The caller sets ORX.SRC/DECIM/PKT_BYTES/NUM_SAMPS; this program
 * flushes, starts and stops ORX.CTRL. Python cannot keep up with the stream while it also runs other tests.
 * Framing as in libkc705: C2H is a byte stream, so read exactly what completes the packet at the head and
 * resynchronise on the header magic (an earlier, interrupted run may have left data in the channel). */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define MAGIC 0xC7050002u
#define ORX_CTRL (0x4004 / 4)
#define MAXLEN 65504u

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(int argc, char **argv)
{
    char path[256];
    static uint8_t buf[2 * (MAXLEN + 32)] __attribute__((aligned(4096)));
    static uint8_t chunk[MAXLEN + 32] __attribute__((aligned(4096)));
    if (argc != 3) return 2;
    snprintf(path, sizeof path, "%s_user", argv[1]);
    int ufd = open(path, O_RDWR | O_SYNC);
    snprintf(path, sizeof path, "%s_c2h_0", argv[1]);
    int fd = open(path, O_RDONLY);
    if (ufd < 0 || fd < 0) { perror(path); return 1; }
    volatile uint32_t *r = mmap(0, 0x20000, PROT_READ | PROT_WRITE, MAP_SHARED, ufd, 0);
    if (r == MAP_FAILED) { perror("mmap"); return 1; }

    uint64_t packets = 0, bytes = 0, gaps = 0, discont = 0, stale = 0;
    uint32_t next = 0;
    size_t have = 0, plen = 0;
    int started = 0, rc = 0;
    r[ORX_CTRL] = 2;
    usleep(10000);
    double t0 = now(), end = t0 + atof(argv[2]);
    r[ORX_CTRL] = 1;
    while (now() < end) {
        uint32_t h[4];
        size_t need = plen ? plen : MAXLEN + 32;
        if (have >= 16) {
            memcpy(h, buf, 16);
            if (h[0] != MAGIC || h[3] > MAXLEN || h[3] % 16) {
                have -= 16;
                memmove(buf, buf + 16, have);
                continue;
            }
            need = h[3] + 32;
            if (have >= need) {
                plen = need;
                if (!started && h[2] < 16) started = 1, next = h[2];      /* the stream armed just now */
                if (started) {
                    gaps += h[2] != next;
                    discont += (h[1] >> 19) & 1;
                    next = h[2] + 1;
                    packets++;
                    bytes += h[3];
                } else if (++stale > 100000) {
                    fprintf(stderr, "orx_rx: no start of stream\n");
                    rc = 1;
                    break;
                }
                have -= need;
                memmove(buf, buf + need, have);
                continue;
            }
        }
        ssize_t n = read(fd, chunk, need - have);
        if (n <= 0) { perror("read"); rc = 1; break; }
        memcpy(buf + have, chunk, n);
        have += n;
    }
    double dt = now() - t0;
    r[ORX_CTRL] = 0;
    printf("%llu %llu %llu %llu %.6f\n", (unsigned long long)packets, (unsigned long long)bytes,
           (unsigned long long)gaps, (unsigned long long)discont, dt);
    return rc;
}
