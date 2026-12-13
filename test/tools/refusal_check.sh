#!/bin/bash
# Check that the emulator refuses what it must refuse, at once and with a
# message, instead of starting a machine that is not the one asked for.
#
# usage: refusal_check.sh <alphabox-binary> <label>
#
# Each case writes a small configuration, starts the emulator and expects it
# to end by itself within REFUSAL_TMO seconds with a non-zero exit status and
# the case's message in its output. A case whose emulator is still running
# then is stopped (only the PID started here) and fails: it accepted what it
# should have refused.
#
#   restore-garbage     ALPHABOX_RESTORE names a file that is no state file
#   restore-missing     ... a file that does not exist
#   restore-version     ... a state file of a version this build does not read
#                       Until 2026-11-11 each of these printed a line and
#                       cold-booted, so a test or a measurement resumed
#                       nothing and did not know.
#   ds20e-hose          a card on pci2.7 of a DS20E: the board has hoses 0
#   ds20l-hose          and 1, and the device used to be accepted and then
#                       sit where the console never looks
#   permedia2-memory    permedia2 with memory = 6: the frame buffer's
#                       addresses wrap by a mask, which needs a power of two
#                       (skipped on a build without SDL3, where no video
#                       card is accepted)
#   usage-unknown       `alphabox rn`: a subcommand that does not exist used
#                       to print the usage and exit 0
#   config-missing      `alphabox run` where no es40.cfg is: the message
#                       lists where it looked and what to do (skipped when
#                       the host has one in /etc or /usr)
#   configure-time      `configure --defaults --set time=yes`: no date to
#                       write; it used to ask for one for ever
#   configure-date      ... with time.value=2000-13-45: no such date
#   configure-size      ... with a floppy image of size banana: it used to write the
#                       default size without a word
#   console-missing     rom.srm names a file that is not there: the message
#                       names it
#   console-wrong       rom.srm is a file that is no console (an endless
#                       loop): it used to print dots for ever
#   console-size        a DS10 image whose header loads it at the last
#                       megabyte of memory, and which is longer than that:
#                       it used to be copied past the end of memory
#   break-menu          the serial port's BREAK menu, over telnet: a save
#                       that cannot be written and a load of a file that is
#                       no state file each say so on the terminal and the
#                       machine goes on; so does a state file cut off
#                       after its header, which has replaced part of the
#                       machine by the time that shows: the machine is put
#                       back from a save made first. It used to end the
#                       emulator. The console must still answer afterwards.
#
# No firmware is needed: every refusal comes before the console is loaded,
# except the restores and the BREAK menu, which use the merge gate's console
# (test/rom).
#
# Output: one line per case, `PASS|FAIL <case> <reason>`, and the runs in
# $ALPHABOX_WORK/runs/refusal-<label>/ (ALPHABOX_WORK defaults to <repo>/lab).
# Exit 0 only if every case passed.
#
# Environment:
#   REFUSAL_TMO    seconds a case may take (default 300: the restores load
#                  and decompress the console first, a minute on a busy host;
#                  console-wrong runs its loop for some minutes and has
#                  three times this)
#   REFUSAL_PORT   the telnet port of break-menu (default 21780)
#   REFUSAL_ONLY   run this case alone
set -u
export LC_ALL=C
T=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$T/../.." && pwd)
WORK=${ALPHABOX_WORK:-$R/lab}
TMO=${REFUSAL_TMO:-300}

[ $# -eq 2 ] || { sed -n '2,5p' "$0"; exit 2; }
BIN=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
[ -x "$BIN" ] || { echo "refusal_check: $BIN is not executable"; exit 2; }
OUT=$WORK/runs/refusal-$2
rm -rf "$OUT"; mkdir -p "$OUT"
rc=0

# cfg <dir> <platform> <devices>: a machine with one processor
cfg() {
  {
    echo 'sys0 = tsunami'
    echo '{'
    echo "  platform = \"$2\";"
    echo '  memory.bits = 26;'
    echo '  rom.srm = "cl67srmrom.exe";'
    echo '  rom.flash = "flash.rom";'
    echo '  rom.dpr = "dpr.rom";'
    echo '  cpu0 = ev68cb { speed = 1000M; }'
    # nothing connects: a port that waited for a terminal would never
    # reach the restore
    echo '  serial0 = serial { null_attach = true; }'
    echo '  serial1 = serial { null_attach = true; }'
    echo "$3"
    echo '}'
  } > "$1/es40.cfg"
}

# expect <case> <message> [arguments]: run the emulator in the case's
# directory (the environment as the caller set it; `run es40.cfg` without
# other arguments) and check how it ends
want() { [ -z "${REFUSAL_ONLY:-}" ] || [ "$REFUSAL_ONLY" = "$1" ]; }
expect() {
  want "$1" || return 0
  local d=$OUT/$1 n=0 st c=$1 m=$2
  shift 2
  [ $# -gt 0 ] || set -- run es40.cfg
  set -- "$c" "$m" "$@"
  ( cd "$d" && shift 2 && exec "$BIN" "$@" ) > "$d/alphabox.out" 2>&1 < /dev/null &
  local pid=$!
  while kill -0 $pid 2>/dev/null && [ $n -lt $((TMO * 5)) ]; do
    sleep 0.2; n=$((n + 1))
  done
  if kill -0 $pid 2>/dev/null; then
    kill $pid 2>/dev/null; sleep 2; kill -9 $pid 2>/dev/null
    wait $pid 2>/dev/null
    echo "FAIL $1 still running after $TMO s: not refused"; rc=1; return
  fi
  wait $pid; st=$?
  if [ $st -eq 0 ]; then
    echo "FAIL $1 exit status 0"; rc=1
  elif ! grep -aq -- "$2" "$d/alphabox.out"; then
    echo "FAIL $1 exit status $st without \"$2\""; rc=1
  else
    echo "PASS $1 exit status $st, \"$2\""
  fi
}

es40_dev='  pci0.7 = ali { vga_console = false; }
  pci0.15 = ali_ide { }
  pci0.19 = ali_usb { }'

# --- restores that cannot be resumed
for c in restore-garbage restore-missing restore-version; do
  mkdir -p "$OUT/$c"; cfg "$OUT/$c" es40 "$es40_dev"
  cp "$R/test/rom/cl67srmrom.exe" "$OUT/$c/"
done
head -c 4096 /dev/urandom > "$OUT/restore-garbage/snap.axp"
# the magic number, then version 2.1
printf '\x40\xe5\xfa\xa1\x01\x00\x02\x00' > "$OUT/restore-version/snap.axp"
head -c 4096 /dev/zero >> "$OUT/restore-version/snap.axp"
for c in restore-garbage restore-missing restore-version; do
  ALPHABOX_RESTORE=snap.axp expect $c "could not be resumed"
  rm -f "$OUT/$c/cl67srmrom.exe" "$OUT/$c/decompressed.rom"
done

# --- cards where the board has no hose
mkdir -p "$OUT/ds20e-hose" "$OUT/ds20l-hose"
cfg "$OUT/ds20e-hose" ds20e '  pci0.5 = ali { vga_console = false; }
  pci0.6 = ali_ide { }
  pci2.7 = sym53c810 { }'
expect ds20e-hose "this machine has PCI hoses 0 and 1"
cfg "$OUT/ds20l-hose" ds20l "$es40_dev
  pci3.4 = sym53c810 { }"
expect ds20l-hose "this machine has PCI hoses 0 and 1"

# --- a frame buffer size the card's model cannot address
if "$BIN" --version | grep -q 'Features:.* SDL3'; then
  mkdir -p "$OUT/permedia2-memory"
  cfg "$OUT/permedia2-memory" es40 "$es40_dev
  pci0.2 = permedia2 { memory = 6; }"
  printf 'gui = sdl\n{\n}\n' >> "$OUT/permedia2-memory/es40.cfg"
  SDL_VIDEODRIVER=dummy expect permedia2-memory "memory must be 2, 4 or 8"
else
  echo "SKIP permedia2-memory this build has no SDL3"
fi

# --- command lines that name nothing to do
mkdir -p "$OUT/usage-unknown" "$OUT/config-missing"
expect usage-unknown "Usage:" rn
if ls /etc/es40.cfg /usr/etc/es40.cfg /usr/local/etc/es40.cfg >/dev/null 2>&1; then
  echo "SKIP config-missing this host has an es40.cfg in /etc or /usr"
else
  expect config-missing "no configuration file. Looked for ./es40.cfg" run
fi

# --- answers `alphabox configure` cannot take
for c in configure-time configure-date configure-size; do mkdir -p "$OUT/$c"; done
expect configure-time "time.value = \"\": an answer is needed" \
  configure --defaults --set time=yes
expect configure-date "not a date and time" \
  configure --defaults --set time=yes --set time.value=2000-13-45
expect configure-size "not a size" \
  configure --defaults --set floppy.disk=0 --set floppy.path=f.img \
  --set floppy.size=banana
for c in configure-time configure-date configure-size; do
  want $c || continue
  [ ! -e "$OUT/$c/es40.cfg" ] || { echo "FAIL $c es40.cfg was written"; rc=1; }
done

# --- console image files that are no console
mkdir -p "$OUT/console-missing" "$OUT/console-wrong" "$OUT/console-size"
cfg "$OUT/console-missing" es40 "$es40_dev"
sed -i.bak 's/cl67srmrom.exe/nothere.exe/' "$OUT/console-missing/es40.cfg"
expect console-missing "cannot open nothere.exe"
cfg "$OUT/console-wrong" es40 "$es40_dev"
# behind the update bundle's wrapper: BR to itself
python3 - "$OUT/console-wrong/cl67srmrom.exe" "$OUT/console-size/DS10SRM.ROM" <<'PY'
import struct, sys
open(sys.argv[1], "wb").write(bytes(0x240) + struct.pack("<I", 0xc3ffffff) * 4096)
# the Alpha ROM header: 56 bytes, the image loaded at 63 MB of 64, 2 MB long
h = [0x5a5ac3c3, 0xa5a53c3c, 56, 0, 2 << 20, 0, 63 << 20] + [0] * 7
open(sys.argv[2], "wb").write(struct.pack("<14I", *h) + bytes(2 << 20))
PY
TMO=$((TMO * 3)) expect console-wrong "did not decompress to a console"
[ ! -e "$OUT/console-wrong/decompressed.rom" ] ||
  { echo "FAIL console-wrong decompressed.rom was saved"; rc=1; }
rm -f "$OUT/console-wrong/cl67srmrom.exe"
cfg "$OUT/console-size" ds10 '  pci0.7 = ali { vga_console = false; }
  pci0.13 = ali_ide { }'
sed -i.bak 's/cl67srmrom.exe/DS10SRM.ROM/' "$OUT/console-size/es40.cfg"
expect console-size "does not fit in memory"
rm -f "$OUT/console-size/DS10SRM.ROM"

# --- the BREAK menu says what did not happen
want break-menu || exit $rc
PORT=${REFUSAL_PORT:-21780}
d=$OUT/break-menu
mkdir -p "$d/autosave.axp.tmp" # a directory there: the save cannot be written
cfg "$d" es40 "$es40_dev"
sed -i.bak "s/serial0 = serial { null_attach = true; }/serial0 = serial { port = $PORT; }/" "$d/es40.cfg"
cp "$R/test/rom/cl67srmrom.exe" "$d/"
head -c 4096 /dev/urandom > "$d/autosave.axp"
( cd "$d" && exec "$BIN" run es40.cfg ) > "$d/alphabox.out" 2>&1 < /dev/null &
pid=$!
python3 - "$PORT" "$d" "$TMO" > "$d/menu.out" 2>&1 <<'PY'
import socket, sys, time
port, d, tmo = int(sys.argv[1]), sys.argv[2], int(sys.argv[3])
end = time.time() + tmo
s = None
while time.time() < end:
    try:
        s = socket.create_connection(("127.0.0.1", port), timeout=2)
        break
    except OSError:
        time.sleep(0.5)
if s is None:
    sys.exit("no connection to the serial port")
s.settimeout(1)
seen = b""
def wait(text, secs):
    global seen
    t = time.time() + secs
    while time.time() < t:
        if text in seen:
            seen = seen.split(text, 1)[1]
            return True
        try:
            b = s.recv(4096)
        except socket.timeout:
            continue
        except OSError:
            break
        if not b:
            break
        seen += b
    return text in seen
def choose(c, text):
    s.sendall(bytes([255, 243]))  # IAC BREAK
    if not wait(b"<BREAK> received", 30):
        sys.exit("no menu before choice %s" % c)
    if not wait(b"continue\r\n", 10):
        sys.exit("the menu did not end before choice %s" % c)
    s.sendall(c.encode())
    if not wait(text, 30):
        sys.exit("choice %s: no '%s'" % (c, text.decode()))
time.sleep(3)  # the port is read once the machine runs
choose("3", b"%SRL-E-SAVESTATE: the state was NOT saved")
if not wait(b"%SRL-I-CONTINUE", 10):
    sys.exit("choice 3: the machine did not go on")
choose("4", b"%SRL-E-LOADSTATE: autosave.axp was NOT loaded")
if not wait(b"%SRL-I-CONTINUE", 10):
    sys.exit("choice 4: the machine did not go on")
# the magic number and version 2.4, and nothing behind them
open(d + "/autosave.axp", "wb").write(bytes([0x40, 0xe5, 0xfa, 0xa1, 4, 0, 2, 0]))
choose("4", b"%SRL-E-LOADSTATE: autosave.axp could not be loaded")
if not wait(b"the machine was put back as it was", 60):
    sys.exit("choice 4, cut-off file: the machine was not put back")
if not wait(b"%SRL-I-CONTINUE", 10):
    sys.exit("choice 4, cut-off file: the machine did not go on")
# and it is a machine still: the console comes to its prompt and answers
end = time.time() + tmo
while time.time() < end:
    s.sendall(b"\r")
    if wait(b">>>", 3):
        break
else:
    sys.exit("no console prompt after the failed load")
s.sendall(b"show version\r")
if not wait(b"version", 30):
    sys.exit("the console does not answer after the failed load")
choose("1", b"%SRL-I-EXIT")
print("ok")
PY
n=0
while kill -0 $pid 2>/dev/null && [ $n -lt 150 ]; do sleep 0.2; n=$((n + 1)); done
if kill -0 $pid 2>/dev/null; then
  kill $pid 2>/dev/null; sleep 2; kill -9 $pid 2>/dev/null; wait $pid 2>/dev/null
  if grep -q '^ok$' "$d/menu.out"; then
    echo "FAIL break-menu the emulator did not exit on choice 1"
  else
    echo "FAIL break-menu $(tail -1 "$d/menu.out")"
  fi
  rc=1
else
  wait $pid; st=$?
  if ! grep -q '^ok$' "$d/menu.out"; then
    echo "FAIL break-menu $(tail -1 "$d/menu.out") (exit status $st)"; rc=1
  elif [ -e "$d/autosave.undo.axp" ]; then
    echo "FAIL break-menu autosave.undo.axp was left behind"; rc=1
  else
    echo "PASS break-menu the save and the two loads said so; the machine went on each time"
  fi
fi
rm -f "$d/cl67srmrom.exe" "$d/decompressed.rom"

exit $rc
