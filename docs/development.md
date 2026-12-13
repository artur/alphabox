# Development and testing

## Where things are

| Directory | Contents |
| --- | --- |
| `src/` | the emulator; [source-layout.md](source-layout.md) maps it |
| `test/rom/` | the ES40 firmware regression test and its reference console log |
| `test/tools/` | the test tools below |
| `test/unit/` | unit tests: one model or device's source with the rest of the machine stubbed out |
| `test/cpu/` | the instruction conformance oracle: the image builder, the cases, a model of the instructions written from the Architecture Reference Manual, and the processor rows it runs |
| `test/arc/`, `test/vms/`, `test/nt/` | configurations and firmware for the ARC, OpenVMS and Windows NT runs |
| `test/platforms/` | real machines' console output, for platform bring-ups |
| `docs/` | this documentation |

Threading uses `std::thread`, `std::mutex` and `std::chrono`; the Poco-style
wrappers inherited from es40 are gone and stay gone. Format changed lines
with the repository's `.clang-format` (`git clang-format`).

## Test tools

The scripts in `test/tools/` find the repository from their own location and
write their output to `$ALPHABOX_WORK` (default `lab/`, which git ignores).
They stop only the emulator processes they started. Each script's header
gives its usage and variables.

### SRM firmware

| Tool | Purpose |
| --- | --- |
| `srm_run.sh` | SRM boot to `P00>>>` for one build: console-log diff against `test/rom/axp_correct.log`, JIT_VERIFY mismatch count, emit errors. |
| `srm_probe.sh` | SRM on a variant of the test machine: CPUs, memory, drives, a NIC, extra configuration, console commands, exit paths. |
| `boards_check.sh` | Every board of `src/platforms/Platforms.cpp` to its console prompt, with its own firmware from `roms/`: `show config` (and `show fru` on the EV7 boards), a PASS/FAIL line per board, normalised console logs. |
| `marvel_init_check.sh` | The EV7 boards with more processors (es47 2, es80 and gs1280 4): `init` twice, and every secondary started again each time, counted in the console's messages, the HWRPB's processor slots and `show cpu`. A console that stops answering gets every running processor's state dumped (SIGUSR2; a parked one prints nothing, and the FAIL line says how many of the board's dumped) and the machine saved to `stall.axp` (SIGUSR1) before the emulator stops. `boards_check.sh` runs it after its boards. |
| `snap_roundtrip.sh` | Every board saved at its console prompt, restored and saved again: the two state files compared byte for byte, part by part, and the restored console asked the same commands again. |
| `guests_check.sh` | Every guest operating system with media (Windows 2000, the 2000 beta, XP 64-bit, OpenVMS on the ES40 and ES47, Linux, NetBSD, and the ARC console; OpenVMS on the DS20E, DS20, DS10 and DS20L when named) booted on a clone of its disk and checked: a desktop, a DCL or shell login with a few commands, an installer menu. A PASS/FAIL line per guest, the last frame and the console log. |
| `clock_drift.sh` | A guest's clock against the host's: `vms-es40`, `linux` or `w2k` of `guests_check.sh` (whose boot and login it sources) cold booted on a clone, its clock read just after login, a minute later and N minutes later (20 by default), the drift in seconds per hour, PASS/FAIL against a bound (2 s per hour). Also the Linux guest's interval timer rate against the HWRPB's. |
| `ev8_simd_guest.sh` | The 21464's 1C SIMD set and 07 paired single under Linux: `ev8_simd.c` sent to `guests_check.sh`'s `linux-es47` guest on the `ev8` row through its serial console (base64 in short lines), compiled by the guest's gcc with the new words as `.long`, its SIMD and paired-single kernels checked against scalar C; PASS when the program prints `EV8SIMD: PASS` ([ev8.md](platforms/ev8.md), S5 and S6). |
| `alphaz_guest.sh`, `alphaz_fb.py` | AlphaZ ([guest/alphaz](../guest/alphaz/README.md)) built by its `build.sh` and run in guests, each on a clone of its disk: Windows 2000 on the ES40 with its `ev68cb` processors or, through `ALPHABOX_CPU_ANY_BOARD`, with `ev7`, `ev7z` or `ev8` ones (the text of `ALPHAZ.EXE /report`, and a PNG of each tab of the window, moved through with Ctrl+Tab), and `alphaz-linux` in `guests_check.sh`'s `linux` and `linux-es47` (`ev7`, `ev7z`, `ev8`, `ev8` with four TPUs). Each value checked against the configuration: IMPLVER and AMASK against the row in `CpuModels.cpp`, the clock against `speed`, the processor count, the memory against `memory.bits`, the EV8 self-check; a PASS/FAIL line a guest. |
| `srm_dwell.sh` | Boot to the prompt and sit there for N seconds: what the console's polling loop costs. |
| `srm_cfg.py` | The test machine's configuration, generated from `test/rom/es40.cfg`; the three scripts above and `gdb_check.sh` use it. |
| `gdb_check.sh` | The gdb stub against the console: attach at reset, breakpoints (one inside a compiled loop), steps, registers, memory, the monitor commands, the clock across a stop, Ctrl-C, one or more CPUs ([debugging.md](debugging.md)). `GDB_HOST='[::1]'` connects over IPv6. |
| `ipv6_check.sh` | The emulator's own endpoints over IPv6, against the console (below): the serial port on `::1` and on `::` (an IPv4 client, then an IPv6 one), the gdb stub over `::1` without gdb, a NIC's UDP link on `::1` to `net_peer.py`, and the serial port's default (this host only). |
| `srm_console.py` | Drives the console over its telnet port: waits for the prompt (`--wake` asks a restored console for it), runs commands, stops the emulator or saves it (`--after sigusr1`). `--host` is the port's address (IPv4, IPv6 or a name). |
| `net_peer.py` | The other end of a NIC's UDP link: answers ARP, BOOTP and TFTP with a CALL_PAL HALT image. `--host ::1` for a link over IPv6. |
| `make_halt_floppy.py` | A floppy whose boot block runs CALL_PAL HALT. |
| `ev7_pal_iprs.py` | Every internal-register access in a console's PALcodes: `HW_MFPR`/`HW_MTPR` with their entry point and the bits tested or set, `HW_LD`/`HW_ST` and the EV7 registers they reach, `IMPLVER`/`AMASK`; checked against the core and the Marvel register table. `--dis` disassembles. Written for the EV7 ([platforms/marvel.md](platforms/marvel.md)); works on the ES40's console too. |
| `unix_pal_probe.py` | A boot image that switches to the console's UNIX PALcode with SWPPAL, calls a dozen of its routines (optionally clock interrupts and a cache flush) and halts: the UNIX PALcode without a UNIX guest. |

Give each `srm_run.sh` its own `PORT` to run several builds at once.

`ipv6_check.sh <alphabox> <label> [section ...]` is the check for a
change to the serial port's sockets, the gdb stub's or the UDP back
end's ([configuration.md](configuration.md#serial-consoles)). It runs
five machines, one after another, on ports `PORT` to `PORT + 7` (default
21860), in `$ALPHABOX_WORK/runs/ipv6-<label>/<section>`:

- `serial6`: `serial0` on `address = "::1"`; a client over IPv6 reaches
  `P00>>>` and runs `show version`;
- `dual`: `serial0` on `"::"`, dual stack; a client over `127.0.0.1` runs
  `show version` and leaves, then one over `::1` gets the prompt back and
  runs `show cpu`, and the emulator reports each by its address;
- `gdb6`: the stub, which listens on `127.0.0.1` and `::1`; a remote
  protocol exchange over `::1` written in the script (no gdb needed): the
  stop reply, `g` (67 registers, the PC at reset 0x8000) and a detach,
  after which the console reaches its prompt;
- `udp6`: a DE500 on the UDP back end with both ends on `::1` and
  `net_peer.py --host ::1` at the other: `boot ewa0 -protocols bootp`
  gets the BOOTP reply and the TFTP image and runs it to its HALT;
- `loopback`: `serial0` with no `address`, the default; it listens on
  `127.0.0.1` and `::1` and says this host only, a client over each
  reaches the prompt, and one at this host's own network address is
  refused (skipped on a host with no address but its loopback).

Each prints PASS or FAIL lines, with the JIT_VERIFY mismatch count, and
the script exits 0 only if all passed. On a host without an IPv6 loopback
it says so, with the commands that add one, and exits 2.
`srm_cfg.py --serial-address ADDR` (`none` for no `address` key) and
`--nic-udp-host ADDR` make the same machines by hand.

`boards_check.sh <alphabox> <label> [board ...]` is the gate for a change to
a shared board or chipset file, which `srm_run.sh` (the ES40 only) cannot
see. It boots the boards one after another on ports 21600 and up, writes
`$ALPHABOX_WORK/runs/boards-<label>/<board>.log` (normalised, so two labels
diff) and the emulator's `%SYS-W-`, `%SYS-E-` and FAILURE lines, and exits
0 only if every board reached its prompt. The machines that ship only an
update utility (DS20L, ES45, DS25, DS15) first run it to install their
console into the flash, as on a real machine. `boards_check.sh --diff A B`
compares the command output of two runs. A board passes only if the
emulator also exits with status 0. After the boards, the EV7 boards among
them are booted again for `marvel_init_check.sh` (ports 21612 to 21614,
`<board>-init` lines; `BOARDS_INIT=0` skips it): `init` restarts a Marvel
console's secondaries, which the boot alone never exercises.
`BOARDS_EV7_CPU` gives the EV7 boards, in both scripts, another processor
class than `ev7` (`ev7z`, `ev8`), and with `ev8` `BOARDS_EV8_TPUS` each
chip's `tpus`: the scripts then want chips x TPUs processors in `show
config`, `show cpu` and the HWRPB ([ev8.md](platforms/ev8.md), S4).
`BOARDS_SPEED` sets every processor's `speed` in both scripts (default
`1000M`): `BOARDS_SPEED=1300M BOARDS_EV7_CPU=ev7z` is the real ES47 7/1300
whose captures are in `test/platforms/es47/`.

`snap_roundtrip.sh <alphabox> <label> [board ...]` checks that a machine's
state survives a snapshot. For each board, `boards_check.sh` boots it, runs
its commands and saves it at the prompt (`SIGUSR1`); the emulator then
restores that file and saves it again before anything runs
(`ALPHABOX_RESTORE_SAVE`, [headless.md](headless.md#snapshots)), and the two
files must be the same byte for byte. The one exception is a field that
follows the host's clock, which runs on between the two saves: the ALi's
8254 counts and OUT bits, listed in the script with why. Where the files
differ, `<board>.cmp` names the part (memory, system, chipset or a
component and its class) and the offsets in it, from the map
`ALPHABOX_SNAPSHOT_MAP` writes. Last, the emulator restores the first file
again, the console is woken with a carriage return, and the same commands
must print the same output. All twelve boards run by default. On an EV7
board the memory array spans every processor's memory, 16 GB apart, up to
2^40 bytes, and its state file (version 2.5; 2.4 on the other boards) keeps
only the processors' memory, so the save and the restore do not touch the
holes. Files of versions 2.2 and 2.3 still restore, without what 2.4 added:
which component asserts which interrupt line, and a Marvel's CMM (its ports,
memory, TOY offset and NVRAM image).
Output goes to `$ALPHABOX_WORK/runs/snap-<label>/`, the boot to
`boards-snap-<label>/`.

`refusal_check.sh <alphabox> <label>` checks what the emulator must refuse
at once, with a message and a non-zero exit status, in place of starting a
machine that is not the one asked for: `ALPHABOX_RESTORE` of a file that is
no state file, is missing, or has a version this build does not read (each
used to cold-boot in silence); a card on a hose a DS20E or DS20L does not
have; a Permedia 2 with `memory = 6` (skipped on a build without SDL3); a
subcommand that does not exist; `alphabox run` where there is no
configuration file; answers `alphabox configure` cannot take (no date for
a fixed time, a date that is none, a size that is none); a console image
file that is missing, that never decompresses, or that is longer than the
memory above its load address. It also drives the serial port's BREAK
menu over telnet (`REFUSAL_PORT`, 21780): a save that cannot be written, a
load of a file that is no state file, and a load of a state file cut off
after its header must each say so on the terminal, and the console must
still answer afterwards. A case whose emulator is still running after
`REFUSAL_TMO` seconds (300) has accepted what it should have refused, and
fails. `REFUSAL_ONLY=<case>` runs one case. Output goes to
`$ALPHABOX_WORK/runs/refusal-<label>/`.

`guests_check.sh <alphabox> <label> [guest ...]` is the gate for a change
that only a guest exercises: input, timers, disks, video, USB, sound,
floating point. It boots each guest from an APFS clone of its image (never
the original), on ports 21950 and up, and waits for a marker with a timeout.
The Windows guests (`w2k`, `w2k-beta`, `xp64`) must reach a desktop with a
taskbar and no dialog; for `w2k` the taskbar clock is also read, by
matching the font's glyphs against a table in the script, and must be
within 5 minutes of the host's time (a clock it cannot read is reported,
not failed). Windows keeps local time in the TOY and corrects it itself on
the first boot after a daylight saving change, so when the host's UTC
offset differs from the one it had when the image was last written, the
run starts the TOY at the old offset (`timezone = "local+60m"` for an image
from the summer booted in the winter), as a battery clock would have kept
it. `vms-es40`, `vms-es47` and `linux` log in on the serial
console and run commands (`SHOW TIME`, `uname -a`, a C program compiled
and run), `arc` waits for the AlphaBIOS menu, which it reads with
tesseract (without it `arc` fails), and `netbsd` for the installer's
menu. It writes
`$ALPHABOX_WORK/runs/guests-<label>/<guest>.png` (the last frame),
`<guest>.log` (the console) and `<guest>.warn`, and exits 0 only if every
guest passed. A whole run takes about 15 minutes. `GUESTS_EV7_CPU` boots
`vms-es47` and `linux-es47` on another processor class than `ev7` (`ev7z`,
`ev8`; with `ev8`, `GUESTS_EV8_TPUS` sets each chip's `tpus`, and SHOW
CPU and Linux's "cpus active" must count every TPU), `GUESTS_ES40_CPUS`
boots `vms-es40` and `linux` on that many EV68s (1 to 4, default 1; SHOW
CPU and "cpus active" must count them), and
`GUESTS_EXTRA_CMDS` gives `vms-es47`, `linux-es47` and `linux` more commands (separated
by `;`) before they shut down; the Linux guests read their date after
them, since it is compared with the host's clock.

Four more guests run only when named, so the default run stays short:
`vms-ds20e`, `vms-ds20`, `vms-ds10` and `vms-ds20l` boot the same
OpenVMS 8.4 disk on those boards, each with its own console, IDE place
and processor count (2, 2, 1, 2). Each logs in, runs `SHOW CPU`, reads
`F$GETSYI("HW_NAME")` and the active CPU count, copies
`SYS$BASE_IMAGE.EXE` with BACKUP (a DMA exercise) and compares the copy
with `DIFFERENCES` (no differences allowed), runs `SHOW ERROR` (no device
with errors) and shuts down. Run them after a change to the Tsunami
chipset code, the board rows or the chip revisions, which an operating
system may read and act on: `guests_check.sh <alphabox> <label> vms-ds20e
vms-ds20 vms-ds10 vms-ds20l`. The DS20L's console is the one its update
utility wrote into `lab/ds20l-lfu/flash.rom`.

#### Guest clocks

`clock_drift.sh <alphabox> <label> <guest> [minutes]` measures how a
guest keeps time: `vms-es40`, `linux` or `w2k`, configured, booted and
logged in by `guests_check.sh`'s own code (it sources that script). After
the login it reads the guest's clock five times in a row (`DRIFT_READS`),
again a minute later and again after `minutes` (`DRIFT_MINUTES`, 20 by
default):

- OpenVMS: `WRITE SYS$OUTPUT F$TIME()`, the time `SHOW TIME` prints, to
  the hundredth; `SHOW TIME` itself is logged beside it.
- Linux: `date +%s.%N`. The Linux reading also takes the timer's count in
  `/proc/interrupts`, so the rate of the interval timer the guest takes is
  measured over the first minute and over the run, against the HWRPB's
  `timer frequency` in `/proc/cpuinfo`; and it logs the cycle frequency,
  the clocksource and what the kernel said of its cycle counter.
- Windows 2000: `echo %TIME% > COM1` typed into a command window through
  the key pipe, with `serial0` moved to a telnet port, to the hundredth.
  When nothing arrives on the port the command window is read from the
  screen instead, with tesseract. Neither works yet: the RC2 image's COM1
  gave nothing, and tesseract misreads the console's raster font, which
  shows the time plainly (18:13:44.21 read as "18 213=44_.21"). Matching
  its glyphs exactly, as `guests_check.sh` reads the taskbar clock, is the
  next step.

The offset of a read is the guest's clock minus the host's when its line
arrived on the serial port; a reading is the mean of its reads, and their
spread is the resolution the run actually had. The drift is the change of
the offset between the first and the last reading, per hour of host time,
and the run passes when it is within `DRIFT_BOUND` (2 s per hour). The
host's load average is noted at each reading. The host's monotonic clock
is kept beside its wall clock: a run in which they part by more than a
second (the host slept, or its clock was set) or whose last reading came
more than a minute late ends `RERUN`, not PASS or FAIL. Before it starts,
the host needs memory pressure level 1, under 17.5 GB of swap in use and
over 4 GB free (`DRIFT_SKIP_HOSTCHECK=1` skips the check). Output:
`$ALPHABOX_WORK/runs/clock-<label>/<guest>.txt` (the result),
`<guest>.chat` (the readings), `<guest>.log` (the console). Run one guest
at a time, with `GUESTS_PORT_BASE` set when other runs use the default
ports. `DRIFT_DUTY=<run_ms>:<stop_ms>` stops and continues the emulator
(SIGSTOP, SIGCONT) from the first reading on, so it runs `run_ms` of every
`run_ms + stop_ms`: a host that gives it that share, the same every run,
without loading anyone else's work.

The measurements of 2026-10-26, on the AArch64 JIT lane, the ES40 with one
EV68 at 833 MHz (two at 800 MHz for Windows); "main" is `2c4f8df`, "fix"
the same with `3a0b44f` ([cpu-fidelity.md](cpu-fidelity.md), "Guest
time"). Load is the host's one-minute load average at the first, the
one-minute and the last reading; the spread is the largest difference
between the five reads of one reading, the resolution the run had.

| Guest | Binary | Share of the host | Minutes | Load | Spread | Drift | |
| --- | --- | --- | --- | --- | --- | --- | --- |
| OpenVMS 8.4 | main | the shared host's | 20 | 28.9, 12.0, 9.1 | 0.008 s | -67.2 s/h | FAIL |
| OpenVMS 8.4 | main | the shared host's | 10 | 3.3, 26.2, 5.6 | 0.148 s | -0.05 s/h | PASS |
| OpenVMS 8.4 | main | 58% (`DRIFT_DUTY=30:20`) | 10 | 6.7, 4.6, 7.3 | 0.266 s | -644.6 s/h | FAIL |
| OpenVMS 8.4 | fix | 58% (`DRIFT_DUTY=30:20`) | 10 | 5.5, 4.5, 6.4 | 0.034 s | -0.10 s/h | PASS |
| Linux 7.0.1 | fix | the shared host's | 20 | 7.0, 10.8, 24.6 | 0.028 s | +1.54 s/h | PASS |
| Windows 2000 RC2 | fix | the shared host's | 20, 6 | 48.4, 16.5, 46.6 | | not read | RERUN |

- Windows 2000 reached its desktop with the taskbar clock on the host's
  minute both times, and the command window showed `%TIME%`, but neither
  reading path took it (above): no drift figure yet.

With every processor keeping its own interval timer (2026-10-28,
[cpu-fidelity.md](cpu-fidelity.md), "Every processor keeps its own
interval timer"), the same guests on the shared host, ten minutes each,
`GUESTS_ES40_CPUS` setting the processors (`lab/runs/clock-tick-*`):

| Guest | Processors | Load | Spread | Drift | |
| --- | --- | --- | --- | --- | --- |
| OpenVMS 8.4 | 1 | 16.4, 12.2, 25.8 | 0.008 s | -0.057 s/h | PASS |
| OpenVMS 8.4 | 2 | 14.7, 20.0, 14.5 | 0.008 s | -0.086 s/h | PASS |
| Linux 7.0.1 | 1 | 56.0, 78.4, 152.8 | 0.117 s | +0.778 s/h | PASS |
| Linux 7.0.1 | 2 | 118.0, 105.5, 131.6 | 0.188 s | +0.098 s/h | PASS |

The time of day comes from processor 0's ticks either way. Linux's timer
(the count in `/proc/interrupts`) ran at 1023.88 Hz over its run on one
processor and 1023.63 Hz on two, at those loads, against the HWRPB's
1024.

- The first OpenVMS run lost 22.5 s in twenty minutes on an unthrottled
  emulator while the host's load ran from 9 to 30: processor 0's thread
  starved, the interval timer's backlog passed a second and was dropped.
  The second, mostly at a load of 3 to 6, dipped by 0.3 s while the load
  was 26 and repaid it (`ALPHABOX_IRQSTATS`: 4819 ticks in one five
  seconds, 5490 in the next). The 58% runs are that, made the same every
  time.
- Linux keeps time by jiffies (`jiffies` is the clocksource: the kernel is
  an SMP build, which registers `rpcc` only on a uniprocessor). Its
  interval timer ran at 1023.987 Hz over the first minute and 1023.980 Hz
  over the run, against the HWRPB's 1024.00: 19 parts per million slow,
  0.07 s an hour. The +1.54 s/h is the kernel's own: on Alpha `USER_HZ` is
  1024, so `TICK_USEC` rounds 976.5625 us up to 977 and NTP's base second
  is 1.000448 s, +1.61 s/h, which a real ES40 shows too. The emulator's
  part is the -0.07.
- Linux also printed "HWRPB cycle frequency bogus, and unable to estimate
  a proper value!": `validate_cc_value`'s table of speeds per processor
  starts the EV68CB at 1 GHz, so at 833 MHz it throws its own estimate
  away and keeps the HWRPB's 833333333 (with the jiffies clocksource it
  does not time anything by it).

The firmware's calibration, with `srm_probe.sh` (HWRPB at physical 2000h:
`e -q pmem:2068` is the interval clock frequency times 4096, `pmem:2070`
the cycle counter frequency):

| Board | `speed` | Start line | `show config` | HWRPB cycle frequency | HWRPB interval clock |
| --- | --- | --- | --- | --- | --- |
| ES40 | 667M | 667 MHz | 666 MHz | 666666666 Hz | 1024 Hz |
| ES40 | 800M | 800 MHz | | | 1024.0 to 1024.6 Hz at the prompt (`ALPHABOX_IRQSTATS`) |
| ES40 | 833M | 833 MHz | | 833333333 Hz (Linux's `/proc/cpuinfo`) | 1024.00 Hz, 1023.98 measured |
| DS20E | 500M | 500 MHz (banner) | 500 MHz | 500000000 Hz | 1024 Hz |

The console measures a cycle time in whole picoseconds: 667 MHz is 1499.25
ps, taken as 1500, so the HWRPB says 666666666 Hz for a counter that runs
at 667000000, 500 ppm apart (833 MHz: 1200 ps, 400 ppm). A guest that
times by the HWRPB's frequency and the cycle counter sees that much
error; Linux would estimate its own, if it accepted the part's speed. A
`speed` that is a whole number of picoseconds (500M, 1000M, or 666666667
and 833333333 written out) has none.

Under a starved thread the console's own speed calibration was wrong,
before the fix and after, since its cycle counter followed the host while
the ticks waited for the thread: at 800 MHz with a 60% share from power on
it printed 962 MHz before and 654 after, at a 25% share 1923 and 1042.
Unthrottled it prints 800 with both. Since the cycle counter keeps to the
interval timer (2026-10-28, [cpu-fidelity.md](cpu-fidelity.md)) it prints
the configured speed down to a 2% share: 833 MHz in every run at 833M.

### Configuration

| Tool | Purpose |
| --- | --- |
| `cfg_corpus.py` | The configuration parser and rules, without starting a machine: every `.cfg` in the repository, the cases in `test/config/valid/`, the `srm_cfg.py` machines of every board, and what `alphabox configure` writes for every board and for each `test/config/configure/*.answers`, against their resolved trees in `test/config/golden/`; and the malformed files in `test/config/malformed/` (plus generated ones), each of which must be refused with an error naming its file, line and column. |

`cfg_corpus.py build/alphabox` prints PASS or FAIL per case. It uses
`alphabox run --dump-config` ([configuration.md](configuration.md)), so it
needs no ROM and takes seconds. A change to a golden file is a change of
behaviour: regenerate them with `--update` only when that is the intent,
and say why in the commit. The golden exit statuses are those of a build
with SDL and pcap; on another build only the trees are compared.

`srm_probe.sh` takes its variants from the environment:

- `CPUS=`, `MEMBITS=`, `PLATFORM=` and `ROM=` pick the machine and firmware;
  `CPU=<class>` the processors' row, for one the board takes besides its
  own (`CPU=ev8` on the ES40, an Alphabox construction).
- `SCSI=<class>`, `IDE_CFG=<file>` and `FLOPPY=<image>|halt` add drives.
- `NIC=<class>` adds a NIC; `NET_PEER=<nic port>:<peer port>` puts it on a
  UDP link to `net_peer.py`, so `boot eia0`/`boot ewa0` runs a full network
  boot.
  `NAT=1` with `NIC=` instead puts it on the NAT back end (libslirp) with a
  CALL_PAL HALT image as `boot.img`; type `set ewa0_protocols bootp` before
  `boot ewa0`.
- `EXTRA_CFG=<file>` adds any configuration: bridges, more devices.

### CPU and JIT correctness

| Tool | Purpose |
| --- | --- |
| `JIT_VERIFY` build | Every compiled block re-run by the interpreter and compared. A clean SRM boot is ~130 million blocks. |
| `ALPHABOX_JIT_SHADOW=1` on a JIT build | The shadow check: the block a production build runs (inline memory probes, probe reuse, pins, exits), which a `JIT_VERIFY` build does not compile, run after the interpreter from the same registers and memory and compared. A clean SRM boot compares ~94 million blocks. `test/tools/shadow_check.sh <binary> <label>` runs it on an SRM boot (at 1 and at 2) and on the oracle, and passes when blocks were compared and none differed; a Windows 2000 boot compares ~790 million ([headless.md](headless.md)). |
| `ALPHABOX_JIT_FPTEST=1` on that build | The JIT's inline IEEE operations checked over 8.5 million cases. |
| `alphabox_fptest` (built with every lane; `ctest` runs it) | The interpreter's IEEE and VAX operate instructions without a guest, about 20 million cases: IEEE results and flags against the host FPU in every rounding mode, VAX results against an exact model, hand tables from the manuals, and the same routines as they were at the commit `ALPHABOX_FP_BASELINE` names. Each difference from that baseline must be one of the intended changes listed in `test/fp/fp_test.cpp`. The 21464's paired single (`cpu/AlphaCPU_paired.cpp`), 7 million cases more: each half against the model of its scalar S instruction, the host FPU in every rounding mode, the halves' exceptions ORed; the bit manipulations; every function code's decode, OPCDEC and FEN. |
| `test/cpu/cpu_oracle.py` | Instruction conformance against the Architecture Reference Manual and the 21264 HRM, no firmware: about 20,000 results from 16,500 cases (integer operate, CMOV, the /V traps, loads and stores, BWX, CIX, MVI, LDx_L/STx_C, branches and jumps, the FIX moves, OPCDEC, CALL_PAL, user mode, the EV8's additions, and the JIT groups), each from the interpreter and from compiled code, on any processor row (`--cpu`). A second per lane (below). |
| `smc_test.sh`, `smc_image.py` | A guest that rewrites its own compiled code: the emulator halts if the change was seen, hangs if the stale block ran. A second image patches with one unaligned store that crosses from a 256-byte line without code into the loop's; under the audit (`ALPHABOX_JIT_NOPFLUSH=2`) it must halt with nothing reported. |
| `bench_image.py` | A bootable image from a list of instruction words. |
| Bring-up traces | `ALPHABOX_TRACE_UNKNOWN`, `_CALLS`, `_I2C`, `_MP`, `_FLASH`, `ALPHABOX_DUMP_MEMORY`: what a firmware asked for and did not get ([headless.md](headless.md)). |

`JIT_VERIFY` finds disagreements between the JIT and the interpreter, not
disagreements with the architecture; for those see
[cpu-fidelity.md](cpu-fidelity.md).

#### The instruction oracle

```
test/cpu/cpu_oracle.py <alphabox-binary> [label] [--cpu ROW] [--port N] [--group G] [--passes N]
```

The expected value of every result comes from the manuals, not from the
interpreter: `test/cpu/aarm.py` is the Architecture Reference Manual's
pseudocode for each instruction, and the cases (`test/cpu/cases.py`) cite
the HRM wherever the 21264 decides what the manual leaves open (a load to
R31 takes its DTB miss, an operate into R31 is retired without executing
and so never traps).

- **The image** (`test/cpu/image.py`) replaces the console firmware: it is
  written as the decompressed console the emulator loads, so nothing is
  booted. A small PALcode of its own sets up the processor (kernel mode,
  interrupts masked, the KSEG superpages, PALshadow registers), records
  every exception it takes in a trap record and resumes after it, and
  serves a few CALL_PALs (FPE on and off, user mode and back, and the
  JIT cases' interrupt, I_CTL, PALshadow and IC_FLUSH services). The
  results go out over COM1, which the tool reads; `exit_on_pal_halt` ends
  the run.
- **More than one image** **[decision]** (2026-10-28, before EV8 S8).
  An image's code area is 736 KB (`image.CODE_PA` to `CODE_TOP`), inside
  the 2 MB that the decompressed-console loader reads, and the EV8 rows'
  groups had filled 721 KB of it (`ev8n`; `ev8` 672 KB). So a group may
  name an image of its own (`cases.IMAGE_OF`; the first otherwise), and
  the tool builds and boots each image in turn, with the same
  configuration and checks, and counts their results together (a run
  directory of its own, `image<n>`, inside the run's). Each image has its
  own literal pool, tables and harness results (one more "traps in the
  pass" result per image), and a group in another image sets up what it
  needs itself (VEN, for Tarantula's). Of the choices this one moves
  nothing: the first image keeps every group it had, laid out exactly as
  before (the image built for each row is byte for byte main's, checked
  at 98a1816), where moving `CODE_TOP` would have moved the pool, the
  trap record and the scratch pages under every case and every boot-image
  script that uses them. On 98a1816 the verdicts and counts of every row
  (`ev68cb`, `ev7`, `ev8`, `ev8n`) were main's on the interpreter, JIT,
  JIT_VERIFY and x86-64 lanes, and with groups `simd` and `paired` put in
  a second image on purpose `ev8` gave the same verdicts, one PASS more
  (the second image's harness result).
- **Both engines in one run.** Every case runs 20 times. The first pass
  is stored apart: it is always interpreted, and on a JIT lane the last
  pass is compiled code (the default compile threshold is 16; a
  `JIT_VERIFY` build compiles at once and reports over 1,000,000
  compiled-block executions in a run). `ENGINES DIFFER` lists the cases
  whose two passes disagree.
- **Every case is a block.** The JIT records a block from a dispatch to
  the first change of flow and does not record a span that a dispatch
  batch's budget cuts, so each case starts with a `BR` over one word
  (`image.Builder.block`; a `BR` to the next instruction does not end a
  recorded span). Without that a group was one straight run that the JIT
  recorded from wherever a batch ended, differently each pass, and the
  last pass ran 8% of the case words compiled; with it, 71% (the rest are
  the skipped words and what follows an instruction the JIT does not
  compile). `--no-blocks` gives the old layout.
- **The JIT groups** (`jitregs`, `jitbranch`, `jitfault`, `jitint`,
  `jitllsc`, `jitpal`, `jitmode`, `jitsmc`, `jitmisc`, `jitcall`, `jitxlate`;
  `test/cpu/jit_cases.py`)
  are shaped for the translator: all case registers live across chained
  exits and helper calls, branches that go one way while a block is
  recorded and the other way when it runs compiled, faults in the middle
  of a compiled block, an interrupt at the return from PALcode,
  LDx_L/STx_C split across blocks, PALmode blocks with and without the
  shadow registers, one block entered in two modes, code rewritten
  before an `IC_FLUSH`, and loads that reach the memory helpers'
  translation (an `M_CTL` write or a DTB fill empties the page cache
  first) on each superpage, a TB hit and miss, an access violation and a
  fault-on-read. A case that must behave differently while its
  blocks compile does so through an `edge` register, 1 in the first and
  the last pass only, which are the two checked.
- **Verdicts.** PASS is the manual's value. KNOWN is a documented
  divergence's value: the case names it (docs/cpu-fidelity.md, or a
  finding of the CPU or the JIT audit, CPU-nn or JIT-nn), and some apply
  to compiled code only. FAIL is
  anything else, and so is a trap no case expected. The exit status is 0
  when nothing failed. A KNOWN case that passes on both engines is listed,
  so that its entry is removed with the fix.
- **Cost.** Under a second per lane (about 1.2 s under Rosetta), in
  `$ALPHABOX_WORK/runs/cpu-oracle-<label>`, removed when the run passes.
  `--port` (or `$PORT`) picks COM1's telnet port; without one a free port
  is used. The results, about 550 KB (1.4 MB on the EV8 rows, with group
  `tarantula`), come back over COM1, which keeps
  only its newest 256 KB when its reader falls behind: a run that lost
  some (`%SRL-W-DROPPED`, a host too busy to read) is run once more, and
  fails if it loses some again.
- **Any processor row.** `--cpu` names the row (`ev68cb`, the default,
  `ev7`, `ev7z`, `ev8`, `ev8n`; `--list` shows them). The board is always the ES40:
  plain instructions do not depend on it, and the image replaces the
  console, so a row of another family runs there with the
  `ALPHABOX_CPU_ANY_BOARD` test hook ([headless.md](headless.md)), which
  the tool sets for every such row. The ES40 needs it for `ev8n` alone:
  it takes the EV7 family's rows as an Alphabox construction
  ([cpu-fidelity.md](cpu-fidelity.md)). The emulator's line for the row,
  `%CPU-I-CONSTRUCT` or (for `ev8n`) `%CPU-W-ANYBOARD`, is checked to name
  its part.
  Every row the oracle can run has the 21264's core, which its PALcode
  is written for, but `ev8n`, the 21464 on its own privileged interface:
  for it the image has an EV8 PALcode (`image.build_pal8`) with the same
  services, so the other groups run there as on `ev8`; the cases of the
  21264's PALcode interface (its PALshadow bank, I_CTL<SDE>, ASTs) are
  skipped (`rows.PAL21264`), and group `ev8n` (`test/cpu/ev8n_cases.py`)
  checks the 21464's: IPRs, HW_LD/HW_ST, modes and RET, the shadow
  registers, the entries, superpages, TB groups, 64 KB pages
  ([ev8-native.md](platforms/ev8-native.md), S11). Its cases run PALmode
  snippets through the PALcode's CALL_PAL 91 (`b.pal8_call`). The oracle
  runs `ev8n` with one TPU.
- **What is row-specific** is in `test/cpu/rows.py`: IMPLVER, the AMASK
  feature mask and so the extensions (BWX, FIX, CIX, MVI, prefetch with
  modify intent), whether an unused 18.xxxx code is a no-op
  (`cpu_family_unused_misc_is_nop`), its extensions (`cpu_model::ext`),
  and the instructions a row has beyond the 21264's (the EV8 row's CCB,
  CMOV2 and FCMOV2, which group `ev8` checks, and LDL_ARM, LDQ_ARM and
  QUIESCE, group `quiesce`; the 1C SIMD set and 07 paired single, groups
  `simd` and `paired`; Tarantula, `rows.TARANTULA`, group
  `tarantula`). The values are the
  manuals', as `src/cpu/CpuModels.cpp` gives them, and every run first
  reads that file and `CpuModel.hpp` and fails if the two tables differ,
  so a row added to the emulator is added to `rows.py` with it.
- **SKIP.** A case runs only where the row has what it needs: the
  extension of every word it emits (found from the words themselves),
  and what it asks for with `b.need()` (an encoding that must be unused,
  the 18.xxxx no-op rule); `b.part()` does the same for a span inside a
  case. Elsewhere the builder takes back everything the case emitted, and
  the run prints its results as `SKIP`, by reason: the EV8's instructions
  on the other rows (`rows.Own`), and on the EV8 row the cases that need
  those words to be unused (`rows.Unused`). The image's own code needs BWX
  (its printer stores bytes), so a row without it is refused. A case that
  may be skipped must not leave anything a later case relies on, and its
  setup belongs to it: a case that loads operands before `b.begin()`
  calls `b.start()` first.

A case is a few lines of `cases.py`: load operands with `b.load`, emit the
instruction, store each register or trap-record field to check with
`b.store` or `b.trap_check`, giving the value from `aarm.py` or the manual.
The registers R24 to R29 belong to the harness (checked after every
group); a case uses R0 to R23 and R30. A JIT case builds a sequence with
`jit_cases.Seq`, which runs the words through `aarm.py` to give the
expected registers.

**QUIESCE.** On a row that has it the oracle sets the quiesce timeout to
2^24 cycles (`ALPHABOX_QUIESCE_TIMEOUT`, [headless.md](headless.md)), and
group `quiesce` reads RPCC around each QUIESCE: one that slept took the
timeout, one that did not a few instructions. With one processor nothing
else writes, so an armed QUIESCE ends at the timeout. What other
processors and devices do is `test/cpu/quiesce_mp.py`'s:

```
test/cpu/quiesce_mp.py <alphabox-binary> [label] [--cpu ROW] [--port N]
```

two processors of the row on the ES40 (the same hook and image PALcode;
processor 0 starts processor 1 through the dual-port RAM's start word),
the timeout at 2^28 cycles. Processor 1 waits on a lock, as the 21464 IDS
writes the loop; processor 0 releases it 2^24 cycles later with a store,
then with a STx_C; then processor 0 sends an interprocessor interrupt;
then a sym53c810's SCRIPTS Memory Move writes the lock (DMA); then nobody
writes. Each wait must end before the timeout (the last at it), as many
delays as were released must have passed on processor 1's counter since
its first wait began, and `ALPHABOX_TRACE_QUIESCE` must count one wake-up
of each cause. The delays are added up, not checked one by one, because
on a loaded host a starved processor 0's counter runs ahead of the host's
clock while it catches up, so one wait can read long and the next short
([cpu-fidelity.md](cpu-fidelity.md), the cycle counter's bound); time
processor 0 loses outside the delays would not add up, so it spends one
delay before the first wait and nothing is measured after the timeout.
About a second. The Linux side is
`test/tools/es47_quiesce.py` ([ev8.md](platforms/ev8.md), "S3").

**The native EV8's TPUs.** `test/cpu/tpu_mp.py <alphabox-binary> [label]
[--port N]` boots one `ev8n` chip of four TPUs on the ES40 (the same hook,
the EV8 PALcode): every TPU must reset at PAL_BASE + 0xB00 with its own
TPU_ID, TPUs 1-3 parked with LDQ_ARM and QUIESCE until TPU 0 stores a start
address in their mailboxes, and each must read CPU_CNFG, a per-chip IPR,
as TPU 0 wrote it and VCTL, a per-TPU one, as its own. Under a second.

**The Marvel boards in 21464 mode.** `test/cpu/marvel8_mp.py
<alphabox-binary> [label] [--layout L] [--port N]` boots one image on the
ES47 (2 chips of 4 TPUs), the ES80 (8 of 4) and the GS1280 (16 of 2) with
`ev8n` processors, on the board rows and with no hook (the image is the
machine's `rom.decompressed`, [headless.md](headless.md)), its output on
the CMM's terminal through GIO. It checks GIO at 32 bits and its clock,
the terminal echoing a character the tool types, the register windows at
ipe8 and through Linux's KSEG form, each chip's memory at its PID's base,
CPU_BASE, R_WHOAMI and R_ROUT, an IPI to each TPU waking it alone (from
QUIESCE or a loop), the timer's tick per TPU, the interrupt queue's four
entries and an IO7 interrupt (a sym53c810's SCRIPTS INT) refused by the
full queue and resent, and that three configurations are refused for
their reasons ([ev8-native.md](platforms/ev8-native.md), S11b). About
1030 results, a few seconds; `test/unit/marvel21464_test` is the map and
topology without an image. Each wait of TPU 0's for another TPU, a device
or the typed character ends after a second of its cycle counter (two for
the character), which follows the host's clock while the processor runs
([cpu-fidelity.md](cpu-fidelity.md), "The cycle counter keeps to the
interval timer"): a bound in loop turns failed on a loaded host, where a
woken TPU was run after it ran out.

**The EV8 PALcode.** `test/cpu/pal8_test.py <alphabox-binary> [label]
[--port N] [--nada PATH]` builds the Alphabox PALcode for the native 21464
(`firmware/ev8/build.py`, which runs nada: `lab/tools/nada/nada` by
default, or `NADA`) and boots it on the ES47 in 21464 mode (2 chips of 4
`ev8n` TPUs) with a test program in the console's place, its output on the
CMM's terminal. It checks the reset and parking of every TPU, the start of
each secondary through the HWRPB's RXRDY as Linux starts one, the DTB and
ITB fills through the virtual page table and the double miss, every OS
entry with its arguments and frame from kernel and user mode (entMM for
the TB faults, DFAULT, IACV and BAD_JUMP_IVA; entIF, entArith, entUna,
entSys; entInt for the interprocessor interrupt, the timer, two IIDs put
into the interrupt queue and a sym53c810's interrupt ended by the
PALcode), every CALL_PAL against its ARM page (swpctx, tbi, wtint and
cserve's TOY among them), the halts with their records and message, and
each TPU's impure area ([ev8-native.md](platforms/ev8-native.md), "S12a,
phase 1" and "phase 2"). About 2700 results in under a second;
`firmware/ev8/build.py` alone writes the `rom.decompressed` into
`lab/firmware-ev8/`.

**The EV8 console.** `test/cpu/console8_test.py <alphabox-binary> [label]
[--port N] [--nada PATH] [--only RUN,...]` builds the PALcode and the
console (`firmware/ev8/console.c`) and a test kernel,
`test/cpu/console8_kernel.c`, which nada links as an ELF where Linux's
vmlinux goes, and boots it through the machine block's `kernel`, `initrd`
and `cmdline` on the ES47 (2 chips of 4 TPUs), the ES80 and the GS1280 (8
of 4 each). The kernel reads what the console built the way Linux does
(`setup.c`, `smp.c`, `gct.c`, `core_marvel.c`, `mm/init.c`'s
`callback_init` and `switch_to_system_map`) and prints every value; the
script checks them against the ARM and Linux: the HWRPB field by field
through INIT_HWRPB and region 0, every slot, the memory descriptors at
N18's places, the GCT's IO7 nodes, the CTB, the CRB's map and descriptors,
GETC (a character the script types), PUTS and GET_ENV before and after
FIXUP and the kernel's own page tables, that no callback changes R2-R15,
R29 or SP, the zero page's command line and initrd (its bytes), the timer
the console started, every secondary started as `smp.c` starts it, and the
halt back to the console's prompt, where `show` and `boot` are typed. More
runs: `auto_action = "halt"` with a kernel of physical program headers,
no kernel, a GS1280 of 16 chips of 2 TPUs (processor numbers to 61, 64
HWRPB slots), and ten configurations the emulator refuses
([ev8-native.md](platforms/ev8-native.md), S12b). About 5000 results, a
few seconds a run.

**Idle EV8 processors.** `test/cpu/idle8.py <alphabox-binary> [label]
[--secs N] [--platform es47|es80|gs1280] [--chips N] [--tpus N]` boots
the same console and kernel with `idle=N` on the command line: every
processor idles as Linux's does (`wtint` at IPL 7, the interrupt at IPL
0) for N seconds (10 by default) of processor 0's ticks. It prints the
host processors the emulator keeps busy between the kernel's two marks,
and per processor the returns from `wtint` and the ticks per second and
the `ALPHABOX_TRACE_QUIESCE` counts. A measurement, not a check, and not
in the gate ([ev8-native.md](platforms/ev8-native.md), "Idle TPUs").

**The EV8's 1C SIMD set and paired single.** Group `simd`
(`test/cpu/simd_cases.py`) checks every row of
[ev8-isa.md](platforms/ev8-isa.md) 3.3 on the rows with `CPU_EXT_EV8`, in
the register and literal forms, a dozen instructions to a case, with the
expected values computed from the sheet: saturation in every lane at both
ends, PERMB8's selectors, the tree sums, VMINMAX's running pair, the shift
counts. Group `paired` (`test/cpu/paired_cases.py`) checks every row of 3.4
under every qualifier its class accepts: a sweep of results on pairs that
do not trap (the FPCR's status and disables set first), then cases with
the trap record, Fc and the FPCR for each exception per half, NaNs,
infinities, denormals, underflow and the disables, the estimates, PCVTFI,
the compares, FEN. Each half's expected outcome is the scalar S
instruction's, `test/cpu/sfloat.py` (exact arithmetic, the ARM and 21264
HRM rules, denormals and underflow included). Both groups check that the
other rows raise OPCDEC for the same words (`rows.NOT_EV8`, one SKIP
reason for all of them, as `rows.EV8` for the cases themselves), and that
the codes the sheet leaves free trap everywhere; the paired OPCDEC cases
run in batches of 32 words, the trap count theirs.

**Tarantula.** Group `tarantula` (`test/cpu/tarantula_cases.py`) checks
the vector extension of [ev8-isa.md](platforms/ev8-isa.md), section 4, on
the rows that have it (`ev8`, `ev8n`; `rows.TARANTULA`): VCTL and what
VEN = 0 does to every group, every VC instruction, every VV and VS
function in its register and literal forms at vector lengths 0, 1, 64 and
128 with and without the mask, a SETVL above 128, $vr31, the field rules,
and the FP functions' rounding modes, FPCR updates and trap. Its first
cases, the sheet's example words for opcodes 01 to 06, run on every row
and must raise OPCDEC (VEN is 0 outside the group's window, so the other
groups' OPCDEC cases of those opcodes hold on these rows too). The
expected values are the sheet's rules, and an FP element's the scalar
/SUI instruction's (`test/cpu/tfloat.py`, exact arithmetic with
fractions). Operands go in and results come out through memory, the
sheet's route: `t_fill` writes a register's 128 quadwords from a table of
64 to a buffer and loads them with VLOADQ, `t_read` stores one with
VSTOREQ and copies its elements to the results (both at vl 128 and vs 8,
put back after). Until S8 the group used a test hook for this,
`ALPHABOX_TARANTULA_PEEK`, retired with it ([headless.md](headless.md)).
On `ev8` VEN is set by a store to the VCTL CSR, which the ES40 answers;
on `ev8n` through the IPR, in PALmode.

```
test/cpu/tarantula_vv.py <alphabox-binary> [label] [--cpu ev8|ev8n] [--port N]
```

boots one processor of the row on the ES40 (the same hooks, the image's
PALcode) and runs four kernels, each against scalar code on the same
inputs in the same image: daxpy (VSMULT, VVADDT), a dot product in T and
quadword (VVMULT, VVMULQ, the sum by scalar code over the products), a
masked update (VSCMPGT, SETVM, VSADDQ under the mask, VVMRG) and a
strip-mined loop over 300 quadwords, SETVL giving each pass its length.
Values go in by the route the sheet gives (an index vector built from VC
and VS, then one element at a time with a one-element mask and VSMRG)
and come out by VSTOREQ. The image counts the elements that
differ; the script checks the counts, the scalar results against its own
computation, three passes of the loop and no exception taken. About a
second.

**Tarantula's memory instructions.** Group `tarmem`
(`test/cpu/tarantula_mem_cases.py`), the first group in the oracle's
second image, checks SM, RM and DRAINM ([ev8-isa.md](platforms/ev8-isa.md)
4.3, 4.5, 4.6, 4.8 and section 5) on the rows with Tarantula, and what
every other row does with the same words (OPCDEC; 18.5000 an unused
code; AMASK #8). It first checks VSTOREQ of registers no load wrote (a
broadcast, the iota built by VC and VS), then reads registers with that
route (`dump`) and fills them with VLOADQ (`fill`). Memory is known: a
2 MB load region above the image holds a function of each quadword's
address, written in the first pass, and before a store the cases set a
sentinel at, before and after each element's quadword of a 4 MB store
region, then read each element's quadword and sum the 384 around them.
It covers strides of 8, -8, 0, 24, -40, 136, 8200, -8200, 8184 and, under
a mask of every eighth element, 1 and -1; vector lengths 0 to 128 with
and without masks; gathers and scatters through a permutation, duplicate
indices (the highest active element's value remains) and the iota;
$vr31; instructions with nothing active; and every fault the sheet names
(UNALIGN, a kernel DTB miss, a page crossing through the DTB, user-mode
access violations, faults on read and write and a DTB miss, each on a
middle element), with the trap record and the registers and memory
unchanged. About 13,300 results on `ev8` and `ev8n`.

```
test/cpu/tarantula_mem.py <alphabox-binary> [label] [--cpu ROW] [--port N] [--iterations N]
```

boots two processors of the row (`ev8` by default, or `ev8n`) on the ES40
with the image's PALcode and a
DTB-miss handler of its own, which fills the DTB from a table and returns
to the faulting instruction, as an operating system's PALcode would,
taking a second TB entry first, as an EV7 PALcode's virtual page-table
fetch does. A VLOADQ over 128 pages (a stride of 8 KB + 8) must take 128
misses; one at a stride of 32 MB, whose pages share one slot of the TB
shadow, 128 too (the instruction keeps its translations for its restart;
without them it never completes, and the handler gives up after 5000);
a VSCATQ over 128 pages with page 64 absent must find element 0's
quadword unchanged when the page fault is taken, then write every
element. Then processor 1 sends processor 0 N messages (2000) of 128
quadwords, by VSTOREQ or STQ, WMB and a flag; processor 0 waits for the
flag, executes MB or DRAINM and reads them with VLOADQ; no element may be
wrong. About a second. On `ev8n` the counts are the same and the
interface is the 21464's: the EV8 PALcode, the miss at DTBM_SINGLE, each
entry written by the IDS's DTB writer block (DTB_TAG0/1, then DTB_PTE0/1
with VALID set) and the instruction restarted by RET through
DTBMS_RET_ADDR; CALL_PAL 90 is DTB_IM and VEN the IPR 0xAC. Each chip has
one TPU (`tpus = 1`), and processor 1, which the 21464's reset has already
started (N17, so the DPR's start byte finds it running), waits in the
PALcode's mailbox until processor 0 stores the image's entry there.

**A code change across processors.** `test/cpu/codepage_mp.py
<alphabox-binary> [label] [--cpu ROW] [--port N] [--iterations N]
[--polls K]` boots two processors of the row (default `ev68cb`) on the
ES40, the image's PALcode, and goes through N iterations (3000), each on
a page that no block was compiled from: the writer stores the old code
there from compiled code, so the page is cached as writable inline; the
executor calls it until it compiles, which makes it a code page and asks
every processor to drop that translation; the writer, in a run of K polls
(1024) with no backward branch, so no gated exit, stores the new code,
executes `MB` and sets a flag; the executor `IMB`s and calls the page,
which must return the new code. A second run under
`ALPHABOX_JIT_NOPFLUSH=2` must report no block whose source changed while
the code-page map said nothing was written. On 35b8e15 the old code ran
in most iterations on both back ends (JIT-05,
[cpu-fidelity.md](cpu-fidelity.md)). A `JIT_VERIFY` build and the
interpreter have nothing to show and must pass. A second or two.

### Performance

| Tool | Purpose |
| --- | --- |
| `perf_ab.py` | The only way a performance claim gets made (below). |
| `nt_bench.sh`, `ntbench/` | A real NT application benchmark, one section per JIT datapath, timed by the guest itself. |
| `nt_snap.sh` | The same benchmark resumed from a desktop snapshot instead of a cold boot. |
| `sect_mips.sh` | The guest's MIPS on one benchmark section, from the snapshot. |
| `cpu_bench.sh`, `bench_image.py` | How fast the emulator executes a loop of Alpha code, with no OS. |
| `boot_rate.sh` | How much guest code a Windows boot gets through, and when the desktop arrives; two arms of one binary. |
| `jit_profile.sh`, `jit_profile.py` | A host sampling profile of compiled code, mapped back to guest blocks and instructions. |
| `win_bench.sh` | Headless guest boot on a throwaway clone: final screenshot, host CPU use, per-CPU MIPS. |
| `win_workload.sh`, `win_workload.py` | Times a CPU-bound command inside a booted Windows guest. |
| `mips_summary.py` | Percentiles of the `JIT_STATS` throughput lines in emulator logs. |
| `test/vms/vms_dcl.py` | OpenVMS 8.4 on the ES40 booted from a clone, logged in and timed through a DCL workload. Wall-clock times on the host as it is: an estimate, not a `perf_ab.py` result. |

[performance.md](performance.md) says what bounds each workload. What each
tool needs to be read correctly:

- **`perf_ab.py`** runs two binaries, or one binary with
  `--env-base K=V` on the base arm. A runtime switch in one binary is how
  anything under ~10% per section is measured, since code layout alone
  moves a section by that much between builds.
  - N >= 2 interleaved rounds of `nt_bench.sh`, or with `--snapshot` of
    `nt_snap.sh run`.
  - Per-section medians with ranges and an overlap flag; identical computed
    results checked; hashes, HEAD and the method recorded.
  - `--expect section:pct` predictions are marked hit or miss.
  - It waits for a quiet host before each round and times a round again
    if anything else ran during it (`--busy-ok` times anyway, and the
    ledger says so).
  - Results are appended to `lab/results/ledger.md`.
- **`nt_bench.sh`** runs `ntbench/axpbench.c` (sections `alu branch call
  ldst stride fp byte div sort`), JScript under `cscript` and `makecab`
  LZX. The guest writes its numbers to `C:\NADA\OUT.TXT`, which the
  harness reads back with mtools: no keyboard injection and no framebuffer
  timing. It needs [nada](https://github.com/artur/nada) for
  `-t alpha-windows` (`NADA=<dir>`, default `~/Documents/proj/nada`) and
  `mtools`. The disk staging, Startup hook, shutdown helper and
  end-detection come from nada's own `run-ntalpha.sh` test script.
- **`nt_snap.sh`** `make` boots the install once and snapshots the
  logged-in desktop (`SIGUSR1` saves with all threads stopped;
  `ALPHABOX_SNAPSHOT`, `ALPHABOX_SNAPSHOT_EXIT`). `run` resumes it
  (`ALPHABOX_RESTORE`), types the run command into Start > Run and runs a
  benchmark section: DONE ~16 s after launch instead of a two-minute
  boot. The S3 card's registers, VRAM and mode decode have been in the
  file since 2026-09-19, so the resumed desktop draws and takes input.
- **`cpu_bench.sh`** reads the rate the processor reports for itself
  (`ALPHABOX_RATE`) over the loop's steady stretch. `BODY=` sets the loop
  length: long measures the translated code, short measures leaving one
  block for the next. Do not use a `JIT_STATS` build: its counters are
  part of what would be measured.
- **`win_bench.sh`**: the MIPS are only meaningful if the guest is busy. At
  an idle desktop the number is the guest's idle loop, and the host sits
  near 1% CPU, which is the tell.
- **`win_workload.sh`** is narrow: the `cmd` loop it usually runs is
  integer-only over a handful of code pages, so it cannot show the FP
  path, the address path or call overhead. Prefer `nt_bench.sh` for those.
- **`jit_profile.sh`** needs the `JIT_DISASM` lane and macOS `sample`.
- **`vms_dcl.py`** boots `$ALPHABOX_WORK/vms84/disk-installed.img` (an
  APFS clone, removed afterwards) on `guests_check.sh`'s `vms-es40`
  machine and times, in host seconds: `srm` (start to `P00>>>`), `boot`
  (`boot dqa0` to the end of startup), `username`, `login`, then each DCL
  step to its prompt: SHOW SYSTEM, a DCL loop (`SYS$MANAGER:LOOP.COM`), a
  MACRO-32 program, three BACKUP + DIFFERENCES of `SYS$BASE_IMAGE.EXE`, a
  BACKUP saveset of `SYS$LDR` and its listing, SPAWN (`--workload full`
  adds MACRO, LINK, SHOW MEMORY, SHOW DEVICE). `--env`, `--memory-bits`,
  `--shutdown`. The decompressed console is cached, so `srm` does not time
  the decompressor. A guest whose memory the host has paged out measures
  the host: two 1 GB guests on a host already swapping stopped making
  progress for minutes on 2026-10-22.

### Graphics

| Tool | Purpose |
| --- | --- |
| `vga_boot.sh` | SRM on a VGA console, window-less; reports the hashes of the frames the screen settles on. |
| `s3_bench.sh` | Times a directory listing scrolling in a Windows command prompt. |
| `d3d_check.sh`, `d3dcheck/` | Direct3D conformance on a Windows 2000 guest: the card's HAL against Microsoft's software rasteriser. |
| `radeon_me_dis.py` | An annotated listing of a Radeon CP micro-engine image ([radeon-microcode.md](radeon-microcode.md)). |
| `ppm2png.py` | Converts a frame dump to PNG. |

`vga_boot.sh` takes `CARD=s3|cirrus|mach64|permedia2|s3virge|radeon|tga`
and a `CHIP=` for the families with several parts; the known frame sets
are in the script header.

`s3_bench.sh` measures what a guest feels as a slow or fast card. With
`ALPHABOX_BLIT_STATS=1` the drawing engine reports its pixels, commands
and transfers. It writes the emulator's pid to `emulator.pid`: profile
*that* pid, since other emulators may be running on the host.

### USB, storage and sound

| Tool | Purpose |
| --- | --- |
| `usb_bench.sh` | USB storage throughput in Windows 2000, by the guest's clock; `FAULTS=` fires `usb:` fault tokens. |
| `usb_audio.sh` | The USB speaker in Windows 2000: plays a sound, captures the stream and compares it with the file. |
| `usb_snap.sh` | USB devices across a snapshot and a restore of a running Windows 2000. |
| `wav_compare.py` | Compares a captured WAV with its reference. |
| `cdb_test.sh` | The SCSI disk's and the 53C8xx's conformance test (`alphabox cdbtest`): status, sense, data and lengths of each command, SCRIPTS programs, and a USB storage device's Bulk-Only Transport lengths (a CBW that declares more or less than its command moves), with no guest. |
| `ide_test.sh` | The IDE controller's register-level test (`alphabox idetest`): task file, control block and bus master registers driven the way a driver does, with its own PRD tables in guest memory, no guest and no firmware. Each check cites ATA/ATAPI-6 or SFF-8038i. The same machine carries a CMD 649 and a 21143, and the groups after the IDE's own use them and the ISA DMA controllers: `dma-short-table` (a WRITE DMA whose table is short of the data, or never ends, aborts and writes nothing), `isa-dma` (a word access past the second controller's channel ports), `iack` (a quadword interrupt acknowledge acknowledges once), `nic-no-master` (a 21143 started with Bus Master Enable clear still stops), and `restore`, which saves the machine with a WRITE DMA in hand and the CMD 649's interrupt pending, runs the program again to restore it in a new process, and checks there that the command completes and the interrupt line follows its status read. |
| `marvel_toy_check.sh` | The Marvel boards' TOY takes the time a guest sets: `guests_check.sh` boots OpenVMS on the ES47, `SET TIME` puts 2 January 2022 into the CMM's TOY, and the offset from the host's clock that the CMM reports must be that date's. A few minutes; PASS or FAIL last. |
| `radeon_selftest.sh` | The Radeon's self-test (`ALPHABOX_RADEON_SELFTEST`, [radeon.md](radeon.md) "How it is checked"), with the engine on its thread and synchronous: 106 and 96 checks, no guest and no console firmware (the card's BIOS image in `$ALPHABOX_WORK/radeon-selftest/vgabios.bin`). A check that never ends is a failure: the run is stopped after `RADEON_SELFTEST_TMO` seconds. Three of its checks are the VGA core's and the card base's, which every card shares. |
| `selftest_check.sh` | The OHCI and virtio-blk self-tests (`ALPHABOX_OHCI_SELFTEST`, `ALPHABOX_VIRTIO_SELFTEST`, [headless.md](headless.md)) on the test machine at its console prompt, one `srm_probe.sh` run each: a tablet on the ALi function, and a `virtio_blk` with a 1 MB image made for the run. `PASS` or `FAIL` and the count of checks per test; a test that did not finish is a failure. The merge gate runs it with `refusal_check.sh` and `radeon_selftest.sh`. |
| `video_selftest.sh` | The Mach64's, the Permedia 2's and the ViRGE's self-tests (`ALPHABOX_VIDEO_SELFTEST`, [headless.md](headless.md)): one run a card with an empty option ROM made for it, no guest and no firmware; 7, 9 and 6 checks. A run that has not ended after `VIDEO_SELFTEST_TMO` seconds fails: an endless span walk is what several checks are for. The merge gate runs it with the other self-tests. |
| `win_storage.sh` | A storage controller (`CTRL=<class>`) with a FAT16 disk added to a Windows guest, which copies a file on it. |
| `fat_disk.py` | Builds and inspects small FAT16 test disks. |
| `aboot_disk.py` | A sparse disk SRM boots Linux from: boot block, BSD disklabel, aboot's `bootlx`, a `/boot` and a root partition ([linux.md](linux.md)). |

`win_storage.sh` checks the copy on the host; `BRIDGE=<class>` puts the
controller behind a PCI-PCI bridge, and `SHARE=<class>` adds a second
controller with a disk of its own four devices further along the bridge's
bus, where its interrupt pin lands on the same chipset input as the
first's, and runs the two copies at once.

`cdb_test.sh` builds an image disk, a read-only one, two RAM disks and two
CD-ROM drives (one empty) on a SCSI bus of their own and drives them the
way a host adapter does: arbitration, selection, IDENTIFY, the CDB, the
data, the status and COMMAND COMPLETE, plus the ATAPI form with no message
phases that the IDE and USB paths use. Each check compares the answer
with the standards (SCSI-2, SPC-3, SBC-3, MMC-3); a command that would stop
the emulator fails its check. A second part builds an ES40 from a
configuration with a 53C875 and a disk on its bus, writes SCRIPTS programs
to memory, starts them through the chip's registers and checks what the
Symbios data manual says they leave (selection, interrupts, SFBR, SBCL,
the timer, Memory Move). It takes a few seconds, needs no firmware, and is
the first thing to run after a change to `CDisk`, the SCSI bus or the
53C8xx.

### Device access records

| Tool | Purpose |
| --- | --- |
| `trace_diff.py` | Compares two `ALPHABOX_RECORD` files ([headless.md](headless.md)) stream by stream, one stream per device and processor. |

A record is the oracle for a change to a device the guests reach through
registers: run the same boot with the base and the changed build, with
`ALPHABOX_RECORD` naming the device, and compare. Give both the same
`time = "2026-01-01 00:00:00";` in `sys0` (`EXTRA_CFG=` for `srm_probe.sh`),
or the DPR's power-up time differs. The streams of the DPR, the flash, the
I2C controller and PCI configuration space then come out the same in every
run of one build, on one processor or four. The Tsunami's
registers also carry the interrupt path, which lands at a different place
in every run; leave it out with

```
trace_diff.py --ignore 'csr cpu\d+ [rw] cchip (80|200|240|280|2c0|600|640|680|6c0) ' base.txt head.txt
```

Each difference left is then a change in what the guest was told, with one
gap: the ignored registers are the interrupt path, so a "same" says nothing
about which interrupt lines were asserted when. The routing the console
programs is still compared (it is in configuration space); a change to the
line state itself, such as a shared input's wire-OR, needs a unit test and
a guest boot that exercises it. A device
that depends on nothing but its accesses (the flash, an EEPROM, the I2C
parts) can also be tested by replay: record it with `raw` in the list,
keep the part of the file that matters under `test/unit/data/` with `#`
lines saying where it came from and what was left out, and have its unit
test read it with `test/unit/AccessReplay.hpp`, feed the writes and check
every read. `flash_test` replays the ES40 console setting a console
variable, `i2c_test` the DS20E console's boot through its PCF8584. A fix
that changes what the device answers changes the record too: record it
again with the fixed build, and say so in the commit.

### Builds and helpers

| Tool | Purpose |
| --- | --- |
| `build_lanes.sh` | Builds every configured build directory and runs its unit tests (`ctest`: `test/unit/` and the FP differential); a lane whose tests fail counts as failed. |
| `build_revs.sh` | Builds every commit of a series in a worktree. |
| `keys_for.py` | Key tokens for a line of text. |
| `alphabox hvprobe` | Hypervisor.framework's mechanics measured on the host. |

`alphabox hvprobe` is not a script but a subcommand, built with
`-DALPHABOX_HVF=ON` (macOS on Apple silicon, JIT lane). It measures ID
registers, exit round trips and a stage-1 fault handled inside the VM, for
[hypervisor.md](hypervisor.md).

### Unit tests

`test/unit/` holds tests that build one device's source with the rest of
the machine stubbed out and drive it through its registers, as a guest
driver does. Each is an executable in every build directory, and `ctest
--test-dir <build>` runs them all.

| Test | What it drives |
| --- | --- |
| `kbc_test` | The 8042 keyboard controller, keyboard and mouse (`Keyboard.cpp`): ports 60h and 64h, host keys and mouse motion, save and restore. |
| `uart16550_test` | The 16550 UART model (`Uart16550.cpp`): the register sequences consoles and drivers make, against the data sheet's answers. |
| `irqlines_test` | The wire-OR of the chipset's interrupt inputs (`InterruptLines.hpp`): devices and functions sharing an input, from several threads at once. |
| `ispring_test` | The ISP1040's request ring pointers (`Isp1040Regs.hpp`): an in pointer at or past the ring's length is met within one turn. |
| `replacefile_test` | A file replaced all or nothing (`ReplaceFile.hpp`), as the Marvel boards' console NVRAM is saved: a write that fails leaves the file as it was. |
| `pcicfg_test` | The configuration space every PCI device inherits (`PCIDevice.cpp`): write masks, BAR and ROM sizing, access sizes, accesses past a function's 256 bytes, the state file. |
| `pcibridge_test` | The PCI-PCI bridge (`bridge/`), configured as the ES40 console configures one: the type 1 header, configuration cycles once the bus is numbered, the windows and what a master abort reads, the interrupt swizzle, the secondary bus reset. |
| `ethernet_test` | The frame check sequence a NIC with `crc = true` appends to a received frame (`Ethernet.cpp`): the CRC-32's check value, the four bytes least significant first, and the residue a receiver computes over frame and FCS. |
| `tarantula_state_test` | Tarantula's section of the state file (`cpu/Tarantula.cpp`): every register, vl, vs, the mask and VCTL read back; a file with no section (written before S7) restores nothing and leaves the file where it was; a truncated or damaged section is refused. |

### The original regression test

On Linux, `cd test/rom && bash test.sh` is the original firmware regression
test; it cannot pass on macOS (BSD `sed`). It deletes the tracked ROM files at
the end; restore them with `git checkout -- test/rom/` before committing.

## Verifying a change

A change is ready when:

1. **Builds:** every build configuration compiles (interpreter with SDL3,
   JIT, headless; see [building.md](building.md)).
2. **SRM:** `srm_run.sh` gives `diff clean` on each build, with
   `0 mismatches` on a JIT_VERIFY build.
3. **Storage:** for changes to the disks, the SCSI bus or the 53C8xx,
   `cdb_test.sh` passes.
4. **Graphics:** for graphics changes, `vga_boot.sh` reproduces the known
   settled frames. Run it alone: on a busy host the cursor phase can hide
   one of the two frames.
5. **Devices:** a device is checked against the real firmware or guest
   driver that uses it, not only against a reference model. The Cirrus
   blitter, for example, matched QEMU's model exactly and still dropped a
   blit that the Windows 2000 driver depends on.
6. **Speed:** a change made for speed is measured with `perf_ab.py`, on a
   workload that the change could actually affect. Under 10% on a single
   pair of runs is noise on a shared host.
   [performance.md](performance.md) says what bounds each workload. Several
   plausible optimizations have measured as no change at all, and saying so
   in the commit message is part of the job.

## Peripherals and open work

[peripherals.md](peripherals.md) lists the PCI devices the ES40 firmware
knows, what Alphabox emulates, and a suggested order for more.
[backlog.md](backlog.md) is the plan for what the machines' processors and
chipsets do not model yet.
