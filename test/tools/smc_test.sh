#!/bin/bash
# Does a guest that rewrites its own compiled code still run the right code?
#
# usage: smc_test.sh <alphabox-binary> [label]
#
# The emulator skips an instruction-cache flush when nothing has been written
# to memory any block was compiled from. This boots a boot block that runs a
# loop until the JIT has compiled it, stores a different instruction into the
# middle of that compiled block, executes CALL_PAL IMB and re-enters the loop
# (smc_image.py). The new instruction branches to a halt, so:
#
#     the emulator halts   = the store was noticed and the block re-formed
#     the emulator hangs   = the stale compiled block ran; the old branch
#                            takes the guest round the loop and back, forever
#
# Four arms, and the last two are the point of the exercise:
#
#   NOPFLUSH=0   the unconditional flush: must halt (the image itself works)
#   NOPFLUSH=1   the flush we skip when the map says nothing was written:
#                must halt (the store was tracked)
#   NOPFLUSH=1 + BREAK   the processor's stores deliberately not reported.
#                It still halts, and that is not a weaker result than it
#                looks: an IMB always invalidates the instruction cache,
#                whatever the map says, so the interpreter re-reads the
#                patched word even when the compiled block cache is stale.
#                Only compiled code can run stale, and this loop is small
#                enough that the interpreter reaches the patch first. What
#                the arm proves is that the run gets through at all.
#   NOPFLUSH=2 + BREAK   the audit: flush anyway, but say so when a block's
#                source changed while the map claimed nothing was written.
#                Must halt AND REPORT. This is the arm that can fail: break
#                the tracking and the report appears, fix it and it is
#                silent. It is the instrument to run a real guest under.
#
# Then two arms on a second image (smc_image.py --unaligned), whose patch is
# one unaligned STQ that starts in a 256-byte line holding no code and ends
# in the loop's line. The emulator does not trap unaligned stores, so the
# processor must report both ends of one:
#
#   NOPFLUSH=1   must halt
#   NOPFLUSH=2   the audit, stores reported as usual: must halt and stay
#                SILENT. A report here is a store the map did not hear of.
#
# Exit status 0 only if all six behave as they must.
set -u
export LC_ALL=C
T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
[ $# -ge 1 ] || { sed -n '2,10p' "$0"; exit 2; }
BIN=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
LABEL=${2:-smc}
PORT=${PORT:-21740}
WORK=${ALPHABOX_WORK:-$R/lab}
D=$WORK/runs/smc-$LABEL
HANG_S=${HANG_S:-70}   # long enough for a working arm; a hang never ends

[ -x "$BIN" ] || { echo "smc_test: $BIN is not executable"; exit 2; }
rm -rf "$D"; mkdir -p "$D"
IMG=$D/smc.img
python3 "$T/smc_image.py" "$IMG" > "$D/image.txt" || exit 2
sed 's/^/  /' "$D/image.txt"
IMGU=$D/smc-unaligned.img
python3 "$T/smc_image.py" --unaligned "$IMGU" > "$D/image-unaligned.txt" || exit 2
sed 's/^/  /' "$D/image-unaligned.txt"
FL=$IMG

# One arm: boot the image and say whether the guest halted.
arm() {
  local tag=$1 port=$2; shift 2
  local start end secs
  start=$(python3 -c 'import time; print(time.time())')
  env "$@" PORT=$port ALPHABOX_WORK=$WORK FLOPPY="$FL" EXIT_ON_HALT=1 \
    CMDS="boot dva0" AFTER=wait-exit CMD_TIMEOUT=$HANG_S \
    bash "$T/srm_probe.sh" "$BIN" "$LABEL-$tag" $((HANG_S + 60)) \
    > "$D/$tag.log" 2>&1
  end=$(python3 -c 'import time; print(time.time())')
  secs=$(python3 -c "print('%.0f' % ($end - $start))")
  if grep -aq "halted CPU 0\|HALT instruction executed\|HALT invoked" "$D/$tag.log"
  then echo "halted after ${secs}s"
  else echo "did NOT halt (${secs}s)"
  fi
}

ok=0
r1=$(arm plain   $((PORT + 0)) ALPHABOX_JIT_NOPFLUSH=0)
r2=$(arm skipped $((PORT + 1)) ALPHABOX_JIT_NOPFLUSH=1)
r3=$(arm broken  $((PORT + 2)) ALPHABOX_JIT_NOPFLUSH=1 ALPHABOX_JIT_NOPFLUSH_BREAK=1)
r4=$(arm audit   $((PORT + 3)) ALPHABOX_JIT_NOPFLUSH=2 ALPHABOX_JIT_NOPFLUSH_BREAK=1)
# srm_probe keeps the emulator's own output in its run directory.
n_audit=$(grep -ac "NOPFLUSH AUDIT" "$WORK/runs/probe-$LABEL-audit/alphabox.out" 2>/dev/null | head -1)
n_audit=${n_audit:-0}
FL=$IMGU
r5=$(arm uskipped $((PORT + 4)) ALPHABOX_JIT_NOPFLUSH=1)
r6=$(arm uaudit   $((PORT + 5)) ALPHABOX_JIT_NOPFLUSH=2)
n_uaudit=$(grep -ac "NOPFLUSH AUDIT" "$WORK/runs/probe-$LABEL-uaudit/alphabox.out" 2>/dev/null | head -1)
n_uaudit=${n_uaudit:-0}

check() { # <what must happen> <result> <description>
  case "$2" in
    halted*) got=halt ;;
    *)       got=hang ;;
  esac
  if [ "$got" = "$1" ]; then printf "  %-34s %-22s ok\n" "$3" "$2"
  else printf "  %-34s %-22s *** FAIL (expected %s) ***\n" "$3" "$2" "$1"; ok=1
  fi
}

echo "== $LABEL: a guest rewriting its own compiled code"
check halt "$r1" "unconditional flush"
check halt "$r2" "flush skipped when map is clean"
check halt "$r3" "stores deliberately unreported"
check halt "$r4" "the audit, with stores unreported"
if [ "$n_audit" -gt 0 ]; then
  printf "  %-34s %-22s ok\n" "... and it reported it" "$n_audit time(s)"
else
  printf "  %-34s %-22s *** FAIL (expected a report) ***\n" \
         "... and it reported it" "silent"; ok=1
fi
check halt "$r5" "unaligned store, flush skipped"
check halt "$r6" "unaligned store, the audit"
if [ "$n_uaudit" = 0 ]; then
  printf "  %-34s %-22s ok\n" "... and it had nothing to report" "silent"
else
  printf "  %-34s %-22s *** FAIL (expected silence) ***\n" \
         "... and it had nothing to report" "$n_uaudit time(s)"; ok=1
fi
[ $ok = 0 ] && echo "  SMC: PASS" || echo "  SMC: FAIL"
exit $ok
