/* jobproc.c - one child process per job (A1).
 *
 * Launched by minisched via fork()+exec(). It does fake CPU work ONLY when
 * told to, over two inherited pipes:
 *      argv: <control_read_fd> <reply_write_fd> <total_burst_ticks> <tick_ms>
 * Protocol:
 *      server -> "RUN <ticks>\n"   on the control pipe
 *      child  -> "USED <n> REMAINING <m>\n"  or  "DONE\n"  on the reply pipe
 * If minisched dies, the control pipe hits EOF and the child exits, so no
 * orphan jobproc processes are left behind (A5).
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

/* read one '\n'-terminated line from fd; returns bytes, 0 on EOF, -1 error */
static ssize_t read_line(int fd, char *buf, size_t cap)
{
    size_t i = 0;
    while (i + 1 < cap) {
        char ch;
        ssize_t r = read(fd, &ch, 1);
        if (r == 0) return (ssize_t)i;          /* EOF */
        if (r < 0) return -1;
        buf[i++] = ch;
        if (ch == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

static void do_ticks(long ticks, int tick_ms)
{
    /* fake CPU work: a short spin plus a real sleep per tick so that
     * real-time mode spends wall-clock time, deterministic callers pass
     * tick_ms=0 (no sleep). */
    for (long k = 0; k < ticks; k++) {
        volatile unsigned long x = 0;
        for (int s = 0; s < 20000; s++) x += s;     /* tiny burn */
        if (tick_ms > 0) {
            struct timespec ts = { tick_ms / 1000,
                                   (long)(tick_ms % 1000) * 1000000L };
            nanosleep(&ts, NULL);
        }
    }
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "jobproc: usage: %s ctrl_fd reply_fd burst tick_ms\n",
                argv[0]);
        return 2;
    }
    int  ctrl    = atoi(argv[1]);
    int  reply   = atoi(argv[2]);
    long remaining = atol(argv[3]);
    int  tick_ms = atoi(argv[4]);

    char line[128], out[128];
    for (;;) {
        ssize_t r = read_line(ctrl, line, sizeof line);
        if (r <= 0) break;                          /* EOF -> server gone */

        long ticks = 0;
        if (sscanf(line, "RUN %ld", &ticks) != 1) continue;
        if (ticks > remaining) ticks = remaining;

        do_ticks(ticks, tick_ms);
        remaining -= ticks;

        int len;
        if (remaining <= 0) len = snprintf(out, sizeof out, "DONE\n");
        else len = snprintf(out, sizeof out, "USED %ld REMAINING %ld\n",
                            ticks, remaining);
        if (write(reply, out, (size_t)len) < 0) break;   /* SIGPIPE/EOF handled */
        if (remaining <= 0) break;
    }
    return 0;
}
