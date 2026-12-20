CC      = gcc
CFLAGS  = -std=gnu11 -Wall -Wextra -O2 -pthread
LDLIBS  = -lrt
BINS    = minisched jobproc monitor submit

all: $(BINS)

minisched: src/minisched.c src/scheduler.c src/sync_demos.c src/common.h src/scheduler.h
	$(CC) $(CFLAGS) -o $@ src/minisched.c src/scheduler.c src/sync_demos.c $(LDLIBS)

jobproc: src/jobproc.c src/common.h
	$(CC) $(CFLAGS) -o $@ src/jobproc.c $(LDLIBS)

monitor: src/monitor.c src/common.h
	$(CC) $(CFLAGS) -o $@ src/monitor.c $(LDLIBS)

submit: src/submit.c src/common.h
	$(CC) $(CFLAGS) -o $@ src/submit.c $(LDLIBS)

tsan: src/minisched.c src/scheduler.c src/sync_demos.c
	$(CC) -std=gnu11 -Wall -Wextra -g -fsanitize=thread -pthread -o minisched_tsan src/minisched.c src/scheduler.c src/sync_demos.c $(LDLIBS)

test: all
	bash tests/validate.sh
	bash tests/zombie_orphan.sh
	bash tests/stress.sh 1000

clean:
	rm -f $(BINS) minisched_tsan /dev/shm/minisched_pcb /tmp/ms_cmd

.PHONY: all test clean tsan
