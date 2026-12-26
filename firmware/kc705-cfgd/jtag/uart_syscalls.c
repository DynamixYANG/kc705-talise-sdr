// SPDX-License-Identifier: MIT
/* Newlib console and heap hooks for the JTAG build's standalone runtime. */
#include <errno.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "board.h"

extern char _heap[], _heap_end[];

ssize_t write(int fd, const void *buf, size_t count)
{
    const uint8_t *bytes = buf;
    if (fd != 1 && fd != 2) {
        errno = EBADF;
        return -1;
    }
    for (size_t i = 0; i < count; ++i) {
        while (reg_rd(UART_BASE + UART_STAT) & (1u << 3)) {
            /* AXI UART Lite TX FIFO full */
        }
        reg_wr(UART_BASE + UART_TX_FIFO, bytes[i]);
    }
    return (ssize_t)count;
}

int isatty(int fd) { return fd >= 0 && fd <= 2; }

ssize_t read(int fd, void *buf, size_t count)
{
    if (fd != 0) {
        errno = EBADF;
        return -1;
    }
    if (!count) return 0;
    int ch;
    do {
        ch = uart_getc_nb();
    } while (ch < 0);
    *(uint8_t *)buf = (uint8_t)ch;
    return 1;
}

off_t lseek(int fd, off_t offset, int whence)
{
    (void)offset;
    (void)whence;
    errno = isatty(fd) ? ESPIPE : EBADF;
    return -1;
}

int close(int fd)
{
    if (isatty(fd)) return 0;
    errno = EBADF;
    return -1;
}

int getpid(void) { return 1; }

int kill(int pid, int signal)
{
    (void)pid;
    (void)signal;
    errno = ENOSYS;
    return -1;
}

int fstat(int fd, struct stat *info)
{
    if (!isatty(fd)) {
        errno = EBADF;
        return -1;
    }
    info->st_mode = S_IFCHR;
    return 0;
}

void *sbrk(ptrdiff_t incr)
{
    static char *next = _heap;
    const ptrdiff_t used = (ptrdiff_t)((uintptr_t)next - (uintptr_t)_heap);
    const ptrdiff_t remaining = (ptrdiff_t)((uintptr_t)_heap_end - (uintptr_t)next);
    if (incr < -used || incr > remaining) {
        errno = ENOMEM;
        return (void *)-1;
    }
    char *old = next;
    next = (char *)((uintptr_t)next + (uintptr_t)incr);
    return old;
}
