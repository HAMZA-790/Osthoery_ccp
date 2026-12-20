/* common.h - shared types and constants for MiniSched
 * CCP Assignment: MiniSched job scheduler.
 */
#ifndef MINISCHED_COMMON_H
#define MINISCHED_COMMON_H

#include <sys/types.h>
#include <time.h>

/* portable short sleep (usleep was removed from POSIX.1-2008) */
static inline void us_sleep(long usec)
{
    struct timespec ts = { usec / 1000000L, (usec % 1000000L) * 1000L };
    nanosleep(&ts, NULL);
}

#define MAX_JOBS      1024
#define MAX_LABEL     32
#define TICK_MS       10          /* one tick = 10 ms (configurable via --tick) */
#define SHM_NAME      "/minisched_pcb"
#define FIFO_PATH     "/tmp/ms_cmd"

/* ---- Process / scheduler states (Chapter 3: process states) ---- */
typedef enum {
    ST_NEW = 0,
    ST_READY,
    ST_RUNNING,
    ST_TERMINATED
} job_state_t;

static const char *const STATE_NAME[] = {"NEW", "READY", "RUNNING", "TERMINATED"};

/* ---- Scheduling policies (Chapter 5) ---- */
typedef enum {
    POL_FCFS = 0,
    POL_SJF,
    POL_SRTF,
    POL_PRIORITY,
    POL_RR
} policy_t;

/* One job / PCB record. Plain struct, NO pointers: it is copied into POSIX
 * shared memory and read by another process (the monitor), where pointers
 * from this address space would be meaningless. */
typedef struct {
    char   label[MAX_LABEL];
    pid_t  pid;              /* child pid in real mode, 0 in deterministic mode */
    int    index;           /* order in the workload file (FCFS tie-break)     */
    job_state_t state;

    int    priority;        /* smaller number = higher priority */
    int    eff_priority;    /* effective priority after aging                  */
    long   arrival;         /* in ticks                                        */
    long   burst;           /* total CPU ticks required                        */
    long   remaining;       /* ticks still to run                              */

    long   first_run;       /* tick of first dispatch, -1 until it runs        */
    long   completion;      /* tick of completion, -1 until done               */
    long   last_ready;      /* tick it last (re)entered the ready queue (aging)*/
    int    exit_status;     /* child exit status (real mode)                   */
} pcb_t;

/* Shared-memory layout the monitor also maps. */
typedef struct {
    int   n_jobs;
    long  clock;            /* current logical/real tick                       */
    int   policy;
    long  finished;         /* finished-job counter (Part D race-condition lab)*/
    pcb_t jobs[MAX_JOBS];
} shared_table_t;

/* A single Gantt-chart segment. */
typedef struct {
    char label[MAX_LABEL];  /* job label, "CS" for context switch, "idle"      */
    long start;
    long end;
} gantt_seg_t;

/* Aggregate run configuration. */
typedef struct {
    policy_t policy;
    int   deterministic;    /* --det                                           */
    int   cpus;             /* --cpus N (real mode)                            */
    long  quantum;          /* --quantum (Round Robin)                         */
    long  cs_cost;          /* context-switch cost in ticks (default 0)        */
    long  aging_step;       /* ticks of waiting per +1 priority (0 = off)      */
    int   unsafe;           /* --unsafe (Part D race demo)                     */
    int   tick_ms;
    char  workload[256];
} config_t;

#endif /* MINISCHED_COMMON_H */
