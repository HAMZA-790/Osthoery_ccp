#!/usr/bin/env bash
# stress.sh [N] - D5: run an N-job workload and check finished == submitted,
# with no deadlock (a timeout guards against a hang).
cd "$(dirname "$0")/.."
N=${1:-200}
wl=/tmp/stress_$$.wl
awk -v n="$N" 'BEGIN{srand(7); for(i=1;i<=n;i++) printf "J%d %d %d %d\n", i, int(rand()*5), 1+int(rand()*6), int(rand()*4)}' > "$wl"
out=$(timeout 60 ./minisched --policy rr --quantum 4 --cpus 4 --tick 0 "$wl" 2>&1)
rc=$?
done=$(echo "$out" | awk '/^total/{print $4}')
rm -f "$wl"
if [ $rc -ne 0 ]; then echo "FAIL: timed out or crashed (rc=$rc) - possible deadlock"; exit 1; fi
echo "submitted=$N  finished=$done"
[ "$done" = "$N" ] && echo "PASS: finished == submitted, no deadlock" || { echo "FAIL"; exit 1; }
