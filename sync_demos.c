/* sync_demos.c - Part B4 (Amdahl) and Part D (synchronization) demonstrations.
 * Selected with:  ./minisched --demo race|buffer|rw|phil|amdahl
 */
#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <time.h>

static double wall(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* ====================================================== D1: race condition */
#define RACE_THREADS 4
#define RACE_INC     1000000L

static long           race_counter_unsafe;
static long           race_counter_locked;
static pthread_mutex_t race_mtx = PTHREAD_MUTEX_INITIALIZER;
static atomic_long    race_counter_atomic;
static int            race_mode;   /* 0 unsafe, 1 mutex, 2 atomic */

static void *race_worker(void *a)
{
    (void)a;
    for (long i = 0; i < RACE_INC; i++) {
        if (race_mode == 0)       race_counter_unsafe++;                 /* data race */
        else if (race_mode == 1) { pthread_mutex_lock(&race_mtx);
                                    race_counter_locked++;
                                    pthread_mutex_unlock(&race_mtx); }
        else                      atomic_fetch_add(&race_counter_atomic, 1);
    }
    return NULL;
}

static int demo_race(const config_t *cfg)
{
    pthread_t th[RACE_THREADS];
    long expected = (long)RACE_THREADS * RACE_INC;
    printf("D1 Race-condition lab: %d threads x %ld increments (expected %ld)\n",
           RACE_THREADS, RACE_INC, expected);

    if (cfg->unsafe) {
        race_mode = 0; race_counter_unsafe = 0;
        double t = wall();
        for (int i = 0; i < RACE_THREADS; i++) pthread_create(&th[i], NULL, race_worker, NULL);
        for (int i = 0; i < RACE_THREADS; i++) pthread_join(th[i], NULL);
        printf("  --unsafe (no lock):  total = %ld   %s   (%.3fs)\n",
               race_counter_unsafe,
               race_counter_unsafe == expected ? "ok" : "WRONG - lost updates",
               wall() - t);
    }

    race_mode = 1; race_counter_locked = 0;
    double t1 = wall();
    for (int i = 0; i < RACE_THREADS; i++) pthread_create(&th[i], NULL, race_worker, NULL);
    for (int i = 0; i < RACE_THREADS; i++) pthread_join(th[i], NULL);
    double mtx_time = wall() - t1;
    printf("  mutex:               total = %ld   %s   (%.3fs)\n",
           race_counter_locked, race_counter_locked == expected ? "ok" : "WRONG", mtx_time);

    race_mode = 2; atomic_store(&race_counter_atomic, 0);
    double t2 = wall();
    for (int i = 0; i < RACE_THREADS; i++) pthread_create(&th[i], NULL, race_worker, NULL);
    for (int i = 0; i < RACE_THREADS; i++) pthread_join(th[i], NULL);
    double atm_time = wall() - t2;
    printf("  C11 atomics:         total = %ld   %s   (%.3fs)\n",
           atomic_load(&race_counter_atomic),
           atomic_load(&race_counter_atomic) == expected ? "ok" : "WRONG", atm_time);
    printf("  -> atomics were %.2fx the mutex time here.\n", mtx_time / atm_time);
    return 0;
}

/* ===================================================== D2: bounded buffer */
#define BUF_CAP   8
#define N_ITEMS   16
static int   buf[BUF_CAP];
static int   buf_in, buf_out;
static sem_t sem_empty, sem_full;
static pthread_mutex_t buf_mtx = PTHREAD_MUTEX_INITIALIZER;

static void *producer(void *a)
{
    (void)a;
    for (int i = 1; i <= N_ITEMS; i++) {
        sem_wait(&sem_empty);                 /* wait for a free slot          */
        pthread_mutex_lock(&buf_mtx);         /* then take the mutex           */
        buf[buf_in] = i; buf_in = (buf_in + 1) % BUF_CAP;
        printf("  produced %2d\n", i);
        pthread_mutex_unlock(&buf_mtx);
        sem_post(&sem_full);
        us_sleep(1000);
    }
    return NULL;
}
static void *consumer(void *a)
{
    (void)a;
    for (int i = 1; i <= N_ITEMS; i++) {
        sem_wait(&sem_full);
        pthread_mutex_lock(&buf_mtx);
        int v = buf[buf_out]; buf_out = (buf_out + 1) % BUF_CAP;
        printf("              consumed %2d\n", v);
        pthread_mutex_unlock(&buf_mtx);
        sem_post(&sem_empty);
        us_sleep(4000);                          /* slow consumer                 */
    }
    return NULL;
}
static int demo_buffer(const config_t *cfg)
{
    (void)cfg;
    printf("D2 Bounded buffer (capacity %d, %d items): counting semaphores + mutex\n",
           BUF_CAP, N_ITEMS);
    sem_init(&sem_empty, 0, BUF_CAP);
    sem_init(&sem_full,  0, 0);
    pthread_t p, c;
    pthread_create(&p, NULL, producer, NULL);
    pthread_create(&c, NULL, consumer, NULL);
    pthread_join(p, NULL); pthread_join(c, NULL);
    sem_destroy(&sem_empty); sem_destroy(&sem_full);
    printf("  done. (If the two wait() calls were swapped - mutex before the\n"
           "  counting semaphore - a full buffer would hold the mutex and block,\n"
           "  deadlocking the consumer: see the report.)\n");
    return 0;
}

/* ===================================================== D3: readers-writers */
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static long rw_shared;
static _Atomic int rw_stop;
static void *rw_reader(void *a)
{
    long id = (long)a, reads = 0;
    while (!rw_stop) {
        pthread_rwlock_rdlock(&rw);
        volatile long v = rw_shared; (void)v; reads++;
        pthread_rwlock_unlock(&rw);
        us_sleep(500);
    }
    printf("  reader %ld did %ld reads\n", id, reads);
    return NULL;
}
static void *rw_writer(void *a)
{
    (void)a; long writes = 0;
    while (!rw_stop) {
        pthread_rwlock_wrlock(&rw);
        rw_shared++; writes++;
        pthread_rwlock_unlock(&rw);
        us_sleep(1500);
    }
    printf("  writer did %ld writes\n", writes);
    return NULL;
}
static int demo_rw(const config_t *cfg)
{
    (void)cfg;
    printf("D3 Readers-writers: 2 readers + 1 writer on a shared stats value (1s)\n");
    pthread_t r1, r2, w;
    pthread_create(&r1, NULL, rw_reader, (void *)1L);
    pthread_create(&r2, NULL, rw_reader, (void *)2L);
    pthread_create(&w,  NULL, rw_writer, NULL);
    sleep(1);
    rw_stop = 1;
    pthread_join(r1, NULL); pthread_join(r2, NULL); pthread_join(w, NULL);
    printf("  final value = %ld (no torn reads).\n", rw_shared);
    printf("  Writer starvation: with readers-preference a steady stream of readers\n"
           "  can keep the write lock from ever being granted; a writer-preferring\n"
           "  or fair (ticket) lock fixes it.\n");
    return 0;
}

/* ================================================== D4: dining philosophers */
#define NPHIL 5
static pthread_mutex_t forks[NPHIL];
static _Atomic long phil_meals[NPHIL];
static _Atomic int phil_stop;
static int             phil_fixed;

static void *philosopher(void *a)
{
    long id = (long)a;
    int left = id, right = (id + 1) % NPHIL;
    while (!phil_stop) {
        if (phil_fixed) {
            /* fix: resource ordering - always take the lower-numbered fork first,
             * which breaks the circular-wait condition. */
            int lo = left < right ? left : right, hi = left < right ? right : left;
            pthread_mutex_lock(&forks[lo]);
            pthread_mutex_lock(&forks[hi]);
            phil_meals[id]++;
            pthread_mutex_unlock(&forks[hi]);
            pthread_mutex_unlock(&forks[lo]);
            us_sleep(300);
        } else {
            /* naive: everyone grabs left then right -> circular wait -> deadlock */
            pthread_mutex_lock(&forks[left]);
            us_sleep(1000);
            pthread_mutex_lock(&forks[right]);
            phil_meals[id]++;
            pthread_mutex_unlock(&forks[right]);
            pthread_mutex_unlock(&forks[left]);
        }
    }
    return NULL;
}
static int demo_phil(const config_t *cfg)
{
    phil_fixed = !cfg->unsafe;   /* --unsafe shows the naive deadlock */
    printf("D4 Dining philosophers (%d): %s version\n", NPHIL,
           phil_fixed ? "FIXED (resource ordering)" : "NAIVE (will deadlock)");
    for (int i = 0; i < NPHIL; i++) pthread_mutex_init(&forks[i], NULL);
    pthread_t th[NPHIL];
    for (long i = 0; i < NPHIL; i++) pthread_create(&th[i], NULL, philosopher, (void *)i);

    /* watchdog: if no meal progress for 3 s, report deadlock and stop. */
    long prev = 0;
    for (int s = 0; s < 6; s++) {
        sleep(1);
        long tot = 0; for (int i = 0; i < NPHIL; i++) tot += phil_meals[i];
        if (s >= 2 && tot == prev && !phil_fixed) {
            printf("  watchdog: no progress for 3 s -> DEADLOCK detected.\n");
            break;
        }
        prev = tot;
    }
    phil_stop = 1;
    if (!phil_fixed) {
        /* threads may be stuck; detach instead of joining so the demo returns. */
        for (int i = 0; i < NPHIL; i++) pthread_detach(th[i]);
        printf("  Naive version breaks because all 4 conditions hold. The fix\n"
               "  (resource ordering) breaks CIRCULAR WAIT.\n");
    } else {
        for (int i = 0; i < NPHIL; i++) pthread_join(th[i], NULL);
        long tot = 0; for (int i = 0; i < NPHIL; i++) tot += phil_meals[i];
        printf("  no deadlock; %ld meals eaten. Fix breaks CIRCULAR WAIT.\n", tot);
    }
    return 0;
}

/* =================================================== B4: Amdahl / speedup */
#define SAMPLES 1000000L
static long   amdahl_data[SAMPLES];
typedef struct { long lo, hi; long sum, max; } chunk_t;
static void *reduce_chunk(void *a)
{
    chunk_t *c = a; c->sum = 0; c->max = 0;
    for (long i = c->lo; i < c->hi; i++) { c->sum += amdahl_data[i];
        if (amdahl_data[i] > c->max) c->max = amdahl_data[i]; }
    return NULL;
}
static double run_reduce(int threads, long *sum_out, long *max_out)
{
    pthread_t th[4]; chunk_t ck[4];
    long per = SAMPLES / threads;
    double t = wall();
    for (int i = 0; i < threads; i++) {
        ck[i].lo = i * per;
        ck[i].hi = (i == threads - 1) ? SAMPLES : (i + 1) * per;
        pthread_create(&th[i], NULL, reduce_chunk, &ck[i]);
    }
    long sum = 0, mx = 0;
    for (int i = 0; i < threads; i++) {
        pthread_join(th[i], NULL);
        sum += ck[i].sum; if (ck[i].max > mx) mx = ck[i].max;
    }
    *sum_out = sum; *max_out = mx;
    return wall() - t;
}
static int demo_amdahl(const config_t *cfg)
{
    (void)cfg;
    srand(42);
    for (long i = 0; i < SAMPLES; i++) amdahl_data[i] = rand() % 1000;
    printf("B4 Parallel statistics over %ld samples (fork-join reduction)\n", SAMPLES);
    long s, m; double t1 = run_reduce(1, &s, &m);
    double t2 = run_reduce(2, &s, &m);
    double t4 = run_reduce(4, &s, &m);
    printf("  sum=%ld  max=%ld  avg=%.2f\n", s, m, (double)s / SAMPLES);
    printf("  %-8s %-10s %-9s %-s\n", "threads", "time(s)", "speedup", "Amdahl(S est)");
    printf("  %-8d %-10.4f %-9.2f %s\n", 1, t1, 1.0, "-");
    double sp2 = t1 / t2, sp4 = t1 / t4;
    /* Amdahl: speedup = 1/(S + (1-S)/p). Solve S from measured speedup at p=4. */
    double S = (4.0 / sp4 - 1.0) / 3.0; if (S < 0) S = 0;
    printf("  %-8d %-10.4f %-9.2f S=%.3f\n", 2, t2, sp2, S);
    printf("  %-8d %-10.4f %-9.2f pred@4=%.2f\n", 4, t4, sp4,
           1.0 / (S + (1 - S) / 4.0));
    printf("  Gap vs ideal (4x) comes from the serial fraction S, thread\n"
           "  creation/join overhead and memory bandwidth limits.\n");
    return 0;
}

/* -------------------------------------------------------------- dispatch */
int run_demo(const char *name, const config_t *cfg)
{
    if (!strcmp(name, "race"))   return demo_race(cfg);
    if (!strcmp(name, "buffer")) return demo_buffer(cfg);
    if (!strcmp(name, "rw"))     return demo_rw(cfg);
    if (!strcmp(name, "phil"))   return demo_phil(cfg);
    if (!strcmp(name, "amdahl")) return demo_amdahl(cfg);
    fprintf(stderr, "unknown demo '%s' (race|buffer|rw|phil|amdahl)\n", name);
    return 2;
}
