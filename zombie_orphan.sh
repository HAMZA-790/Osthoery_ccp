#!/usr/bin/env bash
# zombie_orphan.sh - A5: demonstrate (i) no zombies after a normal run, and
# (ii) no orphan jobproc processes after minisched is killed with -9.
cd "$(dirname "$0")/.."

echo "=== (i) Zombie test: after a normal run, no defunct jobproc remain ==="
./minisched --policy rr --quantum 4 --cpus 2 --tick 5 workloads/short_jobs.wl >/dev/null 2>&1
Z=$(ps -eo stat,comm | awk '/jobproc/ && /Z/' | wc -l)
echo "defunct jobproc after normal run: $Z  (expect 0 - every child is reaped with waitpid)"

echo ""
echo "=== (ii) Orphan test: kill -9 minisched, children must exit on pipe EOF ==="
cat > /tmp/long.wl <<'EOF'
L1 0 500 0
L2 0 500 0
L3 0 500 0
EOF
./minisched --policy rr --quantum 4 --cpus 2 --tick 20 /tmp/long.wl >/dev/null 2>&1 &
MS=$!
sleep 0.5
BEFORE=$(pgrep -c jobproc || echo 0)
echo "jobproc children alive before kill: $BEFORE"
kill -9 $MS
sleep 1
# A still-RUNNING child is an orphan; a child in Z (defunct) has already exited
# on pipe EOF and is just waiting to be reaped by init (pid 1).
ALIVE=$(ps -eo stat,comm | awk '/jobproc/ && $1 !~ /Z/' | wc -l)
ZOMB=$(ps -eo stat,comm | awk '/jobproc/ && $1 ~ /Z/' | wc -l)
echo "jobproc still RUNNING 1s after kill -9: $ALIVE  (expect 0 - EOF on control pipe)"
echo "jobproc exited (defunct, reaped by init on a real system): $ZOMB"
# cleanup any stragglers and the shm/fifo the killed server could not remove
pkill -9 jobproc 2>/dev/null
rm -f /dev/shm/minisched_pcb /tmp/ms_cmd 2>/dev/null
[ "$ALIVE" -eq 0 ] && echo "PASS: no running orphans" || echo "FAIL: orphans remain"
