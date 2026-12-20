#!/usr/bin/env bash
# validate.sh - mandatory validation tests V1..V6 from the assignment, in
# deterministic mode. Exit code 0 only if every test matches exactly.
set -u
cd "$(dirname "$0")/.."
MS=./minisched
pass=0; fail=0

# waiting column (7), completion column (5), turnaround column (6), per job
col() { awk -v c="$2" '$1 ~ /^P[0-9]+$/ {print $c}' <<<"$1" | paste -sd,; }

run() { $MS --det --policy "$1" ${3:+--quantum $3} "workloads/$2"; }

check() {
    local name="$1" got="$2" exp="$3"
    if [ "$got" = "$exp" ]; then echo "  PASS  $name"; pass=$((pass+1))
    else echo "  FAIL  $name : got [$got] expected [$exp]"; fail=$((fail+1)); fi
}

echo "Mandatory validation (deterministic mode):"
check "V1 FCFS waiting"    "$(col "$(run fcfs v1.wl)" 7)" "0,24,27"
check "V2 FCFS waiting"    "$(col "$(run fcfs v2.wl)" 7)" "0,3,6"        # file order P2,P3,P1
check "V3 SRTF waiting"    "$(col "$(run srtf v3.wl)" 7)" "7,0,1"
check "V4 SRTF completion" "$(col "$(run srtf v4.wl)" 5)" "13,5,22"
check "V4 SRTF waiting"    "$(col "$(run srtf v4.wl)" 7)" "4,0,11"
check "V5 RR turnaround"   "$(col "$(run rr v5.wl 4)" 6)" "17,22,9,9,20,15"
check "V5 RR waiting"      "$(col "$(run rr v5.wl 4)" 7)" "12,16,6,8,15,11"
check "V6 RR waiting"      "$(col "$(run rr v6.wl 4)" 7)" "6,4,7"

echo ""
echo "Edge cases (must not crash):"
$MS --det --policy fcfs workloads/short_jobs.wl >/dev/null 2>&1 && echo "  PASS  simultaneous/short jobs" && pass=$((pass+1)) || { echo "  FAIL  short jobs"; fail=$((fail+1)); }
printf 'X 0 1 0\n' > /tmp/one.wl
$MS --det --policy srtf /tmp/one.wl >/dev/null 2>&1 && echo "  PASS  one-tick job" && pass=$((pass+1)) || { echo "  FAIL  one-tick job"; fail=$((fail+1)); }

echo ""
echo "Result: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
