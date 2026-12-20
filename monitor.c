/* monitor.c - separate process that maps the shared PCB table and prints it
 * (A3). It only reads, so it is a reader in the readers-writers problem (D3).
 */
#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>

int main(int argc, char **argv)
{
    int repeat = (argc > 1 && atoi(argv[1]) > 0) ? atoi(argv[1]) : 1;

    int fd = shm_open(SHM_NAME, O_RDONLY, 0666);
    if (fd < 0) { perror("monitor: shm_open (is minisched running?)"); return 1; }

    shared_table_t *t = mmap(NULL, sizeof *t, PROT_READ, MAP_SHARED, fd, 0);
    if (t == MAP_FAILED) { perror("monitor: mmap"); close(fd); return 1; }

    for (int pass = 0; pass < repeat; pass++) {
        printf("\n==== MiniSched shared PCB table (clock=%ld, policy=%d, finished=%ld) ====\n",
               t->clock, t->policy, t->finished);
        printf("%-6s %8s %-11s %5s %7s %7s %10s %10s\n",
               "Job", "PID", "State", "Prio", "Arr", "Burst", "Remaining", "Complete");
        for (int i = 0; i < t->n_jobs; i++) {
            const pcb_t *j = &t->jobs[i];
            printf("%-6s %8d %-11s %5d %7ld %7ld %10ld %10ld\n",
                   j->label, (int)j->pid, STATE_NAME[j->state], j->priority,
                   j->arrival, j->burst, j->remaining, j->completion);
        }
        fflush(stdout);
        if (pass + 1 < repeat) us_sleep(200000);
    }
    munmap(t, sizeof *t);
    close(fd);
    return 0;
}
