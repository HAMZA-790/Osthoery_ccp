/* scheduler.h - deterministic scheduling engine, metrics and Gantt chart. */
#ifndef MINISCHED_SCHEDULER_H
#define MINISCHED_SCHEDULER_H

#include "common.h"

/* Parse a workload file ("label arrival burst priority" per line, # = comment).
 * Fills jobs[] and returns the count, or -1 on error. */
int  load_workload(const char *path, pcb_t jobs[], int max);

/* Parse a policy name ("fcfs","sjf","srtf","priority","rr"). -1 if unknown. */
int  parse_policy(const char *name);
const char *policy_name(policy_t p);

/* Run the deterministic (one vCPU, logical clock) simulation in place.
 * Fills first_run / completion / remaining for every job and the Gantt chart.
 * Returns the number of Gantt segments written (<= segcap). */
int  simulate(pcb_t jobs[], int n, const config_t *cfg,
              gantt_seg_t segs[], int segcap, long *out_context_switches);

/* Pretty-print the per-job metrics table, averages and the Gantt chart. */
void print_report(const pcb_t jobs[], int n, const config_t *cfg,
                  const gantt_seg_t segs[], int nseg, long context_switches);

#endif
