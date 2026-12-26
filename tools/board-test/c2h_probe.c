// SPDX-License-Identifier: MIT
/* C2H read experiments on the t15 image (stream start loss, /2 throughput). Board needed.
 *   c2h_probe <mode> <decim_log2> <seconds> [arg]
 *   mode  read64      : blocking 64 KiB reads (the lossless reference)
 *         bigpre KiB  : ONE read of KiB (default 1024) issued BEFORE ORX.CTRL.ENABLE (a helper writes ENABLE 100 ms later),
 *                       then reads of the same size
 *         aio DEPTH   : DEPTH (default 16) 64 KiB reads queued with io_submit before ENABLE, resubmitted as they complete
 * Prints per run: bytes, MB/s, packets framed with seq gaps (header scan, 16-byte steps), read size histogram of the first reads,
 * completion order violations (aio), FPGA overflow counter delta (ORX.OVF_TOTAL).
 * Only touches ORX.CTRL / DECIM / SRC; restores CTRL=2 (flush/stop) and DECIM 0 at the end. */
#include <fcntl.h>
#include <linux/aio_abi.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define ORX_CTRL 0x4004
#define ORX_DECIM 0x4034
#define ORX_SRC 0x4030
#define ORX_OVF_TOTAL 0x4040
#define MAGIC 0xC7050002u
static int ufd;
static uint32_t rd(uint32_t a) { uint32_t v = 0; if (pread(ufd, &v, 4, a) != 4) perror("pread"); return v; }
static void wr(uint32_t a, uint32_t v) { if (pwrite(ufd, &v, 4, a) != 4) perror("pwrite"); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void *enabler(void *arg) { usleep(100000); wr(ORX_CTRL, 1); return arg; }

/* Stream state machine over the bytes in arrival order: header (32 B) -> payload (length from the header) -> next header.
 * A header that does not start where the previous packet ended, or bytes that are not a header, mean a hole / misalignment:
 * counted as `resyncs` (bytes skipped at 16-byte steps until a valid header). seq jumps are counted as gaps / lost packets. */
typedef struct { uint64_t pk, gaps, lostpk, resyncs, resync_bytes, stale_first; int have; uint32_t last, first_seq; uint64_t need; uint8_t h[32]; size_t hn; int started; } scan_t;
static int valid_hdr(const uint8_t *b) { const uint32_t *w = (const uint32_t *)b; return w[0] == MAGIC && (w[1] & 0xF) == 0 && !(w[3] & 15) && w[3] > 0 && w[3] <= 65504; }
static void scan(scan_t *s, const uint8_t *b, size_t n, int first_read)
{
    if (first_read && n >= 32 && (n < 32 + ((const uint32_t *)b)[3]) && ((const uint32_t *)b)[0] == MAGIC) { s->stale_first++; return; }
    size_t i = 0;
    while (i < n) {
        if (s->need) { size_t t = n - i < s->need ? n - i : (size_t)s->need; s->need -= t; i += t; continue; }
        size_t t = 32 - s->hn < n - i ? 32 - s->hn : n - i;
        memcpy(s->h + s->hn, b + i, t); s->hn += t; i += t;
        if (s->hn < 32) break;
        if (valid_hdr(s->h)) {
            const uint32_t *w = (const uint32_t *)s->h;
            if (s->have && w[2] != s->last + 1) { s->gaps++; s->lostpk += w[2] - s->last - 1; }
            if (!s->have) s->first_seq = w[2];
            s->have = 1; s->last = w[2]; s->pk++; s->need = w[3]; s->hn = 0;
        } else { /* not a header: slide by 16 bytes */
            s->resyncs++; s->resync_bytes += 16; memmove(s->h, s->h + 16, 16); s->hn = 16;
        }
    }
}
int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: %s read64|bigpre|aio decim secs [arg]\n", argv[0]); return 2; }
    const char *mode = argv[1];
    const double secs = atof(argv[3]);
    const int arg = argc > 4 ? atoi(argv[4]) : 0;
    ufd = open("/dev/xdma0_user", O_RDWR);
    if (ufd < 0) { perror("user"); return 1; }
    wr(ORX_CTRL, 2); usleep(100000);
    wr(ORX_SRC, 0); wr(ORX_DECIM, (uint32_t)atoi(argv[2]));
    int fd = open("/dev/xdma0_c2h_0", O_RDONLY);
    if (fd < 0) { perror("c2h"); return 1; }
    const uint32_t ovf0 = rd(ORX_OVF_TOTAL);
    scan_t sc; memset(&sc, 0, sizeof sc);
    uint64_t bytes = 0; size_t nrd = 0; size_t first[24]; uint64_t violations = 0;
    size_t cap = (!strcmp(mode, "bigpre") ? (size_t)(arg ? arg : 1024) * 1024 : 65536);
    uint8_t *buf = NULL; if (posix_memalign((void **)&buf, 4096, cap + 4096)) return 1;
    double t0 = now();
    if (!strcmp(mode, "aio")) {
        const int depth = arg ? arg : 16;
        aio_context_t ctx = 0;
        if (syscall(SYS_io_setup, (unsigned)depth, &ctx)) { perror("io_setup"); return 1; }
        struct iocb *cb = calloc((size_t)depth, sizeof *cb); uint8_t **bf = calloc((size_t)depth, sizeof *bf);
        uint64_t nsub = 0, nexp = 0;
        for (int i = 0; i < depth; i++) if (posix_memalign((void **)&bf[i], 4096, 65536)) return 1;
        for (int i = 0; i < depth; i++) {
            cb[i].aio_fildes = (uint32_t)fd; cb[i].aio_lio_opcode = IOCB_CMD_PREAD; cb[i].aio_buf = (uintptr_t)bf[i];
            cb[i].aio_nbytes = 65536; cb[i].aio_data = nsub++; struct iocb *p = &cb[i];
            if (syscall(SYS_io_submit, ctx, 1, &p) != 1) { perror("io_submit"); return 1; }
        }
        pthread_t th; pthread_create(&th, NULL, enabler, NULL);
        struct io_event ev[32];
        while (now() - t0 < secs + 0.1) {
            struct timespec to = {0, 200000000};
            long n = syscall(SYS_io_getevents, ctx, 1, 32, ev, &to);
            for (long k = 0; k < n; k++) {
                long res = (long)ev[k].res; int idx = (int)(((struct iocb *)(uintptr_t)ev[k].obj) - cb);
                if (ev[k].data != nexp) violations++;
                nexp = ev[k].data + 1;
                if (res > 0) {
                    if (nrd < 24) { first[nrd] = (size_t)res; }
                    nrd++; bytes += (uint64_t)res;
                    scan(&sc, bf[idx], (size_t)res, nrd == 1);
                }
                if (now() - t0 < secs) { cb[idx].aio_data = nsub++; struct iocb *p = &cb[idx]; syscall(SYS_io_submit, ctx, 1, &p); }
            }
        }
        pthread_join(th, NULL);
        syscall(SYS_io_destroy, ctx);
    } else {
        pthread_t th; int started = 0;
        if (!strcmp(mode, "bigpre")) { pthread_create(&th, NULL, enabler, NULL); started = 1; } else wr(ORX_CTRL, 1);
        while (now() - t0 < secs) {
            ssize_t n = read(fd, buf, cap);
            if (n <= 0) { if (n < 0) perror("read"); break; }
            if (nrd < 24) { first[nrd] = (size_t)n; }
            nrd++; bytes += (uint64_t)n;
            scan(&sc, buf, (size_t)n, nrd == 1);
        }
        if (started) pthread_join(th, NULL);
    }
    double dt = now() - t0;
    wr(ORX_CTRL, 2); wr(ORX_DECIM, 0);
    printf("%s arg=%d decim=%s: %.1f MB/s, bytes %llu, reads %zu, packets %llu, seq gaps %llu (lost packets %llu), resyncs %llu (%llu bytes skipped), stale first reads %llu, first seq %u, order violations %llu, FPGA overflows %u\n",
           mode, arg, argv[2], (double)bytes / dt / 1e6, (unsigned long long)bytes, nrd, (unsigned long long)sc.pk, (unsigned long long)sc.gaps,
           (unsigned long long)sc.lostpk, (unsigned long long)sc.resyncs, (unsigned long long)sc.resync_bytes, (unsigned long long)sc.stale_first, sc.first_seq, (unsigned long long)violations, rd(ORX_OVF_TOTAL) - ovf0);
    printf("  first reads:");
    for (size_t i = 0; i < nrd && i < 24; i++) printf(" %zu", first[i]);
    printf("\n");
    close(fd); close(ufd);
    return 0;
}
