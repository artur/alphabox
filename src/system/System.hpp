/* Alphabox Alpha Emulator
 * Copyright (C) 2020 Tomáš Glozar
 * Website: https://github.com/lenticularis39/axpbox
 *
 * Forked from: ES40 emulator
 * Copyright (C) 2007-2008 by the ES40 Emulator Project
 * Copyright (C) 2007 by Camiel Vanderhoeven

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
 * Although this is not required, the author would appreciate being notified of,
 * and receiving any modifications you may make to the source code that might
 * serve the general public.
 */

#include "Chipset.hpp"
#include "InterruptLines.hpp"
#include "Platform.hpp"
#include "SystemComponent.hpp"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>

#if !defined(INCLUDED_SYSTEM_H)
#define INCLUDED_SYSTEM_H

#define MAX_COMPONENTS 100

#include "IrqStats.hpp" // SIrqStats, g_irqstats

#if defined(PROFILE)
#define PROFILE_FROM U64(0x8000)
#define PROFILE_TO U64(0x1a81c0)
#define PROFILE_AFTER U64(0x200000)
#define PROFILE_BUCKSIZE 16
#define PROFILE_LENGTH (PROFILE_TO - PROFILE_FROM)
#define PROFILE_INSTS (PROFILE_LENGTH / 4)
#define PROFILE_BUCKETS (PROFILE_INSTS / PROFILE_BUCKSIZE)
#define PROFILE_YN(a)                                                          \
  ((a >= PROFILE_FROM) && (a < PROFILE_TO) && profile_started)
#define PROFILE_BUCKET(a)                                                      \
  profile_buckets[(a - PROFILE_FROM) / 4 / PROFILE_BUCKSIZE]
#define PROFILE_DO(a)                                                          \
  if ((a & (~U64(0x3))) >= PROFILE_AFTER)                                      \
    profile_started = true;                                                    \
  if (PROFILE_YN(a)) {                                                         \
    PROFILE_BUCKET(a)++;                                                       \
    profiled_insts++;                                                          \
  }

extern u64 profile_buckets[PROFILE_BUCKETS];
extern u64 profiled_insts;
extern bool profile_started;
#endif

// ALPHABOX_KEYPIPE token "dbg-dump" (docs/headless.md): bumped by the GUI,
// and every CPU prints its state at its next dispatch batch -- registers of
// both banks, the code around the PC and the stack. For looking at a guest
// after it hangs; one relaxed load per batch until then.
inline std::atomic<int> g_dbg_dump_req{0};

/// Structure used for mapping memory ranges to devices.
struct SMemoryUser {
  CSystemComponent *component; /**< Device that occupies this range. */
  int index; /**< Index within the device. Used by devices that occupy more than
                one range. */
  u64 base;  /**< Address of first byte. */
  u64 length; /**< Number of bytes in range. */
};

/// Structure used for configuration values.
struct SConfig {
  char *key;   /**< Name of the value. */
  char *value; /**< Value of the value. */
};

/// Which parts of physical memory compiled code was built from, and how
/// many writes have landed on one of them.
///
/// An IMB means "I may have changed code": every compiled block then has to
/// prove its source words are still what it was built from, and at the SRM
/// prompt that is seven million re-hashes per hundred million instructions
/// which have never once found a changed byte -- three hundred million of
/// them across a Windows boot, not one of them changed. The firmware simply
/// issues an IMB from a polling loop. This map lets the flush ask a cheaper
/// question first: has anything been written to memory a block was compiled
/// from since the last flush? If not, there is nothing to flush.
///
/// It is kept at two granularities because the two users need different
/// things. Whether compiled code may store into a page inline is a question
/// about a page, because that is the unit the data page cache maps. Whether
/// a write can have changed code is a question about a much smaller range:
/// the SRM console keeps a counter 1.5 KB away from its own code on the same
/// page and writes it fourteen million times a second, so at page
/// granularity every flush would still find that page written and the
/// answer would always be "maybe". At 256 bytes the counter and the code are
/// plainly apart.
///
/// The map is conservative in the only direction that is safe: bits are set
/// when code is compiled and never cleared, so a page that once held code
/// keeps the slower write path even after the guest reuses it. Writes are
/// counted, not located -- one counter for the whole machine is all a flush
/// needs, and it keeps the write path down to a load, a test and a branch
/// that is almost never taken. Every processor and every device thread
/// shares one map, so a write by one processor invalidates another's blocks
/// and DMA into a code page counts like a store.
class CSystem;
class CGdbStub; // the guest debugger's gdb server (src/debug)

/// Why a processor's watch_flag (LDx_ARM, QUIESCE: the 21464's) cleared,
/// as ALPHABOX_TRACE_QUIESCE counts it: another processor's store or
/// successful STx_C, a device's write, an interrupt for it, the quiesce
/// timeout, or anything else that needs the processor (stopping it, the
/// Marvel start hand-off).
enum WatchWake {
  WATCH_NONE,
  WATCH_STORE,
  WATCH_STC,
  WATCH_DMA,
  WATCH_INTERRUPT,
  WATCH_TIMEOUT,
  WATCH_OTHER,
  WATCH_CAUSES
};

class CCodePageMap {
public:
  static constexpr int kPageShift = 13; // the Alpha's 8 KB page
  static constexpr int kLineShift = 8;  // 256 bytes: the dirty-decision unit
  void init(CSystem *sys, u64 dram_bytes, void *page_bits, void *line_bits);
  /// A block was compiled from [phys, phys+bytes): mark its page and lines.
  void note_code(u64 phys, size_t bytes);
  /// Something wrote guest memory somewhere we cannot place (a firmware
  /// reload, a restored savefile): treat everything as written.
  void note_write_all() { m_gen.fetch_add(1, std::memory_order_release); }
  u64 write_gen() const { return m_gen.load(std::memory_order_acquire); }
  /// Does this page hold any compiled code? (The data page cache's unit:
  /// such a page is never offered to compiled code for an inline store.)
  bool holds_code(u64 phys) const {
    const u64 pg = phys >> kPageShift;
    return m_page_bits && pg < m_pages &&
           (__atomic_load_n(&m_page_bits[pg >> 3], __ATOMIC_RELAXED) &
            (1u << (pg & 7)));
  }
  /// The page bits themselves, for compiled code that tests holds_code()
  /// inline (AArch64's physical HW_ST): bit (pa >> 13) & 7 of byte pa >> 16.
  const u8 *page_bits() const { return m_page_bits; }
  /// Was code compiled from this 256-byte line?
  bool holds_code_line(u64 phys) const {
    const u64 ln = phys >> kLineShift;
    return m_line_bits && ln < m_lines &&
           (__atomic_load_n(&m_line_bits[ln >> 3], __ATOMIC_RELAXED) &
            (1u << (ln & 7)));
  }
  /// A guest store or a DMA transfer landed at phys.
  ///
  /// The store is made before this runs, and a compiler marks lines, fences
  /// and re-checks its source (CJitEngine::compile_block): without a fence
  /// here too, the store could still be in this processor's store buffer
  /// when the re-check looks, and the line bit read here could be the old
  /// one, so that neither saw the other (JIT-05, window 1). A fence between
  /// the store and the line bit makes the two a Dekker pair. It is paid
  /// only for a page whose bit is already set: a page that becomes code
  /// while this store is in flight has its marker ask every processor to
  /// drop its cached translations, after the bit, and the writer's MB
  /// (CAlphaCPU::memory_barrier), which the ARM's sequence for a code change
  /// requires before its flag, honours that request and counts a write; the
  /// marker's fence and re-check pair with that MB instead, and note_code
  /// is serialised so a later marker's re-check comes after the requests.
  void note_write(u64 phys) {
    if (!holds_code(phys))
      return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (holds_code_line(phys)) {
      m_gen.fetch_add(1, std::memory_order_release);
      if (m_trace)
        trace_write(phys);
    }
  }
  void note_write_range(u64 phys, size_t bytes);
  u64 code_pages() const { return m_marked.load(std::memory_order_relaxed); }
  /// ALPHABOX_TRACE_CODEWRITE=1: which lines are being written and how
  /// often. A guest that keeps busy data next to its code is what this
  /// optimisation lives or dies by, and this is how to see it.
  void trace_write(u64 phys);

private:
  std::atomic<u64> m_gen{0};    // writes that landed on a compiled line
  std::atomic<u64> m_marked{0}; // code pages marked so far
  // One bit per 8 KB page and per 256 bytes. Every processor's compiler
  // thread sets bits in these, and one byte covers 64 KB of guest memory
  // (8 KB for the lines), so two processors compiling anywhere near each
  // other write the same byte. A plain |= loses one of the two, and a lost
  // bit is permanent: writes to that line would never be reported again and
  // a flush that should have happened would be skipped. The bits are
  // therefore set and read atomically -- relaxed is enough, because what
  // orders a write against a flush is m_gen's release/acquire, and a bit
  // that is set late only costs an extra real flush.
  u8 *m_page_bits = nullptr;
  u8 *m_line_bits = nullptr;
  u64 m_pages = 0, m_lines = 0;
  CSystem *m_sys = nullptr;
  bool m_trace = false;
  // One note_code at a time (JIT-05). The processor that marks a page asks
  // every processor to drop its inline-writable translations of it, after
  // setting the bit; another processor compiling elsewhere in that page
  // finds the bit set and asks nobody. Unserialised, the second one's
  // re-check and publication could come between the first one's bit and
  // its requests (a host thread preempted there), and a processor storing
  // through a translation cached before the page became code would then
  // find no request at its MB: its stores neither seen by that re-check nor
  // counted. Serialised, every request of an earlier marking is made
  // before a later one's fence and re-check. Taken once per compile.
  std::mutex m_mark_mx;
};

class CSystem {
  static void *alloc_guest_memory(size_t bytes);
  static void free_guest_memory(void *p, size_t bytes);

public:
#ifdef ALPHABOX_HVF
  // The device threads outside and the dispatch loop inside both read and
  // write this object, so under ALPHABOX_HV=1 it is placed in memory the
  // two share. Elsewhere it is an ordinary allocation.
  static void *operator new(size_t n);
  static void operator delete(void *p) noexcept;
#endif

public:
  void DumpMemory(unsigned int filenum);
  char *PtrToMem(u64 address);
  unsigned int get_memory_bits();
  /// The sizes of the board's four memory arrays in megabytes as
  /// `memory.arrays` gives them, or nullptr when the configuration has no
  /// such key and the chipset derives the arrays from memory.bits.
  const uint32_t *memory_arrays() const {
    return m_has_memory_arrays ? m_memory_arrays : nullptr;
  }
  /// False, with a message, when `fn` is not a state file this build
  /// reads; the machine is then untouched.
  bool RestoreState(const char *fn);
  /// The format version (the low half of the file's version word) of the
  /// state file being restored, for the parts later versions added.
  u32 state_file_version() const { return m_state_version; }
  /// False, with a message, when the file could not be written; the
  /// file of that name from before, if any, is then unchanged.
  bool SaveState(const char *fn);

  /// The machine's chipset (Chipset.hpp), chosen by the board row: what is
  /// neither memory nor a registered device range goes to it.
  CChipset *chipset() const { return m_chipset; }

  /// Translate a DMA address from PCI hose `pcibus` (Chipset::pci_phys).
  u64 PCI_Phys(int pcibus, u32 address) {
    return m_chipset->pci_phys(pcibus, address);
  }
  /// `source` asserts or lets go of device interrupt input `number`, as
  /// the board's interrupt map numbers it; `line` tells apart the requests
  /// of one source (a PCI device's functions). The input is a wire the
  /// board ORs from everything on it, and the chipset is told that OR
  /// (InterruptLines.hpp, Chipset::interrupt).
  /// The source is a component: a state file names it by its place among
  /// them.
  void interrupt(int number, bool assert, CSystemComponent *source, int line) {
    m_irq_lines.drive(number, source, line, assert, [this](int n, bool level) {
      m_chipset->interrupt(n, level);
    });
  }
  /// One period of processor `cpu`'s interval timer has elapsed, on its
  /// own thread (Chipset::interval_tick).
  void interval_tick(int cpu) { m_chipset->interval_tick(cpu); }
  /// An instant of processor 0's interval-timer schedule, in nanoseconds of
  /// the steady clock, or 0 before it has one: the phase every processor's
  /// schedule keeps (TickSchedule.hpp). Processor 0 sets it at every tick.
  s64 tick_phase() const {
    return m_tick_phase.load(std::memory_order_relaxed);
  }
  void set_tick_phase(std::chrono::steady_clock::time_point next) {
    m_tick_phase.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                           next.time_since_epoch())
                           .count(),
                       std::memory_order_relaxed);
  }
  /// The PCI reset of one hose (a Pchip's SPRST): RST# on that hose's bus
  /// resets every device on it, those behind its bridges included, and
  /// nothing on the other hoses.
  void reset_pci_devices(int hose);
  int LoadROM();
  /// The machine's code-page map: every processor's JIT marks the pages it
  /// compiled from here, and every write path reports to it.
  CCodePageMap *code_pages() { return &m_code_pages; }
  void init_code_page_map();
  /// A page has just become a code page. Every processor may hold a cached
  /// translation that still lets compiled code store into it inline, so ask
  /// them all to drop what they cached; each bumps the map's write count as
  /// it does, which makes the next flush a real one and covers any store it
  /// may already have made through such a translation.
  void request_code_page_flush();
  u64 ReadMem(u64 address, int dsize, CSystemComponent *source);
  void WriteMem(u64 address, int dsize, u64 data, CSystemComponent *source);
  void Run();
  /// The gdb stub, when `gdb` (or ALPHABOX_GDB) names a port: started just
  /// before the processors' threads, so that `gdb.wait` holds them at their
  /// first instruction (docs/debugging.md).
  void start_debugger();

  void init();
  void start_threads();
  void stop_threads();

  // Firmware-triggered system reset support (LFU writes to the TIG SRCR
  // registers after a flash update). The CPU thread polls
  // IsSystemResetRequested() and parks until the main thread processes it.
  void RequestSystemReset();
  bool IsSystemResetRequested() const;
  bool ProcessPendingReset();
  void ResetChipsetState();

  // exit_on_pal_halt: a kernel-mode CALL_PAL HALT asks the main loop (Run) to
  // exit gracefully; the CPU carries on into the HALT until then.
  bool exit_on_pal_halt() const { return m_exit_on_pal_halt; }
  void RequestPalHaltExit() {
    m_pal_halt_exit.store(true, std::memory_order_relaxed);
  }

  // True while we are performing an in-process reset (stop/reset/start).
  // Devices (S3/SDL) use this to PAUSE instead of destroying the window.
  void SetResetInProgress(bool v) {
    m_reset_in_progress.store(v, std::memory_order_release);
  }
  bool IsResetInProgress() const {
    return m_reset_in_progress.load(std::memory_order_acquire);
  }

  /// The machine this is: which board, its slots, interrupts and firmware
  /// (Platform.hpp). Chosen by the "platform" configuration value.
  const platform_config &platform() const { return *m_platform; }

  int RegisterMemory(CSystemComponent *component, int index, u64 base,
                     u64 length);

  /// Whether a registered device range holds physical address `a`: what
  /// answers there is a device, not the chipset (an IO7 asks which of its
  /// slots hold a card).
  bool device_at(u64 a) const {
    for (int i = 0; i < iNumMemories; i++)
      if (a >= aMemoryBounds[i].base && a < aMemoryBounds[i].end)
        return true;
    return false;
  }

  /// A device's bulk data register, at its absolute physical address. The
  /// processor consults this before leaving the VM for a device access.
  struct BulkPort {
    u64 addr = 0;
    SBulkPort d;
  };
  static constexpr int kMaxBulkPorts = 8;
  const BulkPort *bulk_for(u64 addr) const {
    for (int i = 0; i < m_nbulk; i++)
      if (m_bulk[i].addr == addr)
        return &m_bulk[i];
    return nullptr;
  }
  void RegisterComponent(CSystemComponent *component);
  /// The components registered so far, for board hardware that talks to a
  /// configured device (the ES47's CMM finds its serial port).
  int component_count() const { return iNumComponents; }
  CSystemComponent *component(int i) const { return acComponents[i]; }
  void UnregisterComponent(CSystemComponent *component);
  int RegisterCPU(class CAlphaCPU *cpu);

  /// Device memory that is plain bytes on the host -- a linear framebuffer
  /// -- offered for direct access: a CPU's data page cache then maps its
  /// pages like DRAM and compiled code reads and writes them inline, with
  /// no device call. One range (the S3's linear window). The owner offers it
  /// when the window is live and withdraws it (size 0) before the bytes stop
  /// being the truth; every CPU's page cache is flushed on either change,
  /// on the CPU's own thread. The end is published last, so a CPU that
  /// reads a torn triple sees no range rather than a wrong one.
  void set_direct_memory(u64 base, u64 size, u8 *host);
  inline u8 *direct_host_page(u64 phys_page) const {
    const u64 end = m_direct_end.load(std::memory_order_acquire);
    if (phys_page < end && phys_page >= m_direct_base)
      return m_direct_host + (phys_page - m_direct_base);
    return nullptr;
  }

  const platform_config *m_platform = nullptr; ///< the machine (Platform.hpp)

  /**
   * Report an access no device claimed: what, where, how wide, and the
   * instruction that made it. Off unless ALPHABOX_TRACE_UNKNOWN is set in
   * the environment; bringing up an unfamiliar firmware is mostly reading
   * this trace (docs/platforms.md).
   */
  void trace_unknown(const char *space, u64 address, int dsize, bool write,
                     u64 data, CSystemComponent *source);
  static bool trace_unknown_on();

  /**
   * Report the registers a console uses to start other processors and hand
   * work to them, when ALPHABOX_TRACE_MP is set: how a machine brings its
   * processors up is board-specific (docs/platforms.md).
   */
  void start_secondaries();
  void release_secondaries();
  /// The chipset saw processor `cpu` clear the console's arbitration, the
  /// way it elects its primary (Tsunami: Cchip MISC<ACL>).
  void arbitration_cleared(int cpu);
  /// Set by start_secondaries() until processor 0 is far enough into its
  /// PALcode reset to have won the console's election (release_secondaries).
  std::atomic<bool> m_secondaries_pending{false};
  void trace_mp(const char *what, u32 reg, u64 value);
  static bool trace_mp_on();

  CSystem(CConfigurator *cfg);
  void ResetMem(unsigned int membits);

  CAlphaCPU *get_cpu(int cpunum) { return acCPUs[cpunum]; };
  int get_cpu_num() { return iNumCPUs; };
  /// Thread processing units per processor chip: 1, or up to 4 for the
  /// 21464 on the Marvel boards, each a processor (CConfigurator::
  /// processor_tpus; docs/platforms/ev8.md, S4). Known from construction,
  /// before the processors exist.
  int tpus_per_chip() const { return m_tpus; }
  /// How many processor chips the configuration describes (its processor
  /// sections), known with tpus_per_chip().
  int processor_chips() const { return m_chips; }

  virtual ~CSystem();
  unsigned int iNumMemoryBits;
  uint32_t m_memory_arrays[4] = {0, 0, 0, 0};
  bool m_has_memory_arrays = false;
  int parse_memory_arrays(const char *text);

  void panic(char *message, int flags);

#define PANIC_NOSHUTDOWN 0
#define PANIC_SHUTDOWN 1
#define PANIC_ASKSHUTDOWN 2
  class CLLSCDRAMGuard {
  public:
    CLLSCDRAMGuard(CSystem *system, bool active);
    ~CLLSCDRAMGuard();
    CLLSCDRAMGuard(const CLLSCDRAMGuard &) = delete;
    CLLSCDRAMGuard &operator=(const CLLSCDRAMGuard &) = delete;

  private:
    CSystem *system;
  };

  class CPCIDMAWriteGuard {
  public:
    CPCIDMAWriteGuard(CSystem *system, bool active);
    ~CPCIDMAWriteGuard();
    CPCIDMAWriteGuard(const CPCIDMAWriteGuard &) = delete;
    CPCIDMAWriteGuard &operator=(const CPCIDMAWriteGuard &) = delete;
    void invalidate(u64 address, size_t bytes);

  private:
    CSystem *system;
    bool touched_code = false; // the transfer landed on compiled code
  };

  // LDx_L: record locked range + loaded value
  void cpu_lock(int cpuid, u64 address, u64 value);
  // `intervened`: the CPU ran a memory operation between its LDx_L and this
  // STx_C (CAlphaCPU::llsc_intervened), which fails a STx_C to memory.
  bool cpu_take_lock(int cpuid, u64 address, bool intervened, u64 *expected,
                     bool *same_address);
  // STx_C: consume this CPU's lock and do the conditional store (1 = success).
  u64 cpu_stx_c(int cpuid, u64 phys, int size_bits, u64 value, char *dram,
                u64 dram_sz, CSystemComponent *source, bool intervened);
  // exception/interrupt: drop the lock (and the watch, below)
  void cpu_clear_lock(int cpuid);

  /// LDx_ARM and QUIESCE, the 21464's (CPU_EXT_EV8; docs/platforms/ev8.md,
  /// S3 and decision D16): a watch_flag per processor beside its load lock,
  /// and the physical address its LDx_ARM loaded. The watched range is the
  /// lock range, a 64-byte line (cpu_lock_matches), as the IDS requires
  /// [21464 IDS Rev 1.1k, PDF p. 670]. Another processor's store, successful
  /// STx_C or DMA write anywhere in it clears the flag and wakes a processor
  /// sleeping in QUIESCE (CAlphaCPU::quiesce_wake). The flags are not in the
  /// state file: a restore leaves every one clear, which is a wake-up the IDS
  /// allows (software tests its lock again after QUIESCE).
  ///
  /// Arm: called by processor `cpuid` on its own thread, inside the LL/SC
  /// reader guard (CLLSCDRAMGuard) and before it reads the line, so that a
  /// DMA write is wholly before the arm and the read, or clears the flag.
  /// `compare` false: the flag is set, and no store clears it (the native
  /// EV8's QUIESCE_TIMEOUT<WATCH_EN> clear).
  void cpu_arm_watch(int cpuid, u64 address, bool compare = true);
  bool cpu_watch_armed(int cpuid) const {
    return m_cpu_watch_flags.load(std::memory_order_seq_cst) & (1u << cpuid);
  }
  /// The processor's own reasons: QUIESCE ending, CALL_PAL, an exception.
  void cpu_clear_watch(int cpuid) {
    if (m_cpu_watch_flags.load(std::memory_order_relaxed) & (1u << cpuid))
      m_cpu_watch_flags.fetch_and(~(1u << cpuid), std::memory_order_seq_cst);
  }
  /// A store by processor `by` landed in memory at `phys` (`stc`: a
  /// successful STx_C). A processor's own store leaves its own flag alone:
  /// the IDS names another processor's [p. 670] [inference]. The fence
  /// pairs with cpu_arm_watch's: either the store is seen by the arming
  /// processor's read of the line, or the arm is seen here.
  void cpu_note_store_watch(int by, u64 phys, bool stc, size_t bytes = 1) {
    if (!m_watch_machine)
      return;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    const u32 others =
        m_cpu_watch_flags.load(std::memory_order_relaxed) & ~(1u << by);
    if (others)
      cpu_watch_hit(phys, bytes, others, stc ? WATCH_STC : WATCH_STORE);
  }
  /// The machine has a processor with LDx_ARM and QUIESCE (RegisterCPU):
  /// only then do stores look at the flags.
  bool watch_machine() const { return m_watch_machine; }
  const bool *watch_machine_ptr() const { return &m_watch_machine; }
  const std::atomic<u32> *watch_flags() const { return &m_cpu_watch_flags; }
  /// Is `phys` on a page some processor has watched? Compiled code never
  /// stores into such a page inline (CAlphaCPU::dpc_host_base_w), so every
  /// store to it passes cpu_note_store_watch. Pages stay marked, as code
  /// pages do (CCodePageMap).
  bool watch_page(u64 phys) const {
    const u64 pg = phys >> CCodePageMap::kPageShift;
    return m_watch_page_bits && pg < m_watch_pages &&
           (__atomic_load_n(&m_watch_page_bits[pg >> 3], __ATOMIC_ACQUIRE) &
            (1u << (pg & 7)));
  }
  /// Bumped when a page becomes watched; each processor records the value
  /// it had read when it last dropped its cached translations
  /// (CAlphaCPU::honour_dpc_flush_request).
  u64 watch_mark_gen() const {
    return m_watch_mark_gen.load(std::memory_order_acquire);
  }
  /// May processor `self` sleep? Not while another running processor may
  /// still hold an inline-writable translation of a page marked since it
  /// last flushed: its stores there would not be seen. Asks such a processor
  /// to flush again.
  bool cpu_watch_settled(int self);

private:
  /// Clear the flags in `mask` whose line [phys, phys + bytes) touches,
  /// and wake those processors (`why`: a WatchWake).
  void cpu_watch_hit(u64 phys, size_t bytes, u32 mask, int why);
  void cpu_watch_mark_page(u64 phys);
  std::atomic<u32> m_cpu_watch_flags{0};
  u64 m_cpu_watch_address[32] = {};
  bool m_watch_machine = false;
  u8 *m_watch_page_bits = nullptr; // init_code_page_map
  u64 m_watch_pages = 0;
  std::atomic<u64> m_watch_mark_gen{0};

private:
  // Console loading (LoadROM), one form per function.
  bool run_decompressor(u64 base, const std::function<bool(int)> &progress);
  void start_console();
  bool load_console_from_es40_flash();
  bool load_console_from_cpq_flash();
  bool load_console_from_cpq_partition(u32 srm_off, u32 srm_len);
  bool load_console_from_flash_image();
  bool load_decompressed_console();
  void load_console_from_file();
  void save_decompressed_console();
  u64 console_image_base() const;
  /// How much low memory the decompressed-image cache holds (Platform.hpp
  /// console_bytes).
  size_t m_console_bytes = 0x200000;

  /// LDx_L/STx_C watch a 64-byte line of physical memory as the chipset
  /// decodes it.
  bool cpu_lock_matches(u64 locked_address, u64 address) const {
    return !((locked_address ^ address) & m_phys_mask & ~U64(63));
  }

  CChipset *m_chipset = nullptr; ///< the board's chipset (Chipset.hpp)
  /// What drives each of the chipset's device interrupt inputs (interrupt).
  CInterruptLines m_irq_lines;
  u32 m_state_version = 0;
  void save_irq_lines(FILE *f);
  bool restore_irq_lines(FILE *f);
  /// The chipset's physical address mask (CChipset::phys_mask), kept here
  /// so the memory path masks with a member rather than a virtual call.
  u64 m_phys_mask = 0;

  CCodePageMap m_code_pages;
  void *m_code_page_bits = nullptr, *m_code_line_bits = nullptr;
  size_t m_code_page_bytes = 0, m_code_line_bytes = 0;

  std::atomic<bool> m_reset_requested{false};
  std::atomic<bool> m_reset_in_progress{false};

  bool m_exit_on_pal_halt = false;          // sys0 exit_on_pal_halt
  std::unique_ptr<CGdbStub> m_gdb;          // sys0 gdb, or ALPHABOX_GDB
  std::atomic<bool> m_pal_halt_exit{false}; // set by a CPU on CALL_PAL HALT

  std::atomic<s64> m_tick_phase{0}; // tick_phase()

  int iNumCPUs;
  int m_tpus = 1;  ///< tpus_per_chip()
  int m_chips = 0; ///< processor_chips()
  // ABA guard: a per-cache-line STx_C sequence number. The value compare in
  // cpu_stx_c cannot see another CPU writing a different value and putting the
  // old one back between our LDx_L and STx_C; a changed sequence can.
  static const u32 kLLBuckets = 65536; // 64-byte line hash, power of two
  // Zeroed here: a C++17 atomic's default constructor leaves it unset, and
  // a lock that starts non-zero would never be taken.
  std::atomic<u32> m_ll_seq[kLLBuckets] = {};
  std::atomic<u8> m_ll_lock[kLLBuckets] = {}; // seq check + CAS + bump
public:
  /// The most processors a machine has (a GS1280's 16 chips here, or eight
  /// EV8 chips of four TPUs; the arrays below are indexed by the
  /// processor's number, and the lock and watch flags are a bit each in a
  /// 32-bit word).
  static constexpr int kMaxCPUs = 32;

private:
  u32 m_ll_seq_snap[kMaxCPUs]; // per-CPU sequence at LDx_L time

  u64 cpu_lock_value[kMaxCPUs]; // per-CPU LDx_L value, for same-address STx_C
  /// Per-CPU lock: a bit per processor holding a load lock, and the address
  /// it locked. The state file keeps the first four processors' (state
  /// below), as it always has.
  std::atomic<u32> m_cpu_lock_flags{0};
  u64 m_cpu_lock_address[kMaxCPUs];

  // writer bit + active LL/SC operation count
  std::atomic<u32> cpu_llsc_dma_gate{0};

  void cpu_llsc_enter();
  void cpu_llsc_leave();
  void pci_dma_write_enter();
  void pci_dma_write_leave();

public:
  // Model the EV68 invalidating probe for reservation lines touched by DMA.
  void cpu_clear_external_locks(u64 address, size_t bytes);

private:
  /// The state structure contains all elements that need to be saved to the
  /// statefile. The chipset's state follows it in the file
  /// (CChipset::save_state); together they are byte for byte the state
  /// structure CSystem held when it was the Tsunami. The lock state of the
  /// first four processors is copied in and out of it (SaveState,
  /// RestoreState); a lock of a fifth or later is not kept, which costs
  /// that processor a failed STx_C after a restore.
  struct SSys_state {
    std::atomic<int> cpu_lock_flags;
    u64 cpu_lock_address[4];
  } state;
  static_assert(sizeof(SSys_state) == 40, "the state file format changed");
  void *memory;

  //    void * memmap;
  int iNumComponents;
  CSystemComponent *acComponents[MAX_COMPONENTS];
  int iNumMemories;
  BulkPort m_bulk[kMaxBulkPorts];
  void note_bulk_port(CSystemComponent *component, int index, u64 base);
  int m_nbulk = 0;
  struct SMemoryUser *asMemories[MAX_COMPONENTS];

  /// The same ranges again, laid out for the lookup every non-memory access
  /// begins with: the bounds inline rather than behind a hundred separate
  /// allocations, so the scan reads a few cache lines instead of chasing a
  /// pointer per range. Kept in step with asMemories by RegisterMemory.
  struct SMemoryBounds {
    u64 base;
    u64 end; // first byte past the range
  } aMemoryBounds[MAX_COMPONENTS];
  /// The range that answered last. Accesses arrive in runs -- a guest
  /// drawing a window sends thousands in a row to the same card -- so trying
  /// it first turns the scan into one comparison. A stale or torn value only
  /// costs a miss: the bounds are checked before it is used.
  int iLastMemory = -1;
  /// Per range, whether ALPHABOX_RECORD selects its component: -1 not asked
  /// yet (asked at the first access, when the component is complete), 0 no,
  /// 1 yes.
  std::atomic<signed char> aMemoryRecord[MAX_COMPONENTS];
  void record_access(int i, u64 offset, int dsize, bool write, u64 value);

  class CAlphaCPU *acCPUs[kMaxCPUs];

public:
  u64 m_direct_base = 0;
  std::atomic<u64> m_direct_end{0};
  u8 *m_direct_host = nullptr;

private:
  CConfigurator *myCfg;
};

extern CSystem *theSystem;

#endif // !defined(INCLUDED_SYSTEM_H)
