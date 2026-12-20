/* minisched.c - main process.
 *
 * Deterministic mode (--det): pure one-vCPU logical-clock simulation that
 * reproduces the hand-worked slide results (V1-V6).
 *
 * Real mode (--cpus N): forks one jobproc child per job (A1), talks to each
 * over a control + reply pipe (A2), keeps a shared PCB table in POSIX shared
 * memory (A3) that the monitor reads, accepts new jobs over a FIFO (A4), and
 * runs N vCPU worker threads (B1) with thread-local counters (B2) and a clean
 * shutdown (B3).  The ready queue and counters are protected by one mutex so
 * Part D can reason about every shared object in one place.
 */
#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include "scheduler.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/time.h>

/* forward decls for the Part B / Part D entry points (sync_demos.c, amdahl.c) */
int run_demo(const char *name, const config_t *cfg);

/* ------------------------------------------------------------- real mode */

typedef struct { int ctrl_w; int reply_r; } job_pipe_t;

static shared_table_t *g_tab;              /* mapped shared memory            */
static job_pipe_t      g_pipe[MAX_JOBS];   /* server-side pipe ends per job   */
static config_t        g_cfg;

static int   g_ready[MAX_JOBS * 4];
static int   g_rhead, g_rtail;
static char  g_admitted[MAX_JOBS];
static int   g_finished_cnt;
static _Atomic int g_stop;
static struct timeval g_t0;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_cv   = PTHREAD_COND_INITIALIZER;

/* per-vCPU thread-local counters (B2) */
typedef struct { long busy_ticks; long ctx_switches; long jobs_run; } vcpu_stats_t;
static __thread vcpu_stats_t tls_stats;
static vcpu_stats_t g_vcpu[8];             /* copied out at join              */

static long now_ticks(void)
{
    struct timeval tv; gettimeofday(&tv, NULL);
    long ms = (tv.tv_sec - g_t0.tv_sec) * 1000 + (tv.tv_usec - g_t0.tv_usec) / 1000;
    return ms / (g_cfg.tick_ms > 0 ? g_cfg.tick_ms : TICK_MS);
}

static void ready_push(int idx) { g_ready[g_rtail++ % (MAX_JOBS * 4)] = idx; }
static int  ready_empty(void)   { return g_rhead == g_rtail; }

/* pick (and remove) the best ready job for the current policy. Caller holds lock. */
static int pick_next(void)
{
    if (ready_empty()) return -1;
    int count = g_rtail - g_rhead, bestpos = 0;
    for (int k = 1; k < count; k++) {
        int a = g_ready[(g_rhead + k) % (MAX_JOBS * 4)];
        int b = g_ready[(g_rhead + bestpos) % (MAX_JOBS * 4)];
        pcb_t *ja = &g_tab->jobs[a], *jb = &g_tab->jobs[b];
        int better = 0;
        switch (g_cfg.policy) {
            case POL_SJF:      better = ja->burst     < jb->burst;     break;
            case POL_SRTF:     better = ja->remaining < jb->remaining; break;
            case POL_PRIORITY: better = ja->priority  < jb->priority;  break;
            default:           better = 0; break;   /* FCFS, RR: FIFO order */
        }
        if (better) bestpos = k;
    }
    int sel = g_ready[(g_rhead + bestpos) % (MAX_JOBS * 4)];
    /* remove bestpos by shifting the ring down to head */
    for (int k = bestpos; k > 0; k--) {
        int cur = (g_rhead + k) % (MAX_JOBS * 4);
        int prv = (g_rhead + k - 1) % (MAX_JOBS * 4);
        g_ready[cur] = g_ready[prv];
    }
    g_rhead++;
    return sel;
}

static ssize_t read_line_fd(int fd, char *buf, size_t cap)
{
    size_t i = 0; char ch;
    while (i + 1 < cap) {
        ssize_t r = read(fd, &ch, 1);
        if (r == 0) return (ssize_t)i;
        if (r < 0)  return -1;
        buf[i++] = ch;
        if (ch == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

/* one vCPU worker thread (B1). */
static void *vcpu_worker(void *arg)
{
    int id = (int)(long)arg;
    tls_stats.busy_ticks = tls_stats.ctx_switches = tls_stats.jobs_run = 0;
    int last = -1;

    for (;;) {
        pthread_mutex_lock(&g_lock);
        while (ready_empty() && !g_stop && g_finished_cnt < g_tab->n_jobs)
            pthread_cond_wait(&g_cv, &g_lock);
        if (g_stop || g_finished_cnt >= g_tab->n_jobs) {
            pthread_mutex_unlock(&g_lock);
            break;
        }
        int idx = pick_next();
        if (idx < 0) { pthread_mutex_unlock(&g_lock); continue; }

        pcb_t *j = &g_tab->jobs[idx];
        j->state = ST_RUNNING;
        if (j->first_run < 0) j->first_run = now_ticks();
        if (last != idx) { tls_stats.ctx_switches++; last = idx; }
        g_tab->clock = now_ticks();

        long q;
        if (g_cfg.policy == POL_RR)            q = g_cfg.quantum;
        else if (g_cfg.policy == POL_FCFS ||
                 g_cfg.policy == POL_SJF)      q = j->remaining;   /* non-preempt */
        else                                   q = 1;             /* SRTF/Priority */
        if (q > j->remaining) q = j->remaining;

        int ctrl = g_pipe[idx].ctrl_w, reply = g_pipe[idx].reply_r;
        pthread_mutex_unlock(&g_lock);   /* never hold the lock across pipe I/O */

        char cmd[64]; int len = snprintf(cmd, sizeof cmd, "RUN %ld\n", q);
        if (write(ctrl, cmd, (size_t)len) < 0) continue;

        char rep[128];
        ssize_t r = read_line_fd(reply, rep, sizeof rep);
        if (r <= 0) continue;

        long used = q, rem = j->remaining - q;
        int done = (strncmp(rep, "DONE", 4) == 0);
        if (!done) sscanf(rep, "USED %ld REMAINING %ld", &used, &rem);

        pthread_mutex_lock(&g_lock);
        tls_stats.busy_ticks += used;
        j->remaining = done ? 0 : rem;
        g_tab->clock = now_ticks();
        if (done || j->remaining <= 0) {
            j->remaining  = 0;
            j->completion = now_ticks();
            j->state      = ST_TERMINATED;
            close(g_pipe[idx].ctrl_w);         /* EOF -> child exits cleanly   */
            int status; waitpid(j->pid, &status, 0);   /* reap (no zombie, A5) */
            j->exit_status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            tls_stats.jobs_run++;
            g_finished_cnt++;
            g_tab->finished++;                  /* protected counter (D1)      */
            pthread_cond_broadcast(&g_cv);
        } else {
            j->state = ST_READY;
            ready_push(idx);                    /* requeue (RR / preemptive)   */
            pthread_cond_broadcast(&g_cv);
        }
        pthread_mutex_unlock(&g_lock);
    }
    g_vcpu[id] = tls_stats;                      /* publish TLS counters        */
    return NULL;
}

/* admission thread: move jobs into the ready queue as their arrival passes. */
static void *admission(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        if (g_stop || g_finished_cnt >= g_tab->n_jobs) { pthread_mutex_unlock(&g_lock); break; }
        long t = now_ticks();
        int all = 1;
        for (int i = 0; i < g_tab->n_jobs; i++) {
            if (!g_admitted[i]) {
                if (g_tab->jobs[i].arrival <= t) {
                    g_admitted[i] = 1;
                    g_tab->jobs[i].state = ST_READY;
                    ready_push(i);
                    pthread_cond_broadcast(&g_cv);
                } else all = 0;
            }
        }
        pthread_mutex_unlock(&g_lock);
        if (all) break;
        us_sleep(2000);
    }
    return NULL;
}

/* create control + reply pipes, fork a jobproc child (A1, A2). */
static int spawn_job(int idx, const char *self_dir)
{
    int ctrl[2], reply[2];
    if (pipe(ctrl) < 0 || pipe(reply) < 0) { perror("pipe"); return -1; }

    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return -1; }

    if (pid == 0) {                       /* ---- child ---- */
        close(ctrl[1]);                   /* child reads control, writes reply */
        close(reply[0]);
        /* close every sibling pipe end this child inherited, otherwise this
         * child would keep a sibling's control-write end open and that sibling
         * would never see EOF when minisched dies (orphan bug). */
        for (int k = 0; k < idx; k++) {
            close(g_pipe[k].ctrl_w);
            close(g_pipe[k].reply_r);
        }
        char a1[16], a2[16], a3[32], a4[16], path[512];
        snprintf(a1, sizeof a1, "%d", ctrl[0]);
        snprintf(a2, sizeof a2, "%d", reply[1]);
        snprintf(a3, sizeof a3, "%ld", g_tab->jobs[idx].burst);
        snprintf(a4, sizeof a4, "%d", g_cfg.deterministic ? 0 : g_cfg.tick_ms);
        snprintf(path, sizeof path, "%s/jobproc", self_dir);
        execl(path, "jobproc", a1, a2, a3, a4, (char *)NULL);
        perror("exec jobproc");           /* only on failure */
        _exit(127);
    }
    /* ---- parent ---- close the ends it does not use (A2) ---- */
    close(ctrl[0]);
    close(reply[1]);
    g_pipe[idx].ctrl_w  = ctrl[1];
    g_pipe[idx].reply_r = reply[0];
    g_tab->jobs[idx].pid   = pid;
    g_tab->jobs[idx].state = ST_NEW;
    return 0;
}

static char g_selfdir[512] = ".";

/* add a job submitted at run time through the FIFO (A4). */
static void add_runtime_job(const char *label, long burst, int prio)
{
    pthread_mutex_lock(&g_lock);
    int idx = g_tab->n_jobs;
    if (idx >= MAX_JOBS) { pthread_mutex_unlock(&g_lock); return; }
    pcb_t *j = &g_tab->jobs[idx];
    memset(j, 0, sizeof *j);
    snprintf(j->label, MAX_LABEL, "%s", label);
    j->index = idx; j->arrival = now_ticks();
    j->burst = burst; j->remaining = burst;
    j->priority = prio; j->eff_priority = prio;
    j->first_run = -1; j->completion = -1; j->state = ST_NEW;
    g_tab->n_jobs++;
    pthread_mutex_unlock(&g_lock);

    if (spawn_job(idx, g_selfdir) < 0) return;    /* fork+exec (outside lock) */

    pthread_mutex_lock(&g_lock);
    g_admitted[idx] = 1;
    g_tab->jobs[idx].state = ST_READY;
    ready_push(idx);
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);
    printf("[submit] added job %s burst=%ld priority=%d at tick %ld\n",
           label, burst, prio, j->arrival);
}

/* reader thread for the named pipe; a self-held write end keeps it from EOF. */
static void *fifo_reader(void *arg)
{
    (void)arg;
    int rfd = open(FIFO_PATH, O_RDONLY | O_NONBLOCK);
    if (rfd < 0) return NULL;
    int wfd = open(FIFO_PATH, O_WRONLY | O_NONBLOCK);   /* keep-alive writer */
    char line[128]; size_t li = 0;
    while (!g_stop) {
        char ch; ssize_t r = read(rfd, &ch, 1);
        if (r == 1) {
            if (ch == '\n') {
                line[li] = '\0'; li = 0;
                char name[MAX_LABEL]; long b; int p = 0;
                if (sscanf(line, "%31s %ld %d", name, &b, &p) >= 2)
                    add_runtime_job(name, b, p);
            } else if (li + 1 < sizeof line) line[li++] = ch;
        } else {
            us_sleep(5000);
        }
    }
    if (wfd >= 0) close(wfd);
    close(rfd);
    return NULL;
}

static volatile sig_atomic_t g_sigint = 0;
static void on_sigint(int s) { (void)s; g_sigint = 1; }

static int run_real(pcb_t jobs[], int n, const char *self_dir)
{
    /* shared memory PCB table (A3) */
    shm_unlink(SHM_NAME);
    int fd = shm_open(SHM_NAME, O_CREAT | O_RDWR, 0666);
    if (fd < 0) { perror("shm_open"); return 1; }
    if (ftruncate(fd, sizeof(shared_table_t)) < 0) { perror("ftruncate"); return 1; }
    g_tab = mmap(NULL, sizeof(shared_table_t), PROT_READ | PROT_WRITE,
                 MAP_SHARED, fd, 0);
    if (g_tab == MAP_FAILED) { perror("mmap"); return 1; }
    memset(g_tab, 0, sizeof *g_tab);
    g_tab->n_jobs = n;
    g_tab->policy = g_cfg.policy;
    for (int i = 0; i < n; i++) g_tab->jobs[i] = jobs[i];

    /* named pipe for submit (A4) */
    unlink(FIFO_PATH);
    if (mkfifo(FIFO_PATH, 0666) < 0 && errno != EEXIST) perror("mkfifo");

    signal(SIGPIPE, SIG_IGN);              /* handle broken pipes gracefully   */
    signal(SIGINT, on_sigint);

    gettimeofday(&g_t0, NULL);

    /* fork all jobproc children BEFORE creating threads (B1): a child of a
     * multithreaded process only keeps the calling thread, so forking first
     * avoids inheriting locks held by other threads. */
    for (int i = 0; i < n; i++)
        if (spawn_job(i, self_dir) < 0) return 1;

    snprintf(g_selfdir, sizeof g_selfdir, "%s", self_dir);
    int ncpu = g_cfg.cpus; if (ncpu < 1) ncpu = 1; if (ncpu > 8) ncpu = 8;
    pthread_t workers[8], adm, fifo;
    pthread_create(&adm, NULL, admission, NULL);
    pthread_create(&fifo, NULL, fifo_reader, NULL);
    for (int i = 0; i < ncpu; i++)
        pthread_create(&workers[i], NULL, vcpu_worker, (void *)(long)i);

    /* main thread watches for Ctrl-C / completion (B3 clean shutdown). */
    while (!g_sigint) {
        pthread_mutex_lock(&g_lock);
        int fin = g_finished_cnt, tot = g_tab->n_jobs;
        pthread_mutex_unlock(&g_lock);
        if (fin >= tot) break;
        us_sleep(5000);
    }
    pthread_mutex_lock(&g_lock);
    g_stop = 1;
    pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_lock);

    pthread_join(adm, NULL);
    pthread_join(fifo, NULL);
    for (int i = 0; i < ncpu; i++) pthread_join(workers[i], NULL);

    /* copy final PCB state back for the report */
    for (int i = 0; i < n; i++) jobs[i] = g_tab->jobs[i];

    /* per-vCPU table (B2) */
    printf("\nPer-vCPU counters (thread-local):\n");
    printf("%-6s %12s %14s %10s\n", "vCPU", "busy_ticks", "ctx_switches", "jobs_run");
    long tb = 0, tc = 0, tj = 0;
    for (int i = 0; i < ncpu; i++) {
        printf("%-6d %12ld %14ld %10ld\n", i, g_vcpu[i].busy_ticks,
               g_vcpu[i].ctx_switches, g_vcpu[i].jobs_run);
        tb += g_vcpu[i].busy_ticks; tc += g_vcpu[i].ctx_switches; tj += g_vcpu[i].jobs_run;
    }
    printf("%-6s %12ld %14ld %10ld\n", "total", tb, tc, tj);

    /* clean shutdown: close descriptors, unlink FIFO and shm (B3) */
    for (int i = 0; i < n; i++) { close(g_pipe[i].ctrl_w); close(g_pipe[i].reply_r); }
    unlink(FIFO_PATH);
    munmap(g_tab, sizeof(shared_table_t));
    close(fd);
    shm_unlink(SHM_NAME);
    return 0;
}

/* ------------------------------------------------------------------- main */

static void usage(const char *p)
{
    fprintf(stderr,
      "usage: %s [--det] [--policy fcfs|sjf|srtf|priority|rr] [--cpus N]\n"
      "          [--quantum Q] [--cs C] [--aging A] [--tick MS] <workload.wl>\n"
      "   or: %s --demo race|buffer|rw|phil|amdahl [--unsafe] [--cpus N]\n",
      p, p);
}

int main(int argc, char **argv)
{
    memset(&g_cfg, 0, sizeof g_cfg);
    g_cfg.policy = POL_FCFS;
    g_cfg.cpus = 2;
    g_cfg.quantum = 4;
    g_cfg.cs_cost = 0;
    g_cfg.aging_step = 0;
    g_cfg.tick_ms = TICK_MS;
    const char *demo = NULL, *workload = NULL;

    for (int i = 1; i < argc; i++) {
        if      (!strcmp(argv[i], "--det"))      g_cfg.deterministic = 1;
        else if (!strcmp(argv[i], "--unsafe"))   g_cfg.unsafe = 1;
        else if (!strcmp(argv[i], "--policy") && i+1 < argc) {
            int p = parse_policy(argv[++i]);
            if (p < 0) { fprintf(stderr, "unknown policy\n"); return 2; }
            g_cfg.policy = p;
        }
        else if (!strcmp(argv[i], "--cpus")    && i+1 < argc) g_cfg.cpus = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--quantum") && i+1 < argc) g_cfg.quantum = atol(argv[++i]);
        else if (!strcmp(argv[i], "--cs")      && i+1 < argc) g_cfg.cs_cost = atol(argv[++i]);
        else if (!strcmp(argv[i], "--aging")   && i+1 < argc) g_cfg.aging_step = atol(argv[++i]);
        else if (!strcmp(argv[i], "--tick")    && i+1 < argc) g_cfg.tick_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--demo")    && i+1 < argc) demo = argv[++i];
        else if (argv[i][0] != '-')                           workload = argv[i];
        else { usage(argv[0]); return 2; }
    }

    if (demo) return run_demo(demo, &g_cfg);

    if (!workload) { usage(argv[0]); return 2; }
    snprintf(g_cfg.workload, sizeof g_cfg.workload, "%s", workload);

    pcb_t jobs[MAX_JOBS];
    int n = load_workload(workload, jobs, MAX_JOBS);
    if (n <= 0) { fprintf(stderr, "no jobs loaded\n"); return 1; }

    if (g_cfg.deterministic || g_cfg.cpus <= 0) {
        gantt_seg_t segs[MAX_JOBS * 64];
        long ctx = 0;
        int ns = simulate(jobs, n, &g_cfg, segs, MAX_JOBS * 64, &ctx);
        print_report(jobs, n, &g_cfg, segs, ns, ctx);
        return 0;
    }

    /* self directory, so we can exec ./jobproc next to ./minisched */
    char selfdir[512] = ".";
    char exe[512];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (len > 0) { exe[len] = '\0'; char *s = strrchr(exe, '/'); if (s) { *s = '\0'; snprintf(selfdir, sizeof selfdir, "%s", exe); } }

    int rc = run_real(jobs, n, selfdir);
    if (rc == 0) {
        config_t rep = g_cfg;
        print_report(jobs, n, &rep, NULL, 0, 0);
    }
    return rc;
}
