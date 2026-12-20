/* scheduler.c - deterministic scheduling engine.
 *
 * Deterministic mode is a single-vCPU discrete simulation on a logical clock,
 * so results are repeatable and match the hand-worked slide examples (V1-V6).
 * The same policies drive the real (threaded) mode in minisched.c.
 */
#define _POSIX_C_SOURCE 200809L
#include "scheduler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- parsing */

int parse_policy(const char *name)
{
    if (!strcmp(name, "fcfs"))     return POL_FCFS;
    if (!strcmp(name, "sjf"))      return POL_SJF;
    if (!strcmp(name, "srtf"))     return POL_SRTF;
    if (!strcmp(name, "priority")) return POL_PRIORITY;
    if (!strcmp(name, "rr"))       return POL_RR;
    return -1;
}

const char *policy_name(policy_t p)
{
    switch (p) {
        case POL_FCFS:     return "FCFS";
        case POL_SJF:      return "SJF (non-preemptive)";
        case POL_SRTF:     return "SRTF (preemptive)";
        case POL_PRIORITY: return "Priority (preemptive, aging)";
        case POL_RR:       return "Round Robin";
    }
    return "?";
}

int load_workload(const char *path, pcb_t jobs[], int max)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror("open workload"); return -1; }

    char line[256];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\n' || *s == '\0') continue;   /* comment/blank */

        char label[MAX_LABEL];
        long arrival, burst, prio = 0;
        int got = sscanf(s, "%31s %ld %ld %ld", label, &arrival, &burst, &prio);
        if (got < 3) {
            fprintf(stderr, "warning: skipping malformed line: %s", line);
            continue;
        }
        if (n >= max) { fprintf(stderr, "too many jobs (max %d)\n", max); break; }

        pcb_t *j = &jobs[n];
        memset(j, 0, sizeof *j);
        snprintf(j->label, MAX_LABEL, "%s", label);
        j->index        = n;
        j->arrival      = arrival;
        j->burst        = burst;
        j->remaining    = burst;
        j->priority     = (int)prio;
        j->eff_priority = (int)prio;
        j->state        = ST_NEW;
        j->first_run    = -1;
        j->completion   = -1;
        j->last_ready   = arrival;
        j->pid          = 0;
        n++;
    }
    fclose(f);
    return n;
}

/* ------------------------------------------------------------ Gantt helper */

/* Append one tick of `label` to the Gantt list, merging with the last segment
 * if it is the same label and contiguous. */
static void gantt_add(gantt_seg_t segs[], int *nseg, int cap,
                      const char *label, long t_start, long t_end)
{
    if (*nseg > 0) {
        gantt_seg_t *last = &segs[*nseg - 1];
        if (last->end == t_start && !strcmp(last->label, label)) {
            last->end = t_end;
            return;
        }
    }
    if (*nseg >= cap) return;
    snprintf(segs[*nseg].label, MAX_LABEL, "%s", label);
    segs[*nseg].start = t_start;
    segs[*nseg].end   = t_end;
    (*nseg)++;
}

/* ----------------------------------------------- eligibility / selection */

/* pick the best ready index for the non-RR policies at time t, preferring the
 * currently running job on ties to avoid gratuitous context switches.
 * Returns -1 if none are ready. */
static int select_job(pcb_t jobs[], int n, policy_t pol, long t,
                      int current, long aging_step)
{
    int best = -1;
    for (int i = 0; i < n; i++) {
        pcb_t *j = &jobs[i];
        if (j->arrival > t || j->remaining <= 0) continue;

        /* aging: improve effective priority by one step per aging_step ticks
         * spent waiting in the ready queue (Priority policy only). */
        if (pol == POL_PRIORITY && aging_step > 0 && i != current) {
            long waited = t - j->last_ready;
            j->eff_priority = j->priority - (int)(waited / aging_step);
        }

        if (best < 0) { best = i; continue; }
        pcb_t *b = &jobs[best];

        long cmp = 0;
        switch (pol) {
            case POL_FCFS:     cmp = (j->arrival != b->arrival)
                                      ? j->arrival - b->arrival : 0; break;
            case POL_SJF:      cmp = j->burst - b->burst; break;
            case POL_SRTF:     cmp = j->remaining - b->remaining; break;
            case POL_PRIORITY: cmp = j->eff_priority - b->eff_priority; break;
            default: break;
        }
        if (cmp < 0) best = i;
        else if (cmp == 0) {
            /* tie-break: arrival, then file order (README rule) */
            if (j->arrival < b->arrival ||
                (j->arrival == b->arrival && j->index < b->index))
                best = i;
        }
    }

    /* prefer to keep the current job if it ties with the chosen one (fewer
     * context switches, and matches "equal burst -> FCFS/keep running"). */
    if (best >= 0 && current >= 0 && current != best &&
        jobs[current].arrival <= t && jobs[current].remaining > 0) {
        pcb_t *c = &jobs[current], *b = &jobs[best];
        long cmp = 0;
        switch (pol) {
            case POL_SJF:      cmp = c->burst - b->burst; break;
            case POL_SRTF:     cmp = c->remaining - b->remaining; break;
            case POL_PRIORITY: cmp = c->eff_priority - b->eff_priority; break;
            default:           cmp = 1; break;   /* FCFS never preempts */
        }
        if (cmp == 0) best = current;
    }
    return best;
}

/* ------------------------------------------------------- the simulation */

static long next_arrival_after(const pcb_t jobs[], int n, long t)
{
    long best = -1;
    for (int i = 0; i < n; i++)
        if (jobs[i].remaining > 0 && jobs[i].arrival > t)
            if (best < 0 || jobs[i].arrival < best) best = jobs[i].arrival;
    return best;
}

/* Round Robin uses an explicit FIFO queue so the tie-break rules apply:
 *  - a job arriving at the same tick a quantum expires is enqueued BEFORE the
 *    preempted job;
 *  - equal arrivals keep workload-file order. */
static int simulate_rr(pcb_t jobs[], int n, const config_t *cfg,
                       gantt_seg_t segs[], int segcap, int *nseg,
                       long *ctx)
{
    int queue[MAX_JOBS * 64];
    int head = 0, tail = 0;
    char enq[MAX_JOBS];
    memset(enq, 0, sizeof enq);
    *nseg = 0; *ctx = 0;

    long t = 0;
    int done = 0, current = -1;

    /* helper to enqueue all jobs that have arrived by time `upto` (in file
     * order) and not yet been queued. */
    #define ENQUEUE_ARRIVED(upto)                                     \
        for (int _i = 0; _i < n; _i++)                                \
            if (!enq[_i] && jobs[_i].arrival <= (upto)) {             \
                queue[tail++] = _i; enq[_i] = 1;                      \
                jobs[_i].state = ST_READY;                            \
            }

    ENQUEUE_ARRIVED(0);

    while (done < n) {
        if (head == tail) {                 /* queue empty -> idle to next arr */
            long na = next_arrival_after(jobs, n, t);
            if (na < 0) break;
            gantt_add(segs, nseg, segcap, "idle", t, na);
            t = na;
            ENQUEUE_ARRIVED(t);
            continue;
        }
        int idx = queue[head++];
        pcb_t *j = &jobs[idx];

        if (current >= 0 && current != idx) {
            (*ctx)++;
            if (cfg->cs_cost > 0) {
                gantt_add(segs, nseg, segcap, "CS", t, t + cfg->cs_cost);
                t += cfg->cs_cost;
                ENQUEUE_ARRIVED(t);
            }
        }
        if (j->first_run < 0) j->first_run = t;
        j->state = ST_RUNNING;

        long run = j->remaining < cfg->quantum ? j->remaining : cfg->quantum;
        long t_end = t + run;

        /* Enqueue jobs that arrive strictly BEFORE the quantum ends, in order. */
        for (long tt = t + 1; tt < t_end; tt++) {
            for (int i = 0; i < n; i++)
                if (!enq[i] && jobs[i].arrival == tt) {
                    queue[tail++] = i; enq[i] = 1; jobs[i].state = ST_READY;
                }
        }
        gantt_add(segs, nseg, segcap, j->label, t, t_end);
        t = t_end;
        j->remaining -= run;
        current = idx;

        /* At the instant the quantum ends: new arrivals are queued BEFORE the
         * preempted job (assignment tie-break rule). */
        ENQUEUE_ARRIVED(t);

        if (j->remaining <= 0) {
            j->completion = t;
            j->state = ST_TERMINATED;
            done++;
            current = -1;
        } else {
            queue[tail++] = idx;            /* requeue preempted job last */
            j->state = ST_READY;
            j->last_ready = t;
        }
    }
    #undef ENQUEUE_ARRIVED
    return done;
}

int simulate(pcb_t jobs[], int n, const config_t *cfg,
             gantt_seg_t segs[], int segcap, long *out_ctx)
{
    int nseg = 0;
    long ctx = 0;

    if (cfg->policy == POL_RR) {
        simulate_rr(jobs, n, cfg, segs, segcap, &nseg, &ctx);
        *out_ctx = ctx;
        return nseg;
    }

    long t = 0;
    int done = 0, current = -1;

    while (done < n) {
        int idx = select_job(jobs, n, cfg->policy, t, current, cfg->aging_step);
        if (idx < 0) {                      /* CPU idle until next arrival */
            long na = next_arrival_after(jobs, n, t);
            if (na < 0) break;
            gantt_add(segs, &nseg, segcap, "idle", t, na);
            t = na;
            continue;
        }
        pcb_t *j = &jobs[idx];

        if (current >= 0 && current != idx) {
            ctx++;
            if (cfg->cs_cost > 0) {
                gantt_add(segs, &nseg, segcap, "CS", t, t + cfg->cs_cost);
                t += cfg->cs_cost;
            }
        }
        if (j->first_run < 0) j->first_run = t;
        j->state = ST_RUNNING;
        current = idx;

        int preemptive = (cfg->policy == POL_SRTF || cfg->policy == POL_PRIORITY);
        if (!preemptive) {
            /* run to completion (FCFS, SJF) */
            long t_end = t + j->remaining;
            gantt_add(segs, &nseg, segcap, j->label, t, t_end);
            t = t_end;
            j->remaining = 0;
        } else {
            /* run until the next arrival (a possible preemption point) or end */
            long na = next_arrival_after(jobs, n, t);
            long t_limit = (na < 0) ? t + j->remaining : na;
            long run = j->remaining;
            if (t + run > t_limit) run = t_limit - t;
            if (run <= 0) run = 1;                 /* safety */
            long t_end = t + run;
            gantt_add(segs, &nseg, segcap, j->label, t, t_end);
            t = t_end;
            j->remaining -= run;
        }

        if (j->remaining <= 0) {
            j->completion = t;
            j->state = ST_TERMINATED;
            done++;
            current = -1;
        }
    }
    *out_ctx = ctx;
    return nseg;
}

/* --------------------------------------------------------------- reporting */

void print_report(const pcb_t jobs[], int n, const config_t *cfg,
                  const gantt_seg_t segs[], int nseg, long ctx)
{
    printf("\n=== MiniSched: %s%s ===\n", policy_name(cfg->policy),
           cfg->deterministic ? "  [deterministic]" : "");
    if (cfg->policy == POL_RR)
        printf("quantum = %ld tick(s)   ", cfg->quantum);
    printf("context-switch cost = %ld tick(s)\n\n", cfg->cs_cost);

    printf("%-6s %7s %6s %5s %10s %10s %9s %9s\n",
           "Job", "Arr", "Burst", "Prio", "Complete", "Turnaround",
           "Waiting", "Response");
    printf("--------------------------------------------------------------------------\n");

    double sum_tat = 0, sum_wait = 0, sum_resp = 0;
    long sum_burst = 0, makespan = 0, first_arr = jobs[0].arrival;

    for (int i = 0; i < n; i++) {
        const pcb_t *j = &jobs[i];
        long tat  = j->completion - j->arrival;
        long wait = tat - j->burst;
        long resp = j->first_run - j->arrival;
        sum_tat += tat; sum_wait += wait; sum_resp += resp;
        sum_burst += j->burst;
        if (j->completion > makespan) makespan = j->completion;
        if (j->arrival < first_arr) first_arr = j->arrival;

        printf("%-6s %7ld %6ld %5d %10ld %10ld %9ld %9ld\n",
               j->label, j->arrival, j->burst, j->priority,
               j->completion, tat, wait, resp);
    }
    printf("--------------------------------------------------------------------------\n");
    printf("Average           turnaround=%.2f  waiting=%.2f  response=%.2f\n",
           sum_tat / n, sum_wait / n, sum_resp / n);

    (void)first_arr;
    int ncpu = cfg->deterministic ? 1 : (cfg->cpus < 1 ? 1 : cfg->cpus);
    double util = makespan > 0 ? (double)sum_burst / (double)(makespan * ncpu) * 100.0 : 0.0;
    printf("CPU utilization=%.1f%% (%d vCPU)  throughput=%.3f jobs/100ticks  context-switches=%ld\n",
           util, ncpu, makespan > 0 ? (double)n / makespan * 100.0 : 0.0, ctx);

    /* Gantt chart (deterministic mode records segments; real mode does not) */
    if (nseg > 0) {
        printf("\nGantt chart:\n");
        for (int i = 0; i < nseg; i++)
            printf("|%s %ld-%ld", segs[i].label, segs[i].start, segs[i].end);
        printf("|\n");
    }
}
