/* Alphabox Alpha Emulator
 * Copyright (C) 2020 Tomáš Glozar
 * Copyright (C) 2026 Artur Goulão
 * Website: https://github.com/lenticularis39/axpbox
 *          https://github.com/artur/alphabox
 *
 * Forked from: ES40 emulator
 * Copyright (C) 2007-2008 by the ES40 Emulator Project
 * Copyright (C) 2007 by Camiel Vanderhoeven
 *
 * Contains code from ES40-Emu:
 * Copyright (C) 2025-2026 gdwnldsKSC and the ES40-Emu contributors
 * Website: https://github.com/ES40-Emu/es40
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301,
 * USA.
 *
 * Although this is not required, the author would appreciate being notified
 * of, and receiving any modifications you may make to the source code that
 * might serve the general public.
 */

/**
 * \file
 * Contains the definitions for the emulated DecChip 21264CB EV68 Alpha
 *processor.
 **/
#if !defined(INCLUDED_ALPHACPU_H)
#define INCLUDED_ALPHACPU_H

#include <type_traits> // std::remove_reference_t for the TB entry alias
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

#include "CpuModel.hpp"
#include "System.hpp"
#include "SystemComponent.hpp"
#include "Tarantula.hpp"
#include "TickSchedule.hpp"
#include "WakeSemaphore.hpp"
#include "cpu_defs.hpp"
#ifdef ALPHABOX_HVF
#include "HvRuntime.hpp"
#endif
class CJitEngine;   // JIT block-cache engine (ES40_JIT builds)
class CDebugTarget; // the guest debugger's run control (src/debug)

/// The processor executing on this thread, or nullptr on a device thread.
/// Diagnostics only (the unknown-access trace): never a control path.
extern thread_local class CAlphaCPU *t_running_cpu;

/// Is this a well-formed virtual address for the current VA size? Defined
/// with address translation in AlphaCPU.cpp; the JIT's memory helpers in
/// AlphaCPU_jit.cpp have to ask the same question before translating.
bool alpha_valid_va_form(u64 virt, bool va48);

/// For a routine on the path of every page-cache miss, from the interpreter
/// and from the JIT's memory helpers: `inline` alone left virt2phys_fast a
/// function of its own in the AArch64 JIT build, a call on that path that
/// the copies it replaced did not make.
#if defined(_MSC_VER)
#define ALPHABOX_FORCE_INLINE __forceinline
#else
#define ALPHABOX_FORCE_INLINE inline __attribute__((always_inline))
#endif

// Bumped by every CPU's instruction-cache flush (IC_FLUSH / IMB). Each CPU's
// JIT compares it at the start of a dispatch batch and flushes its own block
// cache when another CPU flushed: compiled blocks are per-CPU, but guest code
// pages are shared, so new code loaded by one CPU must invalidate the others.
inline std::atomic<u64> g_jit_code_flush{0};

// Bumped by every CPU's instruction-cache flush (IC_FLUSH / IMB), whether or
// not it found code written. Each CPU compares it at its periodic check (the
// JIT's dispatch batch, the interpreter's timer check) and drops its own
// instruction-cache lines when another CPU flushed. The 21264's Icache is
// not coherent either ("Icache coherence is not maintained by hardware",
// EV68CB/DC HRM 4.5.1), but its blocks are 64 bytes: a processor keeps old
// code only where it fetched those very bytes. A line here is 2 KB, so a
// processor that ran anything near a patched instruction kept the old one
// past the writer's IMB, until its own. Linux patches CALL_PAL WTINT out of
// arch_cpu_idle on the first processor that traps on it, with an IMB there
// only (traps.c, do_entIF); with four EV7s the boot processor, which had run
// copy_thread in the same 2 KB, then trapped on the old instruction and
// died (docs/linux.md). Seeing another processor's change at its IMB is more
// coherent than the hardware, which the architecture allows.
inline std::atomic<u64> g_icache_flush{0};

/// Number of entries in the Instruction Cache
#define ICACHE_ENTRIES 1024
// Size of Instruction Cache entries in DWORDS (instructions)
#define ICACHE_LINE_SIZE 512
/** These bits should match to have an Instruction Cache hit.
    This includes bit 0, because it indicates PALmode . */
#define ICACHE_MATCH_MASK (u64)(U64(0x1) - (ICACHE_LINE_SIZE * 4))
                  /// DWORD (instruction) number of an address in an ICache
                  /// entry.
#define ICACHE_INDEX_MASK (u64)(ICACHE_LINE_SIZE - U64(0x1))
/// Byte numer of an address in an ICache entry.
#define ICACHE_BYTE_MASK (u64)(ICACHE_INDEX_MASK << 2)
/// Number of entries in each Translation Buffer
#define TB_ENTRIES 128 // as the real EV68 (16 thrashed data-TB misses under NT)

/**
 * \brief Emulated CPU.
 *
 * The CPU emulated is the DECchip 21264CB Alpha Processor (EV68).
 *
 * Documentation consulted:
 *  - Alpha 21264/EV68CB and 21264/EV68DC Microprocessor Hardware Reference
 *Manual [HRM] (http://download.majix.org/dec/21264ev68cb_ev68dc_hrm.pdf)
 *  - DS-0026A-TE: Alpha 21264B Microprocessor Hardware Reference Manual [HRM]
 *(http://ftp.digital.com/pub/Digital/info/semiconductor/literature/21264hrm.pdf)
 *  - Alpha Architecture Reference Manual, fourth edition [ARM]
 *(http://download.majix.org/dec/alpha_arch_ref.pdf)
 *	.
 **/
class CAlphaCPU : public CSystemComponent {
public:
  /// The part this processor is (identity and extensions).
  const cpu_model &model() const { return *m_model; }

  void flush_icache_asm();
  virtual int SaveState(FILE *f);
  virtual int RestoreState(FILE *f);
  void irq_h(int number, bool assert, int delay);
  void count_down_irq(int line, int step);
  inline bool int_deliverable() const;
  void irq_trace_entry(); // ALPHABOX_IRQTRACE: interrupt-storm diagnosis
  void irq_trace_ipr(const char *what, u32 fn, u64 val);
  /// HW_MFPR's value and HW_MTPR's effect on the IPR `function` names
  /// (cpu_pal.hpp), for both engines: the interpreter's DO_HW_MFPR and
  /// DO_HW_MTPR and compiled code's jit_hw_mfpr and jit_hw_mtpr. `jit` names
  /// the engine in the IRQ trace.
  inline u64 hw_mfpr(u32 function, bool jit = false);
  inline void hw_mtpr(u32 function, u64 value, bool jit = false);
  /// The FLTV (opcode 0x15) and FLTL (0x17) operates, for both engines
  /// (execute() and jit_fltv, jit_fltl). False for a function code that is
  /// none of them.
  bool fltv_operate(u32 ins, u32 function);
  bool fltl_operate(u32 ins, u32 function);
  /// The 21464's paired single (opcode 07, AlphaCPU_paired.cpp) on a row
  /// with CPU_EXT_EV8, for both engines (execute() and jit_paired). False
  /// for a code the sheet does not assign (OPCDEC).
  bool paired_operate(u32 ins);
  u32 paired_add(u32 a, u32 b, u32 ins, bool sub);
  u32 paired_mul(u32 a, u32 b, u32 ins);
  u32 paired_cmp(u32 a, u32 b, u32 ins, int op);
  u32 paired_maxmin(u32 a, u32 b, u32 ins, bool max);
  u32 paired_cvt(u32 b, u32 ins);
  u32 paired_est(u32 b, u32 ins, bool root);
  int get_cpuid();
  void flush_icache();
  void note_ic_flush_pc();  // ALPHABOX_TRACE_ICFLUSH: histogram of the PC that
                            // issued each icache flush
  void dump_ic_flush_pcs(); // ...printed when the CPU goes away

  virtual void run(); // Poco Thread entry point
  void run_loop();    // the dispatch loop run() ends in
#ifdef ALPHABOX_HVF
  static uint64_t hv_run_loop(void *self); // run_loop() as a VM entry
#endif
  void execute();
  void release_threads();

  void set_PAL_BASE(u64 pb);
  virtual void check_state();
  void report_opcdec(u32 opcode, int function); // %CPU-W-OPCDEC, once each
  /// The processor a configuration section describes; `tpu` > 0 for the
  /// other thread processing units of an EV8 chip, which share its section
  /// (docs/platforms/ev8.md, S4).
  CAlphaCPU(CConfigurator *cfg, CSystem *system, int tpu = 0);
  virtual ~CAlphaCPU();
  u64 get_r(int i, bool translate);

  /// Whether ALPHABOX_TRACE_CALLS asked for the subroutine-call trace.
  /// Read once at startup: this sits in the interpreter's hot path.
  static bool trace_calls_on() { return s_trace_calls; }
  /// Report a call the first time this site reaches this routine.
  void trace_call(u64 from, u64 to);
  static bool s_trace_calls;
  u64 get_f(int i);
  void set_r(int reg, u64 val);
  void set_f(int reg, u64 val);
  u64 get_prbr(void);
  u64 get_hwpcb(void);
  u64 get_pc();
  u64 get_pal_base();

  void enable_icache();
  /// LoadROM's SRM decompression, on the main thread before the CPU threads
  /// exist: run at most `budget` instructions, stopping before the first one
  /// whose address is below `floor`. Exactly there, not at the end of a
  /// dispatch batch: LoadROM saves the PC and memory it stops at as
  /// decompressed.rom, and a batch's worth of the console's own start-up run
  /// past the jump into it is state that a start from that file would not
  /// have (the registers those instructions set are not saved). Returns
  /// true once the PC is below `floor`.
  bool run_until_below(u64 floor, int budget);
  void restore_icache();

  bool get_waiting() { return state.wait_for_start; };
  /// The interrupts this processor has taken, counted at execute()'s
  /// interrupt entry. A processor that sends it a halt waits for the count
  /// to move before it goes on (CEv7Csr::halt_wait).
  u64 interrupts_taken() const { return m_int_taken.load(); }
  /// Wait until interrupts_taken() is no longer `seen`, or this processor
  /// cannot run native code before it next looks for an interrupt (it is
  /// parked waiting for its start, in PALmode, or being stopped, or the
  /// machine is being reset or held by a debugger), or until `until`. False
  /// only when `until` came first.
  bool wait_interrupt_taken(u64 seen,
                            std::chrono::steady_clock::time_point until);
  /// Release a parked processor. Whoever starts one -- the console's DPR
  /// register, or start_secondaries() -- sets its PC first and then calls
  /// this, from ITS OWN thread. The release must therefore publish those
  /// writes: on a weakly ordered host the parked processor could otherwise
  /// see itself released while still holding the PC it was left with at
  /// reset, and begin executing at the primary's console entry.
  void stop_waiting() {
    std::atomic_thread_fence(std::memory_order_release);
    *const_cast<volatile bool *>(&state.wait_for_start) = false;
  }
  u64 get_clean_pc();
  void next_pc();
  void set_pc(u64 p_pc);
  void add_pc(u64 a_pc);

  u64 get_speed() { return cpu_hz; };

  u64 va_form(u64 address, bool bIBOX);

  int virt2phys(u64 virt, u64 *phys, int flags, bool *asm_bit, u32 instruction);
  /// What virt2phys_fast() found (JIT-08).
  enum VirtXlate {
    XL_OK = 0,    // translated: *phys (and *asm_bit) set
    XL_ACV = 1,   // a malformed address, a superpage outside kernel mode,
                  // or the entry's access bit clear
    XL_MISS = 2,  // not in the TB
    XL_FAULT = 3, // the entry's fault-on-read, -write or -execute bit set
  };
  /// virt2phys without its side effects (defined below the class).
  ALPHABOX_FORCE_INLINE int virt2phys_fast(u64 virt, int flags, int cm,
                                           u64 *phys, bool *asm_bit,
                                           int *entry);

  virtual void init();
  virtual void start_threads();
  virtual void stop_threads();
  void ResetForSystemReset();

  /// LDx_ARM and QUIESCE (the 21464's, CPU_EXT_EV8; docs/platforms/ev8.md,
  /// S3): this processor's watch_flag cleared (CSystem::cpu_watch_hit), or
  /// something needs it now (an interrupt raised for it, stopping it, the
  /// Marvel start hand-off). Any thread. Ends a QUIESCE in progress.
  using WatchWake = ::WatchWake;
  void quiesce_wake(WatchWake why);
  /// Something changed that a QUIESCE in progress decides on (an interrupt
  /// raised, a flush asked for): let it look.
  void quiesce_notify() {
    if (m_quiescing.load()) {
      std::lock_guard<std::mutex> g(m_quiesce_mx);
      m_quiesce_cv.notify_all();
    }
  }
  /// CSystem::watch_mark_gen() as of this processor's last flush of its
  /// page cache (CSystem::cpu_watch_settled).
  u64 watch_gen_seen() const {
    return m_watch_gen_seen.load(std::memory_order_acquire);
  }

private:
  // The guest debugger parks and steps the processor, reads its TBs and
  // moves its clock on after a stop (src/debug/DebugTarget.cpp).
  friend class CDebugTarget;
  std::unique_ptr<std::thread> myThread;
  std::atomic_bool myThreadDead{false};
  WakeSemaphore mySemaphore;
  bool StopThread = false;

  int get_icache(u64 address, u32 *data);
  u8 icache_exec_modes(u64 address, u64 v_a);
  // Would get_icache() hit line i for a fetch of `address` right now? The
  // same test as its fast probe, for the side-effect-free probes outside it.
  bool icache_line_hits(int i, u64 address) const {
    const auto &l = state.icache[i];
    return l.valid && l.gen == state.icache_gen &&
           (l.asn == state.asn || l.asm_bit) &&
           ((l.exec_modes >> state.cm) & 1) &&
           l.address == (address & ICACHE_MATCH_MASK);
  }
  int FindTBEntry(u64 virt, int flags);
  int initiate_acv_fault(u64 virt, int flags, u32 instruction);
  void add_tb(u64 virt, u64 pte_phys, u64 pte_flags, int flags, int asn);
  void add_tb_i(u64 virt, u64 pte);
  void add_tb_d(u64 virt, u64 pte, int dtb);
  void tbia(int flags);
  void tbiap(int flags);
  void tbis(u64 virt, int flags);
  void tbis_d(u64 virt, int asn);

  /* Floating Point routines */
  u64 ieee_lds(u32 op);
  u32 ieee_sts(u64 op);
  u64 ieee_cvtst(u64 op, u32 ins);
  u64 ieee_cvtts(u64 op, u32 ins);
  s32 ieee_fcmp(u64 s1, u64 s2, u32 ins, u32 trap_nan);
  u64 ieee_cvtif(u64 val, u32 ins, u32 dp);
  u64 ieee_cvtfi(u64 op, u32 ins);
  u64 ieee_cvtfi_n(u64 op, u32 ins, bool l32);
  u64 ieee_fadd(u64 s1, u64 s2, u32 ins, u32 dp, bool sub);
  u64 ieee_fmul(u64 s1, u64 s2, u32 ins, u32 dp);
  u64 ieee_fdiv(u64 s1, u64 s2, u32 ins, u32 dp);
  u64 ieee_sqrt(u64 op, u32 ins, u32 dp);
  int ieee_unpack(u64 op, UFP *r, u32 ins);
  void ieee_norm(UFP *r);
  u64 ieee_rpack(UFP *r, u32 ins, u32 dp);
  void ieee_trap(u64 trap, u32 instenb, u64 fpcrdsb, u32 ins);
  u64 vax_ldf(u32 op);
  u64 vax_ldg(u64 op);
  u32 vax_stf(u64 op);
  u64 vax_stg(u64 op);
  void vax_trap(u64 mask, u32 ins);
  void vax_unpack(u64 op, UFP *r, u32 ins);
  void vax_unpack_d(u64 op, UFP *r, u32 ins);
  void vax_norm(UFP *r);
  u64 vax_rpack(UFP *r, u32 ins, u32 dp);
  u64 vax_rpack_d(UFP *r, u32 ins);
  int vax_fcmp(u64 s1, u64 s2, u32 ins);
  u64 vax_cvtif(u64 val, u32 ins, u32 dp);
  u64 vax_cvtfi(u64 op, u32 ins);
  u64 vax_fadd(u64 s1, u64 s2, u32 ins, u32 dp, bool sub);
  u64 vax_fmul(u64 s1, u64 s2, u32 ins, u32 dp);
  u64 vax_fdiv(u64 s1, u64 s2, u32 ins, u32 dp);
  u64 vax_sqrt(u64 op, u32 ins, u32 dp);

  // New FP helpers.....
  void write_fpcr_arch(u64 arch_val);
  u64 read_fpcr_arch() const;

  bool icache_enabled;
  bool skip_memtest_hack = false;

  // ... ... ...
  std::chrono::steady_clock::time_point start_time;
  u64 cpu_hz;

  // This processor's interval timer: its own wall-clock schedule, which its
  // thread fires as it passes dispatch-batch boundaries
  // (interval_timer_poll), count-preserving and paced (TickSchedule.hpp).
  // Only this thread reads it.
  TickSchedule m_tick;
  u64 tick_last_icount = 0;     // instruction_count at the last observed tick
  u32 tick_seen_seq = 0;        // m_tick.fired() when last looked at
  u64 m_max_instr_per_tick = 0; // timer.max_instr_per_tick (0 = pacing off)
  /// The instruction-paced envelope is full: hold until this processor's
  /// tick is due (true) or something needs the thread first (false).
  bool tick_hold();

  // The host's monotonic clock, read as cheaply as the host allows.
  //
  // What this costs is not a detail: a guest RPCC read syncs the cycle
  // counter, and Windows 2000 reads RPCC about twenty million times a second,
  // so the read alone was a third of a core. Measured on an Apple M-series
  // host: std::chrono::steady_clock::now() 14.8 ns, mach_absolute_time()
  // 5.0 ns, the generic timer register 0.28 ns -- and they are all the same
  // counter. steady_clock merely reaches it through a call and a unit
  // conversion. Where the register is not ours to read, the standard clock
  // is what we have; ticks are then nanoseconds and nothing else changes.
#if defined(__aarch64__)
  static inline u64 host_ticks() {
    u64 v;
    asm volatile("mrs %0, cntvct_el0" : "=r"(v));
    return v;
  }
  static inline u64 host_tick_hz() {
    u64 f;
    asm volatile("mrs %0, cntfrq_el0" : "=r"(f));
    return f ? f : 1000000000ULL;
  }
#else
  static inline u64 host_ticks() {
    return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  static inline u64 host_tick_hz() { return 1000000000ULL; }
#endif
  /// Host nanoseconds as host ticks, for the few places that bill an
  /// instrumentation stall back out of the cycle counter.
  static inline u64 ns_to_host_ticks(u64 ns) {
    const u64 hz = host_tick_hz();
    return hz == 1000000000ULL ? ns
                               : (u64)((__uint128_t)ns * hz / 1000000000ULL);
  }

  // Wall-clock RPCC: state.cc advances by real elapsed time * cpu_hz so it
  // tracks the configured CPU frequency regardless of how fast/bursty the JIT
  // runs. This is the last sync timestamp, in host ticks; the delta since it
  // (when cc_ena) is added to state.cc each jit_run, then it's reset to now.
  u64 cc_last_sync = 0;
  /// Guest cycles per host tick in 32.32 fixed point, so the conversion is a
  /// multiply and a shift rather than a divide by a frequency the compiler
  /// cannot see. Truncation makes the counter slow by under one part in 2^32.
  u64 cc_cycles_per_tick_q32 = 0;
  u64 cc_tick_hz = 1000000000ULL; // host_tick_hz(), read once
  u64 cc_wall_remainder = 0; // sub-cycle numerator carried across syncs (Q32)
  u64 cc_last_read = 0; // last RPCC value returned (forward-progress floor)
  u64 cc_borrow = 0;    // cycles lent to that floor, repaid from wall progress
  // The counter keeps to this processor's interval timer (TickSchedule.hpp,
  // CcBound): it is billed up to the host's clock less cc_lag, and never
  // past cc_lim, both in host ticks and set after each tick
  // (interval_timer_poll). A processor the host runs has no lag and never
  // reaches the limit. (The two fields are at the end of the class, with the
  // others added since the emitter's one-displacement layout.)
  void cc_bound_after_tick(std::chrono::steady_clock::time_point now,
                           u64 period_ns);
  /// A sleep of the thread's own ends (QUIESCE, the idle pause, the
  /// instruction-paced hold): the time slept counts in full, and the next
  /// tick it fires sets no lag (CcBound, cc_bound_after_sleep).
  void cc_bound_after_sleep(std::chrono::steady_clock::time_point now);
  void cc_bound_reset() {
    cc_lag = 0;
    cc_lim = ~U64(0);
  }
  /// The host instant the counter may be billed up to at `now`.
  u64 cc_billable(u64 now) const {
    u64 at = now >= cc_lag ? now - cc_lag : 0;
    return at < cc_lim ? at : cc_lim;
  }

  // Advance the wall-clock cc to now. Called at dispatch-batch boundaries and
  // on every guest RPCC read: a stale batch-start value makes NetBSD's PCC
  // timecounter see time go backwards (negative ping times).
  void sync_cc_wallclock() {
    const u64 now = host_ticks();
    if (cc_last_sync > now)
      cc_last_sync = now; // a stall can't exceed real elapsed; never bill
                          // negative
    // Up to where the interval timer lets it, and never back: a thread
    // starved past its ticks bills nothing until they are repaid.
    u64 to = cc_billable(now);
    if (to < cc_last_sync)
      to = cc_last_sync;
    u64 cc_delta = to - cc_last_sync;
    cc_last_sync = to;
    if (state.cc_ena) {
      // Cap (not drop) odd deltas at 1s: dropping made the cc run slow through
      // early-boot device-init stalls, and SRM's cycles-per-tick calibration
      // locked that in as a too-low CPU speed (the 357MHz bug).
      if (cc_delta > cc_tick_hz)
        cc_delta = cc_tick_hz;
      const u64 scaled =
          cc_delta * cc_cycles_per_tick_q32 + cc_wall_remainder; // sub-cycles
      u64 add = scaled >> 32;
      cc_wall_remainder = scaled & U64(0xffffffff);
      if (cc_borrow) { // repay the floor by withholding progress, never going
                       // backwards
        const u64 repay = cc_borrow < add ? cc_borrow : add;
        add -= repay;
        cc_borrow -= repay;
      }
      state.cc += add;
    }
  }

  // RPCC read with forward progress: the real counter advances every cycle,
  // so two reads never return the same value, even when the host clock hasn't
  // moved between them.
  u64 rpcc_read() {
    sync_cc_wallclock();
    if (state.cc_ena && state.cc <= cc_last_read) {
      cc_borrow += cc_last_read + 1 - state.cc;
      state.cc = cc_last_read + 1;
    }
    cc_last_read = state.cc;
    return ((u64)state.cc_offset) << 32 | (state.cc & U64(0xffffffff));
  }

  // The system bus, reached the way this build must reach it. Guest DRAM is
  // shared memory and is read directly wherever the caller already checks
  // for it; everything else is a device, and a device model may take locks,
  // allocate, or talk to a thread of its own -- none of which works from
  // inside the VM. So when the dispatch loop runs at EL1 these two leave
  // the VM and run on the host thread. Outside the VM they are the plain
  // call they always were. The argument block is a local: inside the VM
  // that is the vCPU stack, which both sides see.
  struct SysCall {
    CSystem *sys;
    CSystemComponent *src;
    u64 addr;
    u64 data;
    int size;
  };
  static u64 sys_read_out(void *p);
  static u64 sys_write_out(void *p);
  // The same instant as steady_clock::now(), but read from the generic
  // timer. std::chrono reaches the clock through Apple's counter register,
  // which the hypervisor traps: one VM exit per call, and the dispatch loop
  // calls it once per batch -- which was most of the cost of running
  // compiled code inside. cntvct_el0 is not trapped. Anchored once per
  // processor, in the shared object, so both sides agree on the epoch.
  inline void clock_anchor() {
    m_clk_ticks0 = host_ticks();
    m_clk_tp0 = std::chrono::steady_clock::now();
  }
  inline std::chrono::steady_clock::time_point now_fast() const {
#if defined(__aarch64__)
    // Read the generic timer directly. std::chrono reaches the clock through
    // a register the hypervisor traps, which inside the VM is the difference
    // between 1647 and 4615 MIPS; outside it is worth nothing measurable, and
    // this is the shape that serves both.
    if (m_clk_ticks0) {
      const u64 hz = host_tick_hz();
      const u64 d = host_ticks() - m_clk_ticks0;
      // split so the nanosecond scaling cannot overflow on a long run
      return m_clk_tp0 + std::chrono::nanoseconds((d / hz) * 1000000000ull +
                                                  (d % hz) * 1000000000ull / hz);
    }
#endif
    return std::chrono::steady_clock::now();
  }
  void rate_tick();
#ifdef ES40_JIT
  // The block is opaque here: jitengine.hpp is not included by this header.
  struct CompileArg {
    CAlphaCPU *cpu;
    void *b;
  };
  static u64 compile_thunk(void *p);
  void compile_outside(void *b);
#endif

public:
  // Zeroed memory (see the definition). An interrupt raised by a device
  // thread, the stop flag, the instruction count the main thread reads all
  // cross the VM's boundary, so under ALPHABOX_HV=1 the processor object
  // lives in shared memory.
  static void *operator new(size_t n);
  static void operator delete(void *p) noexcept;
  inline u64 sys_read(u64 addr, int size) {
#ifdef ALPHABOX_HVF
    if (hv::enabled()) {
      // A bulk data register is a transfer, not a register: served from the
      // shared buffer without leaving the VM. The word that completes the
      // buffer is left to the device, which clears the request and wakes
      // its controller.
      if (const CSystem::BulkPort *bp = cSystem->bulk_for(addr)) {
        const int words = (size == 32) ? 2 : (size == 16 ? 1 : 0);
        if (words && *bp->d.drq[*bp->d.selected & 1] &&
            *bp->d.ptr + words < *bp->d.size) {
          u64 v = bp->d.data[(*bp->d.ptr)++];
          if (words == 2)
            v |= (u64)bp->d.data[(*bp->d.ptr)++] << 16;
          ++m_bulk_served;
          return v;
        }
      }
      SysCall c{cSystem, this, addr, 0, size};
      return hv::escape(&sys_read_out, &c);
    }
#endif
    return cSystem->ReadMem(addr, size, this);
  }
  inline void sys_write(u64 addr, int size, u64 data) {
#ifdef ALPHABOX_HVF
    if (hv::enabled()) {
      if (const CSystem::BulkPort *bp = cSystem->bulk_for(addr)) {
        const int words = (size == 32) ? 2 : (size == 16 ? 1 : 0);
        if (words && *bp->d.drq[*bp->d.selected & 1] &&
            *bp->d.ptr + words < *bp->d.size) {
          bp->d.data[(*bp->d.ptr)++] = (u16)(data & 0xffff);
          if (words == 2)
            bp->d.data[(*bp->d.ptr)++] = (u16)((data >> 16) & 0xffff);
          ++m_bulk_served;
          return;
        }
      }
      SysCall c{cSystem, this, addr, data, size};
      hv::escape(&sys_write_out, &c);
      return;
    }
#endif
    cSystem->WriteMem(addr, size, data, this);
  }
  u64 m_bulk_served = 0; ///< transfers served without leaving the VM

  // DRAM fast-path cache
  char *dram_ptr; // cSystem->PtrToMem(0) - host pointer to base es40 ram array
                  // thingy
  u64 dram_size; // 1ULL << cSystem->get_memory_bits() — size of DRAM in bytes
  // The code-page map's page bits (CCodePageMap::page_bits), read by the
  // AArch64 emitter's inline physical HW_ST: a store into a page that holds
  // code takes the helper, which reports it to the map.
  const u8 *m_code_page_bits = nullptr;

  // Sequential icache fast path
  // Tracks position within current icache line for back-to-back sequential
  // fetches.
  u32 *seq_line_ptr; // pointer to current icache line data[]
  int seq_offset;    // next word offset within the line
  int seq_remaining; // words left in this line
  u64 seq_next_pc;   // expected PC for sequential hit

  inline void break_seq_icache() {
    seq_remaining = 0;
    // Also drop the icache-disabled fetch cursor: compiled JIT blocks write
    // state.pc natively, so pc_phys/rem_ins_in_page are stale after a
    // native pass and the next interpreted fetch must retranslate.
    state.rem_ins_in_page = 0;
  }

  /// g_icache_flush at this CPU's last look, or at its own flush.
  u64 m_icache_flush_seen = 0;
  /// Another CPU flushed its instruction cache (g_icache_flush): drop this
  /// CPU's lines too, as flush_icache does, so that the next fetch reads
  /// what that CPU wrote before its IMB.
  inline void honour_remote_icache_flush() {
    const u64 f = g_icache_flush.load(std::memory_order_relaxed);
    if (f == m_icache_flush_seen)
      return;
    std::atomic_thread_fence(std::memory_order_acquire);
    m_icache_flush_seen = f;
    ++state.icache_gen;
    state.next_icache = 0;
    state.last_found_icache = 0;
    break_seq_icache();
  }

  // Data page translation cache: direct-mapped by virtual page (kDpcEntries
  // slots/dir) so a multi-page access pattern doesn't thrash a single slot. The
  // inline load checks one slot.
  // 64 slots/dir (8KB pages -> 512KB). Raising this to 256 was measured and
  // does NOT pay: read-helper calls fell only 373634 -> 343914 per 100M
  // instructions (8%) on CPU-bound Windows code, and the workload did not move
  // (61.7 s against 59.4 s, one run each). The slot count is not the lever:
  // the misses that remain are two pages sharing a slot, whatever its index
  // (data_page_cache2 below; docs/performance.md). The ceiling,
  // should anyone try again, is the inline probe's addressing: it reaches both
  // rows with one displacement while dpc_tag + kDpcEntries*64 + 8 <= 32760, so
  // 256 is the largest power of two that stays free; past that the emitter has
  // to compute the slot address, on every memory op. (Since then level 1 is
  // the 32-byte dpc_l1 mirror, and it is the fields behind it that run out of
  // reach: at 512 slots state.r lands at 19760, and the JITLAYOUT check
  // refuses to start. Measured with JIT_STATS, 128 -> 256 slots took the
  // cold-stub entries 772K -> 550K.)
  static constexpr int kDpcBits = 8;
  static constexpr int kDpcEntries = 1 << kDpcBits;
  static constexpr u64 kDpcMask = (u64)kDpcEntries - 1;
  // A slice of the address, not a hash -- and that is a measured decision, not
  // an oversight. Slicing means two pages differing only ABOVE bits 13..18
  // always collide whatever the table size, which is exactly what a kernel and
  // a user page do: 100% of this probe's misses are "another page in my slot".
  // Folding the high bits in (h ^= h>>13; h ^= h>>26) does fix that -- read
  // helper calls per 100M instructions fell 364984 -> 242727 and writes
  // 45560 -> 115 -- and it still lost, because it costs two instructions on
  // every HIT and hits vastly outnumber misses:
  //
  //   cmd /c for /l loop   59.4 / 58.4 s  ->  57.3 / 57.3 s   (2-3% faster)
  //   nt_bench.sh axp all  24429 ms       ->  26007 ms        (6.5% SLOWER,
  //                                          three runs each, no overlap)
  //
  // The win only appears where misses are CONFLICT misses among a few hot
  // pages. Code that fits the cache pays the two instructions for nothing, and
  // code that streams past it misses anyway. Anyone retrying this needs an
  // index that costs at most one extra instruction. See docs/performance.md.
  inline u64 dpc_index(u64 va) const { return (va >> 13) & kDpcMask; }
  /// One translated page.
  ///
  /// The first two fields are the only ones compiled code reads, and it
  /// reads them together: they are adjacent and the slot is 64 bytes, so
  /// the index is a shift and the pair is one load. Everything a hit needs
  /// to know is in them -- which page this is, who it belongs to, whether
  /// it can be touched inline, and where it lives on the host.
  struct SDataPageCache {
    /// virt_page | (asn << 2) | cm, and bit 12 for a page compiled code
    /// must not touch inline (MMIO); all ones when the slot is empty. The
    /// low thirteen bits of a virtual page are zero, which is what leaves
    /// room for the address space and the mode.
    u64 tag;
    /// Where the page is on the host, less its virtual address, so that an
    /// access is bias + va: one register-offset load, no masking.
    u64 bias;

    u64 virt_page; // va & ~0x1FFF
    u64 phys_base; // pa & ~0x1FFF
    u64 host_base; // dram_ptr + phys_base for DRAM pages, 0 for MMIO
    int cm;        // current mode (CM) at fill time
    int asn;       // data ASN (asn0) at fill time
    bool valid;
    char pad0[3];
    u32 gen;     // level 2 only: m_dpc2_gen at fill; any other value is empty
    char pad[8]; // a 64-byte slot: the JIT's index is a shift

    /// What compiled code compares against: the page, the address space and
    /// the mode in one word. `mmio` sets a bit no key ever has, so such a
    /// page fails the comparison and takes the slow path without the fast
    /// path having to ask a second question.
    static inline u64 make_tag(u64 vp, int cm, int asn, bool mmio) {
      return vp | ((u64)(asn & 0xff) << 2) | (u64)(cm & 3) |
             (mmio ? U64(0x1000) : 0);
    }

    inline void fill(u64 vp, u64 phys, u64 host, int cm_, int asn_) {
      virt_page = vp;
      phys_base = phys;
      host_base = host;
      cm = cm_;
      asn = asn_;
      valid = true;
      bias = host - vp;
      tag = make_tag(vp, cm_, asn_, host == 0);
    }

    inline void invalidate() {
      valid = false;
      host_base = 0;
      tag = ~U64(0); // matches no key
    }
  };
  static_assert(sizeof(SDataPageCache) == 64,
                "the JIT indexes the page cache with a shift");
  /// Level 1 as compiled code sees it: the tag and bias of each slot of
  /// data_page_cache (declared after `state`), 16 bytes a slot, in step with
  /// it (dpc_sync). The inline probe reads only these two words, and at 16
  /// bytes the 4 KB a row that 64 slots used to take holds 256 -- a quarter
  /// of the conflict misses, which on makecab were ~15% of its time
  /// (docs/performance.md) -- without moving `state` out of reach.
  ///
  /// A slot's read and write entries sit side by side (32 bytes an index),
  /// so both are within one LDP's reach of the mirror's start: a store's
  /// probe loads its tag and bias in one instruction, like a load's.
  struct SDpcMirror {
    u64 tag, bias;
  } dpc_l1[kDpcEntries][2]; // [dpc_index(va)][rw]; [0]=read, [1]=write
  static_assert(sizeof(SDpcMirror) == 16, "the JIT indexes it with a shift");
  inline void dpc_sync(int rw, u64 idx) {
    dpc_l1[idx][rw].tag = data_page_cache[rw][idx].tag;
    dpc_l1[idx][rw].bias = data_page_cache[rw][idx].bias;
  }
  /// The second level: a larger direct-mapped page cache behind the first,
  /// inclusive of it -- every fill goes into both, so a level-2 hit is just a
  /// copy back into level 1. The first level has to stay small and near the
  /// front of the object, where compiled code probes it inline with short
  /// displacements; this one is probed from the memory ops' cold stubs
  /// (a64_dpc2_thunk) and the helpers, so it can be large and live after
  /// `state`. 16384 slots a row cover 128 MB, against level 1's 512 KB, in
  /// 2 MB of memory per processor: the nada benchmark's stride section walks
  /// 6144 pages and ran 2.4-3x faster at 8192+ slots once evicted pages
  /// stayed cached (docs/performance.md). A full flush bumps m_dpc2_gen
  /// instead of clearing 2 MB.
  static constexpr int kDpc2Bits = 14;
  static constexpr int kDpc2Entries = 1 << kDpc2Bits;
  static inline u64 dpc2_index(u64 va) {
    return (va >> 13) & (u64)(kDpc2Entries - 1);
  }
  /// A level-1 miss that level 2 can answer: copy the slot into level 1, and
  /// the caller carries on as with a hit.
  inline bool dpc_promote(int rw, u64 idx, u64 vp, int cm, int asn) {
    const SDataPageCache &l2 = data_page_cache2[rw][dpc2_index(vp)];
    if (!(l2.valid && l2.gen == m_dpc2_gen && l2.virt_page == vp &&
          l2.cm == cm && l2.asn == asn))
      return false;
    data_page_cache[rw][idx] = l2;
    dpc_sync(rw, idx);
    return true;
  }
  /// After a level-1 fill: its mirror, and the same translation into level 2.
  inline void dpc_l2_put(int rw, const SDataPageCache &l1) {
    dpc_sync(rw, dpc_index(l1.virt_page));
    SDataPageCache &l2 = data_page_cache2[rw][dpc2_index(l1.virt_page)];
    l2 = l1;
    l2.gen = m_dpc2_gen;
  }

  /// An exact index of the TB: which slot holds each 8 KB page, two ways
  /// per set. A real EV68 looks its DTB up fully associatively in a cycle;
  /// FindTBEntry used to search it with a linear loop when its last-match
  /// guess failed, which on code that walks memory is every page-cache miss
  /// (the 47 ns helper of docs/performance.md, most of it that scan). The
  /// index is kept in step by every insert, eviction and invalidation, so a
  /// miss in it means "not in the TB" and the scan is skipped; an entry
  /// with a granularity hint spans pages and cannot be indexed, so while any
  /// is live (m_tb_gh_live) the scan is used. A hit is still validated
  /// against the entry exactly as the scan would, so the index can never
  /// return a wrong mapping. Nor may it miss one: a set that overflowed is
  /// marked (m_tb_idx_lost) and a miss there falls back to the scan. (It
  /// used to be served by a refill from the shadow "at worst" -- but the
  /// shadow may not have the page either, and then a page the TB holds
  /// took a DTB miss: see dtb_still_maps for why PALcode cannot take one.)
  /// In a JIT_VERIFY build the scan runs as the oracle after every index
  /// miss and counts the false negatives.
  /// Derived state: rebuilt from state.tb on reset and restore, not saved.
  static constexpr int kTbIdxBits = 11;
  static constexpr int kTbIdxEntries = 1 << kTbIdxBits;
  // Eight ways: page 0 alone is mapped under many ASNs at once under SRM,
  // and the verify oracle counted 317 false negatives in 6.4M probes with
  // two ways and 270 with four, all in that one set. A probe stops at the
  // first empty way, so the width costs nothing elsewhere.
  static constexpr int kTbIdxWays = 8;
  // m_tb_idx itself is declared after `state`: at 32 KB it would put the
  // guest registers out of one load's reach of compiled code's cpu pointer.
  int m_tb_gh_live[2] = {0, 0}; // live entries with a granularity hint
#ifdef JIT_VERIFY
  u64 m_tb_idx_false_neg = 0; // index said "absent", the scan found it
  u64 m_tb_idx_probes = 0;
#endif
  static inline int tb_idx_set(u64 virt) {
    return (int)((virt >> 13) & (u64)(kTbIdxEntries - 1));
  }
  /// Insert at way 0, the others sliding down; a slot already present just
  /// moves to the front; the oldest falls out (a false negative for it,
  /// served by the oracle in verify builds and by a refill otherwise).
  inline void tb_idx_insert(int t, u64 virt, int slot) {
    u8 *w = m_tb_idx[t][tb_idx_set(virt)];
    const u8 v = (u8)(slot + 1);
    int k = 0;
    while (k < kTbIdxWays - 1 && w[k] != v && w[k] != 0)
      k++;
    if (w[k] != v && w[k] != 0) // the last way, someone else's: it falls out
      m_tb_idx_lost[t][tb_idx_set(virt)] = 1;
    for (; k > 0; k--)
      w[k] = w[k - 1];
    w[0] = v;
  }
  /// Remove a slot, keeping the ways packed from the front (a lookup stops
  /// at the first empty way).
  inline void tb_idx_remove(int t, u64 virt, int slot) {
    u8 *w = m_tb_idx[t][tb_idx_set(virt)];
    const u8 v = (u8)(slot + 1);
    for (int k = 0; k < kTbIdxWays; k++)
      if (w[k] == v) {
        for (; k < kTbIdxWays - 1; k++)
          w[k] = w[k + 1];
        w[kTbIdxWays - 1] = 0;
        return;
      }
  }
  /// One entry leaves or enters the TB: the index, or the count of the
  /// unindexable (granularity-hint) ones. Defined with the GH_ masks.
  void tb_idx_drop(int t, int slot);
  void tb_idx_add(int t, int slot);
  void tb_idx_rebuild(); // from state.tb, both TBs

  /// (asn0 << 2) | cm: the half of a page-cache tag that is not the page.
  /// Kept beside the state it is made of so compiled code can load it in one
  /// instruction; dpc_context_changed() is what keeps it true.
  u64 m_dpc_key = 0;
  u32 m_dpc2_gen = 1; // level 2's current generation (see data_page_cache2)
  inline void dpc_context_changed() {
    m_dpc_key = ((u64)(state.asn0 & 0xff) << 2) | (u64)(state.cm & 3);
  }

  // Drop only the cached translation(s) a single data-TB entry could have
  // produced: its page in both rows for an 8K entry (match_mask bit 13 set),
  // or everything for a granularity-hint (large page) entry. Another page
  // sharing the slot is left alone (m_dpc_keep): emptying the whole slot threw
  // away a hot unrelated page on every TB fill.
  inline void flush_data_page_cache_range(u64 virt, u64 match_mask) {
    if (!(match_mask & U64(0x2000))) {
      flush_data_page_cache();
      return;
    }
    const u64 idx = dpc_index(virt);
    const u64 idx2 = dpc2_index(virt);
    // A TB entry keeps VA<47:13> only (its match mask), while a page-cache
    // slot holds the whole sign-extended address: compare the bits both
    // have, or a system-space page would never match its own entry.
    const auto same = [virt](u64 vp) {
      return !((vp ^ virt) & U64(0x0000ffffffffe000));
    };
    for (int rw = 0; rw < 2; rw++) {
      if (!m_dpc_keep || same(data_page_cache[rw][idx].virt_page)) {
        data_page_cache[rw][idx].invalidate();
        dpc_sync(rw, idx);
      }
      if (!m_dpc_keep || same(data_page_cache2[rw][idx2].virt_page))
        data_page_cache2[rw][idx2].invalidate();
    }
  }
  /// ALPHABOX_DPC_KEEP=0: the page cache as it was -- a TB fill empties the
  /// slot of the page it evicts and of the page it inserts, whatever they
  /// hold. The default keeps what those do not touch (see add_tb).
  bool m_dpc_keep = true;
  /// The host bytes behind a physical page for the page cache: DRAM, or
  /// device memory the system offers for direct access (a framebuffer), or
  /// 0 for everything else (MMIO: every access goes through the device).
  inline u64 dpc_host_base(u64 phys) const {
    const u64 page = phys & ~U64(0x1FFF);
    if ((phys | U64(0x1FFF)) < dram_size)
      return (u64)dram_ptr + page;
    return (u64)cSystem->direct_host_page(page);
  }
  /// The same, for the write half of the cache. A page some block was
  /// compiled from answers 0, which tags the slot as one compiled code must
  /// not write inline: the store takes the helper instead, and the helper
  /// tells the code-page map about it. Reads are untouched.
  inline u64 dpc_host_base_w(u64 phys) const {
    if (m_nopflush && m_code_map && m_code_map->holds_code(phys))
      return 0;
    // A page an LDx_ARM watched (the 21464's): its stores take the helper,
    // which tells the watches (CSystem::cpu_note_store_watch).
    if (cSystem->watch_machine() && cSystem->watch_page(phys))
      return 0;
    return dpc_host_base(phys);
  }
  /// A store landed in DRAM at phys: tell the map, so that the next IMB
  /// knows whether it has work.
  /// `bytes` is the store's size: an unaligned store does not trap here
  /// (docs/cpu-fidelity.md), so it may end in the next 256-byte line, or
  /// the next page of a granularity-hint mapping, and that one may hold
  /// compiled code where the first does not.
  inline void note_dram_write(u64 phys, unsigned bytes = 1) {
    if (m_code_map && !m_nopflush_break) {
      m_code_map->note_write(phys);
      const u64 last = phys + bytes - 1;
      if ((phys ^ last) >> CCodePageMap::kLineShift)
        m_code_map->note_write(last);
    }
    cSystem->cpu_note_store_watch((int)state.iProcNum, phys, false, bytes);
  }
  /// A page became a code page after this processor had already cached it
  /// as inline-writable. Drop those cached translations; the refill will
  /// exclude it.
  void honour_new_code_pages();
  /// Another thread changed what the page cache may map (the direct range
  /// moved or went away): flush on this CPU's own thread, at the next timer
  /// check, which the JIT's gate also honours.
  std::atomic<bool> m_dpc_flush_req{false};
  friend class CSystem; // set_direct_memory() asks every CPU to flush
  void request_dpc_flush() {
    m_dpc_flush_req.store(true, std::memory_order_release);
    state.check_timers = true;
    quiesce_notify(); // a processor asleep in QUIESCE flushes there
  }
  /// The flush request above, honoured on this processor's thread: drop the
  /// cached translations and note what the maps had marked by then.
  void honour_dpc_flush_request();
  /// MB, and the reserved barriers that act as one (ARM C.13), in both
  /// engines: a full fence, then the flush request above if one is
  /// pending. A processor that cached a page as writable inline before it
  /// became code stores into it unreported until it honours the request,
  /// and the ARM's way to hand another processor new instructions is the
  /// writer's MB, then a flag, then the executor's IMB (Alpha Architecture
  /// Handbook, chapter 5, "Multiple-Processor Instruction Stream"; WMB is
  /// not in that rule). Honoured here, the request's counted write comes
  /// before the flag, so the executor's IMB sees it and does not skip the
  /// flush. The fence first makes it a Dekker pair with the compiler, which
  /// asks before its own fence and re-check (CJitEngine::compile_block):
  /// either the re-check sees this processor's stores, or this load sees
  /// the request.
  inline void memory_barrier() {
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (m_dpc_flush_req.load(std::memory_order_relaxed))
      honour_at_mb();
  }
  /// The request honoured, then the fence again: the guest's next store,
  /// its flag, must not become visible before the write counted here.
  void honour_at_mb();
  u64 m_stat_dpc_flushes = 0; // flush_data_page_cache() calls (JIT_STATS)
  inline void flush_data_page_cache() {
    ++m_stat_dpc_flushes;
    for (int i = 0; i < kDpcEntries; i++) {
      data_page_cache[0][i].invalidate();
      data_page_cache[1][i].invalidate();
      dpc_l1[i][0].tag = dpc_l1[i][1].tag = ~U64(0);
    }
    if (++m_dpc2_gen == 0) { // wrapped: an old slot could match again
      for (int i = 0; i < kDpc2Entries; i++) {
        data_page_cache2[0][i].invalidate();
        data_page_cache2[1][i].invalidate();
      }
      m_dpc2_gen = 1;
    }
  }

  // ASN switch: bump the chain epoch so compiled chain edges revalidate through
  // the asn-keyed lookup paths (the chain guard checks tag+epoch only). No-op
  // in non-JIT builds.
  void jit_note_asn_change();

  /// The part this processor is: identity and architecture extensions,
  /// chosen by the configuration class (CpuModels.cpp).
  const cpu_model *m_model = nullptr;

  /// Nonzero from an LDx_L until the next memory operation of the list in
  /// HRM D.19 (Restriction 23): LDL/LDQ/LDF/LDG/LDS/LDT, the same stores,
  /// LDQ_U not to R31 and STQ_U. A STx_C to memory fails when it is zero,
  /// as on the 21264. Compiled code clears it too (it reaches it from the
  /// cpu pointer). Not in the state file: a STx_C right after a restore
  /// fails, which the architecture allows.
  u64 m_llsc_clean = 0;

  /// Set when an interrupt is delivered, which clears check_int: the next
  /// HW_RET to native mode raises check_int again, so whatever is still
  /// pending is looked at then, as the 21264 signals it again "when the
  /// PALcode returns to native mode" (HRM 5.2.11). Compiled HW_RETs read it
  /// from the cpu pointer.
  u64 m_int_resignal = 0;
  /// ALPHABOX_LLSC_MEMOP=0: a memory operation between LDx_L and STx_C does
  /// not make the STx_C fail (as before 2026-10-22); an A/B switch.
  bool m_llsc_memop = true;
  /// What a STx_C passes to CSystem::cpu_stx_c: did a listed memory
  /// operation run since the LDx_L?
  bool llsc_intervened() const { return m_llsc_memop && !m_llsc_clean; }

  // interrupts_taken() and the waits for it: the count moves at the
  // interrupt entry, which notifies only while somebody waits.
  std::atomic<u64> m_int_taken{0};
  std::atomic<int> m_int_waiters{0};
  std::mutex m_int_mx;
  std::condition_variable m_int_cv;
  bool may_run_native();

#ifdef ES40_JIT
  // JIT block-discovery engine (per-CPU), allocated in init().
  CJitEngine *m_jit = nullptr;
  s64 m_jit_budget = 0; // instruction ceiling for a compiled chain
  void *m_link_from =
      nullptr; // JitBlock* whose successor link the dispatcher should patch
  u64 m_link_target = 0; // a static exit's target PC, recorded with link_from
  // The JIT engine's epoch (CJitEngine::m_epoch refers to it) and its
  // computed-jump cache, kept here so compiled code reaches both from the cpu
  // pointer and needs no register of its own for them.
  u64 m_jit_epoch = 0;
  void *m_jit_ind_base = nullptr;
  // The return stack of the AArch64 emitter (jitemit_a64.hpp, "Return
  // prediction"): a compiled JSR or BSR pushes the guest return address,
  // with the mode, and the host address of the code that continues there; a
  // compiled RET whose target is the top entry's returns to it with a host
  // RET, which the host predicts. Emptied whenever compiled code is freed.
  struct JitRas {
    u64 key;    // guest return PC | mode; ~0: empty
    void *host; // the call site's landing code
  };
  static constexpr unsigned kJitRas = 16; // a power of two
  u32 m_jit_ras_top = 0;
  JitRas m_jit_ras[kJitRas];
  int m_dbg_dump_seen = 0;
  void dbg_dump_state();
  void trace_icprobe(int i, u64 va);
  u64 m_jit_code_seen = 0;     // g_jit_code_flush at this CPU's last JIT flush
  // Idle pacing (JIT dispatcher, see jit_idle_pause): a CPU spinning in the NT
  // idle loop sleeps until irq_h raises an interrupt for it or 1 ms passes.
  std::mutex m_idle_mx;
  std::condition_variable m_idle_cv;
  std::atomic<bool> m_idle_sleeping{false};
  u64 m_idle_pc = 0;          // recognized idle-loop head (0 = not seen yet)
  u64 m_park_pc = 0;          // recognized HAL "wait to be started" loop head
  u64 m_idle_last_icount = 0; // instruction_count at the previous visit
  u32 m_idle_streak = 0;      // consecutive tight visits to the head
  u64 m_idle_sleeps = 0;      // pauses taken (diagnostics)
  // ALPHABOX_IDLESTATS=1 diagnostics: head visits, visits within the tight
  // window, zero-delta visits, sleeps blocked by check_int / check_timers,
  // host time slept, last visit delta.
  u64 m_idle_visits = 0, m_idle_near = 0, m_idle_zero = 0;
  u64 m_idle_blk_int = 0, m_idle_blk_tmr = 0, m_idle_slept_ns = 0;
  u64 m_idle_last_delta = 0;
  void jit_idle_pause();
  void idle_wake() {
    if (m_idle_sleeping.load()) {
      std::lock_guard<std::mutex> g(m_idle_mx);
      m_idle_cv.notify_all();
    }
  }
  void jit_run(int budget);    // drives the ES40_JIT lane via the interpreter
  void jit_flush_blocks();     // invalidate all discovered JIT blocks
  void jit_flush_blocks_asm(); // invalidate only !asm_global blocks (preserve
                               // global PAL across ASN flush)
  // Compiled-block memory helpers: load size_bits from va into *out / store
  // value to va. Return 0 on success, 1 on fault/unaligned (caller bails to the
  // interpreter).
  static int jit_read(CAlphaCPU *cpu, u64 va, int size_bits, u64 *out);
  /// The memory helpers' translation: virt2phys_fast (JIT-08), its entry
  /// left out.
  int jit_xlate(u64 va, int flags, int cm, u64 *phys) {
    int entry;
    return virt2phys_fast(va, flags, cm, phys, nullptr, &entry);
  }
  static int jit_read_phys(CAlphaCPU *cpu, u64 phys, int size_bits,
                           u64 *out); // HW_LD physical: no translation
  static int jit_read_locked(CAlphaCPU *cpu, u64 va, int size_bits,
                             u64 *out); // LDx_L: load + establish LL/SC lock
  static int jit_read_vpte(CAlphaCPU *cpu, u64 va, int size_bits,
                           u64 *out); // HW_LD VPTE: kernel-checked virtual read
  static int
  jit_read_wchk(CAlphaCPU *cpu, u64 va, int size_bits,
                u64 *out); // HW_LD func 0xa: longword virtual + WrChk
  static int jit_write(CAlphaCPU *cpu, u64 va, int size_bits, u64 value);
  static int jit_write_phys(CAlphaCPU *cpu, u64 phys, int size_bits,
                            u64 value); // HW_ST physical: no translation
  static int jit_fp_read(CAlphaCPU *cpu, u64 va, u32 fa,
                         u32 descr); // LDS/LDT: f[fa] = convert(MEM[va])
  static int jit_fp_write(CAlphaCPU *cpu, u64 va, u32 fa,
                          u32 descr); // STS/STT: MEM[va] = convert(f[fa])
  static u64 jit_stc(CAlphaCPU *cpu, u64 va, int size_bits,
                     u64 value); // STx_C: store-conditional
  // CALL_PAL OPCDEC trap (privileged func in user mode): GO_PAL(OPCDEC) incl.
  // cpu_clear_lock.
  static void jit_opcdec(CAlphaCPU *cpu, u64 cpc);
  // HW_MFPR (PALmode): return the IPR named in ins; the caller (compiled
  // codegen) writes Ra. hw_mfpr() does the work.
  static u64 jit_hw_mfpr(CAlphaCPU *cpu, u32 ins, u64 cur);
  // HW_MTPR (PALmode): store value (Rb) to the side-effect-free IPR named by
  // function. hw_mtpr() does the work.
  static void jit_hw_mtpr(CAlphaCPU *cpu, u32 function, u64 value);
  // Indirect jump (JMP/HW_RET): look up the target block; return its chained
  // re-entry or null.
  static void *jit_indirect(CAlphaCPU *cpu, u64 target);
#ifdef JIT_VERIFY
  // ALPHABOX_JIT_FPTEST=1: compiled inline IEEE FP ops vs the interpreter
  void jit_fp_selftest();
#endif
  // ALPHABOX_JIT_RPCCTEST=1: the inline RPCC stub against the helper it
  // replaces. Not under JIT_VERIFY: the stub only exists on the builds
  // that verification cannot cover, which is exactly why it needs this.
  void jit_rpcc_selftest();
  // MISC (0x18) state reads: sel 0=RPCC (cycle counter), 1=RC, 2=RS (read
  // interrupt flag + clear/set). Value the verify can't re-derive -> replayed
  // from the load log like a load.
  static u64 jit_misc(CAlphaCPU *cpu, u32 sel);
  // Int<->FP register moves (ITOFx / FTOIx). fmt: 0=T raw, 1=S, 2=F. Return 1 =
  // FEN-trap bail.
  static int jit_itof(CAlphaCPU *cpu, u32 fc, u64 value, u32 fmt);
  static int jit_ftoi(CAlphaCPU *cpu, u32 fa, u32 fmt, u64 *out);
  // FLTL (0x17) non-arithmetic: FPCR moves, CPYSx, FCMOVx, CVTLQ/QL. Return 1 =
  // FEN-trap bail.
  static int jit_fltl(CAlphaCPU *cpu, u32 ins);
  // FLTV (0x15) VAX arith/convert/compare. Return 0 ok / 1 FEN-trap bail / 2
  // arith trap (exc_sum set).
  static int jit_fltv(CAlphaCPU *cpu, u32 ins);
  // The 21464's opcode 1C SIMD set (Ev8Simd.cpp): Rc from Rav and Rbv (the
  // literal in the literal form); nothing else is read or written.
  static u64 jit_simd(u32 ins, u64 a, u64 b);
  // The 21464's opcode 07 paired single (paired_operate). Return 0 ok / 1
  // FEN-trap bail (not run) / 2 arith trap (run, GO_PAL set state.pc).
  static int jit_paired(CAlphaCPU *cpu, u32 ins);
  // Verify support: the interpreter pass records each value it loads, and the
  // compiled pass replays them instead of re-reading memory - false mismatch
  // fix
  bool m_jit_vreplay =
      false;            // compiled pass: replay recorded loads, don't re-read
  u32 m_jit_vlog_i = 0; // replay cursor
  u64 m_jit_vlog[64];   // values the interpreter pass loaded (<= prefix_len)
  u64 m_jit_vaddr[64];  // diagnostic: load addresses the interpreter computed
  // Store verify: the interpreter pass records each store (addr,value); the
  // compiled pass compares against it (stores touch memory, not GPRs, so the
  // GPR check can't see them).
  u32 m_jit_slog_i = 0;       // store-compare cursor
  // Set by any difference the GPR compare cannot see -- a store, an STx_C,
  // the PC, an IPR, an FP register, the store count -- so verify_compare
  // counts the block as a mismatch too.
  bool m_jit_vbad = false;
  u64 m_jit_slog_addr[64];    // store addresses the interpreter pass wrote
  u64 m_jit_slog_val[64];     // store values the interpreter pass wrote
  u64 m_jit_slog_success[64]; // STx_C outcome (1/0) the interp pass got; 1 for
                              // ordinary stores
#endif
  // ALPHABOX_JIT_SHADOW (jit_shadow_block): the production-shape block
  // checked against the interpreter. What was compared and what was not.
  enum {
    kShCompared,
    kShBad,
    kShOps,
    kShMem,
    kShDiverted,
    kShBailed,
    kShDisturbed,
    kShN
  };
  u64 m_shadow_n[kShN] = {};
  int jit_shadow_block(void *block, u64 start_virt);
  void jit_shadow_report();
  u64 m_jit_native_instr = 0;    // instructions compiled code ran
  u64 m_icount_before_reset = 0; // state.instruction_count restarts at a reset
  void jit_exit_report();
  static bool jit_ras_wanted();

  /// The state structure contains all elements that need to be saved to the
  /// statefile
  struct SCPU_state {
    u64 pc;         /**< Program counter */
    u64 current_pc; /**< Virtual address of current instruction */
    u64 pc_phys;
    u64 cc;                /**< IPR CC: Cycle counter [HRM p 5-3] */
    u64 instruction_count; /**< Number of times doclock has been called */
    bool cc_ena;           /**< IPR CC_CTL: Cycle counter enabled [HRM p 5-3] */
    std::atomic<bool> check_int;    /**< Interrupt maybe pending; raised
                                       cross-thread by irq_h() */
    std::atomic<bool> check_timers; /**< Delayed-irq countdown pending; set
                                       cross-thread by irq_h() */
    bool fpen; /**< IPR PCTX: fpe (floating point enable) [HRM p 5-21..23] */
    int cm;    /**< IPR IER_CM: cm (current mode) [HRM p 5-9..10] */
    int asn0;  /**< IPR DTB_ASN0: data ASN [HRM p 5-28]. Kept right after cm so
                  the JIT dpc  check loads {cm,asn0} as one 8-byte compare vs the
                  slot's {cm,asn}. */
    int asn;   /**< IPR PCTX: asn (address space number) [HRM p 5-21..22] */
    u64 exc_addr; /**< IPR EXC_ADDR: address of last exception [HRM p 5-8] */

    u64 r[64]; /**< Integer registers (0-31 normal, 32-63 shadow) */

    u64 f[64]; /**< Floating point registers (0-31 normal, 32-63 shadow) */

    bool wait_for_start;
    u64 pal_base; /**< IPR PAL_BASE [HRM: p 5-15] */
    u64 dc_stat;  /**< IPR DC_STAT: Dcache status [HRM p 5-31..32] */
    bool ppcen; /**< IPR PCTX: ppce (proc perf counting enable) [HRM p 5-21..23]
                 */
    u64 i_stat; /**< IPR I_STAT: Ibox status [HRM p 5-18..20] */
    u64 pctr_ctl;  /**< IPR PCTR_CTL [HRM p 5-23..25] */
    u32 cc_offset; /**< IPR CC: Cycle counter offset [HRM p 5-3] */
    u64 dc_ctl;    /**< IPR DC_CTL: Dcache control [HRM p 5-30..31] */
    int alt_cm;    /**< IPR DTB_ALTMODE: alternative cm for HW_LD/HW_ST [HRM p
                      5-26..27] */
    int smc;  /**< IPR M_CTL: smc (speculative miss control) [HRM p 5-29..30] */
    bool sde; /**< IPR I_CTL: sde[1] (PALshadow enable) [HRM p 5-15..18] */
    u64 fault_va;   /**< IPR VA: virtual address of last Dstream miss or fault
                       [HRM p 5-4] */
    u64 va_form_va; /**< Address used for VA_FORM computation (may differ from
                       VA for VPTE) */
    u64 exc_sum;    /**< IPR EXC_SUM: exception summary [HRM p 5-13..15] */
    int i_ctl_va_mode;  /**< IPR I_CTL: (va_form_32 + va_48) [HRM p 5-15..17] */
    int va_ctl_va_mode; /**< IPR VA_CTL: (va_form_32 + va_48) [HRM p 5-4] */
    u64 i_ctl_vptb;     /**< IPR I_CTL: vptb (virtual page table base) [HRM p
                           5-15..16] */
    u64 va_ctl_vptb; /**< IPR VA_CTL: vptb (virtual page table base) [HRM p 5-4]
                      */
    int asn1;  /**< IPR DTB_ASN1: asn (address space number) [HRM p 5-28] */
    int eien;  /**< IPR IER_CM: eien (external interrupt enable) [HRM p 5-9..10]
                */
    int slen;  /**< IPR IER_CM: slen (serial line interrupt enable) [HRM p
                  5-9..10] */
    int cren;  /**< IPR IER_CM: cren (corrected read error int enable) [HRM p
                  5-9..10] */
    int pcen;  /**< IPR IER_CM: pcen (perf counter interrupt enable) [HRM p
                  5-9..10] */
    int sien;  /**< IPR IER_CM: sien (software interrupt enable) [HRM p 5-9..10]
                */
    int asten; /**< IPR IER_CM: asten (AST interrupt enable) [HRM p 5-9..10] */
    int sir; /**< IPR SIRR: sir (software interrupt request) [HRM p 5-10..11] */
    std::atomic<int>
        eir; /**< external interrupt request; raised cross-thread by irq_h() */
    int slr; /**< serial line interrupt request */
    int crr; /**< corrected read error interrupt */
    int pcr; /**< perf counter interrupt */
    int astrr;       /**< IPR PCTX: astrr (AST request) [HRM p 5-21..22] */
    int aster;       /**< IPR PCTX: aster (AST enable) [HRM p 5-21..22] */
    u64 i_ctl_other; /**< various bits in IPR I_CTL that have no meaning to the
                        emulator */
    u64 mm_stat; /**< IPR MM_STAT: memory management status [HRM p 5-28..29] */
    bool hwe;    /**< IPR I_CLT: hwe (allow palmode ins in kernel mode) [HRM p
                    5-15..17] */
    int m_ctl_spe; /**< IPR M_CTL: spe (Super Page mode enabled) [HRM p
                      5-29..30] */
    int i_ctl_spe; /**< IPR I_CTL: spe (Super Page mode enabled) [HRM p
                      5-15..18] */
    u64 pmpc;
    u64 fpcr; /**< Floating-Point Control Register [HRM p 2-36] */
    bool bIntrFlag;

    /**
     * \brief Instruction cache entry.
     *
     * An instruction cache entry contains the address and address space number
     * (ASN) + 16 32-bit instructions. [HRM 2-11]
     **/
    struct SICache {
      int asn;                    /**< Address Space Number */
      u32 data[ICACHE_LINE_SIZE]; /**< Actual cached instructions  */
      u64 address;                /**< Address of first instruction */
      u64 p_address;              /**< Physical address of first instruction */
      bool asm_bit;               /**< Address Space Match bit */
      bool valid;                 /**< Valid cache entry */
      /** The flush generation this line was filled in. An instruction memory
          barrier invalidates the whole cache by moving the generation on,
          which is one store instead of a walk of every line -- and the walk
          was a fifth of the processor's time at the console prompt, where
          the firmware issues IMB over a million times a second. */
      u64 gen;
      /** Which processor modes may execute this line: bit per mode, taken
          from the translation buffer when the line was filled. A hit has to
          check it, or a line filled for the kernel would go on answering
          fetches made in user mode -- an access violation that never
          happens. */
      u8 exec_modes;
    } icache[ICACHE_ENTRIES];     /**< Instruction cache entries [HRM p 2-11] */
    u64 icache_gen;               /**< the generation a line must match */
    int next_icache;              /**< Number of next cache entry to use */
    int last_found_icache;        /**< Number of last cache entry found */

    /**
     * \brief Translation Buffer Entry.
     *
     * A translation buffer entry provides the mapping from a page of virtual
     *memory to a page of physical memory.
     **/
    struct STBEntry {
      u64 virt;       /**< Virtual address of page*/
      u64 phys;       /**< Physical address of page*/
      u64 match_mask; /**< The virtual address has to match for these bits to be
                         a hit*/
      u64 keep_mask;  /**< This part of the virtual address is OR-ed with the
                         phys address*/
      int asn;        /**< Address Space Number*/
      int asm_bit;    /**< Address Space Match bit*/
      int access[2][4]; /**< Access permitted [read/write][current mode]*/
      int fault[3];     /**< Fault on access [read/write/execute]*/
      bool valid;       /**< Valid entry*/
      /** The native EV8 only (CPU_FAMILY_EV8): the TPU group the entry was
          filled in, and whether it holds a translation at all; `valid` is
          then "present and of the current group" (ev8_set_group). In the
          padding after `valid`, so the state file keeps its size. */
      u8 ev8_grp;
      u8 ev8_present;
    } tb[2]
        [TB_ENTRIES]; /**< Unified Dstream TB model plus Istream TB entries */

    int next_tb[2]; /**< Number of next translation buffer entry to use */
    int last_found_tb[2]
                     [2]; /**< Number of last translation buffer entry found */
    u32 rem_ins_in_page;  /**< Number of instructions remaining in current page
                           */
    int iProcNum;     /**< number of the current processor (0 in a 1-processor
                         system) */
    u64 last_tb_virt; /**< ITB_TAG staging register for ITB_PTE writes */
    /** Timers for delayed IRQ_H[0:5] assertion. Written by whichever device
        thread raises or drops a line and counted down by the processor that
        owns them, so the countdown has to be a read-modify-write: a plain
        decrement could write back a value a deassert had just zeroed, and
        the line would fire with nothing in DIR to service it. Same size and
        alignment as the int this was. */
    std::atomic<int> irq_h_timer[6];
  } state; /**< Determines CPU state that needs to be saved to the state file */

  /// The data page cache's second level and the TB index (see kTbIdxBits),
  /// placed after `state` so that the state compiled code reads -- the guest
  /// registers first -- stays within reach of the cpu pointer: 16 KB for a
  /// 32-bit load, which is how compiled code reads a longword register.
  SDataPageCache data_page_cache2[2][kDpc2Entries];
  /// Level 1 in full, for the C helpers (and the x86-64 emitter's probe);
  /// compiled AArch64 code reads its mirror, dpc_l1, near the front.
  SDataPageCache data_page_cache[2][kDpcEntries];
  u8 m_tb_idx[2][kTbIdxEntries][kTbIdxWays] = {}; // slot + 1; 0 = empty
  /// A set whose oldest way fell out while its entry was still live: a miss
  /// there is not proof of absence, and FindTBEntry scans the TB. Cleared
  /// when the index is rebuilt or the TB emptied.
  u8 m_tb_idx_lost[2][kTbIdxEntries] = {};

  /// A shadow of 8 KB data translations, kept after the 128-entry TB evicts
  /// them. A real EV6 has 128 DTB entries; a program walking more pages than
  /// that misses on every one, and each miss is a trap into PALcode's
  /// DTB-miss handler -- measured on a 48 MB stride at 4.5M HW_MTPR + 4.4M
  /// HW_MFPR per 100M instructions, 19% of the section in the IPR helpers
  /// alone. Everything the handler would re-insert is what it inserted last
  /// time, so keep it: FindTBEntry refills the TB from here on a miss instead
  /// of trapping. Invisible to the guest as long as every invalidate the
  /// architecture defines is honoured, which tbia/tbiap/tbis do below. Only
  /// GH=0 (8 KB) entries are kept -- a larger-page entry spans many index
  /// slots and the few PALcode inserts of those are not the cost.
  static constexpr int kTbShadowBits = 12;
  static constexpr int kTbShadowEntries = 1 << kTbShadowBits;
  using STBEntry = std::remove_reference_t<decltype(state.tb[0][0])>;
  static_assert(sizeof(STBEntry) == 88,
                "a TB entry's size is part of the state file's format");
  STBEntry m_tb_shadow[kTbShadowEntries] = {};
  u64 m_tb_shadow_refills = 0; // FindTBEntry refills from the shadow
  static inline u64 tb_shadow_index(u64 va) {
    return (va >> 13) & (u64)(kTbShadowEntries - 1);
  }
  int tb_refill_from_shadow(u64 virt, int asn); // -1 if the shadow has nothing
  /// The data page cache is a TB that holds entries longer (add_tb), and
  /// that is only invisible while a page it maps is one the DTB still
  /// translates without PALcode: in the TB itself or in its shadow, from
  /// which FindTBEntry refills. A page that has left both must leave the
  /// page cache too. PALcode depends on it: having stored to a page, it
  /// clears I_CTL[SDE] and stores to the same page again, sure that the
  /// second store cannot miss -- a DTB miss taken with the shadow
  /// registers off runs the miss handler on the interrupted code's
  /// registers (an ES40-family VMS PALcode then enters the console:
  /// "halt code = 5, PC = 0"). dtb_still_maps says whether a translation
  /// the TB just let go is still there; drop_unmapped_page acts on it.
  bool dtb_still_maps(const STBEntry &e) const;
  void drop_unmapped_page(const STBEntry &e) {
    if (e.valid && !dtb_still_maps(e))
      flush_data_page_cache_range(e.virt, e.match_mask);
  }


  u64 last_dtb_virt[2]; /**< DTB_TAG0/1 staging registers for DTB_PTE0/1 writes
                         */

  // Kept last on purpose: the compiled code reaches the page cache and the
  // register file with one displacement from `this`, and that only works
  // while they stay near the front of the object (see kDpcEntries above).
  // New members go here, behind everything the emitter addresses.
  std::chrono::steady_clock::time_point m_rate_last{};
  u64 m_rate_icount = 0;
  /// Batches since the rate hook last looked at the clock. Reading it every
  /// batch would cost several per cent of what the hook is there to measure.
  u32 m_rate_batches = 0;
  // The clock anchor lives here for the same reason as everything else in
  // this block: compiled code reaches the register file and the page
  // caches with one displacement from `this`, and a field inserted ahead
  // of them pushes those past the reach of that addressing. Putting these
  // two in the middle of the class emitted code that read from a null
  // pointer.
  u64 m_clk_ticks0 = 0;
  std::chrono::steady_clock::time_point m_clk_tp0{};
  u64 m_rate_cc = 0; // the cycle counter as of the last rate report
  u64 m_rate_escapes = 0, m_rate_entries = 0, m_rate_bulk = 0;
  u64 m_rate_flush_skipped = 0, m_rate_flush_done = 0;
  u64 m_rate_stall_skips = 0, m_rate_stall_cycles = 0;
  // The cycle counter's bound by the interval timer (cc_billable): behind
  // the host's clock by cc_lag, never past cc_lim, in host ticks. Here and
  // not beside the counter for the reason above: the RPCC stub reaches them
  // at any offset.
  u64 cc_lag = 0;
  u64 cc_lim = ~U64(0);
  /// The thread is firing ticks from a sleep of its own, or has just ended
  /// one: the next tick sets no lag (cc_bound_after_sleep).
  bool m_cc_present = false;
  // How the bound acted, for ALPHABOX_RATE: ticks late by more than a
  // quarter period (a lag set), the largest lag in ns, the backlog skipped.
  u64 m_cc_late = 0, m_cc_lag_max_ns = 0, m_cc_skip_ns = 0;
  u64 m_rate_cc_late = 0, m_rate_cc_skip_ns = 0;
  u32 m_rate_ticks = 0;

public:
  /// How often compiled code leaves for the miscellaneous helper, by kind:
  /// [0] RPCC (the cycle counter), [1] RC, [2] RS.
  u64 m_misc_calls[3] = {0, 0, 0};

private:
  u64 m_rate_misc[3] = {0, 0, 0};

public:
  /// Interpret, never compile: set for every run inside the VM (the code
  /// cache cannot be shared with it) and by ALPHABOX_INTERP=1, which is the
  /// control arm that measures what running inside costs.
  bool m_interp_only = false;

private:
#ifdef ES40_JIT
  /// run_until_below()'s floor: the dispatcher returns before running any
  /// block that starts below it. 0, which nothing is below, at all other
  /// times.
  u64 m_stop_below = 0;
#else
  /// The interpreter's execute() batch: it runs one instruction fewer than
  /// this before returning. run_until_below() takes it down to one.
  int m_exec_batch = 512;
#endif

public:
  /// An IMB that has nothing to flush.
  ///
  /// The firmware issues IMB from a polling loop, and Windows from its
  /// scheduler: at the SRM prompt that is a hundred thousand flushes per
  /// hundred million instructions, each one costing an icache walk, an
  /// epoch bump that breaks every compiled chain, and a source re-hash for
  /// every block that runs again afterwards. Across a Windows boot those
  /// re-hashes have never once found a changed byte (300 million of them,
  /// measured). So the flush asks the machine's code-page map first: if
  /// nothing has been written to a page any block was compiled from since
  /// the last flush, there is nothing to flush, and it returns.
  ///
  /// What makes that safe is that every way guest memory can change reports
  /// to the map -- the interpreter's stores, the JIT's write helpers, a
  /// conditional store, DMA from a device thread, a firmware reload -- and
  /// that compiled code cannot store into a code page inline: such a page
  /// is never installed in the write half of the data page cache, so those
  /// stores take the helper, which reports. ALPHABOX_JIT_NOPFLUSH=0 keeps
  /// the old unconditional flush in the same binary.
  CCodePageMap *m_code_map = nullptr;
  u64 m_code_gen_seen = ~U64(0); // its write count at our last real flush
  u64 m_code_pages_seen = 0;     // pages it had marked when we last looked
  u64 m_flush_skipped = 0;       // flushes that turned out to have no work
  u64 m_flush_done = 0;          // ... and flushes that did
  bool m_nopflush = true;
  /// ALPHABOX_JIT_NOPFLUSH=2: flush unconditionally, as if the map were not
  /// there, but keep deciding what the map WOULD have said -- and shout if a
  /// block's source words turn out to have changed while it said nothing had
  /// been written. That is the failure this optimisation can have, and the
  /// only way to be sure of a write path we have not thought of is to run a
  /// guest with this on and see the count stay at zero.
  bool m_nopflush_audit = false;
  bool m_flush_was_clean = false; // the map said "nothing written" last time
  /// ALPHABOX_JIT_NOPFLUSH_BREAK=1 silences the processor's own stores, as
  /// though a write path had been forgotten. It exists so the test that
  /// modifies guest code can be shown to fail when the tracking is wrong --
  /// a test that cannot fail proves nothing (test/tools/smc_test.sh).
  bool m_nopflush_break = false;

  /// The processor-stall loop (ALPHABOX_STALL_SKIP=1): where it was found,
  /// how many waits were handed their time, how many cycles that was, and
  /// how many were too long to be a delay.
  u64 m_stall_pc = 0;
  u64 m_stall_skips = 0, m_stall_cycles = 0, m_stall_capped = 0;

  /// The processor's PID on an EV7 machine: where its memory and its
  /// on-chip registers are (cpu/ev7/Ev7.hpp). The processor number unless
  /// the board says otherwise; unused on the EV6 family. At the end of the
  /// class, away from what compiled code addresses.
  u32 get_pid() const { return m_pid; }
  void set_pid(u32 pid) { m_pid = pid; }
  /// Which thread processing unit of its chip this processor is: 0, or 1-3
  /// on an EV8 with TPUs (docs/platforms/ev8.md, S4).
  int get_tpu() const { return m_tpu; }

  /// The guest debugger (src/debug, docs/debugging.md). While a gdb is
  /// attached m_debug_on is set and the dispatcher asks m_debug, before
  /// every block, whether to park, to step or how far it may run before a
  /// breakpoint. With none attached this flag is all it looks at.
  std::atomic<bool> m_debug_on{false};
  CDebugTarget *m_debug = nullptr;

  // --- The native EV8 (CPU_FAMILY_EV8, the `ev8n` row) ---------------------
  // docs/platforms/ev8-native.md (S11) and docs/cpu-fidelity.md. The code is
  // in cpu_pal_ev8.hpp (the PALcode instructions and the IPRs) and
  // AlphaCPU_ev8.cpp (modes, entries, translation, the TB with TPU groups,
  // the reset). IDS is the 21464 Internal Design Specification, Rev 1.1k.
  /// This processor is a TPU of a native EV8 (m_model->family ==
  /// CPU_FAMILY_EV8): the IDS's privileged interface in place of the 21264's.
  bool is_ev8n() const { return m_ev8n; }
  /// Reset (N17): every TPU at PAL_BASE + 0xB00 in PALmode, with its TPU_ID,
  /// its chip's CPU_BASE and the IPRs at their reset values. `pal_base` is
  /// the loader's, in the 32 KB page an image's entry names.
  void ev8_reset(u64 pal_base);
  /// Superpages and the sign check, in Appendix C's order [IDS p. 695]:
  /// 1 with *phys set for an enabled superpage taken in kernel mode, 0 for
  /// a well-formed address the TB translates, -1 for a malformed one (bad
  /// VA sign), -2 for a superpage outside kernel mode (an access
  /// violation). Side-effect free; the JIT's helpers ask it too.
  int ev8_superpage(u64 va, bool istream, int cm, u64 *phys) const;
  /// virt2phys on this row: the 21464's superpages, sign check, TB and
  /// entries (CAlphaCPU::virt2phys hands every translation here).
  int ev8_virt2phys(u64 virt, u64 *phys, int flags, bool *asm_bit, u32 ins);

private:
  u32 m_pid = 0;
  int m_tpu = 0;

  bool m_ev8n = false;
  /// What a chip's TPUs share: the per-chip IPRs of Table 16-1 [IDS pp.
  /// 477-481]. TPU 0 owns it; the others point at TPU 0's.
  struct SEv8Chip {
    std::atomic<u64> cpu_cnfg{0}; ///< CPU_CNFG<24:0> (CHIP_ID read-only)
    std::atomic<u64> dc_ctl{0};   ///< DC_CTL<55:48>
    u32 pid = 0;                  ///< CPU_BASE<9:0> (N6): the chip's number
  };
  std::shared_ptr<SEv8Chip> m_ev8_chip;
  /// The per-TPU IPRs the 21264's state has no place for (the rest share
  /// `state`'s fields: cm, asn, asn0, fpen, alt_cm, exc_addr, exc_sum,
  /// fault_va, mm_stat, pal_base, the interrupt enables and requests, the
  /// cycle counter, the superpage enables, the TBs). Not in `state`, whose
  /// size is the state file's format for every row: saved after it, for
  /// this family only.
  struct SEv8 {
    u64 i_ctl = 0, m_ctl = 0; ///< as written: VPTE_BASE, REDUCED_PT, sizes
    bool i_console = false, m_console = false; ///< I_MODE, M_MODE<CONSOLE>
    int i_grp = 0, m_grp = 0;                  ///< I_PCTX, M_PCTX<TPU_GRP>
    u64 dtbms_ret_addr = 0;                    ///< DTBMS_RET_ADDR
    u64 pal_temp[2] = {0, 0};                  ///< PAL_TEMP1, PAL_TEMP2
    u64 vctl = 0;                              ///< VCTL (N8): VEN <0>
    u64 tpu_cnfg = 0;             ///< TPU_CNFG<7:4> (TPU_ID is m_tpu)
    u64 quiesce_timeout = 0x2800; ///< QUIESCE_TIMEOUT [IDS p. 511]
    u64 invalid_ptes = 0;         ///< DTB_PTEs dropped (N10)
  } m_ev8;
  /// The PALmode register an operand names (docs/platforms/ev8-native.md,
  /// 1.3): the 21264's PALshadow bank (R4-R7, R20-R23 with I_CTL<SDE>), or
  /// on the native EV8 the position-dependent S0/S1 of p. 580: operand A
  /// and the destination R24, R25; operand B R22, R23. S0 and S1 are
  /// state.r[56] and state.r[57]. Called in PALmode only (RREG_A, RREG_B).
  int pal_off_a(u32 a) const {
    if (((a & 0xc) == 0x4) && state.sde)
      return 32;
    return (m_ev8n && (a & 0x1e) == 24) ? 32 : 0;
  }
  int pal_off_b(u32 a) const {
    if (((a & 0xc) == 0x4) && state.sde)
      return 32;
    return (m_ev8n && (a & 0x1e) == 22) ? 34 : 0;
  }
  // The pieces (AlphaCPU_ev8.cpp and cpu_pal_ev8.hpp).
  void ev8_init();                   ///< at construction/init: chip state
  void ev8_go_pal(u64 offset);       ///< GO_PAL on this row
  void ev8_trap(u64 entry, u32 ins); ///< enter `entry` writing nothing
  u64 ev8_regs_of(u32 ins) const;    ///< EXC_SUM<28:14> of a word
  inline u64 ev8_mfpr(u32 index);    ///< HW_MFPR (cpu_pal_ev8.hpp)
  inline void ev8_mtpr(u32 index, u64 value);  ///< HW_MTPR
  void ev8_hw_ld(u32 ins);                     ///< HW_LD [IDS pp. 569-570]
  void ev8_hw_st(u32 ins);                     ///< HW_ST
  void ev8_jump(u32 ins);                      ///< JMP/JSR/RET/JSR_CO (N2)
  bool ev8_pal_cmov(u32 ins);                  ///< a CMOV in PALmode (1.3)
  void ev8_call_pal(u32 function);             ///< CALL_PAL's entry and S1
  u64 ev8_va_form(u64 va, bool istream) const; ///< IVA_FORM, VA_FORM
  bool ev8_va52(bool istream) const;           ///< 52-bit VA and 64 KB pages
  void ev8_add_tb(int t, u64 virt, u64 pte);   ///< ITB_PTE, DTB_PTE fills
  void ev8_tb_im(int t, u64 mode);             ///< ITB_IM, DTB_IM
  void ev8_tb_is(int t, u64 va);               ///< ITB_IS, DTB_IS
  void ev8_set_group(int t, int grp);          ///< TPU_GRP: which entries show
  void ev8_tb_clear(int t);                    ///< every entry gone (reset)
  void ev8_tb_changed(int t);                  ///< what caches a TB's entries
  u64 ev8_quiesce_ns() const;                  ///< QUIESCE's timeout, or ~0
  int ev8_save(FILE *f);
  int ev8_restore(FILE *f);

  // --- LDx_ARM and QUIESCE (the 21464's, CPU_EXT_EV8) ----------------------
  // docs/platforms/ev8.md (S3, D16) and docs/cpu-fidelity.md. At the end of
  // the class, away from what compiled code addresses. watch_flag
  // and the watched address are CSystem's (cpu_arm_watch), beside the load
  // lock; what is here is the sleep. QUIESCE waits on m_quiesce_cv, with
  // m_quiescing set under m_quiesce_mx, and every waker clears the flag (or
  // raises what it raises) before it looks at m_quiescing: the check and the
  // sleep cannot miss it.
  /// LDx_ARM: arm the watch on `phys`, the address just translated, unless
  /// an interrupt is pending [21464 IDS Rev 1.1k, PDF p. 678] or it is not
  /// memory [decision]. Called inside the LL/SC reader guard, before the
  /// read.
  void watch_arm(u64 phys);
  /// QUIESCE: sleep while watch_flag is set, at most the quiesce timeout.
  void quiesce();
  /// Every processor drives its own interval timer from its own loop
  /// (jit_run, execute()): fire its tick if it is due. QUIESCE does it
  /// too, so a long quiesce does not hold its clock up.
  void interval_timer_poll(std::chrono::steady_clock::time_point now);
  void quiesce_report(); // ALPHABOX_TRACE_QUIESCE=1, when the CPU goes away
  std::mutex m_quiesce_mx;
  std::condition_variable m_quiesce_cv;
  std::atomic<bool> m_quiescing{false};
  std::atomic<int> m_quiesce_why{WATCH_NONE}; ///< what cleared the flag
  std::atomic<u64> m_watch_gen_seen{0};       ///< see watch_gen_seen()
  u64 m_quiesce_ns = 0; ///< the timeout: QUIESCE_TIMEOUT cycles at cpu_hz
  struct {
    u64 arms = 0, arm_int = 0, arm_io = 0; ///< LDx_ARMs; refused, and why
    u64 no_flag = 0;   ///< QUIESCEs with watch_flag clear: no sleep
    u64 unsettled = 0; ///< ... with another processor's flush outstanding
    u64 sleeps = 0;    ///< QUIESCEs that slept
    u64 woke[WATCH_CAUSES] = {};
    u64 slept_ns = 0;
  } m_qs;

  // --- Tarantula (CPU_EXT_TARANTULA: the `ev8` and `ev8n` rows) -------------
  // The vector extension proposed for the EV8, as docs/platforms/ev8-isa.md,
  // section 4, fixes it; S7 and S8 of docs/platforms/ev8.md: the state, VC,
  // VV, VS, SM, RM and DRAINM, in the interpreter (opcodes 01-06 and DRAINM
  // end every compiled block). The code
  // is AlphaCPU_vector.cpp; the state and its file section Tarantula.hpp. At
  // the end of the class, away from what compiled code addresses.
public:
  /// This processor has Tarantula's state and instructions.
  bool has_tarantula() const { return m_vec != nullptr; }
  /// VCTL in EV7-compatible mode (the `ev8` row): a CSR at offset 0x3F0000
  /// of the processor's own register window, which the Marvel model's
  /// CEv7Csr answers by these two (ev8-isa.md, section 2, D11). False on
  /// the native EV8, whose VCTL is the IPR 0xAC (N8): the CSR offset is not
  /// decoded there.
  bool vctl_is_csr() const { return m_vec && !m_ev8n; }
  u64 vctl_csr_read() const { return m_vctl.load(std::memory_order_relaxed); }
  void vctl_csr_write(u64 v) {
    m_vctl.store(v & tarantula::kVen, std::memory_order_relaxed); // <63:1> RAZ
  }
  /// VCTL on a board without EV7 register windows (the ES40, or another
  /// under ALPHABOX_CPU_ANY_BOARD): range 0 (tarantula_init).
  virtual u64 ReadMem(int index, u64 address, int dsize);
  virtual void WriteMem(int index, u64 address, int dsize, u64 data);

private:
  /// The vector state, on the rows with Tarantula only (nullptr elsewhere,
  /// so every other row's processor keeps its size in memory).
  std::unique_ptr<tarantula::State> m_vec;
  /// VCTL<VEN> of the `ev8` row: written by any processor through the CSR,
  /// read by this one's vector instructions.
  std::atomic<u64> m_vctl{0};
  /// A vector FP instruction in progress: ieee_trap collects what each
  /// element would trap for in m_vec_trap instead of trapping, and the
  /// instruction traps once, after every active element (ev8-isa.md 4.3).
  bool m_vec_defer = false;
  u64 m_vec_trap = 0;
  /// A paired-single estimate in progress (paired_est): ieee_trap drops its
  /// INE, which an estimate never sets (ev8-isa.md 3.4).
  bool m_fp_no_ine = false;
  void tarantula_init();  ///< at init(): the state, and the window's ranges
  void tarantula_reset(); ///< power-up and reset: everything clear, VEN 0
  bool ven() const {
    return (m_ev8n ? m_ev8.vctl : m_vctl.load(std::memory_order_relaxed)) &
           tarantula::kVen;
  }
  /// The translations of a vector memory instruction that faulted, for its
  /// restart (Tarantula.hpp, Restart), and what drops them: every TB
  /// invalidation counts here (vec_xlate_drop), on every row.
  std::unique_ptr<tarantula::Restart> m_vec_rs;
  u64 m_vec_xlate_gen = 0;
  void vec_xlate_drop() { ++m_vec_xlate_gen; }
  /// Opcodes 01-06 on a row with Tarantula (the interpreter's only).
  void tarantula(u32 ins);
  void tarantula_vc(u32 ins);
  void tarantula_int(u32 ins);
  void tarantula_fp(u32 ins);
  /// SM (03) and RM (04): VLOADQ, VSTOREQ, VGATHQ, VSCATQ.
  void tarantula_mem(u32 ins);
  /// The alignment fault of a vector element at `va`.
  void tarantula_unalign(u64 va, bool wr, u32 ins);
  /// The ARITH trap a vector FP instruction raises, reported as the scalar
  /// instruction `ins` (registers 31) would report it.
  void tarantula_trap(u64 flags, u32 ins);
};

/** Translate raw register (0..31) number to a number that takes PALshadow
    registers into consideration (0..63). Considers the program counter
    (to determine if we're in PALmode), and the SDE (Shadow Enable) bit. */
#define RREG(a)                                                                \
  (((a)&0x1f) + (((state.pc & 1) && (((a)&0xc) == 0x4) && state.sde) ? 32 : 0))
/** The same by the operand's position, which the native EV8's shadow
    registers depend on (pal_off_a, pal_off_b): operand A and the
    destination (Ra, Rc), and operand B (Rb). On the other rows both are
    RREG. */
#define RREG_A(a) (((a)&0x1f) + ((state.pc & 1) ? pal_off_a((a)&0x1f) : 0))
#define RREG_B(a) (((a)&0x1f) + ((state.pc & 1) ? pal_off_b((a)&0x1f) : 0))

// Tell the JIT which caller's icache flush this is, for the epoch census.
// A flush rejects every cached block link, so knowing which event does it is
// what tells us whether the link guard can be replaced.
#ifdef ES40_JIT
#define JIT_FLUSH_CAUSE(c)                                                     \
  do {                                                                         \
    if (m_jit)                                                                 \
      m_jit->set_flush_cause(CJitEngine::c);                                   \
  } while (0)
#else
#define JIT_FLUSH_CAUSE(c)                                                     \
  do {                                                                         \
  } while (0)
#endif

/**
 * Empty the instruction cache.
 **/
inline void CAlphaCPU::flush_icache() {
  note_ic_flush_pc();
  // The instruction cache goes, always, and whether anything was written to
  // guest memory has no bearing on it. Its lines are tagged by VIRTUAL
  // address, and the code-page map speaks of physical ones: a guest that maps
  // different code at an address it has used before writes nothing that the
  // map can see -- the new code arrived in a page the map was never told
  // holds any -- and a line left behind would answer the fetch with the code
  // that used to be there. Moving the generation on costs one store, and the
  // lines that matter are refilled as they are fetched.
  ++state.icache_gen;
  state.next_icache = 0; // old version, may be relied on elsewhere
  state.last_found_icache = 0;
  break_seq_icache();
  // Every other CPU drops its lines at its next check (g_icache_flush).
  m_icache_flush_seen = ++g_icache_flush;
  // What CAN be skipped is the compiled block cache below, because a block is
  // validated against the live physical address on every dispatch and against
  // its source words whenever a flush has been seen. A remap therefore misses
  // on the physical, and a rewrite is what the map reports.
  if (m_nopflush && m_code_map) {
    // IMB orders every access before it against every one after it (Alpha
    // Architecture Handbook, Table 5-1), as MB does: the writer's stores
    // against its look at the map below, and an executor's read of a flag
    // against its read of the write count, whether or not the PALcode's IMB
    // executes an MB of its own (JIT-05).
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (m_code_map->code_pages() != m_code_pages_seen)
      honour_new_code_pages(); // a page became code: drop stale inline writes
    const u64 gen = m_code_map->write_gen();
    m_flush_was_clean = (gen == m_code_gen_seen);
    if (m_flush_was_clean) {
      ++m_flush_skipped;
      if (!m_nopflush_audit)
        return;
    } else {
      m_code_gen_seen = gen;
    }
  }
  ++m_flush_done;
#ifdef ES40_JIT
  jit_flush_blocks();
  m_jit_code_seen = ++g_jit_code_flush; // our own flush is already done
#endif
}

/**
 * Empty the instruction cache of lines with the ASM bit clear.
 **/
inline void CAlphaCPU::flush_icache_asm() {
  if (icache_enabled) {
    int i;
    for (i = 0; i < ICACHE_ENTRIES; i++)
      if (!state.icache[i].asm_bit)
        state.icache[i].valid = false;
  }
  break_seq_icache();
#ifdef ES40_JIT
  jit_flush_blocks_asm(); // preserve global (ASM-bit) JIT blocks, matching the
                          // icache ASM-bit rule
#endif
}

/**
 * Set the PALcode BASE register.
 **/
inline void CAlphaCPU::set_PAL_BASE(u64 pb) {
  state.pal_base = pb;

#ifdef DEBUG_PAL
  printf("%%CPU-I-PALSWITCH: PAL=%016" PRIx64 " p21=%016" PRIx64
         " p22=%016" PRIx64 " r22=%016" PRIx64 "\n",
         pb, state.r[53], state.r[54], state.r[22]);
  // Dump PAL scratch area contents
  if (state.r[53] != 0) {

    u64 scratch = U64(0x7cf420);

    printf("%%CPU-I-PALSCR: Scratch area at %016" PRIx64 ":\n", scratch);
    printf("%%CPU-I-PALSCR:   +0x00 VPTB = %016" PRIx64 "\n",
           sys_read(scratch + 0x00, 64));
    printf("%%CPU-I-PALSCR:   +0x08 PTBR = %016" PRIx64 "\n",
           sys_read(scratch + 0x08, 64));
    printf("%%CPU-I-PALSCR:   +0x10 PCBB = %016" PRIx64 "\n",
           sys_read(scratch + 0x10, 64));
    printf("%%CPU-I-PALSCR:   +0x18 KSP  = %016" PRIx64 "\n",
           sys_read(scratch + 0x18, 64));
    printf("%%CPU-I-PALSCR:   +0x98 WHAMI= %016" PRIx64 "\n",
           sys_read(scratch + 0x98, 64));
    printf("%%CPU-I-PALSCR:   +0x170 SCBB= %016" PRIx64 "\n",
           sys_read(scratch + 0x170, 64));
  } else {
    printf(
        "%%CPU-W-NOP21: PAL switched but p21=0! Scratch area not available.\n");
  }
#endif
}

/**
 * Get an instruction from the instruction cache.
 * If necessary, fill a new cache block from memory.
 *
 * get_icache checks all cache entries, to see if there is a
 * cache entry that matches the current address space number,
 * and that contains the address we're looking for. If it
 * exists, the instruction is fetched from this cache,
 * otherwise, the physical address for the instruction is
 * calculated, and the cache block is filled.
 *
 * The last cache entry that was a hit is remembered, so that
 * cache entry is checked first on the next instruction. (very
 * likely to be the same cache block)
 *
 * It would be easiest to do without the instruction cache
 * altogether, but unfortunately SRM uses self-modifying
 * code, that relies on the correct instruction stream to
 * remain in the cache.
 **/
/**
 * Which processor modes may execute the page this line was filled from.
 *
 * A PALmode fetch does not go through the translation buffer at all, so
 * such a line answers in every mode -- the PAL bit is part of the tag, so
 * a native fetch cannot reach it anyway. Otherwise the answer is the
 * I-stream translation's per-mode read permission, which is what
 * virt2phys consulted to let this fill happen in the first place.
 **/
inline u8 CAlphaCPU::icache_exec_modes(u64 address, u64 v_a) {
  if (address & 1)
    return 0xf;

  const int i = FindTBEntry(v_a, ACCESS_EXEC);
  if (i < 0)
    return (u8)(1 << state.cm); // no entry to ask: trust this fetch only

  u8 modes = 0;
  for (int m = 0; m < 4; m++)
    if (state.tb[TB_INDEX_ITB][i].access[0][m])
      modes |= (u8)(1 << m);
  return modes;
}

inline int CAlphaCPU::get_icache(u64 address, u32 *data) {
  // Direct-map the icache: 2 KiB lines (ICACHE_LINE_SIZE * 4 == 2048 bytes).
  // Use VA[...:11] as the set index. The PAL bit (VA<0>) remains part of the
  // tag.
  const u64 kLineShift = 11;
  const u64 v_aligned = address & ~U64(0x3);
  const int i = (int)((v_aligned >> kLineShift) & (ICACHE_ENTRIES - 1));
  u64 v_a;
  u64 p_a;
  int result;
  bool asm_bit;

  if (icache_enabled) {
    // ---- Fast hit probe
    if (state.icache[i].valid && state.icache[i].gen == state.icache_gen &&
        (state.icache[i].asn == state.asn || state.icache[i].asm_bit) &&
        ((state.icache[i].exec_modes >> state.cm) & 1) &&
        state.icache[i].address == (address & ICACHE_MATCH_MASK)) {

      *data =
          endian_32(state.icache[i].data[(address >> 2) & ICACHE_INDEX_MASK]);

      // keep debug/pc_phys coherent even when icache is enabled
      state.pc_phys = state.icache[i].p_address + (address & ICACHE_BYTE_MASK);

      state.last_found_icache = i;
      return 0;
    }

    // ---- Miss: translate + fill
    v_a = address & ICACHE_MATCH_MASK;
    if (address & 1) {
      // PALmode: VA<0> is PAL marker; physical is VA with bit0 cleared
      p_a = v_a & ~U64(0x1);
      asm_bit = true;
    } else {
      result = virt2phys(v_a, &p_a, ACCESS_EXEC, &asm_bit, 0);
      if (result)
        return result;
    }

    // Attempt to get a pointer into DRAM. If this is PIO (e.g., TIG flash),
    // PtrToMem returns null and we must *not* try to memcpy from it.
    char *mem = cSystem->PtrToMem(p_a);
    if (mem && cSystem->PtrToMem(p_a + ((ICACHE_LINE_SIZE * 4) - 1))) {
      // DRAM-backed: fill the direct-mapped icache line.
      memcpy(state.icache[i].data, mem, ICACHE_LINE_SIZE * 4);
      state.icache[i].valid = true;
      state.icache[i].gen = state.icache_gen;
      state.icache[i].asn = state.asn;
      state.icache[i].asm_bit = asm_bit;
      state.icache[i].address = address & ICACHE_MATCH_MASK;
      state.icache[i].p_address = p_a;
      state.icache[i].exec_modes = icache_exec_modes(address, v_a);

      *data =
          endian_32(state.icache[i].data[(address >> 2) & ICACHE_INDEX_MASK]);

      // same pc_phys update on fill
      state.pc_phys = p_a + (address & ICACHE_BYTE_MASK);
      state.last_found_icache = i;
      return 0;
    } else {
      // PIO/TIG-backed: cannot fill icache lines.
      // Read exactly the requested instruction as 4 byte reads via the system
      // bus.
      const u64 p_instr = p_a + (address & ICACHE_BYTE_MASK);
      u32 ins = 0;
      ins |= (u8)sys_read(p_instr + 0, 8);
      ins |= ((u8)sys_read(p_instr + 1, 8)) << 8;
      ins |= ((u8)sys_read(p_instr + 2, 8)) << 16;
      ins |= ((u8)sys_read(p_instr + 3, 8)) << 24;
      *data = ins; // already in target little-endian form

      state.pc_phys = p_instr;
      return 0;
    }
  }

  // ---- Icache disabled (unchanged)
  if (address & 1) {
    state.pc_phys = address & ~U64(0x3);
    state.rem_ins_in_page = 1;
  } else {
    if (!state.rem_ins_in_page) {
      result = virt2phys(address, &state.pc_phys, ACCESS_EXEC, &asm_bit, 0);
      if (result)
        return result;
      state.rem_ins_in_page = 2048 - ((((u32)address) >> 2) & 2047);
    }
  }

  *data = (u32)sys_read(state.pc_phys, 32);
  return 0;
}

/**
 * Convert a virtual address to va_form format.
 * Used for IPR VA_FORM [HRM 5-5..6] and IPR IVA_FORM [HRM 5-9].
 **/
inline u64 CAlphaCPU::va_form(u64 address, bool bIBOX) {
  switch (bIBOX ? state.i_ctl_va_mode : state.va_ctl_va_mode) {
  case 0:
    return ((bIBOX ? state.i_ctl_vptb : state.va_ctl_vptb) &
            U64(0xfffffffe00000000)) |
           ((address >> 10) & U64(0x00000001fffffff8));

  case 1:
    return ((bIBOX ? state.i_ctl_vptb : state.va_ctl_vptb) &
            U64(0xfffff80000000000)) |
           ((address >> 10) & U64(0x0000003ffffffff8)) |
           (((address >> 10) & U64(0x0000002000000000)) * U64(0x3e));

  case 2:
    return ((bIBOX ? state.i_ctl_vptb : state.va_ctl_vptb) &
            U64(0xffffffffc0000000)) |
           ((address >> 10) & U64(0x00000000003ffff8));
  }

  return 0;
}

/**
 * Return processor number.
 **/
inline int CAlphaCPU::get_cpuid() { return state.iProcNum; }

/**
 * The side-effect-free part of virt2phys, on every row: the VA's form, the
 * superpages, the TB and the entry's access and fault bits (the native
 * EV8's by its own rules, ev8_superpage and its TB groups). No page-table
 * walk, no fault vectored, no TB filled: FindTBEntry's lookup hints are
 * all it writes. `cm` is the mode the access is checked in (virt2phys
 * picks it from VPTE and ALT); `flags` is virt2phys's, of which this
 * reads ACCESS_EXEC, ACCESS_WRITE, NO_CHECK and WRCHK. *entry is the TB
 * entry on XL_OK, XL_ACV and XL_FAULT from the TB, else -1. virt2phys
 * vectors what this does not translate; the JIT's memory helpers bail to
 * the interpreter, which then does.
 **/
inline int CAlphaCPU::virt2phys_fast(u64 virt, int flags, int cm, u64 *phys,
                                     bool *asm_bit, int *entry) {
  const bool exec = (flags & ACCESS_EXEC) != 0;
  *entry = -1;
  if (m_ev8n) {
    const int sp = ev8_superpage(virt, exec, cm, phys);
    if (sp < 0)
      return XL_ACV;
    if (sp == 1) {
      if (asm_bit)
        *asm_bit = true; // a superpage matches every address space
      return XL_OK;
    }
  } else {
    if (!alpha_valid_va_form(virt, exec ? (state.i_ctl_va_mode & 1)
                                        : (state.va_ctl_va_mode & 1)))
      return XL_ACV;
    // The superpages before the TB (HRM 5.3.9): SPE[2] maps VA<43:13> to
    // PA<43:13> where VA<47:46> = 2; SPE[1] VA<40:13> to PA<40:13>, PA<43:41>
    // copies of PA<40>, where VA<47:41> = 7E; SPE[0] VA<29:13> where
    // VA<47:30> = 3FFFE. Kernel mode only.
    const int spe = exec ? state.i_ctl_spe : state.m_ctl_spe;
    if (spe) {
      bool hit = true;
      if (((virt & SPE_2_MASK) == SPE_2_MATCH) && (spe & 4))
        *phys = virt & SPE_2_MAP;
      else if (((virt & SPE_1_MASK) == SPE_1_MATCH) && (spe & 2))
        *phys = (virt & SPE_1_MAP) | ((virt & SPE_1_TEST) ? SPE_1_ADD : 0);
      else if (((virt & SPE_0_MASK) == SPE_0_MATCH) && (spe & 1))
        *phys = virt & SPE_0_MAP;
      else
        hit = false;
      if (hit) {
        if (cm && !(flags & NO_CHECK))
          return XL_ACV;
        // A superpage mapping involves neither the TB nor the ASN, so it
        // matches every address space: reported as ASM, instruction-cache
        // lines survive a process switch and the JIT keeps one compiled copy
        // of kernel code for all processes.
        if (asm_bit)
          *asm_bit = true;
        return XL_OK;
      }
    }
  }
  const int i = FindTBEntry(virt, flags);
  if (i < 0)
    return XL_MISS;
  *entry = i;
  const STBEntry &e = state.tb[exec ? TB_INDEX_ITB : TB_INDEX_DATA][i];
  if (!(flags & NO_CHECK)) {
    // WRCHK (HW_LD WrChk, HRM 6.4.1): read AND write access, and neither
    // fault bit.
    if (!e.access[flags & ACCESS_WRITE][cm] ||
        ((flags & WRCHK) && !e.access[1][cm]))
      return XL_ACV;
    if (e.fault[flags & ACCESS_MODE] || ((flags & WRCHK) && e.fault[1]))
      return XL_FAULT;
  }
  *phys = e.phys | (virt & e.keep_mask);
  if (asm_bit)
    *asm_bit = e.asm_bit != 0;
  return XL_OK;
}

/**
 * True when execute()'s interrupt poll would deliver something: an enabled
 * external or software interrupt request, or an enabled AST at or below the
 * current mode. IPR writes that change these inputs (CM, IER, SIRR, AST) use it
 * to raise check_int only when needed -- check_int keeps compiled code out of
 * the dispatcher, and Windows rewrites IER on every IRQL change, so an
 * unconditional kick sent ~1.8M chain exits a second through the interpreter.
 * Device lines raise check_int themselves (irq_h), so nothing is missed.
 **/
inline bool CAlphaCPU::int_deliverable() const {
  return (state.eien & state.eir) || (state.sien & state.sir) ||
         (state.asten &&
          (state.aster & state.astrr & ((1 << (state.cm + 1)) - 1)));
}

/**
 * Assert or release an external interrupt line to the cpu.
 **/
/// Count one delayed interrupt line down by `step`, and raise it if this is
/// the step that reaches zero.
///
/// The whole thing is one read-modify-write because the other end of this
/// timer is a device thread: it may drop the line at any moment, and a
/// plain decrement would write back the value it read a moment earlier and
/// bring a cancelled interrupt back to life -- the processor would then
/// take an interrupt with nothing in the Cchip's DIR to account for it.
/// Whoever wins the exchange to zero is the one that raises the line, so it
/// is raised exactly once.
inline void CAlphaCPU::count_down_irq(int line, int step) {
  int t = state.irq_h_timer[line].load(std::memory_order_relaxed);
  while (t > 0) {
    const int next = (t <= step) ? 0 : t - step;
    if (state.irq_h_timer[line].compare_exchange_weak(
            t, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
      if (next == 0) {
        state.eir |= (U64(0x1) << line);
        state.check_int = true;
      } else {
        state.check_timers = true;
      }
      return;
    }
    // t now holds what someone else put there; zero means they cancelled it.
  }
}

inline void CAlphaCPU::irq_h(int number, bool assert, int delay) {
  bool active = (state.eir & (U64(0x1) << number)) ||
                state.irq_h_timer[number].load(std::memory_order_relaxed);
  if (assert && !active) {
    if (delay) {
      state.irq_h_timer[number].store(delay, std::memory_order_release);
      state.check_timers = true;
    } else {
      state.eir |= (U64(0x1) << number);
      state.check_int = true;
    }
#ifdef ES40_JIT
    idle_wake(); // after the flags: a sleeper that missed them is notified
#endif
    quiesce_notify(); // a QUIESCE looks at what is pending for it now

    return;
  }

  if (assert && (state.eir & (U64(0x1) << number))) {
    // A new request on a line that is already high (a second device asserting
    // while the first is still being serviced): eir is already right, but
    // check_int was consumed when the interrupt was dispatched and nothing
    // re-polls after its REI. Re-kick it for the next dispatch boundary.
    state.check_int = true;
#ifdef ES40_JIT
    idle_wake();
#endif
    quiesce_notify();
    return;
  }

  if (!assert && active) {
    state.eir &= ~(U64(0x1) << number);
    // Cancel it outright: whoever is counting down sees the zero and stops,
    // rather than writing back what it read a moment ago.
    state.irq_h_timer[number].exchange(0, std::memory_order_acq_rel);
    state.check_timers = false;
    for (int i = 0; i < 6; i++) {
      if (state.irq_h_timer[i].load(std::memory_order_relaxed))
        state.check_timers = true;
    }
    // check_timers also carries another thread's request to drop the cached
    // translations (request_dpc_flush): clear, then look, so one made just
    // before the clear above is not lost.
    if (m_dpc_flush_req.load(std::memory_order_acquire))
      state.check_timers = true;
  }
}

/**
 * Return program counter value.
 **/
inline u64 CAlphaCPU::get_pc() { return state.pc; }

/**
 * Return program counter value without PALmode bit.
 **/
inline u64 CAlphaCPU::get_clean_pc() { return state.pc & ~U64(0x3); }

/**
 * Jump to next instruction
 **/
inline void CAlphaCPU::next_pc() {
  state.pc += 4;
  state.pc_phys += 4;
  if (state.rem_ins_in_page)
    state.rem_ins_in_page--;
}

/**
 * Set program counter to a certain value.
 **/
inline void CAlphaCPU::set_pc(u64 p_pc) {
  state.pc = p_pc;
  state.rem_ins_in_page = 0;
  seq_remaining = 0;
}

/**
 * Add  value to the program counter.
 **/
inline void CAlphaCPU::add_pc(u64 a_pc) {
  state.pc += a_pc;
  state.rem_ins_in_page = 0;
  seq_remaining = 0;
}

/**
 * Get a register value.
 * If \a translate is true, use shadow registers if currently enabled.
 **/
inline u64 CAlphaCPU::get_r(int i, bool translate) {
  if (translate)
    return state.r[RREG(i)];
  else
    return state.r[i];
}

/**
 * Get a fp register value.
 **/
inline u64 CAlphaCPU::get_f(int i) { return state.f[i]; }

/**
 * Set a register value
 **/
inline void CAlphaCPU::set_r(int reg, u64 value) { state.r[reg] = value; }

/**
 * Set a fp register value
 **/
inline void CAlphaCPU::set_f(int reg, u64 value) { state.f[reg] = value; }

/**
 * Get the PALcode base register.
 **/
inline u64 CAlphaCPU::get_pal_base() { return state.pal_base; }

/**
 * Get the processor base register.
 * A bit fuzzy...
 **/
inline u64 CAlphaCPU::get_prbr(void) {
  u64 v_prbr; // virtual
  u64 p_prbr; // physical
  bool b;
  if (state.r[21 + 32] && ((u64)(state.r[21 + 32] + 0xaf) <
                           (u64)((U64(0x1) << cSystem->get_memory_bits()))))
    v_prbr = sys_read(state.r[21 + 32] + 0xa8, 64);
  else
    v_prbr = sys_read(0x70a8 + (0x200 * get_cpuid()), 64);
  if (virt2phys(v_prbr, &p_prbr, ACCESS_READ | FAKE | NO_CHECK, &b, 0))
    p_prbr = v_prbr;
  if ((u64)p_prbr > (u64)(U64(0x1) << cSystem->get_memory_bits()))
    p_prbr = 0;
  return p_prbr;
}

/**
 * Get the hardware process control block address.
 **/
inline u64 CAlphaCPU::get_hwpcb(void) {
  u64 v_pcb; // virtual
  u64 p_pcb; // physical
  bool b;
  if (state.r[21 + 32] && ((u64)(state.r[21 + 32] + 0x17) <
                           (u64)((U64(0x1) << cSystem->get_memory_bits()))))
    v_pcb = sys_read(state.r[21 + 32] + 0x10, 64);
  else
    v_pcb = sys_read(0x7010 + (0x200 * get_cpuid()), 64);
  if (virt2phys(v_pcb, &p_pcb, ACCESS_READ | NO_CHECK | FAKE, &b, 0))
    p_pcb = v_pcb;
  if (p_pcb > (u64)(U64(0x1) << cSystem->get_memory_bits()))
    p_pcb = 0;
  return p_pcb;
}

#endif // !defined(INCLUDED_ALPHACPU_H)
