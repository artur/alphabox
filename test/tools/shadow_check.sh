#!/bin/bash
# The shadow check (ALPHABOX_JIT_SHADOW, docs/headless.md) on one JIT build:
# an SRM boot with it at 1 and at 2, and the instruction oracle with it at 1.
# The compiled code a production build runs is compared block by block with
# the interpreter, which a JIT_VERIFY build cannot do for the inline memory
# paths.
#
# usage: PORT=<port> shadow_check.sh <alphabox-binary> <label>
#   Uses ports PORT..PORT+2 and $ALPHABOX_WORK/runs (default <repo>/lab).
#
# Prints one line per run with the blocks compared and the mismatches.
# Exit status: 0 when every run reached its end, compared blocks and
# reported no mismatch; 1 otherwise.
set -u
export LC_ALL=C
T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
[ $# -ge 2 ] || { sed -n '2,13p' "$0"; exit 2; }
BIN=$1 L=$2
PORT=${PORT:-21900}
WORK=${ALPHABOX_WORK:-$R/lab}
rc=0
summary() { # <name> <emulator output> <run's own rc>
  local line
  line=$(grep -a 'JIT\]\[SHADOW\]\[CPU0\].*blocks compared' "$2" | tail -1)
  local n m
  n=$(echo "$line" | sed -n 's/.*\] \([0-9]*\) blocks compared.*/\1/p')
  m=$(echo "$line" | sed -n 's/.*compared, \([0-9]*\) mismatches.*/\1/p')
  if [ "$3" = 0 ] && [ "${n:-0}" -gt 0 ] && [ "${m:-1}" = 0 ]; then
    echo "  ok   $1: ${n} blocks compared, 0 mismatches"
  else
    echo "  FAIL $1: rc=$3, ${n:-no} blocks compared, ${m:-?} mismatches"
    grep -a 'SHADOW' "$2" | head -6 | cut -c1-200
    rc=1
  fi
}
for m in 1 2; do
  ALPHABOX_JIT_SHADOW=$m PORT=$((PORT + m - 1)) bash "$T/srm_run.sh" "$BIN" \
    "shadow$m-$L" 900 > "$WORK/runs/shadow$m-$L.status" 2>&1
  summary "srm, shadow=$m" "$WORK/runs/srm-shadow$m-$L/alphabox.out" $?
done
ALPHABOX_JIT_SHADOW=1 python3 "$R/test/cpu/cpu_oracle.py" "$BIN" "shadow-$L" \
  --port $((PORT + 2)) --keep > "$WORK/runs/shadow-orc-$L.status" 2>&1
summary "oracle, shadow=1" "$WORK/runs/cpu-oracle-shadow-$L/alphabox.out" $?
[ $rc = 0 ] && echo "SHADOW PASS" || echo "SHADOW FAIL"
exit $rc
