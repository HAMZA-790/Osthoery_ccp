/* submit.c - small client that sends one job to minisched through the named
 * pipe /tmp/ms_cmd (A4).  Usage: ./submit <name> <burst> [priority]
 */
#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <name> <burst> [priority]\n", argv[0]);
        return 2;
    }
    const char *name = argv[1];
    long burst = atol(argv[2]);
    int  prio  = (argc > 3) ? atoi(argv[3]) : 0;

    int fd = open(FIFO_PATH, O_WRONLY);
    if (fd < 0) { perror("submit: open FIFO (is minisched running?)"); return 1; }

    char line[128];
    int len = snprintf(line, sizeof line, "%s %ld %d\n", name, burst, prio);
    if (write(fd, line, (size_t)len) < 0) { perror("submit: write"); close(fd); return 1; }

    close(fd);
    printf("submitted: %s burst=%ld priority=%d\n", name, burst, prio);
    return 0;
}
