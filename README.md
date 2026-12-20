# MiniSched — a small job scheduler (CCP)

A "mini operating system": jobs arrive, each job runs as a **real child process**
(`jobproc`), and several **vCPU worker threads** pick jobs from a ready queue and
run them under a switchable **scheduling policy**. A **monitor** process reads a
shared PCB table, and a **submit** client sends jobs at run time through a FIFO.

Course: Operating Systems — Complex Computing Problem.
Language: C (C11), Linux, POSIX, pthreads. No third-party scheduling/threading libraries.

**Group:** Awais (077), Abubakar (067), Hamza (068), Hassan (066), Arham (079), Ghazanfar (056).

## Build

```
make            # builds minisched, jobproc, monitor, submit (-Wall -Wextra, no warnings)
make test       # runs the mandatory validation tests V1..V6 + edge cases
make clean
```

## Run

```
# Deterministic mode (one vCPU, logical clock) — repeatable, matches hand calculations
./minisched --det --policy srtf workloads/v3.wl
./minisched --det --policy rr --quantum 4 workloads/v5.wl

# Real mode (real processes + threads)
./minisched --policy rr --quantum 4 --cpus 2 workloads/mixed.wl
./monitor                      # in another terminal: print the shared PCB table
./submit LATE 6 0              # inject a job at run time through the FIFO

# Context-switch cost appears in the Gantt chart and utilization
./minisched --det --policy srtf --cs 1 workloads/v3.wl

# Priority aging (smaller number = higher priority; aging step in ticks)
./minisched --det --policy priority --aging 1 workloads/starvation.wl
```

### Options
| Flag | Meaning | Default |
|------|---------|---------|
| `--det` | deterministic mode (one vCPU, logical clock) | off |
| `--policy P` | `fcfs`, `sjf`, `srtf`, `priority`, `rr` | fcfs |
| `--cpus N` | number of vCPU worker threads (real mode) | 2 |
| `--quantum Q` | Round-Robin time quantum (ticks) | 4 |
| `--cs C` | context-switch cost (ticks) | 0 |
| `--aging A` | Priority aging: +1 priority per A ticks waited (0 = off) | 0 |
| `--tick MS` | one tick in ms (real mode sleeps) | 10 |

### Synchronization / Amdahl demos (Part B4, Part D)
```
./minisched --demo race --unsafe   # D1: lost updates without a lock, then mutex vs atomics
./minisched --demo buffer          # D2: bounded buffer (counting semaphores + mutex)
./minisched --demo rw              # D3: readers-writers (rwlock)
./minisched --demo phil            # D4: dining philosophers (fixed); add --unsafe for the deadlock
./minisched --demo amdahl          # B4: parallel reduction speedup vs Amdahl's Law
```

## Workload file format
One job per line: `label arrival burst priority`  (lines starting with `#` are comments).
Provided: `cpu_heavy.wl`, `short_jobs.wl`, `mixed.wl`, `starvation.wl`, and `v1.wl`..`v6.wl`.

## How a job runs
`minisched` connects to each `jobproc` with two ordinary pipes (control + reply).
A vCPU writes `RUN <ticks>`; `jobproc` does that many ticks of fake CPU work and
replies `USED <n> REMAINING <m>` or `DONE`. If `minisched` dies, each `jobproc`
sees EOF on its control pipe and exits, so no orphans remain.

## Tie-break rules (Part C4)
- Equal burst / equal key → **FCFS** (workload-file order); a running job is kept on a tie (fewer context switches).
- Round Robin: a job that **arrives** at the same tick a quantum expires is queued **before** the preempted job.
- Priority: smaller number = higher priority; aging lowers the effective number by 1 per `--aging` ticks waited.

## Mandatory validation
`make test` reproduces V1–V6 from the slides exactly (see `tests/validate.sh`).
`tests/zombie_orphan.sh` shows no zombies after a run and no running orphans after `kill -9`.

## Files
```
src/common.h       shared types (PCB, shared-memory layout, config)
src/scheduler.*    deterministic engine: policies, metrics, Gantt
src/minisched.c    main: arg parsing, real mode (fork+pipes+shm+threads+FIFO)
src/jobproc.c      one child process per job
src/monitor.c      reads and prints the shared PCB table
src/submit.c       FIFO client
src/sync_demos.c   Part B4 (Amdahl) and Part D (race, buffer, rw, philosophers)
tests/             validate.sh, zombie_orphan.sh
workloads/         workload files
```
