# How fast it is, and what that depends on

Alphabox is fast enough that the interesting question is no longer "is the
JIT working" but "what is this particular guest waiting for". This file
records what has been measured, how to measure it again, and which
workloads **cannot** be improved by making the processor emulation faster,
because something else bounds them. That last part saves the most time.

Every number here was taken on an Apple M-series host with the JIT build.
Absolute figures move with the host; the shape of the findings does not.

The first three sections are current. Everything after them is a dated
record: each section says when it was measured, and its numbers are of
their day.

| Part | Sections |
| --- | --- |
| Current | [What bounds what](#what-bounds-what), [Measuring it yourself](#measuring-it-yourself), [Where things stand](#where-things-stand) |
| Overall figures | [The numbers](#the-numbers), [What the JIT is actually doing](#what-the-jit-is-actually-doing) |
| The host's time and the guest's waits | [Where the host's time goes](#where-the-hosts-time-goes): helpers, the translation shadow, PALmode, instruction-cache flushes, the delay loop, the idle pacer |
| Emitted code, one binary at a time | [The per-block items](#the-per-block-items-measured-one-binary-at-a-time), [extended blocks](#extended-blocks), [the TB index](#the-tb-index) |
| Device traffic | [The device traffic, by address](#the-device-traffic-by-address) |
| The memory path and the registers | [Where the time goes on a CPU-bound guest workload](#where-the-time-goes-on-a-cpu-bound-guest-workload): the page-cache index, the second way and level, pins, the hot path, peepholes, probe reuse, a compact level 1 |
| Other bounds | [The cycle counter](#the-cycle-counter), [The drawing engine](#the-drawing-engine) |
| Reference | [Changes that did not pay off](#changes-that-did-not-pay-off), [What other emulators do](#what-other-emulators-do-here-and-what-they-gave-up-on) |

## What bounds what

This is the first thing to establish about any workload, before optimizing
anything for it.

| Workload | Bounded by | Faster CPU emulation helps? |
| --- | --- | --- |
| `cpu_bench.sh` (an Alpha loop, no OS) | the emulator | yes: this is the honest measure |
| A CPU-bound command in a booted guest (`win_workload.sh`) | the emulator, plus whatever the OS does around it | yes |
| Booting Windows to the desktop | the guest's own timed delay loops | **no** |
| Scrolling a console window (`s3_bench.sh`) | the drawing engine | **no**: see [the drawing engine](#the-drawing-engine) |
| An idle desktop | idle pacing (by design) | no |

The boot case is worth spelling out, because it looks like a CPU benchmark
and is not. A guest's device initialisation waits by spinning on the cycle
counter until real time passes. The emulator therefore sits at 100% of a
core for as long as the guest asked to wait, whatever speed it runs at:
making the emulator faster buys more spinning, not an earlier desktop.

A "MIPS" number taken from a booting (or idle) guest counts those spin
iterations and means nothing. (Since 2026-09-21 the dispatcher hands the
commonest of those loops its time instead: see
["The wait that did not have to be waited"](#the-wait-that-did-not-have-to-be-waited).
The rest of a boot is still paced by the guest's delays.)

## Measuring it yourself

All of these live in `test/tools/` and are described in
[development.md](development.md).

**`perf_ab.py` is the only way a performance claim gets made.**

- It runs two binaries, N >= 2 interleaved rounds of `nt_bench.sh`, and
  reports per-section medians with ranges and an overlap flag.
- It checks that every section computed the same result under both arms,
  and records both binaries' hashes and HEAD.
- `--expect section:pct` predictions are written down before the run and
  marked hit or miss after it.
- Within a round the arms alternate: odd rounds time base first, even
  rounds head first, so an effect of order (a warmer host, a cache,
  thermal state) does not fall on one arm only. Each round's order is
  printed and recorded in the JSON (`order`, `round_order`); results from
  before 2026-10-28 always timed base first.
- It waits for a quiet host (no build, no other guest, the 1-minute load
  average at most `--max-load`, by default three quarters of the logical
  processors) before each round, for up to four hours, and watches the host
  while the round runs: a round that anything else overlapped is thrown away
  and timed again, up to 24 times. `--busy-ok` times anyway and says so
  in the ledger. Under 6 GB free it waits for space the same way.
- Everything it measures is appended to `lab/results/ledger.md`; quote that
  file, not memory.

Each of those checks corresponds to a mistake that was actually made on
2026-09-19.

`--workload` picks what the guest runs:

- `axp`: the nada benchmark, one section per JIT datapath;
- `cab`: makecab, Microsoft's compiled LZX compressor;
- `js`: JScript under cscript (`int fp str arr obj`), Microsoft's
  interpreter DLL with its own allocator and garbage collector.

The last two are the real-code checks: a change that only the benchmark
likes is not a win. `js`'s sections are sized to ~3 s each. The same binary
against itself moved them by up to 1.3% (ledger row `js-drift`: int 2185,
fp 1515, str 3956, arr 2143, obj 1970 MIPS), so a `js` section needs more
than that to mean anything, whatever the overlap flag says.

The other tools:

- `cpu_bench.sh` with `bench_image.py`: translated-code throughput, no OS
  involved. Never on a `JIT_STATS` build.
- `win_workload.sh`: a CPU-bound command inside a booted guest, with
  `REPEATS=` to take a median and remove boot-to-boot variance, which is
  the dominant noise. Know its limits: the `cmd /c for /l` loop it usually
  runs is integer-only across a handful of hot code pages, runs at 100%
  native coverage with 2000-instruction chains, and so is *incapable* of
  showing pressure on the FP path, the block cache or calls. Conclusions
  drawn from it hold for it, and are not general.
- `nt_bench.sh`: a real NT application benchmark, one section per JIT
  datapath, where the guest times itself and the harness reads the numbers
  off C: afterwards. Use this when the question is which datapath costs
  what, rather than whether one number moved.
- `nt_snap.sh`: the same benchmark without the boot (below).
  `perf_ab.py --snapshot` uses it.
- `sect_mips.sh`: the guest's MIPS over one section's plateau, from the
  snapshot.
- `s3_bench.sh`: times a directory listing scrolling in a console window,
  and reports the drawing engine's own counters. It writes the emulator's
  pid to `emulator.pid` in its run directory: **profile that pid**, because
  other emulators may be running on the same host.
- `win_bench.sh`: boots a guest and reports MIPS, which are meaningful only
  while the guest is busy with real work.

**`nt_snap.sh`.** `make` boots the install once, stages the benchmark, and
takes a whole-machine snapshot with every thread stopped (`SIGUSR1`;
`ALPHABOX_SNAPSHOT_EXIT=1` exits right after, so the disk image is exactly
what the snapshot saw). `run` resumes it (`ALPHABOX_RESTORE`) and types the
run command into Start > Run. A cold boot was ~120 s of a ~165 s run; a
resume is seconds.

Nothing is written to C: behind the resumed OS, since that would corrupt
its cached FAT. So the benchmark files are staged before the snapshot, and
the run command carries its arguments.

Until 2026-09-19 the S3 saved 32 bytes of bookkeeping and no registers or
VRAM, so a resumed desktop drew nothing. Now the file holds:

- the VGA core, the VRAM and the S3's own state (the extended registers,
  the 8514 engine, the linear-window cache);
- the SVGA mode decode (bank registers, the colour-depth selects): derived
  state the write handlers keep outside the core, without which a resume
  drew a black 1280x480.

The derived timing, pitch and mapping are recomputed on restore, and the
render thread re-pushes the text font and redraws. First resume after the
change: the guest took the typed command and wrote DONE 17 s after launch.

**MIPS from the same runs.** In `--snapshot` mode `perf_ab.py` records
`ALPHABOX_RATE` every 0.1 s, finds each section's plateau, and matches it
to the section by length (the guest benchmark sleeps 300 ms before each
section). No separate runs are needed, and an A/B of both workloads takes
about 7 minutes.

### Practical notes, learned the hard way

- **Build-to-build code layout moves a benchmark section by 5-10% on its
  own** (see ["The shadow, and what a miss really cost"](#the-shadow-and-what-a-miss-really-cost)).
  So a change worth less than that is measured with a runtime switch in
  one binary, or not claimed. `perf_ab.py --env-base K=V` runs the base arm
  with the switch off and the head arm with the same executable.
- **A guest run that "did not reach the desktop"** is either a bugcheck or
  a timeout, and only the last framebuffer tells you which: convert it with
  `ppm2png.py` and look.
- **When comparing two builds, interleave the runs**: a difference of under
  10% on a single pair of runs is noise on a shared host.
- **Measure on an otherwise-quiet host.** It matters by about a per cent
  (see [The numbers](#the-numbers)); `uptime` before a measurement is
  cheap. A build that starts in the middle of a round matters far more:
  on 2026-10-20 another session's builds made two rounds of one binary
  take 16968 and 21632 ms against 10968, and the A/B read as "resolved"
  (ledger `alignfold-axp2`, since marked void). Checking before each round
  did not see them; `perf_ab.py` now watches during the round too.

### The switch names in the record

Several entries below quote an `ALPHABOX_*=0` switch that was added so a
change could be measured against itself in one binary. Once a change is
settled those switches are removed: an option nothing exercises is a
second code path nothing tests, and the measurement is recorded here
either way. The names are kept in these entries because they say how the
number was taken; an entry says when its switch is gone.
[headless.md](headless.md) lists the hooks that actually exist.

Gone on 2026-10-22, each collapsed to the path it measured as the default
(the JIT audit, JIT-11): `ALPHABOX_JIT_PEEP`, `_REUSE`, `_PIN16`,
`_PINSET`, `_PIN_SHADOW`, `_ADAPTPIN`, `_DPC_SLOTS`, `_DPC2` and
`_UNALIGNED`.

## Where things stand

The most recent figures in this file are those of late September 2026:
the per-section MIPS in ["Probe reuse"](#probe-reuse) and
["A compact level 1"](#a-compact-level-1-four-times-the-slots-in-the-same-4-kb),
and the last rows of
["Changes that did not pay off"](#changes-that-did-not-pay-off). Earlier
figures are superseded by them where they measure the same thing.
`lab/results/ledger.md` is the source for every `perf_ab.py` number.

What the record has settled:

- On CPU-bound code the emulator's time is the emitted code itself; the
  dispatcher, helpers and devices are a few per cent
  (["Where makecab's time goes"](#where-makecabs-time-goes-a-host-profile)).
- The emitted code runs 7-14 host instructions per guest instruction,
  where a native compiler emits ~1-1.5
  (["The map, ranked"](#the-map-ranked-2026-09-26)).
  Most of the gap is structural.
- On this core, instructions off the address and branch chains cost little.
  Removing them often measures as nothing, and only a measurement says
  which is which.
- Booting and idle are bounded by the guest's own delays, not by the
  emulator.
- The trace tier stays dormant, and since 2026-10-22 deleted
  (["The trace tier stays dormant"](#the-trace-tier-stays-dormant)).

Open, from the record: **the layout band as a lever** (not done). If two
builds of one file swing a section by 5-10%, some hot loop is
alignment-sensitive. Aligning the hot helpers and the dispatch loop to 64
bytes, and fixing the symbol order with a linker order file, would shrink
the band for every future comparison. Whichever layout produced the faster
ldst is then a free, permanent gain once chosen deliberately.

## The numbers

*2026-09-19 to 2026-09-22.* Later per-section figures are in the sections
from ["This round in MIPS"](#this-round-in-mips) on.

**Real guest code** (the NT application benchmark through the desktop
snapshot, JIT_STATS windows of 100M instructions, 2026-09-19 with the work
of that date landed): about **3000 MIPS** overall on one emulated CPU.
That is 4040 median on the alu loop, 2800-3500 on most sections, 2200-2600
on the slowest: roughly 1.35 host cycles per Alpha instruction on an M3
Max. The stats build is a few percent under production.

**A CPU-bound command inside Windows 2000**: a 15-million-iteration `cmd`
batch loop takes about 62 s (`win_workload.sh`, median of three). This was
the most representative number we had, because it is real guest code that
neither waits on real time nor draws anything.

**An idle two-CPU Windows 2000 desktop**: 3-6% of one host core.

**Coverage**: 96.6-96.9% of guest instructions execute as translated host
code; 3.8% of the time is interpretation. Coverage is not the bottleneck
and has not been for some time.

### Translated Alpha code in a tight loop

`cpu_bench.sh`, production build, 2026-09-22, per emulated CPU, each the
median of three runs:

| the loop | MIPS | spread over 3 runs |
| --- | --- | --- |
| 32 integer operates, pinned registers | **4603** | 0.2% |
| the same with a load and a store in it | **3315** | 6.3% |
| the same on registers the JIT does not pin | **1866** | 0.5% |
| 4 instructions, one block chained to itself | **7721** | 2.5% |

For scale, the ES40's own EV68 at 667 MHz did roughly 1300-1500 MIPS in
practice, and the fastest Alpha ever built, the EV7z at 1.30 GHz, about
10300.

**These are not comparable with the figures this file carried before
2026-09-22** (4200 and 3540, and 4300 and 4000 earlier in the month).
Those came out of a method that could not resolve them:

- The tool ran the image at two sizes and reported the difference between
  the two wall-clock times. A run is twenty seconds, of which seventeen are
  the firmware booting, so it was inferring a two-second signal from the
  difference of two twenty-second numbers.
- `srm_console.py` retried its telnet connect once a second, which
  quantised the rest.
- The same loop on the same binary read 3812, 4730 and 5229 MIPS in three
  sittings, and the loop was not varying at all: measured from inside,
  those same runs were steady to 0.6%.

The tool now reads the rate the processor measures for itself
(`ALPHABOX_RATE`, one clock read per 256 batches) and takes the run's last
steady stretch of windows, so a measurement is one run rather than a
subtraction of two.

What spread is left is real, and it is a *mode* rather than noise. A run is
steady from its first window to its last and lands on one of two rates:
the four-instruction loop runs at ~7720 or ~6260 MIPS, and the load/store
loop at ~3315 or ~3110. The 6.3% in the table is one run of three landing
low, not a measurement wandering. That is what a compiled block placed
differently in the code cache looks like, decided before the loop starts.
The tool prints the spread so it shows up rather than averaging away; a
spread above about one per cent is worth looking at.

**These were measured on an otherwise-quiet host, which matters by about a
per cent.** The first set of figures committed on 2026-09-22 (4560, 3302,
1889, 7632) was taken while a runaway script from the previous day's
session held a core at 100%. The same loop measures 4603 with it gone, and
the two do not overlap.

## What the JIT is actually doing

*2026-09-19.* From `JIT_STATS` on a Windows 2000 guest. Treat its *counts*
as reliable and its *time shares* as not: the instrumented build runs at a
fraction of the production speed, so its own counters are part of what it
measures.

- Chain length is a property of the **workload**, not of the engine. The
  same build gives 27 instructions per chain at 96.6% native while
  scrolling a console, where the guest traps to the drawing engine
  constantly, and **878 instructions at 99.7% native** running a CPU-bound
  command. Quote the one that matches the workload being discussed.
- **~80%** of those returns are cached-link misses, **18%** are computed
  jumps whose inline cache missed. The computed-jump cache hits only ~40%
  of the time.
- The link misses are **not** a fanout problem, and not a prediction
  problem either. Bucketing them by how many distinct successors the source
  block has gives `f1=690 sources / 811278 misses` with f2 through f5+
  exactly zero.
- Counting whether the successor was already in a slot gives **stale
  5766038 against new target 4378** on the scan-style exits, and **stale
  65889244 against new 163168** on the static exits (the AArch64 data
  links, which were not counted at all until the census below). 99.9% of
  link misses are the guard rejecting a successor that was right there. No
  larger or cleverer successor cache can address any of it.
- The mechanism is a **global** epoch counter that the link guard compares
  each successor's validation epoch against, so one bump invalidates every
  cached link in the engine at once.

**Which event bumps it is the part that was guessed wrong, and it changes
the conclusion.** Attributing every bump to its cause (the census printed
by `JIT_STATS`, and `ALPHABOX_TRACE_ICFLUSH=1` for the PC behind it):

| Cause | Bumps, Windows run | Bumps, 18 s SRM boot |
| --- | --- | --- |
| guest `IC_FLUSH` | 1692262 | 1830608 |
| address-space switch | 34876 | 2 |
| `tbis` | 19385 | 0 |
| `tbia` | 182 | 4 |

It is not the context switch. It is the guest's own icache flush, and in
the SRM boot **100% of 2.74 million of them come from a single PAL
instruction**: `77ff1310`, `HW_MTPR IC_FLUSH`, with four NOPs and a
`HW_RET` around it, the PALcode's IMB routine. On real hardware that costs
tens of cycles and nobody cared; here each one rejects the entire link
graph.

**And none of it touches the benchmark.** Those flushes stop before the
measured workload begins. Over the last hundreds of `JIT_STATS` windows of
a CPU-bound `cmd` loop the deltas are zero flushes, zero `tbis`, and about
two address-space switches per 100M instructions. Stale link misses fall
to ~1000 per 100M instructions. All of the staleness above is accumulated
while **booting**, which is delay-loop-bound and cannot speed up.

So the earlier "3% from disabling the address-space half" was measuring
noise plus boot. The ranked plan built on it (branch patching, an inline
lookup probe, a return stack, cross-page linking) targets at most the 3.4%
of dispatch in
["Where the time goes on a CPU-bound guest workload"](#where-the-time-goes-on-a-cpu-bound-guest-workload),
of which linking is a sliver.

The reverse-index implementation was kept in the tree behind a switch,
default off, until it became clear that an option nobody runs is a code
path nobody tests. It has been removed, and this entry is the record of
why. Every static exit is an epoch-guarded data link.

## Where the host's time goes

*2026-09-19.* A host profile (`sample`, 25 s, 1 ms) of the emulator while
the guest ran `nt_bench.sh`, counting only the busy thread (the other seven
are device and GUI threads asleep in `semwait`/`cvwait`):

| where | share |
| --- | --- |
| emitted JIT code | **~92%** |
| `jit_run`: the dispatcher, with the memory helpers inlined into it | ~5% |
| `FindTBEntry`: the TB lookup behind a page-cache miss | ~2% |
| `execute`: the interpreter | 0.4% |
| clock reads, interrupts, everything else | <1% |

No lock contention, no syscall cost, no helper hot spot: on this workload
`jit_read` and `jit_write` do not even appear as leaf frames. The guest CPU
thread is on a performance core. Forcing `QOS_CLASS_USER_INTERACTIVE` on it
(`ALPHABOX_CPU_QOS=1`, an experiment hook since removed) changed nothing
(-0.4%, inside the noise). **The remaining cost is the emitted code itself,
and nothing around it.**

How much code that is, from `JIT_REGPROF` on the same workload:

- **Real MIPS on real code: ~1400** on the instrumented build, ~1530 on the
  production build (scaling by wall time), against ~4300 for the
  self-looping `cpu_bench.sh` loop. The host is an M3 Max whose
  performance cores run at 4.05 GHz, so that is **2.9 host cycles per
  guest instruction instrumented, ~2.65 in production**.
- With ~10-12 host instructions per guest instruction on the executed path
  the IPC is about 4: high, but below what the core can sustain. So part of
  each guest instruction is serial latency on the address chain rather
  than pure instruction count. Fewer instructions will do most of the work;
  shortening the chain does the rest.
- **Memory ops are 36.6% of hot instructions**, and 28.9% of those follow
  an access through the same base register within 8 KB. Those are
  probe-hoisting candidates, the only technique here that takes the probe
  off the address chain entirely instead of shortening it. (Built later as
  ["Probe reuse"](#probe-reuse).)
- **Five hot registers are not pinned.** Ranked by executions times
  accesses, R25, R15, R28, R13 and R14 are each in the top sixteen at
  0.8-1.2 billion, and none has a host register, so every reference is a
  load or a store. The pin set was chosen from a Windows 2000 *setup*
  profile; this benchmark's compiler uses different registers.
- A fixed global pin set is workload-dependent by construction, and the
  callee-saved registers are all spoken for. Freeing `x20` and `x28` (the
  register-file and epoch bases, both reachable from `x19` with a merged
  hot struct) buys two more, and per-block allocation buys the rest.
  (Measured later, in
  ["What a pinned register is worth, and to whom"](#what-a-pinned-register-is-worth-and-to-whom):
  5-30% a section, and a fixed set only moves the gain between workloads.
  `x20` and `x28` were freed in
  ["Sixteen pins, chosen by what runs"](#sixteen-pins-chosen-by-what-runs).)
- The report's "93 bytes per instruction, execution-weighted" is **not**
  the executed path length: it weights each block's *whole* size, prologue
  and cold stubs included, by how often the block runs. The executed path
  is the 29-33 instructions per specimen in `lab/jit-disasm-sample.md`.

So the answer to "why is it this slow" has one part, not several: about
ten host instructions run for every guest instruction, on a core that
executes them as fast as it can.

Reaching an EV7z's 10300 MIPS would need about seven times fewer: roughly
one and a half host instructions per guest instruction, which is
native-compiler territory. That means register allocation across blocks,
no per-access probe on the common path, and blocks long enough that exits
stop mattering. Peepholes and the exit and access work above are worth
having and are worth perhaps a third in total; the rest is a different
kind of code generator.

### Helper time, measured

*2026-09-19.* `JIT_STATS` times every helper entry to return (callees
included) with the counter register and reports the share per window. On
`nt_bench.sh`, the whole benchmark: **8.8% of wall time inside helpers**,
distributed as

| section | helper share | per call | what |
| --- | --- | --- | --- |
| alu, branch, call, div | ~0.1% | | never miss the page cache |
| sort | ~5% | ~10 ns | bursty read + write |
| byte | ~9% | ~10 ns | many cheap misses over a 1 MB buffer |
| ldst | ~17% | ~10 ns | many cheap misses: read 11%, write 5% |
| stride | **~63%** | **~78 ns** reads | **PALcode's DTB-miss handler**: 19% of the window in the IPR helpers alone |

`stride` also makes 4.5M `HW_MTPR` + 4.4M `HW_MFPR` per 100M instructions.

Two different problems, then:

- `stride` pays for *slow* misses that go through PALcode. The lever is a
  host-side shadow of translations consulted before a miss is delivered,
  invisible to the guest while every invalidate is honoured.
- `ldst` and `byte` pay for *many* cheap misses: conflict misses in a
  64-slot direct-mapped cache. The fix there must tax misses only (a second
  way, or a second-level lookup in the cold stub), not hits, which is
  exactly what the hashed index got wrong
  (["Slicing an index"](#slicing-an-index-and-why-fixing-it-still-lost)).

Instrument note: the first measurement used `steady_clock` at ~15 ns a read
and reported 11.9%; three points of that were the clock. And the counter
the builtin reads runs at 1 GHz on this host though `hw.tbfrequency` says
24 MHz. The conversion is calibrated at first use rather than assumed,
because assuming it put every per-call figure out by 42x.

### The shadow, and what a miss really cost

*2026-09-19.* The shadow landed (`be4de87`): stride -75.8% (2,308 -> 558
ms), the whole benchmark -8.1%, results byte-identical.

The prediction had been -40%, priced from the helper share alone, and the
miss was informative. Of the 469 ms a stride window lost per 100M
instructions:

- **helpers were 49%**;
- the interpreter (the faulting load re-run, then the trap) 22%;
- dispatch 11%;
- the compiled PAL handler itself ~19%.

A path is priced from the `time-split` line, not from one counter. What is
left of stride is 98% inside `jit_read` at 47 ns a call, 3.7M calls per
100M instructions, with no TB miss and no interpreter: the 128-entry TB
scan when the per-page hint misses, which stride's eviction pattern
guarantees. (["The TB index"](#the-tb-index) replaced the scan.)

That A/B also said ldst +6.7%, sort +5.7% and byte -9.6%, none of them
predicted. The per-window census (windowed page-cache miss causes, helper
calls and per-call cost, TB-miss bails) found the steady-state windows of
ldst identical with and without the shadow. So the change was A/B'd again
**inside one binary**: `ALPHABOX_TB_SHADOW=0` (a switch since removed) on
the base arm, the same executable on both (`perf_ab.py --env-base`), three
rounds.

Result: stride -76.7%, ldst -1.8%, sort -2.9%, byte -1.0%, everything else
within +-2% and overlapping; -9.5% in total. The three unexplained numbers
were **code layout**: two different builds of the CPU file place the
interpreter's and the helpers' hot loops differently, and that alone moves
a section by 5-10% either way.

Rule from it: a section-level effect under ~10% between two *builds* is not
attributed to the change until a same-binary switch, or a layout-neutral
comparison, has reproduced it.

### PALmode, measured

*2026-09-19.* `JIT_REGPROF` tells PALmode blocks apart (`e6bbc0b`): on the
benchmark, **0.3-0.6% of hot instructions run in PALmode**, and PAL blocks
cost 84-88 bytes per instruction against 101 for everything else.

The shadow bank (R23, R21, R4, R22, R7) is PAL's hottest register set and
is never pinned, so a PAL-specific pin set is a real idea. It is bounded at
about 0.1% of the benchmark, against a spill/reload at every chained
CALL_PAL/HW_RET edge. Not worth it on this evidence.

### The icache-flush storm

*2026-09-19.* The one kernel-heavy phase in a Windows 2000 boot (15 s at
186 MIPS under the SRM console's PALcode) is a flush storm: one
`CALL_PAL IMB` site (`0x1a10b4`, 99.3% of 3.4M flushes) every ~1,200
instructions.

Every flush dropped every uncompiled block, `record()` restarted its
hotness count, and nothing reached `compile_after`: 26M blocks recorded,
1.5k compiled, interpreter 54% and dispatch 31% of the phase.

`106b1c3` keeps only the count across a flush (nothing derived from the old
bytes survives), and the phase went to interpreter 1.2%, 291 MIPS. It took
the same 15 s, running 1.6x the instructions and 1.6x the IMBs. The
firmware is polling on real time around disk I/O (680k `HW_MFPR` and 620k
locked ops per 100M instructions), so that phase is a device-pacing
question, not a JIT one.

Dispatch stays at 58% there because every flush still bumps the epoch and
kills every link; a no-op flush through dirty-code-page tracking is the
other half, if the phase ever matters (it was built next: below). The
prediction was written down before the run
(`lab/results/flushfix-prediction.md`): three of four held, and the
fourth's miss is the finding.

### The flush that has nothing to flush

*2026-09-20.* That other half, measured. An `IMB` says "I may have changed
code", so every compiled block has to prove its source words again before
it runs; the counters say what that proof finds:

```
[JIT][STATS][CPU0]   revalidate 6981432 | unchanged 6981432 | bytes changed 0 | remapped 0 | 54761154 words hashed
```

Per 100M instructions at the SRM prompt: seven million re-hashes, 54.7M
words, and not one changed byte. Over a whole Windows 2000 boot,
300,798,944 of them, still not one. The firmware issues `IMB` from a
polling loop, and nothing it polls ever writes code.

So the flush asks a cheaper question first (`CCodePageMap`,
`CAlphaCPU::flush_icache`): has anything been written to memory a block
was compiled from since the last flush? If not it returns: no icache walk,
no epoch bump, no re-hash.

Every path that writes guest memory reports to the map. Compiled code
cannot store into a code page inline, because such a page is never
installed in the write half of the data page cache: those stores take the
helper, which reports.

**Two granularities, and one page is the reason.** Whether compiled code
may store into a page inline is a question about a page, since that is
what the cache maps. Whether a write can have changed code is a question
about 256 bytes.

At page granularity the answer at the console was "maybe" every single
time. `ALPHABOX_TRACE_CODEWRITE=1` shows the SRM console writing one
counter 249 million times at offset `0xd40` of the page whose code sits at
`0x1500`-`0x1ca0`: same page, 1.5 KB away. At 256 bytes the counter and the
code are plainly apart, and the skip rate goes from 0% to 100%.

Measured, same binary, `ALPHABOX_JIT_NOPFLUSH=0/1`:

| workload | off | on | change |
| --- | --- | --- | --- |
| SRM console at `P00>>>` | 441 MIPS | 1681 MIPS | **3.8x** |
| Windows 2000 boot, instructions in 90 s | 134.1G, 135.4G | 153.0G, 152.1G | **+13%**, disjoint |
| Windows 2000, time to the desktop | 95 s, 95 s | 95 s, 95 s | no change |
| `perf_ab --snapshot`, 3 rounds, 9 sections | | | -0.9%, every section overlapping |

**Who issues the IMBs decides all of it.** `ALPHABOX_RATE=5` through a
boot:

- 1.1-1.4 **million** IMB/s while the console firmware runs, 100% of them
  with nothing to flush;
- 4 to 16 IMB/s once Windows is up, 74-96% with nothing to flush (Windows
  does load code, so some are real).

That is why the compute sections cannot see this at all, and why the
desktop arrives at the same second: that phase is firmware delay loops
around disk I/O, as the flush-storm entry above already found. What this
removes is CPU work that was provably never needed, not wall-clock time in
a boot.

**The test can fail.** `test/tools/smc_test.sh` boots a guest that runs a
loop until the JIT compiles it, stores a branch-to-halt over an instruction
inside that compiled block, executes `IMB` and re-enters the loop. The
emulator halts if the new instruction runs, and hangs forever on the old
one. Four arms:

- unconditional flush: halts;
- flush skipped: halts;
- stores deliberately unreported through `ALPHABOX_JIT_NOPFLUSH_BREAK=1`:
  hangs, as it must;
- the audit mode `ALPHABOX_JIT_NOPFLUSH=2`, which flushes anyway and
  reports a source change the map failed to predict: halts, and reports
  it.

A Windows boot under the audit reports nothing.

### The wait that did not have to be waited

*2026-09-21.* Where does a Windows 2000 boot actually spend its 95 seconds?
Not where two rounds of JIT work had assumed. Aggregating the hot
chain-entry PCs over a whole boot (`JIT_STATS`, 318 windows) gives one
answer, and it is not subtle:

```
ffffffff807282a8   100.8 G instructions   70.0%
```

That is `KeStallExecutionProcessor`, the Alpha HAL's microsecond delay:

```
      rpcc t1            ; start
loop: rpcc t2            ; now
      subl t2, t1, t2    ; elapsed
      subl t0, t2, t2    ; remaining = asked for - elapsed
      bgt  t2, loop
```

Weighting each window by its own duration, that loop is **62 of the 95
seconds**. A driver asking to be delayed is asking this emulator's cycle
counter to advance, so the dispatcher now hands it the cycles and lets the
loop fall out (see [cpu-fidelity.md](cpu-fidelity.md) for the divergence
that buys).

Measured, same binary, two interleaved rounds each:

| | time to desktop | instructions executed |
| --- | --- | --- |
| `ALPHABOX_STALL_SKIP=0` | 95 s, 95 s | 161.2 G, 149.5 G |
| skip, loop left compiled | 80 s, 80 s | 141.9 G, 139.9 G |
| skip, loop kept interpreted | **60 s, 60 s** | **106.2 G, 101.0 G** |

The middle row is the lesson. Compiled, the loop chains to itself and spins
a whole dispatch batch before the dispatcher is asked about it: roughly 150
turns of a six-instruction loop per wait. So two thirds of the saving was
still being spun away. Keeping that one block out of the JIT
(`CJitEngine::drop_block`) was worth another 20 seconds. A block a dispatch
loop needs to be *asked* about is worth less compiled than interpreted.

### An interrupt that waited for the timer

*2026-09-30.* A USB 2.0 disk on the EHCI card read 16 MB in about a second
under nada's driver, the built-in OHCI stack in under a tenth of that, and
the card's own trace said the card was not the difference: it picked every
transfer up within a microframe. Tracing the other side showed where the
time went. From the card raising its interrupt to the driver's interrupt
handler reading the card took a median **1489 us**; the whole of the
guest's path after that, handler to next transfer queued, 128 us.

The cause was the idle pacer. Windows NT's idle loop on Alpha begins
`call_pal ei; call_pal di`: interrupts are enabled for exactly one
instruction, at the head of the loop. That is where the pacer recognises
the loop and pauses, with the previous turn's `di` still in force.

A device interrupt that fired during a short pause was found masked by the
dispatcher, which consumed its doorbell and left the request pending. Back
at the head, the pacer saw nothing pending and slept to the next timer
tick, although the very next instruction would have taken it. Every
interrupt that reached an idle guest waited up to a tick that way.

The pacer now treats any raised external interrupt as pending, masked or
not (39f040a). The lines are level-driven and fall when the device drops
them, so a quiet guest still sleeps: an idle Windows 2000 desktop costs
6.6% of a host core against 5.0% before.

- Interrupt to handler went from a median of 1489 us to **6.6 us**.
- The 16 MB read went from about 1000 ms to **110 ms** under the EHCI
  driver, and from 94 to 79 ms on the OHCI (the guest's clock, two runs
  each).

The OHCI had mostly escaped because its driver writes the controller's
list-filled bit on every transfer, which woke the controller while the CPU
was still busy: a fast path hiding a slow one, until a driver arrived that
did not take it.

### The LDx_L window

*2026-10-22.* A load or store between `LDx_L` and `STx_C` now fails the
`STx_C` ([cpu-fidelity.md](cpu-fidelity.md), CPU-01). Compiled code pays
for it with one store, at the first listed memory operation of a block
and the first after an `LDx_L` in it. `ALPHABOX_LLSC_MEMOP=0` takes that
store away, so the cost was measured inside one binary (the commit's
JIT build), from the snapshot, three interleaved rounds each. Another
session's builds and guests ran throughout, so both runs are
`--busy-ok`:

| ledger row | total, switch off -> on | verdict |
| --- | --- | --- |
| `llsc-memop-axp` | [10601, 10656, 10578] -> [10718, 10898, 10539] ms, +1.1% | inconclusive (ranges overlap) |
| `llsc-memop-cab` | [6140, 6770, 6260] -> [7000, 6230, 6540] ms, +4.5% | inconclusive (ranges overlap) |

No effect came out above the noise of a busy host (the switched-off arm
alone spans 10% on `cab`); a run on a quiet host is still owed before a
number is quoted. Every section computed the same results in both arms.

### The code-page map's fences, and one translation

*2026-10-25.* JIT-05's fixes ([cpu-fidelity.md](cpu-fidelity.md), "The
code-page map between processors") put work on three paths: every `MB`
tests the processor's page-cache flush request after its fence (compiled:
a byte load and a branch, the helper only with a request pending), every
`IC_FLUSH` fences before it reads the map, and `note_code` takes a mutex
once per compile; and a store reported to the code-page map (the
interpreter's, a store helper's) fences before it reads the line's bit,
where its page holds code. JIT-08 replaced the memory helpers' copy of
`virt2phys`'s fast path with `virt2phys_fast`, inline, which `virt2phys`
calls too, so a page-cache miss gains no call. Each is behind a switch
that restores the old path in the same binary (`ALPHABOX_JIT05_MB=0`,
`ALPHABOX_JIT05_FENCE=0`, `ALPHABOX_JIT08_XLATE=0`;
`ALPHABOX_JIT05_FENCE=2` fences on every reported store, the simple
construction the default avoids).

Measured inside one binary (the branch's JIT build, 9ee50f7), from the
snapshot, two interleaved rounds each, the switch off in the base arm
(`perf_ab.py <label> B B --env-base ALPHABOX_<switch>=0 --workload <w>
--rounds 2 --snapshot`). Other sessions' builds and guests came and went
throughout, and `perf_ab.py` timed several rounds again because one
overlapped them:

| ledger row | total, switch off -> on | verdict |
| --- | --- | --- |
| `jit0508-jit05-mb-axp` | [8007, 8054] -> [8062, 8742] ms, +4.6% | resolved |
| `jit0508-jit05-mb-cab` | [7500, 7430] -> [7450, 7620] ms, +0.9% | inconclusive (ranges overlap) |
| `jit0508-jit05-fence-axp` | [8312, 8484] -> [8375, 8171] ms, -1.5% | inconclusive (ranges overlap) |
| `jit0508-jit05-fence-cab` | [7430, 7130] -> [7500, 7830] ms, +5.3% | resolved |
| `jit0508-jit08-xlate-axp` | [8546, 8351] -> [8429, 8343] ms, -0.7% | inconclusive (ranges overlap) |
| `jit0508-jit08-xlate-cab` | [7780, 7300] -> [7970, 7600] ms, +3.2% | inconclusive (ranges overlap) |

A second sitting of `mb-axp` was stopped unfinished, its last head round
waiting for a quiet host, so that another session's gate could start: no
ledger row. Its timed rounds were base 8140 and 8210 ms and head 8078 ms,
the head faster than either base round.

Every section computed the same results in both arms. The two
"resolved" rows rest on two rounds each: `mb-axp`'s second head round
was timed four times for overlapping other work and its fp section
alone moved 40%, and `fence-cab`'s base arm alone spans 4% (makecab's
same-binary rows elsewhere in the ledger spread as wide). Both are over
the 2% the switches were to be collapsed under, so they stay, as does
`ALPHABOX_JIT08_XLATE` (inconclusive, +3.2% on cab). **The owner decided
on 2026-10-25** to merge the three fixes with their switches in place, on
by default, and to measure them again on a quiet host, three rounds each,
with the commands below. A switch whose cost is then under about 2% on
both workloads is removed (the collapse: `lab/runs/jit0508-collapse.patch`
and `.py`); one that is over goes back to the owner with its numbers. Until
then the switches are not knobs to tune: leave them at their defaults.

```
B=build-jit/alphabox
for sw in JIT05_MB JIT05_FENCE JIT08_XLATE; do
  for wl in axp cab; do
    test/tools/perf_ab.py jit0508-$sw-$wl-q $B $B --env-base ALPHABOX_$sw=0 \
      --workload $wl --rounds 3 --snapshot
  done
done
```

The first quiet-host sitting (2026-10-26, ledger rows `jit0508-*-q`) is
not used: `perf_ab.py` did not yet count another session's load, and
`JIT05_MB` on `cab` spread 25% in one arm ([7600, 6100, 6330] ms).

*2026-10-30.* The same commands with `-q2` labels, on `build-jit` at
e42104b, with `perf_ab.py` holding a round back while the load average is
above 12; then the rows labelled `-inl`, `-q3`, `-q4`, `-inl2` and
`cab-aa-null`, on that build with `JIT05_MB` collapsed and
`virt2phys_fast` forced inline (below). The spread is each arm's (max -
min) over its median; the worst pair is the slowest run with the switch
on over the fastest with it off:

| ledger row | total, switch off -> on | spreads | worst pair | verdict |
| --- | --- | --- | --- | --- |
| `jit0508-JIT05_MB-axp-q2` | [8476, 8210, 8085] -> [7953, 7992, 8171] ms, -2.7% | 4.8% / 2.7% | +1.1% | inconclusive |
| `jit0508-JIT05_MB-cab-q2` | [6780, 6700, 6730] -> [6710, 6860, 6570] ms, -0.3% | 1.2% / 4.3% | +2.4% | inconclusive |
| `jit0508-JIT05_FENCE-axp-q2` | [8000, 7992, 8015] -> [8000, 7992, 7984] ms, -0.1% | 0.3% / 0.2% | +0.1% | inconclusive |
| `jit0508-JIT05_FENCE-cab-q2` | [7840, 7410, 7430] -> [7590, 7610, 7320] ms, +2.2% | 5.8% / 3.8% | +2.7% | inconclusive |
| `jit0508-JIT08_XLATE-axp-q2` | [8000, 8265, 7867] -> [7898, 8039, 8007] ms, +0.1% | 5.0% / 1.8% | +2.2% | inconclusive |
| `jit0508-JIT08_XLATE-cab-q2` | [6560, 6800, 6390] -> [7100, 7370, 6850] ms, +8.2% | 6.2% / 7.3% | +15.3% | resolved |
| `jit0508-JIT08_XLATE-axp-inl` | [8078, 8062, 8093] -> [7968, 7968, 7929] ms, -1.4% | 0.4% / 0.5% | -1.2% | resolved |
| `jit0508-JIT08_XLATE-cab-inl` | [6310, 6270, 6250] -> [6260, 6410, 6730] ms, +2.2% | 1.0% / 7.3% | +7.7% | inconclusive |
| `jit0508-JIT05_FENCE-cab-q3` | [5970, 6000, 5950] -> [6430, 6260, 6410] ms, +7.4% | 0.8% / 2.7% | +8.1% | resolved |
| `cab-aa-null` | [6750, 6120, 6150, 6250, 6350] -> [6600, 6590, 5950, 7250, 7050] ms, +5.6% | 10.1% / 19.7% | +18.5% | inconclusive |
| `jit0508-JIT05_FENCE-cab-q4` | [6040, 6120, 6110, 6520, 5950] -> [6700, 7470, 6120, 6250, 6510] ms, +6.5% | 9.3% / 20.7% | +25.5% | inconclusive |
| `jit0508-JIT08_XLATE-cab-inl2` | [6450, 6080, 6170, 6030, 6090] -> [5930, 6050, 6940, 6110, 6110] ms, +0.3% | 6.9% / 16.5% | +15.1% | inconclusive |

Every section computed the same results in both arms.

`makecab` cannot settle 2% on this host. Timed against itself
(`cab-aa-null`: one binary, the base arm given a variable nothing reads,
five rounds on a quiet host) it moved the median 5.6%, and its arms
spread 10% and 20%, as far as any `cab` row above: the three "resolved"
`cab` rows are within that noise. `axpbench` stays within half a per cent
per arm on a quiet host, and settles what it can.

- **`ALPHABOX_JIT05_MB` is gone** (the owner): with the switch on, both
  medians were faster, and the worst pair is over 2% on `cab` only
  through one run (6860 ms, beside 6570 and 6710). The fix closes a
  stale-code window and stays whatever it costs, so the measurement
  could only record a cost, and it found none.
- **`ALPHABOX_JIT08_XLATE` is gone** (the owner), and `virt2phys_fast` is
  forced inline (`ALPHABOX_FORCE_INLINE`, `AlphaCPU.hpp`). The 2026-10-25
  description above, that a page-cache miss gains no call, was wrong for
  every build since: `inline` alone left `virt2phys_fast` a function of
  its own on the AArch64 JIT build, so `jit_xlate` called it where it had
  jumped to the old copy, and `virt2phys` called it too. Forced inline,
  no copy is left (`nm`), and `axp` measured the switch on 1.4% faster,
  resolved (`-inl`); `cab`'s +8.2% before the change and +2.2% and +0.3%
  after it are inside its noise.
- **`ALPHABOX_JIT05_FENCE` is gone** (the owner): `axp` -0.1%, each arm
  within 0.3%. Its three `cab` sittings (+2.2%, +7.4%, +6.5%) are no
  further from zero than `cab` against itself, and a scratch build that
  counted the fences (one run each from the snapshot, not committed) found
  them outside the timed work: 3.07M fenced stores in a `cab` run and
  3.05M in an `axp` run, 0.76M of each on a code line, from 46 and 45 of
  about 1,080 marked pages. A count that does not change with the program,
  or with how long the run lasts, comes from what every run shares (the
  resume, the Run dialog, the batch file), not from the program measured.
  Nor is it pages left marked after their code went: few pages fence, and
  a quarter of the fenced stores land on a compiled line, so these are
  pages that mix code and data.

## One binary at a time

*2026-09-19.* The per-block items, extended blocks and the exact TB index,
each measured inside one binary. The switches they
were measured with have since been collapsed into the winning shape
(af47adc, b62e064).

### The per-block items, measured one binary at a time

At the time every emitter change carried a runtime switch
(`ALPHABOX_JIT_*=0` emitted the old shape), so each was A/B'd inside one
binary, three rounds, predictions on record:

| change | total | verdict |
| --- | --- | --- |
| the PC store off the hot path: `state.pc` written only on an exit's miss path or in a gate stub, never where a link hit tails into the next body | **-1.7%**, no overlap, every section -0.8..-2.8% | kept (the old shape was collapsed away once the answer was in) |
| `x27` as a down-counter: the gate's budget half one `tbnz` instead of a load and a compare | 0.0% (two runs, both inside the noise) | reverted; the flag-free exit that enabled it stays |
| exit records in an arena two `add`s from `x28` instead of a 3-4 instruction 64-bit constant | +0.4%, inside the noise | reverted |

Three instructions removed from a hot path bought 1.7%; a load, a compare
and a four-instruction constant removed from the same paths bought nothing
at all. On this core, instruction count off the address and branch chains
is not time, and only a measurement says which is which.

### Extended blocks

The last per-block item. A block used to end at every branch, taken or
not, and the cold pass that sizes a block already runs on through the
branches it does not take (`n_instr` ends at the one it takes).

So the translator now runs on through an integer conditional branch the
cold pass fell through. The AArch64 emitter makes its taken side an exit
in the middle of the block (count, gate if backward, a static exit with a
link slot of its own), while the fall-through is simply the next
instruction: the pins stay live and the value-forward slot survives the
branch.

- BR/BSR always leave; FP branches still end a block.
- The x86-64 emitter is untouched (the scan is arch-gated).
- `ALPHABOX_JIT_EBB=0` restored one branch per block in the same binary
  (a switch since removed).

Measured inside one binary through the snapshot (ledger: `ebb`, 3 rounds,
results identical): **-2.0% in total, no overlap**: alu -5.9%, ldst -3.7%,
byte -2.5%, branch -2.3%, the rest inside the noise. The prediction was
-4%: the exit sequence a not-taken branch used to pay is cheaper than its
instruction count, like everything else on this core.

JIT_VERIFY earned its keep on the first build: 41k mismatches. `emit_op`
loaded the branch register into `x0` before deciding to defer the branch,
and then recorded `x0` as still holding the previous op's forwarded value:
harmless while a branch always ended the block, wrong once instructions
followed it.

Block length, measured (JIT_STATS at the end of a resumed benchmark run):
compiled blocks average 9.0 instructions with extended blocks against 6.3
without (chains 257.2 vs 192.8 instructions between dispatches).

### The TB index

What was left of stride after the shadow was 98% inside `jit_read` at 47 ns
a call: the 128-entry linear scan of the TB whenever the advisory hint
missed, which on code that walks memory is every page-cache miss.

The scan is now replaced by an exact index of the TB: which slot holds
each 8 KB page, eight ways per set, 2048 sets.

- It is kept in step by every insert, eviction and invalidation (`add_tb`,
  the shadow refill, `tbia`, `tbiap`, `tbis`, `tbis_d`), rebuilt from
  `state.tb` on reset and restore, and never saved.
- A miss in the index means the page is not in the TB, so the scan is
  skipped and the shadow refill or the DTB-miss trap follows at once.
- An entry with a granularity hint spans pages and cannot be indexed, so
  while any is live the scan is used.
- A hit is validated against the entry exactly as the scan would validate
  it, so the index can never return a wrong mapping; a false negative can
  only cost a refill.

In a JIT_VERIFY build the scan runs as the oracle after every index miss:
0 mismatches. The false negatives it counted were all in one set (page 0,
live under many ASNs at once under SRM): 317 of 6.4M probes with two ways,
270 with four, 3 of 6303123 with eight. `ALPHABOX_TB_INDEX=0` kept the scan
in the same binary (a switch since removed). (A later fix, in
[cpu-fidelity.md](cpu-fidelity.md), marks a set that overflowed so a miss
there scans the TB.)

Measured (ledger: `tb-index2`, same binary against the scan alone; and
`tb-index-vs-head`, against a clean HEAD build that still had the hint,
both through the snapshot, three rounds, results identical):

- against HEAD, **-4.5% in total, stride -70.8%** (562 to 164 ms), the
  other sections -1% to -3% and inside the two-build band;
- against the bare scan, -8.1%, ldst -27%, byte -15%, which is what the
  hint had already been buying.

## The device traffic, by address

*2026-09-20.* The page-cache census counts device accesses; `JIT_STATS` now
also keeps a per-address histogram of the ones the helpers serve
(`dump_device_pages`, printed when the CPU goes away). Over a Windows 2000
boot-plus-benchmark run, by exact register:

| share | register | what |
| --- | --- | --- |
| 58% | the IDE data port 0x1F0 | 81.6M reads, 10.8M writes: the guest moves its disk data by PIO |
| 14% | port 0x61 | 22M reads, 19M of them in one burst of 1.05 s: the refresh-toggle bit a HAL stall loop counts |
| 11% | the parallel port's status | 18M reads, a driver's detection loop |
| 7% | PIT channel 2 | the other delay timer |
| 5.5% | one Pchip CSR, TBA2 | read 8.6M times in the loader phase |
| 3% | the legacy VGA window | text mode |

The S3's linear framebuffer does not appear at all, because the driver
draws through the accelerator.

**The IDE port.** The guest's stack is the generic `pciide.sys` +
`pciidex.sys` + `atapi.sys`, and the trace shows 5,061 READ MULTIPLE, 662
WRITE MULTIPLE and not one bus-master start. Yet the controller advertises
DMA in every register a driver reads: prog-if 0xFA, BAR4 relocatable, the
bus-master status "DMA capable" bits, IDENTIFY words 49/53/63/88.

- Tried and reverted: the bus-master-enable bit set at power on and held
  against the guest's write. Windows read the bus-master status and still
  chose PIO.
- Its registry says the same: `TimingModeAllowed` = 0xFFFFFFFF, nothing
  persisted forbids DMA, and `TimingMode` = 0x10, PIO 4 achieved at every
  boot.
- The decision is inside the Alpha build's generic miniport. The
  emulator's remaining fidelity gap there, SET FEATURES 02/66 aborted where
  a real drive accepts them, is fixed.

**Port 0x61** is the system control port's refresh-toggle bit, which the
emulator flips every 15 us of wall time.

**The framebuffer.** The framebuffer-on-the-fast-path item was built and
verified (the S3 offers BAR0's VRAM to the page caches,
`CSystem::set_direct_memory`, switch `ALPHABOX_LFB_DIRECT`; a resumed
desktop draws through it). It buys nothing on this guest, and stays for
the guests that do write pixels.

At ~15-20 ns an access the whole device traffic is ~2-3 s of a 140 s boot,
and every one of those phases is as long as the guest's own delay loops
make it. A faster port would not shorten them, and a faster toggle would
cheat every driver's delays. What an emulator may do is pace them (sleep
the host thread to the next toggle edge instead of spinning), which is idle
pacing's idea again. (`ALPHABOX_PORT61_PACE` does that for port 0x61 now.)

## Where the time goes on a CPU-bound guest workload

*2026-09-19.* The same `JIT_STATS` windows as in
["What the JIT is actually doing"](#what-the-jit-is-actually-doing), the
`cmd` loop running, per 100M guest instructions:

```
native 100.0% | chain avg 2020 instr over 49494 dispatches
time-split: compiled 96.6% | interp 0.0% | dispatch 3.4%
bail-cause: link 0% | jump 0% | gate/other 100%
helper calls: read 373634 write 43096 locked 85983 stc 85983 indirect 86090
helper bails: unaligned 0 | tbmiss 0 | acv 0 | fault 0 | mmio 0
throughput 1597 MIPS | 105 host-bytes/instr (static avg)
```

Read it in this order:

- **96.6% of the time is inside compiled code.** Dispatch is 3.4%, and
  100% of the returns to the dispatcher are the budget/interrupt gate, not
  a missed link. Nothing on the dispatch side can be worth more than 3.4%.
- **675k helper calls per 100M instructions**, one per ~148 guest
  instructions, and *none* of them are hard cases: every bail counter
  (unaligned, TB miss, ACV, fault, MMIO) is zero. Integer loads do have an
  inline fast path, so these are **misses of the inline data-page-cache
  probe**, which is what a helper call costs when the page simply is not
  in the slot.
- The cache behind that probe was 64 slots, indexed by `(va >> 13) & 63`:
  a *slice* of the address. Classifying the misses says **100% "another
  page is in this slot"**, with mode, address space, MMIO and empty all at
  zero.

### Slicing an index, and why fixing it still lost

*2026-09-19.* The instinct is to make the table bigger, and it is wrong.
Two pages that differ only *above* the sliced field collide whatever the
table size, which is exactly what a kernel page and a user page do.
Measured: 64 -> 256 slots removed 8% of the misses and did not move the
workload.

Hashing the index instead (fold the high bits down before masking)

```c
u64 h = va >> 13;  h ^= h >> 13;  h ^= h >> 26;  return h & kDpcMask;
```

costs two instructions in the inline probe and, on matched `JIT_STATS`
windows of the same phase:

| | read helpers /100M instr | write helpers /100M instr |
| --- | --- | --- |
| sliced | 364984 | 45560 |
| hashed | **242727** (-33%) | **115** (-99.7%) |

On the `cmd` loop that was worth 2-3%: sliced medians of 59.4 s and 58.4 s
against 57.3 s twice.

**And then it lost on the other benchmark, by more.** `nt_bench.sh axp
all`, three runs per arm, no overlap between them:

| | round 1 | round 2 | round 3 |
| --- | --- | --- | --- |
| sliced | 24429 | 24609 | 24429 ms |
| hashed | 26054 | 25968 | 26007 ms |

6.5% slower, and far better resolved than the win it contradicts: under 1%
spread inside each arm, because the guest times itself instead of being
timed by watching a console window.

The two are reconcilable, and the reconciliation is the useful part. The
hash costs two instructions on every **hit** and removes only **conflict**
misses.

- The `cmd` loop has a small working set where kernel and user pages
  alias, so it is nearly all conflict misses and the hash pays.
- The `nt_bench` sections either fit the cache (no misses at all, so the
  two instructions buy nothing) or stream over 48 MB (all capacity misses,
  which no index function helps).
- Its compiler runs no optimizer, so its code is unusually memory-dense,
  which weights the per-hit cost heavily. `stride`, the section built to
  stress this exact path, came out a wash.

**So it was reverted.** Retrying was judged worth it only with an index
that costs at most one extra instruction (a single fold such as
`(va>>13) ^ (va>>31)` separates kernel from user for one `eor`), or with
one that costs nothing. (The next section measured the fold and dropped
it.)

Two things to carry away:

- The change is a **trade**, not an improvement: fewer misses against a
  higher price per hit, and which way it settles is a property of the
  workload, not of the code.
- **The index lives in three places**: `CAlphaCPU::dpc_index`, the AArch64
  probe in `jitemit_a64.hpp`, and three sites in the x86-64 emitter. Change
  one and compiled code and the helpers disagree about where a page lives.

### The misses, split by what would fix them

*2026-09-24.* The classifier above says "another page is in this slot" and
stops. That covers two misses with opposite fixes:

- a **conflict**, two live pages taking turns in one slot, which a better
  index or a second way removes;
- **capacity or a cold page**, which nothing in the index helps.

A `JIT_STATS` build now tells them apart. Each slot remembers the last four
pages it evicted, and a miss on one of them is a conflict. For the
conflicts it also asks whether the one-`eor` fold suggested above,
`(va >> 13) ^ (va >> 31)`, would have put the two pages in different
slots.

Measured on the `nt_bench` sections through `nt_snap.sh` (scale 10, the
busy windows averaged), per 100M guest instructions, after the
translation shadow and the TB index:

| section | read helpers | write helpers | conflicts | the fold separates | read+write helper time |
| --- | --- | --- | --- | --- | --- |
| `ldst` | 293k | 151k | 97% | 0.1% | 11.2% |
| `byte` | 183k | 7k | 95% | 0.1% | 4.9% |
| `sort` | 79k | 45k | 90% | 0.5% | 2.4% |
| `stride` | 1.59M | 156k | mostly *empty*: pages never seen | | 11.8% |

Three things follow:

- The misses on the sections that reuse memory are almost all ping-pong
  conflicts, so a larger table or a different index was never going to
  help much.
- The fold would separate almost none of them, because the two pages agree
  above bit 31 as well: **the fold is not worth trying.**
- The helpers are cheap now, 8-9 ns a call, so the most a fix could win is
  that helper-time column.

A second way would be the right shape: probed only when the first way
misses, so a hit pays nothing, unlike the hash that lost by charging every
hit. It could be worth up to ~11% on `ldst` and ~5% on `byte`, less
whatever its own miss-path probe costs. `stride` needs the other fix, one
that reaches the translation sooner; its misses are cold pages.

### The second way

*2026-09-24.* (Since replaced by a second level, below:
["Real code misses the page cache"](#real-code-misses-the-page-cache-makecab).)

So the table got a second way, `data_page_cache2`, with the same 64 slots
per direction:

- A way-0 hit costs exactly what it did.
- On a way-0 miss, before the helper, the load or store's cold stub probes
  way 1. A hit there **swaps the two ways**, so the page that was just used
  is back in way 0 for the inline probe next time, and does the access in
  the stub.
- A helper fill first moves the live way-0 entry into way 1. The helpers
  and the interpreter's `DATA_PHYS_NT` path do the same promote and
  demote, so both paths see one two-way cache.
- Every flush clears both ways.

Three shapes were measured, same binary, `ALPHABOX_JIT_DPC2=0` as the base
(`lab/results/ledger.md`, rows `dpc2`, `dpc2-swap`, `dpc2-thunk`;
milliseconds, so negative is faster):

| shape | `ldst` | `byte` | `sort` | `branch` | total |
| --- | --- | --- | --- | --- | --- |
| probe way 1, no swap | -1.4% | -3.1% | **+30.1%** | +5.6% | +4.2% |
| probe and swap inline in every stub | -5.0% | -1.9% | -0.7% | +0.8% | +0.1% (inconclusive) |
| probe and swap in one shared thunk | -4.4% | -2.3% | -0.4% | -1.0% | **-0.6%** |

Without the swap, a page that lived in way 1 took the cold stub on every
access, and `sort` paid 30% for it. With the swap written into every stub,
the misses went away, but compiled code grew from 95 to 141 bytes per load
or store, and `branch` and `call` paid for the size.

A single thunk that every stub calls (`a64_dpc2_thunk`: pick the slot,
compare the tag, swap the 64 bytes, hand back the bias) brings the stub
back to 109 bytes. That is the shape that landed. The gain is a third of
what the helper time promised. Our reading, not measured: a way-1 hit still
leaves the inline path for the stub and the thunk, and that costs close to
what the 8-9 ns helper did.

Only the AArch64 emitter has the stub; the x86-64 emitter still goes
straight to the helper, which promotes and demotes the same way.

### What a pinned register is worth, and to whom

*2026-09-24.* The AArch64 emitter kept 14 guest registers in host registers
for a whole chain: six in callee-saved registers, eight in caller-saved
ones that are spilled around helper calls. The set was fixed, chosen from a
Windows 2000 *setup* profile, and every host register was spoken for.
`JIT_REGPROF` profiles of two workloads through `nt_snap.sh` show the hot
registers depend heavily on the workload:

- **the nada benchmark** (`axp`): s0-s6 R9-R15 and v0, a0, ra, sp. R13,
  R15, R14, R12 and R28 are among the hottest and not pinned; a1, a2 (R17,
  R18) and pv (R27), which are pinned, are almost untouched.
- **`makecab`** (the `cab` workload: Microsoft's LZX compressor, compiled
  by Microsoft): R8 is the hottest register of all, and the eight
  registers PALcode shadows, R4-R7 and R20-R23, take **about 45%** of all
  register accesses. None of them was pin-eligible. R9-R11, R26, R27, R29
  and R30, all pinned, are hardly touched.

The shadow-bank registers were excluded because a PAL block names the
shadow bank with them. That exclusion was broader than it needed to be. A
pin holds the main bank, and a PAL block can simply keep its shadow
registers in memory (`a64_regalloc(ra, pal_block)`). The one direct write
to a guest slot from compiled code, CALL_PAL's R23 with shadowing off, also
updates the pin.

`ALPHABOX_JIT_PINSET` measures it, same binary, as experiments rather than
candidate sets:

- `1` gives R17, R18 and R27's slots to R13-R15.
- `2` gives R9-R11, R26, R27, R29 and R30's slots to R8, R4-R6 and R21-R23.

`perf_ab.py` times `cab` from the guest clock between the run's START and
END and checks the cabinet's hash (`lab/results/ledger.md`, rows
`pinset-r13-15`, `pinset-r13-15b`, `pinset2-cab`, `pinset1-cab`,
`pinset2-axp`):

| set | workload | result |
| --- | --- | --- |
| `1` (for the benchmark) | benchmark | faster in all six rounds of two runs: -4.2% and -7.1% total |
| `1` | `cab` | +2.3%, inconclusive (one outlier run) |
| `2` (for `cab`) | `cab` | **-4.6%**, faster in all four rounds, the ranges overlapping by one run |
| `2` | benchmark | +4.1% total |

Per section:

- set `1` on the benchmark: `byte` -14.8/-17.4%, `sort` -8.8/-11.0%,
  `ldst` -7.8/-10.7%, `div` -4.0%;
- set `2` on the benchmark: `branch` +13.5%, `sort` +15.2%, `call` +9.0%,
  `fp` +7.4%, `ldst` +6.8%, all resolved, but **`div` -33.1%**.

The runs were taken on a host with a steady background load, which is why
so few of them resolve on range overlap; the per-round order does not
change. What they establish:

1. **A pinned register is worth 5-30% on code that lives in it.** No other
   single change measured here comes close on a section.
2. **A fixed set of 14 is a trade-off between workloads.** Each set wins on
   the workload it was chosen for and loses on the other one. The default
   set sits between them, and so does every other fixed set.
3. The fix is not a better fixed set. It is pins chosen from what the
   running code uses. In increasing cost:
   - make the shadow-bank registers eligible (done here);
   - free `x20` and `x28` for two more pins (done, below);
   - an adaptive set (done, below);
   - per-block allocation, the native-compiler answer.

### Sixteen pins, chosen by what runs

*2026-09-24.*

**Two more pins.** `x20` held the guest register file's address and `x28`
the engine's epoch and computed-jump cache. The registers were 52 KB into
`CAlphaCPU`, out of reach of one load from `x19`, because the 32 KB TB index
and the second data-page-cache way sat in front of `state`. Both now follow
it, so the registers sit at 11.3 KB.

The limit is 16 KB, not 32: compiled code reads a longword register with a
32-bit load, whose scaled offset stops at 16380. The epoch lives in
`CAlphaCPU::m_jit_epoch`, which the engine's `m_epoch` refers to, and the
jump cache is reached through `m_jit_ind_base`. That frees both registers,
and they take R8 and R13, the hottest unpinned register of `makecab` and
of the benchmark.

`JIT_VERIFY` runs compiled code on `state.r` itself now, as it already did
for the FP registers. Deliberately breaking the harness produced 29.8M
mismatch lines, so it still catches errors.

A first build had the registers at 19.7 KB. Every block that read a
longword register failed to encode and ran in the interpreter instead,
**6-28 times slower**, while the SRM log still matched and `JIT_VERIFY`
still reported 0 mismatches. `CAlphaCPU::init` now refuses a layout that
puts the registers out of reach, and `srm_run.sh` fails on any
`A64-EMIT-ERROR`.

**An adaptive set.** Every 64th dispatch, the dispatcher decodes the block
it is about to enter and counts the integer registers it names.
Dispatches arrive mostly from a chain's budget or interrupt exit, so this
approximates where the guest spends its time. In a PAL block the shadow
bank is not counted, because it stays in memory there.

- Every 4096 samples, `pin_decide` ranks the registers. If the hottest
  sixteen would cover 8 points more of the accesses than the current set,
  it stages them, the hottest eight in the callee-saved slots, and asks for
  a reclaim.
- Three windows must pass between changes, and the counts halve every
  window.
- The reclaim installs the staged set as it frees all compiled code, so
  code compiled for one set never runs under another.
- `JIT_VERIFY` samples too, so the sets it picks are the sets verified.

Reclaiming exposed a bug that predates this work: the RPCC stub lived in
the code runtime a reclaim deletes, and it was never rebuilt, so code
compiled after any reclaim called freed memory on its first cycle-counter
read. Reclaims were rare, only once code memory filled, which is why it had
not shown up. They happen at every pin change now, and the stub is
rebuilt.

Measured on one binary, with the host quiet this time
(`lab/results/ledger.md`, rows `pin16b-cab`, `pin16b-axp`, `adapt-cab`,
`adapt-axp`; every section's result identical across arms):

| change | `cab` | benchmark |
| --- | --- | --- |
| 16 pins against 14, both fixed (`ALPHABOX_JIT_PIN16=0`) | -1.5%, inconclusive by one run | **-4.1%** |
| adaptive against the fixed 16 (`ALPHABOX_JIT_ADAPTPIN=0`) | **-6.6%** | **-7.4%** |

Per section on the benchmark:

- 16 pins: `div` -16.8%, `byte` -8.3%, `ldst` -4.4%, `branch` -2.9%,
  `sort` -2.8%;
- adaptive: `div` -33.5%, `byte` -14.3%, `ldst` -9.1%, `sort` -7.0%,
  `branch` -4.3%.

The set changes about once per phase of the workload: six times during the
benchmark's nine sections, five times during a Windows 2000 boot.
`ALPHABOX_JIT_PINLOG=1` prints each change with the share of accesses the
old and new sets cover. Unlike every fixed set above, this one gains on
both workloads.

**Not the shadow bank.** The adaptive set may not pick R4-R7 and R20-R23,
the registers PALcode sees shadow copies of (37da929). With them pinned, a
Windows 2000 warm restart hung every time: the restarted kernel spun in
`KiRetireDpcList` with a PRCB pointer in R9 that was not one. Any change of
timing hid it (`ALPHABOX_DPC_KEEP=0`, `JIT_VERIFY`, a printf every 100 ms),
and excluding the shadow bank cured it, so the exclusion shipped with the
path that loses the value unfound.

It was not the shadow bank, nor any register. The dispatcher finds a
block's physical address with a side-effect-free probe of the instruction
cache, and that probe never learned about the flush generation (c2acdfb):
an IMB moves the generation on and leaves the lines valid, the fetch
refuses a line of an older generation, the probe did not.

After the restart the probe answered for ACPI.sys with the lines of the
previous boot, whose ACPI.sys sat one 8 KB page lower in physical memory.
The block was recorded at that physical, compiled from the old boot's
bytes, stamped with the current epoch, and entered through
`jit_indirect`, which trusts a block validated in the current epoch. The
instrument (`ALPHABOX_TRACE_ICPROBE=1`, with the old probe put back for the
run) shows the whole chain, the same addresses in every run:

    ICPROBE: pc=fffffffff85633f0 line gen 18632963 of 18634076, line phys 4e53f0, live 4e73f0
    ICPROBE-RECORD: pc=fffffffff85633f0 recorded phys 4e53f0, fetched from 4e73f0
    ICPROBE-CHAIN: jump to fffffffff855b500 enters code compiled from 4dd500, live 4df500

Without the tracing the guest spins in `KiRetireDpcList`; with it, it stops
on `KMODE_EXCEPTION_NOT_HANDLED` at F855B560 in ACPI.sys, 0x60 bytes into
that stale block. `DISPATCH STALE` lines for the same addresses, with the
block's epoch equal to the current one, had been in every hanging log.

Pinning the shadow bank mattered only because it moved a pin-set switch to
the moment the new kernel starts: the switch's reclaim drops every block
but keeps its hotness, and a block recorded again at the same (stale)
physical compiles at once. A fixed set holding shadow registers from
power-on passed (three sets tried, `ALPHABOX_JIT_ADAPTPIN=0`), and so did
the adaptive set with them excluded, even with the old probe. The stale
records happen there too (`ICPROBE-RECORD` for other drivers and a user
DLL); they just did not land on code that ran.

The probe now asks what the fetch asks (`icache_line_hits`: generation,
mode, ASN, tag), in all three places the dispatcher reads lines. With
`ALPHABOX_JIT_PIN_SHADOW=1` the restart passes 3 of 3; the unfixed binary
hung 5 of 5.

The exclusion stays, now for what it is worth rather than as a workaround:
pinning those registers measured nothing on `makecab`, the workload that
uses them most (ledger `noshadow-cab`: +2.5% with them left out,
inconclusive; 1464 against 1496 MIPS), and a PAL block cannot use such a
pin.

*2026-10-19.* The question came back from a survey of ES40-Emu's JIT,
whose fixed set pins R22 and R23, holding the main bank as this one's pins
do. Measured again in one binary with `ALPHABOX_JIT_PIN_SHADOW=1` as the
head arm, no total resolved:

| ledger | workload | base ms | head ms | median |
| --- | --- | --- | --- | --- |
| `pinshadow-axp` | benchmark | 10750, 10695 | 11742, 10210 | +2.4% |
| `pinshadow-cab` | makecab | 10000, 7710, 7770 | 7140, 7260, 10720 | -6.6% |
| `pinshadow-cab2` | makecab | 7420, 7330, 7890 | 7100, 7900, 7250 | -2.3% |
| `pinshadow-js` | jsbench | 18673, 15569 | 16171, 15515 | -7.5% |

Inside the benchmark `div` (-18.3%) and `byte` (-11.9%) resolved faster and
`alu` (+1.8%) resolved slower, and the total does not move. These runs
shared the host with another session's builds, before `perf_ab.py`
watched during a round; the outlying rounds (`makecab`'s 10000 and 10720
ms, jsbench's 18673) are most likely theirs, and a second jsbench run
(`pinshadow-js2`) is void for it. What is left is a lean of a few per cent
on `makecab`, which a quiet host could resolve or not. Until one does, the
exclusion stays.

### Real code misses the page cache: makecab

*2026-09-25.* The benchmark hardly calls the memory helpers any more;
Microsoft's `makecab` does. `JIT_STATS` on the `cab` workload, median over
its busy windows, per 100M instructions:

- **25% of the time in helpers**, 856k read and 446k write helper calls at
  27 ns a call, and 4.3% in the interpreter;
- the inline probe's misses were 43% *empty* slots and 53% another page;
- ~80k unaligned loads, and each one bailed to the interpreter and ended
  the chain.

Three changes, each behind its own switch:

- **Keep what a TB fill does not touch** (`ALPHABOX_DPC_KEEP`). A data-TB
  fill emptied the slot of the page it inserted and of the page it
  evicted, in both ways, whatever those slots held. So each fill threw away
  up to two unrelated hot pages, and the page cache could never hold more
  than the 128-entry DTB. Now only a slot that holds the inserted page is
  emptied, and an evicted entry's page stays cached. That is
  architecturally legal ([cpu-fidelity.md](cpu-fidelity.md)), and it is
  the same rule the translation shadow relies on. Empty-slot misses fell to
  a third.
- **A second level** (`ALPHABOX_JIT_DPC2`). It replaces the second way:
  1024 slots a row behind `state` at first (16384 now, see below), against
  level 1's 512 KB of coverage, and inclusive, so a hit is a copy back into
  level 1. A full flush bumps a generation instead of clearing 128 KB. The
  memory ops' cold stubs call one thunk per row, and the inline hit path is
  unchanged. It removed another 13% of the helper calls. A 16x larger
  level 2 removed only 11% more, so what is left is mostly pages touched
  for the first time, not capacity.
- **Unaligned loads in the helper** (`ALPHABOX_JIT_UNALIGNED`). The
  interpreter does an unaligned load at the unaligned address when it
  stays within the page, and traps when it crosses into the next one. The
  read helper now does the first itself, from DRAM, and bails only for the
  second or for a device. Unaligned bails went from ~80k to 63 per 100M
  instructions, and interpreter time from 4.3% to 0.2%.

Measured on one binary (`lab/results/ledger.md`, rows `mem3-cab`,
`mem3-axp`, `keep-cab`, `l2-cab`, `unal-cab`; results identical):

| change | `cab` | benchmark |
| --- | --- | --- |
| all three against none | **-10.5%** | **-1.9%**: `ldst` -12.3%, `byte` -5.9% |
| keeping, alone | -0.6%, inconclusive | |
| the second level, alone | -4.4%, inconclusive (the host drifted during the run) | |
| unaligned loads, alone | **-5.7%** | |

### The refill path kept the page cache as small as the TB

*2026-09-25.* After those three changes, `stride` was still 7% slower than
before them. `JIT_STATS` explained it: 8.4M read-helper calls per 100M
instructions (one every 12 instructions), 43% of the section's time, all of
them misses in both levels. But only ~1000 of them were TB misses, and a 4x
larger translation shadow changed nothing. So translation was not the
problem; the page cache was.

`tb_refill_from_shadow`, which refills the DTB from the shadow, still
emptied the evicted entry's page, even though `add_tb` no longer did.
`stride` refills on every access, so every refill threw away the page used
128 accesses earlier. The level-2 probe then missed every time and was pure
cost. That path now follows the same rule, under the same
`ALPHABOX_DPC_KEEP`.

With pages surviving, level 2's size matters. `stride` walks 6144 pages.
Single runs through `test/tools/sect_mips.sh`: 348 MIPS at 1024 slots a
row, 835 at 8192, 1035 at 16384. `makecab` was about the same at the two
larger sizes (1217 and 1179). Level 2 is 16384 slots a row now: 128 MB of
coverage in 2 MB per processor.

Same binary, `ALPHABOX_DPC_KEEP=0` as the base (`lab/results/ledger.md`,
rows `keep2-axp`, `keep2-cab`; results identical): `stride` **-65.4%**
(171-179 ms -> 54-62), `makecab` **-22.5%**, every other section within
noise. So the rule is worth far more than "keep, alone" measured above:
half of it was missing.

### This round in MIPS

*2026-09-25.* `test/tools/sect_mips.sh` reads the guest's instruction rate
(`ALPHABOX_RATE`) over a section's plateau. The build before this round's
JIT work (`60c859e`) against this one, two alternating runs each, means
(`div`: its plateau; the first `div` run of the new build measured the
warm-up):

| section | before | after |
| --- | --- | --- |
| `alu` | 3991 | 4190 |
| `branch` | 2762 | 2975 |
| `call` | 3448 | 3604 |
| `ldst` | 3157 | 3987 |
| `stride` | 371 | 982 |
| `fp` | 2148 | 2404 |
| `byte` | 3360 | 4528 |
| `div` | 2844 | 5623 |
| `sort` | 2712 | 3069 |
| `makecab` | 815 | 1277 |

### The hot path, by what it is made of

*2026-09-26.* `JIT_REGPROF` now splits each block's hot path by guest
instruction class:

- For each class it records how many operations there are and the host
  bytes their hot-pass code took; AArch64 instructions are 4 bytes, so
  bytes / 4 is exact.
- The in-block exits' taken sides and the block's exit code are separate
  buckets, and a count of guest-register accesses that go to memory (no
  pin) is kept too.
- The report is windowed and weighted by block executions. Cold stubs, and
  the prologue that chained entry skips, are left out.
- `JIT_DISASM` marks each guest instruction in its listing
  (`alpha <word>`; `lab/alphadis.py` decodes it).

Each section run alone from the snapshot, plus `makecab`, windows over 500
MIPS (logs in `lab/results/stats-logs/rpb-*.log`). "Host/guest" is emitted
hot-path instructions per guest instruction. These are **instruction
counts**. Instructions off the address and branch chains cost little on
this host, so they rank the work; they do not measure time.

| workload | guest instrs per block run | host/guest (ops + exits) | loads | stores | block exit | helper time |
| --- | --- | --- | --- | --- | --- | --- |
| `alu` | 38.3 | 7.05 | 22.9% x 12.0 | 15.2% x 14.0 | 4.5% | 0.1% |
| `branch` | 9.2 | 9.44 | 19.5% x 12.7 | 13.0% x 14.0 | 30.3% | 0.1% |
| `call` | 8.7 | 9.42 | 15.3% x 12.1 | 15.1% x 14.0 | 36.3% | 1.0% |
| `ldst` | 21.9 | 7.62 | 22.4% x 12.0 | 9.0% x 14.0 | 7.2% | 0.1% |
| `stride` | 10.8 | 9.82 | 21.6% x 12.4 | 15.7% x 14.0 | 23.3% | 8.9% |
| `fp` | 24.7 | 13.68 | 9.9% x 12.1 | 16.0% x 14.0 | 6.8% | 1.4% |
| `byte` | 16.7 | 7.39 | 14.7% x 12.6 | 6.6% x 14.4 | 11.3% | 1.1% |
| `div` | 6.2 | 7.73 | 0.2% | 0.1% | 63.4% | 0.1% |
| `sort` | 16.1 | 8.69 | 26.2% x 12.3 | 8.9% x 14.3 | 18.9% | 0.1% |
| `makecab` | 10.8 | 9.61 | 17.0% x 12.7 | 6.1% x 14.4 | 31.4% | 1.6% |

(Loads and stores: share of guest instructions x host instructions each.
Block exit: share of the emitted hot path.) The other classes, per
operation: integer arithmetic 4.3-4.7 (`makecab`: 36% of its instructions),
logical 1-2.8, shift and byte manipulation 4-7, multiply 5, FP operate
16-36, FP load/store 17-18.

What the listings show those costs are made of:

- **A load is 12**: address 1, alignment test 2, slot index 2, tag and
  bias 1 (`ldp`), building the key from page, ASN and mode 3, compare and
  branch 2, the access 1.
- **A store is 14**: the write row sits beyond `ldp`'s reach, so tag and
  bias are two loads, and the value takes a `mov` before the store even
  when it is already in a pinned register. `ldq_u` tests the alignment of
  an address it has just aligned.
- **A block exit** to a cached successor is about 10 on its hit path: the
  count, a 64-bit exit-record address (up to 4 `mov`s), two epoch loads,
  compare, branch, body load, `br`. A backward branch adds the
  6-instruction gate. Branchy code runs 6-11 guest instructions per block,
  so exits are a third of `makecab`'s and `call`'s hot path, and two
  thirds of `div`'s.
- **The operate emitter shuttles through x0/x1.** `addl r4, 1` is
  `mov w0,w4; mov w1,1; add; sxtw; mov x4,x0` (5) where
  `add w4,w4,#1; sxtw` would do (2). `extbl` is 7 where `lsl; lsr; and`
  would do (3, since AArch64 shifts take the low 6 bits of the count).
  `zapnot` with a literal loads its mask from a table (7) instead of using
  an immediate (1). `s4addl` is 6 for 2.
- **Unpinned registers** cost 0.02-0.4 memory accesses per guest
  instruction. `makecab` (0.31) and `stride` (0.40) are the highest, even
  with the adaptive set.

### The map, ranked (2026-09-26)

Ranked by share of the emitted hot path over the benchmark sections and
`makecab`, from the tables above. At 4.05 GHz, `makecab` at 1277 MIPS
spends ~3.2 host cycles per guest instruction and `alu` at 4190 ~1.

| # | part | frequency | host instrs each | share of hot path |
| --- | --- | --- | --- | --- |
| 1 | loads | 15-26% of guest instrs | 12 | 22-39% |
| 2 | block exits | one per 6-11 guest instrs in branchy code | ~10 on a cached link, +6 gate if backward | 30-36% of `makecab`/`call`/`branch`, 63% of `div` |
| 3 | stores | 6-20% | 14 | 7-30% |
| 4 | integer arithmetic | 36% of `makecab`, 10-32% elsewhere | 4.5 | up to 19% |
| 5 | shift / byte manipulation | 5-34% | 4-7 | 6-18% |
| 6 | FP | the `fp` section | 17-18 (memory), 16-36 (operate) | ~60% of `fp` |
| 7 | in-block exits | per taken mid-block branch | as #2 | 3-14% |
| 8 | unpinned registers | 0.02-0.4 memory accesses per guest instr | | |
| 9 | helpers | | | time: 1.6% of `makecab`, 8.9% of `stride` |
| 10 | dispatch + interpreter | | | time: 4-7% |

Why each costs what it does:

1. loads: 9 of the 12 re-check the translation;
2. block exits: count, 64-bit exit-record address, epoch check, indirect
   branch;
3. stores: the load's probe, but tag and bias in two loads, and a copy of
   the value;
4. integer arithmetic: shuttled through x0/x1; literals materialised;
5. shift / byte manipulation: no AArch64 bitfield idioms; `zapnot` masks
   from a table;
6. FP: the probe, plus FPCR rounding and trap emulation;
7. in-block exits: as #2;
8. unpinned registers: `stride` and `makecab` highest;
9. helpers: first-touch pages;
10. dispatch + interpreter: the gate returning to the dispatcher.

A native compiler emits ~1-1.5 host instructions per Alpha instruction;
this one emits 7-14. Most of the gap is structural: a translation check on
every access, and a hand-off on every short block. Emitter quality (#4 and
#5) is the rest, and the easiest part.

Next, by instructions saved (not time until measured):

- peepholes for #4 and #5, ~1 host instr per guest instr on `makecab`;
- reusing a probe for the same page (37% of the benchmark's memory ops are
  candidates, ~8 instructions each, on the address chain);
- a cheaper exit (~4 of its 10);
- stores 14 -> 11.

All four were then done or tried: ["Peepholes"](#peepholes-the-operate-emitter-in-place),
["Probe reuse"](#probe-reuse), and the literal-pool exit and the cheaper
stores in ["Changes that did not pay off"](#changes-that-did-not-pay-off).

### Peepholes: the operate emitter in place

*2026-09-26.* From the map (#4 and #5 above), behind
`ALPHABOX_JIT_PEEP=0`:

- `ADDL`/`SUBL`/`S4`/`S8` in 32-bit registers, in place: the scale is a
  shifted operand, a literal an immediate, and the sign extension goes
  straight into the destination. `addl zero, Rb`, Alpha's
  sign-extend-longword idiom, is one `SXTW`. `addl Ra,#1` went 5 -> 2
  instructions, `s4addl` 6 -> 2.
- Logical operations with a literal take it as an AArch64 logical
  immediate where it encodes (the complement for `BIC`/`ORNOT`/`EQV`):
  3 -> 1.
- `EXT`/`INS`/`MSK`/`ZAP` with a literal selector: one `UBFX`/`UBFIZ`, or
  one `AND` with an immediate (`zapnot` 7 -> 1). With a register selector
  they rely on variable shifts taking the count modulo 64, which drops the
  masking (`extbl` 7 -> 3).

JIT_VERIFY on the snapshot: the whole benchmark (4.05G compiled-block
executions) and `makecab` (994M), 0 mismatches. Same binary, host busy with
another session's builds and guests (`--busy-ok`; ledger rows `peep-axp`,
`peep-cab`), results identical, both resolved:

| section | MIPS without | MIPS with |
| --- | --- | --- |
| `alu` | 4183 | 4468 |
| `branch` | 3135 | 3234 |
| `call` | 3662 | 3847 |
| `ldst` | 4158 | 4701 |
| `fp` | 2371 | 2440 |
| `byte` | 4654 | 5411 |
| `div` | 5323 | 5829 |
| `sort` | 3081 | 3202 |
| `makecab` | 1315 | 1394 |

MIPS here come from the same runs as the timings (see
[Measuring it yourself](#measuring-it-yourself)).

### Probe reuse

*2026-09-26.* A memory op on the same base register as the block's previous
one (same page-cache row, displacement within 8 KB, base unchanged in
between) tests at run time whether it is on the page the previous probe
found. The page is kept in x16 and its bias in x3.

- If it is, the op goes straight to the access: 6 instructions for a
  store, where the probe and store took 14. If not, it probes as usual.
- `a64_plan_reuse` decides per block, allowing only ops known to leave x3
  and x16 alone between producer and consumer.
- A producer's cold stub leaves x16 = 1, which no aligned address matches
  (the test includes bit 0), so only aligned accesses consume. Byte loads
  and stores do not.
- `ALPHABOX_JIT_REUSE=0` turns it off.

The store path also stores straight from the pin (or XZR) instead of
copying to x12 first, and LDQ_U/STQ_U no longer test the alignment of an
address they have just aligned.

The first version counted `LDQ_U R31, 0(SP)` (UNOP, which emits nothing) as
a probe. The next op then reused x3/x16 left by an earlier block, from
another address space or the other row, and Windows 2000 died during
start-up. The planner now skips loads into R31. The verify lane cannot
catch such a bug: it sends every memory op through the helper. The checks
are a Windows boot and `perf_ab`'s identical results.

Same binary, busy host (`--busy-ok`; ledger rows `reuse-axp`,
`reuse-cab`), results identical. The benchmark resolved at -11.0% total;
`makecab` is inconclusive (-0.9%; 5% of its memory ops are candidates):

| section | MIPS without | MIPS with |
| --- | --- | --- |
| `alu` | 4487 | 4843 |
| `branch` | 3295 | 3633 |
| `call` | 3633 | 4577 |
| `ldst` | 4642 | 4790 |
| `fp` | 2475 | 2510 |
| `byte` | 5646 | 5690 |
| `div` | 5794 | 5852 |
| `sort` | 3263 | 3768 |
| `makecab` | 1365 | 1375 |

### Where makecab's time goes: a host profile

*2026-09-27.* `test/tools/jit_profile.sh` samples the emulator with macOS
`sample` while a workload runs from the snapshot, on the `JIT_DISASM` lane.
That lane lists every block with its host address, compile time and
instruction bytes, so each sampled address maps to its block and
instruction, even after a reclaim has reused the address.

On `makecab`, the CPU thread spends **94-95% in compiled code**; the
dispatcher, helpers and devices are under 5% together. Most of that time is
in the LZX match finder: the hottest block (guest `101d8ec`, 16
instructions) takes 26-27%, the top two 37-40%.

Annotated, the top block's samples split roughly as follows:

- **~40%** right after the data-dependent branch of the byte-compare loop
  (`subl`, `bne`): mispredictions. The next block, `bge` then `cmple`, is
  almost all mispredictions too. Native code pays the same penalty.
- **~31%** at the cold stub of one load (`ldq_u a2, 0(t1)`): its inline
  probe misses often and goes through the second-level thunk. That is ~8%
  of all compiled-code time. The other window load, `ldq_u a5, 0(t4)`,
  rarely misses.
- **~13%** on the window byte load itself: host memory latency.
- The arithmetic (`addl`, `extbl`, `lda` and their `sxtw`s) is 0-1 samples
  each. That is why the peepholes and the exit trim measured little here.

So `makecab` is bound by stalls: mispredictions, one missing probe, memory.
Instruction count is not the limit.

### A compact level 1: four times the slots in the same 4 KB

*2026-09-27.* The profile's second item was one load's page-cache detour.
`JIT_STATS` now counts the memory ops' cold stubs per site: entries, and at
the last entry the address and what occupied the level-1 slot.

The `t1` load (guest `101d904`) entered its stub ~290k times per 100M
instructions, and `makecab`'s top eight stubs together ~1.15M. Every entry
was a conflict: a different page held the slot each time (LZX's window, its
match candidates and its hash tables all over memory). At ~40-50 cycles a
detour, that was ~15% of `makecab`'s time.

The inline probe reads only two words of a 64-byte slot, tag and bias. So
compiled code now probes a mirror of level 1, `dpc_l1`: 16-byte
`{tag, bias}` slots, 256 a row, in the same 4 KB a row that 64 full slots
took.

- The full slots (`data_page_cache`, for the C helpers and the x86-64
  emitter's probe) moved after `state`, and every write to one updates its
  mirror entry (`dpc_sync`; the level-2 thunk writes both).
- The layout in front of `state`, and with it the guest registers' reach,
  is unchanged.
- `ALPHABOX_JIT_DPC_SLOTS=64` masks the index back down, for a same-binary
  A/B.

Stats lane, `makecab`, median per busy window: top-8 stub entries 1.15M ->
0.55M, the `t1` load's 296k -> 126k. Not a quarter: the rest are pages
colliding at random, or capacity.

`perf_ab` (ledger `l1slots-cab`, `l1slots-axp`, busy host, results
identical): **`makecab` -7.4%, 1378 -> 1448 MIPS, resolved**. The benchmark
is inconclusive at -1.0%, but every section's MIPS moved up (`ldst` 4564 ->
4822, `div` 5418 -> 5795).

(The first build's thunk used `STP` with a register offset, which does not
exist. It failed to assemble, every stub fell back to the helper, and SRM
and Windows both still passed. `srm_run.sh`'s emit-error check caught it.)

## Many short processes

Measured on 2026-12-13 with a JIT_STATS build and Windows 2000 on two
processors running `cmd /c for /l %i in (1,1,1500) do @cmd /c ver >nul`
(`win_workload.sh`), one run per row, so the times are indications and
not ledger figures.

A block is keyed by its address space, and each new `cmd.exe` is a new
one: per 100 million instructions about 20 000 blocks were compiled, all
but about 4 000 of them code already compiled for the process before.
The dispatcher now takes such a block over when the address, the mode,
the physical page and the source words agree (`CJitEngine::adoptable`;
`ALPHABOX_JIT_ADOPT=0` for the old behaviour). Compiled code holds
nothing that depends on the address space number, and every link into it
is checked against the epoch, which each address space change moves.
Per 100 million instructions, off and on: compiles 20 000 and 4 000,
instructions run compiled 93% and 98.7%, code cache growth 16 MB and
3.4 MB. The workload's time did not change, because of the next point.

The processors were asleep about 70% of the time, each sleep running its
full millisecond, with next to no disk interrupts. NT gives a thread to
an idle processor by writing its NextThread, without an interrupt, so
the sleeping processor saw it only when the sleep ran out. While another
processor is running, an idle one now sleeps
`ALPHABOX_IDLE_HANDOFF_US` microseconds (default 20):

| Handoff sleep | Workload | Host CPU at an idle desktop |
| --- | --- | --- |
| 0 (one millisecond) | 121.1 s | 3.0 to 3.7% |
| 100 | 91.2 s, 91.3 s | 3.7 to 4.2% |
| 20 | 80.7 s | 3.1 to 3.5% |

The host does not sleep as briefly as asked (the average sleep at 20 was
about 0.2 ms), and the processors still sleep about 65% of the time at
the best setting: that remainder is not explained. Two further steps
were tried and removed for showing nothing: waking the other sleepers
when one is woken by an interrupt (91.2 s), and not sleeping at all for
300 microseconds after real work (89.2 s). The host cost with one busy
processor and one idle was not measured.

The same run priced the link epoch: an address space change moved it
3 000 to 5 000 times per 100 million instructions, with about 900 000
stale links found, one per 110 instructions. Of the time a processor
was awake, about 18% went to compiling and about 14% to the rest of the
dispatcher, those misses included. The code arena was reclaimed 3 or 4
times in the whole run.

## The cycle counter

*2026-09-19.* A Windows 2000 guest reads RPCC about **21 million times a
second** (1.5 billion in ninety seconds of booting) and never reads RC or
RS at all. A host profile of the emulator during that boot puts 88% of the
CPU thread inside the helper serving them.

Each read syncs the wall-clock cycle counter, which means reading the host
clock. On this host the same underlying counter costs 14.8 ns through
`std::chrono::steady_clock::now()`, 5.0 ns through `mach_absolute_time()`,
and 0.28 ns read as a register. The sync now reads the register where there
is one.

This is worth 6% of a CPU-bound guest workload: the `cmd` loop above went
from a 65.8 s median to 61.6 s, with the two sets of runs not overlapping
(70.0/65.8/65.6 against 61.6/59.5/61.6).

Finding that took three tries, and the two failures are the lesson:

- The arithmetic benchmark showed nothing, because a tight Alpha loop never
  reads RPCC.
- Booting showed nothing, because the guest spends those reads inside delay
  loops bounded by real time: a cheaper read buys more spinning, not an
  earlier desktop.
- Only a guest doing real work with an operating system around it exercises
  the path at all.

**A change can be real and still be invisible to every benchmark you happen
to have.**

*2026-10-29.* The counter keeps to the processor's interval timer
([cpu-fidelity.md](cpu-fidelity.md), "The cycle counter keeps to the
interval timer"): the AArch64 stub loads two more fields and runs six more
instructions a read, and each tick computes the bound. Measured inside one
binary, with the bound off in the base arm (`ALPHABOX_CC_BOUND=0`, an A/B
switch removed after these runs), the desktop snapshot, three rounds:

- On a busy host (`--busy-ok`, a JIT build at `fd64252`): another
  project's builds and guests kept the host busy for over two hours.
  Ledger `rpccbound-axp-busy` [8015, 7921, 7906] -> [7929, 7875, 7992]
  ms, +0.1%, and `rpccbound-cab-busy` [7070, 6300, 6080] -> [6430, 6610,
  6090] ms, +2.1%: both inconclusive.
- With perf_ab waiting out that project's builds (twenty minutes at a
  time; one axp run gave up after eight overlapped rounds), `build-jit` at
  `e6ae3ce`: ledger `rpccbound-axp-jit2` [8398, 8210, 8179] -> [8226,
  8242, 8304] ms, +0.4%, and `rpccbound-cab-jit` [7700, 7740, 7750] ->
  [7710, 7520, 7740] ms, -0.4%: both inconclusive, every section's results
  identical. The slowest run with the bound against the fastest without
  it is +1.5% (axp) and +0.5% (cab). In each workload one arm spread 2.7%
  or 2.9%, each by a single run, and each such run makes the arm without
  the bound look the slower. The switch was removed on that bound.
- The interpreter, timed first by mistake: `build-default` in a checkout
  configured before the JIT became the default (2026-10-23) was still an
  interpreter build, and stays one until `ES40_DISABLE_ASMJIT` is dropped
  from its cache. Check that `alphabox --version` lists the JIT before
  timing it. Ledger `rpccbound-axp-quiet` +0.9% (spreads 1.3% and 1.9%)
  and `rpccbound-cab-quiet` -0.9% (2.8% and 6.8%).

The commands, on `9892207` or earlier (the switch is gone after it):

```
B=build-jit/alphabox
for wl in axp cab; do
  test/tools/perf_ab.py rpccbound-$wl $B $B --env-base ALPHABOX_CC_BOUND=0 \
    --workload $wl --rounds 3 --snapshot
done
```

## Each processor's own tick

*2026-10-29.* Each processor fires its own interval tick
([cpu-fidelity.md](cpu-fidelity.md), "Every processor keeps its own
interval timer"), where processor 0 used to tick them all. Measured
against that broadcast inside one binary built only for the comparison
(the broadcast behind a switch, never committed:
`lab/runs/tick/ab-switch-9892207.patch`), the two-processor desktop
snapshot, the cycle counter's bound off in both arms: with the broadcast
processor 1 fires no tick of its own, so the bound would hold processor
0's counter alone. Ledger `tick-percpu-smp2c`, four rounds, [8226, 8210,
8281, 8062] -> [8460, 8359, 8203, 8453] ms, +2.3%, inconclusive (spreads
2.7% and 3.1%), every section's results identical. With
`tick-percpu-smp2b` (2026-10-28, two rounds, +1.6%) the runs with each
processor's own tick were the slower in five rounds of six, paired. It
may cost about 2%, unresolved. It stays, as a fidelity fix: it ended the
sixteen-processor ES80's slowdown after `init`. Not chased further.

The per-section MIPS that perf_ab prints are not usable on this
snapshot: they come from processor 0's rate windows only, and Windows
moves the benchmark between the two processors. MIPS figures come from
the one-processor snapshot (`sect_mips.sh`).

## The drawing engine

*2026-09-19.* Listing 5551 files in a console window draws **903,099,931
pixels**, over 259,344 drawing commands and 903,099,931 transfers: one
transfer per pixel. The guest's driver sets a rectangle up with the engine
and then feeds it the pixels one at a time, about 3500 per command, so the
cost of this workload is the cost of a pixel and nothing else. That is why
it is listed above as drawing-bound: the processor is barely involved.

`ALPHABOX_BLIT_STATS=1` makes the engine report this itself.

## Changes that did not pay off

*Collected from 2026-09-19 on.* Recorded so they are not tried twice. Each is still in the tree where it is
strictly better code; none of them is in it for a speedup.

**Device lookup: a flat bounds array + last-hit cache** instead of walking
~100 separately allocated ranges.

- Expected: cheaper MMIO.
- Measured: no change (18 s either way).

**Not invalidating block links on an address-space switch** (an unsafe
experiment).

- Expected: longer chains.
- Measured: slower, if anything.

**Hashing the data-page-cache index instead of slicing it.**

- Expected: fewer of the 373k read-helper calls per 100M instructions.
- Measured: it worked (reads 364984 -> 242727, writes 45560 -> 115) and
  still lost: 2-3% faster on the `cmd` loop, **6.5% slower** on
  `nt_bench.sh axp` (24429 against 26007 ms, three runs each, no overlap).
  Two instructions on every hit, to remove only conflict misses. Reverted.

**Computed-jump inline cache 1024 -> 16384 entries** (`kIndBits` 10 -> 14),
on QEMU's measured -8.7% wall for the same change on an Alpha guest.

- Expected: fewer dispatcher round-trips.
- Measured: dispatcher round-trips did roughly halve at matched window
  indices, and the wall clock did not resolve: 57.3 against 55.3 in round
  one, 56.2 against **58.4** in round two. Opposite signs, so no effect we
  can measure.

**Data page cache 64 -> 256 slots per direction** (`kDpcBits` 6 -> 8),
512 KB -> 2 MB of coverage.

- Expected: fewer of the 373k read-helper calls per 100M instructions.
- Measured: read-helper calls 373634 -> 343914, only 8%, and the workload
  did not move (61.7 s against 59.4 s). The probe misses are not conflict
  misses, so slot count is the wrong lever.
- (That was the `cmd` loop. On the memory sections and `makecab` the misses
  later turned out to be conflicts, and 256 level-1 slots in the same 4 KB
  paid there: see
  ["A compact level 1"](#a-compact-level-1-four-times-the-slots-in-the-same-4-kb).)

**A static exit loads its record's address from the block's literal pool**
(1 PC-relative LDR) instead of building it (MOVZ + 2 MOVK).

- Expected: the exit 10 -> 8 instructions, a third of branchy code's hot
  path.
- Measured: no change. Benchmark MIPS within noise in every section
  (`call` 4605 -> 4594), `makecab` 1448 -> 1455 MIPS, both inconclusive,
  quiet host (ledger `exitlit-axp`, `exitlit-cab`). The address build was
  off the critical path; what an exit costs is its dependent
  load/compare/branch and the indirect `br`, not its length. Kept: it is
  less code.

**Stores 13 -> 11.** The level-1 mirror's read and write entries
interleaved (32 bytes an index), so a store loads its tag and bias with one
LDP too; and a zero-displacement access on a pinned base probes through the
pin instead of copying it to x2.

- Expected: fewer instructions on every store and on `0(base)` accesses.
- Measured: `ldst` -2.2% (4842 -> 4937 MIPS, resolved); the rest within
  noise, `makecab` 1524 -> 1534 MIPS (ledger `stores-axp`, `stores-cab`).
  Off the critical path, as expected. Kept: less code.

**A victim way behind the TB index's eight**: a translation pushed out of a
full set parked for one more lookup.

- Expected: fewer false-negative index misses, the few that the eight ways
  leave.
- Measured: **+0.8%** (21046-21250 ms against 21257-21398, two builds),
  inside the layout band two builds differ by. With three false negatives
  in 6.3M probes there was almost nothing for it to catch. Dropped.

**The alignment test folded into the page-cache compare** (from the
ES40-Emu survey): an aligned access keeps its low address bits in the
masked address it compares with the slot's tag, so a misaligned one misses
the cache and goes to the helper, and the separate TST and branch go.

- Expected: one test and one branch fewer on every aligned load and store.
- Measured: nothing usable. One run inconclusive (`alignfold-axp`, +16.4%
  on a round another session's build slowed), the second void for the same
  reason (`alignfold-axp2`); the host was never quiet long enough for a
  third. It passed a Windows boot. Not merged.

### Return prediction

The survey below names it as what every comparable emulator does: compile a
guest call and return as a host `BL` and `RET`, so that the host's return
predictor pairs them. It was built on 2026-12-12 as a return stack of 16
entries per processor (`ALPHABOX_JIT_RAS=1`; `jitemit_a64.hpp`, "Return
prediction"): a compiled `JSR` or `BSR` pushes the guest return address,
with the mode, and the address of its landing code, and a compiled `RET` to
the top entry's address leaves through a host `RET`. On an SRM boot 546 of
589 million compiled returns left that way, where the computed-jump cache
hits about four in ten.

It did not show in the time. Same binary, return stack off against on:

| Ledger label | Workload | Result |
| --- | --- | --- |
| `ras-axp` | axpbench, all sections, 3 rounds | -0.2%, inconclusive |
| `ras-cab` | makecab, 3 rounds | -1.9%, inconclusive |
| `ras-call10` | axpbench `call` at scale 10, 4 rounds | -6.8%, inconclusive |
| `ras-call10b` | the same, 8 rounds | +2.8%, inconclusive |

In the last two a few rounds of one arm ran about 15% slow, first the arm
without the stack and then the arm with it; the fast rounds of both arms
were the same, 2710 to 2750 ms. The `call` section is a loop around a leaf
function with one return address, which the computed-jump cache already
serves on every pass, and the host predicts an indirect branch with one
target as well as it predicts a return. A workload whose returns go to many
callers would be the one to show a gain; none of the three here is that
enough to be measured on this host. It stays off by default and behind the
switch until a measurement resolves, either way. The oracle's `jitcall`
group runs with it on.

### And some that did, for contrast

**The 8514/A pixel routine**: a mask instead of six divides, direct memory
instead of eight virtual calls. The listing 20 s -> 18 s.

**Reading the host clock as a register** instead of through
`steady_clock`. The `cmd` loop 65.8 s -> 61.6 s.

**Four instructions off the inline memory access** (`ubfx` index, `ldp` for
tag+bias, the displacement folded into one `add`, loading into the
destination's pin). The access sequence went 16 -> 12 host instructions;
`nt_bench.sh axp` **-4.6%**, 24335-24640 ms against 23328-23398, no
overlap. `stride` was flat, because it misses the page cache on every
access and never runs the probe.

**An advisory page -> TB-entry index in front of `FindTBEntry`'s linear
scan.** `nt_bench.sh axp` **-4.6%** via `perf_ab.py` (22570-22695 ms ->
21562-21609, results identical): `ldst` -25.7%, `byte` -13.3%, `stride`
only -3.0%. The prediction was the reverse.

- The hypothesis recorded then: `stride`'s consecutive pages share one
  granularity-hint entry, so the last-match guess already hit there, and
  `ldst`/`byte` alternate between an array page and the stack, which
  defeats a single guess.
- The test proposed was per-section helper-call and TB-miss counts from
  single-section runs (`nt_snap.sh run ... axp <section>`), and for
  `stride` a count of PAL-mode DTB-miss flows. If those dominated, the
  lever was a larger host-side shadow of translations consulted before a
  miss is delivered to PALcode.
- Followed up since: the shadow (next item) and the exact TB index
  (["The TB index"](#the-tb-index)) replaced this hint.

**A shadow of 4096 8 KB data translations** kept past TB eviction, refilled
from inside `FindTBEntry` instead of trapping to PALcode. `nt_bench.sh axp`
**-8.1%** via `perf_ab.py` (21210-21523 ms -> 19601-19656, results
identical): `stride` **-75.8%** (predicted -40), `byte` -9.6%.

- Recorded then as unexplained: `ldst` +6.7% and `sort` +5.7%, no overlap,
  predicted flat.
- Explained since: a same-binary A/B found `ldst` -1.8% and `sort` -2.9%;
  the two-build numbers were code layout (see
  ["The shadow, and what a miss really cost"](#the-shadow-and-what-a-miss-really-cost)).

**Branching on a conditional terminator's own condition** instead of
building both successor PCs and comparing them. `nt_bench.sh axp`
**-2.2%**, 23000-23015 ms against 22476-22515. `div` **-12.5%**, because
the benchmark's compiler emits division as an inline restoring loop of
conditional branches.

Together those compound to about **6.7%** on that benchmark. Quote the two
measured deltas rather than the difference between the first and last
absolute numbers: the same binary measured 23328-23398 ms in one sitting
and 23000-23015 in the next, so there is ~1.5% of drift between sittings
that only a within-pair comparison controls for.

## What other emulators do here, and what they gave up on

Surveyed in September 2026 against Dolphin, QEMU TCG, PCSX2, PPSSPP,
RPCS3, box64, FEX, dynarmic and the binary-translation literature
([jit-techniques.md](jit-techniques.md) has the detail). The three
findings that agreed across independent sources:

- **Nobody else validates a block link against a global counter.** Dolphin
  puts the processor mode into the block's *identity* and treats a link as
  valid until the target block is destroyed, keeping a reverse index
  (`links_to`) so destroying a block unpatches its inbound links. QEMU
  reaches the same place by keying blocks physically and chaining only
  within a page. Either way the invalidation is surgical, never global.
- **Nobody else consults a data structure on a link hit.** Dolphin, PCSX2,
  PPSSPP and RPCS3 all patch a direct branch into the compiled code, so a
  taken link is one predicted branch; Dolphin even folds the cycle-budget
  test into its condition. Our two-slot cache costs four dependent loads
  and an indirect branch the host cannot predict.
- **Nobody else uses a per-site inline cache for indirect branches.**
  Dolphin has none at all: it makes guest calls and returns into real host
  `BL`/`RET` so the host's own return predictor works, measured at 8%.
  QEMU uses one large PC-hashed table probed inline, measured at 95.8% hit
  against our 40%. (Ours is in fact one table too, of 1024 entries indexed
  by the target PC; growing it 16x measured as no change, above.) Alpha
  tags `JSR`/`RET` architecturally, so we can classify at compile time with
  no heuristic.

The point of that last trick is finer than "keep a shadow stack", and it is
the same in Rosetta 2 (which reserves a memory region named *Rosetta Return
Stack* for it) and in Transitive's patent on the technique: **validate in
software, predict in hardware**.

A guest return compiled as anything other than a host return is an
indirect branch, and the patent puts the cost
plainly: it is "very difficult for target hardware to effectively predict
the addresses of indirect branches, and not surprisingly such a solution
can perform very poorly". The software stack only checks that the return
went where it should; the host's return-address predictor is what makes it
fast.

### The trace tier stays dormant

The tier was measured as a net loss (traces preempt block chaining) and
kept off; on 2026-10-22 it was deleted (the JIT audit, JIT-10: its 4.5 MB
cache per processor was still zeroed and walked), and git keeps it. The
outside evidence is emphatic enough that this should not be revisited
without a new reason:

- IBM's production trace JIT, retrofitted from its own method JIT, reached
  **95.5%** of it on DaCapo (10.5% more code, 27% more compile time, worse
  startup), winning on one benchmark of thirteen and losing by over 15% on
  three (CGO 2011). The same authors later measured each basic block
  duplicated **13 times** across traces, with 40% of traces short-lived.
- Mozilla deleted TraceMonkey entirely, 67,643 lines, because a method JIT
  with type inference was faster on average and being knocked off trace
  "happens a lot - more than anyone expected".
- The one positive trace-versus-method result is against HotSpot's
  *non-optimizing* compiler; against the real one the same system reached
  67% / 85% / 93% on SPECjbb2005 / SPECjvm2008 / DaCapo.
