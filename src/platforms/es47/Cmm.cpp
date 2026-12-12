/* Alphabox Alpha Emulator
 * Copyright (C) 2026 Artur Goulão
 * Website: https://github.com/artur/alphabox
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
 */

/**
 * \file
 * The ES47's CMM (Cmm.hpp). Addresses and routine names in the comments are
 * the console's (SRM V7.3-1 running image; docs/platforms/marvel.md, M4).
 **/
#include "StdAfx.hpp"

#include "AlphaCPU.hpp"
#include "Cmm.hpp"
#include "Ev7.hpp"
#include "Marvel.hpp"
#include "ReplaceFile.hpp"
#include "Serial.hpp"
#include "System.hpp"
#include "Topology.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <ctime>

namespace {

// --- The far-side registers (GIO register numbers) ---------------------------
constexpr u32 R_STATUS = 0x0;  ///< status and control
constexpr u32 R_DATA = 0x1;    ///< byte window: 16-bit data
constexpr u32 R_ADDRESS = 0x2; ///< byte window: CMM address
constexpr u32 R_TX = 0x4;      ///< console terminal: a character out
constexpr u32 R_RX = 0x5;      ///< console terminal: a character in
constexpr u32 R_STATE = 0x8;   ///< the PALcode's state and interrupt enables
constexpr u32 R_REASON = 0x9;  ///< read: the terminal interrupts pending
constexpr u32 R_COMM = 0xb;    ///< <0>: the console asks the CMM to start

// R_STATUS bits.
constexpr u64 ST_GO = 0x001;      ///< write: start a window access; read: busy
constexpr u64 ST_LOW = 0x002;     ///< write: store the low byte (even address)
constexpr u64 ST_HIGH = 0x004;    ///< write: store the high byte (odd address)
constexpr u64 ST_ATTN = 0x008;    ///< write: attention, a mailbox changed
constexpr u64 ST_INTR = 0x010;    ///< read: a terminal interrupt is pending
constexpr u64 ST_FLAG = 0x020;    ///< the console's own flag, kept as written
constexpr u64 ST_CPU1 = 0x040;    ///< read: this processor is the module's 2nd
constexpr u64 ST_TXFULL = 0x080;  ///< read: the terminal cannot take a char
constexpr u64 ST_RXREADY = 0x100; ///< read: a character waits in R_RX

// R_STATE: the PALcode keeps its state in <5:2> and the console terminal's
// interrupt enables in <1:0> and <7:6> (cserve 0x46 merges a mask of 0xc3
// into the word, 0x3d3fc): RX ready and TX empty, <0>/<1> for the module's
// first processor and <6>/<7> for its second (txon, 0x31aca0, sets 0x2 or
// 0x80 by cpu_id). R_REASON reports the same bits for the interrupts that
// happened, which the PALcode's handler (0x39bd0, for RBOX_INT<9>) turns
// into SCB vectors 0x6c0, 0x6d0, 0x700 and 0x710.
constexpr u64 rx_bit(u32 n) { return n ? 0x40 : 0x01; }
constexpr u64 tx_bit(u32 n) { return n ? 0x80 : 0x02; }

// --- The CMM's memory, per processor (n = place on the module) -------------
// Offsets from area(n) = 0x40000 + n * 0x6000, as the console computes them.
constexpr u32 area(u32 n) { return 0x40000 + n * 0x6000; }
/// PALcode, block + 0x1298: 0 for the partition's primary, which builds its
/// PAL area and HWRPB pointers from scratch (0x3ea0c); anything else for a
/// secondary, whose PALcode then keeps the pointers the console copied into
/// its PAL area before starting it (start_secondary: PAL area 0x128 and
/// 0x190-0x1a7). Without that a secondary maps the console's addresses onto
/// its own memory and halts on the zeros there.
constexpr u32 A_STATE = 0x12a0;
constexpr u32 A_SPEED =
    0x12a6; ///< PALcode: u16 MHz (block + 0x129e), cserve 0x4a
/// u8 the I/O port's clock ratio, the CMM's code (ev7csr::io_clock_code),
/// which the XSROM puts in RBOX_IO_CFG<8:5> and the console's power_on_ior
/// (0x2e1b30) reads; the CMM writes it with the speed (CMM3 V2.7-5).
constexpr u32 A_IO_RATIO = 0x12a9;
/**
 * The route table the XSROM leaves for the console (start_secondaries,
 * 0x2dd0f0, for the primary; the PALcode's own copy loop at 0x3f108 for a
 * secondary): u16 the number of routes to processors, u16 the number of
 * further routes, then that many longwords. The console stores each one
 * shifted left by four in its route table, entry n for PID n (and 0x80 on
 * for the others), which the PALcode's cserve 0x4f returns to OpenVMS
 * (Topology.cpp has the fields).
 */
constexpr u32 A_ROUTES = 0xe10;
constexpr u32 A_IO_ROUTES = 0xe12;
constexpr u32 A_ROUTE = 0xe14;
constexpr u32 kRoutes = 0x80;
constexpr u32 A_TOY = 0x1aac;    ///< rtc_read: MC146818 registers 0-11
constexpr u32 A_REQ = 0x1ac8;    ///< smlan_write: 3 request slots
constexpr u32 A_RSP = 0x3310;    ///< smlan_read: 3 response slots
constexpr u32 A_TOY_NV = 0x4b98; ///< rtc_read: TOY NVRAM, index 12 and up
constexpr u32 kSlots = 3;
constexpr u32 kSlotSize = 0x818;
constexpr u32 kMsgMax = kSlotSize - 4;
/// The system type, a longword whose low byte the PALcode reads first and
/// smlan_init keeps (0x3ac160): 1 is a GS1280, 0x11 an ES47 or ES80 -- told
/// apart by <19:16>, 0 for an ES47 and 1 for an ES80 -- and anything else
/// the console's development system, "TS212c" (build_dsrdb, 0x2dd8f0). The
/// board row's layout holds it (Topology.hpp).
constexpr u32 A_SYSTYPE = 0x40004;

// Request slot: +0 u8 state (3 = free, 0 = posted by the console), +2 u16
// length, +4 the message. Response slot: +0 u8 state (<0> full, set by the
// CMM; <1> taken, set by the console, <2> console: tell me when read),
// +4 the message.
constexpr u8 REQ_FREE = 3;
constexpr u8 RSP_FULL = 1;
constexpr u8 RSP_TAKEN = 2;

// An SMLAN message: the header the console builds (get_own_partition_number
// and its siblings) and the CMM's own dump routine names (dumppkt.c:
// destination, originator, identifier, command, status).
constexpr u32 M_ORIG = 0x0; ///< 0 from the console
constexpr u32 M_DEST = 0x4; ///< the micro asked: pid2ip, e.g. 10.0.1.0

constexpr u32 M_ID = 0x8;
constexpr u32 M_CMD = 0xc;
constexpr u32 M_STATUS = 0xe;
constexpr u32 M_DATA = 0x10;

/// The console's NVRAM image (fetch_sm_nvram, save_sm_nvram).
constexpr u32 kNvramSize = 0x800;
/// The TOY NVRAM bytes kept for each place (index 12 up to 0x10b; the
/// console writes the operating system type there, `set os_type`).
constexpr u32 kToyNvSize = 0x100;
constexpr u32 kMbmConfigSize = 0xd8;

/**
 * The VRMs a module holds, bit n for VRM n, as get_vrm_status (SMLAN 0x090f)
 * reports them and EEPROM 0x16 + n describes them. n is the console's own
 * place for the VRM: build_vrm_hw (0x2f8990) takes bit n of the reply for
 * VRM n and build_vrm_fru (0x2fa850) names it from its table at 0x403500
 * and reads its EEPROM 0x16 + n, so VRM0-5.CPU are n 0-5, VRM0-4.RIMM n
 * 6-10 and VRM0.TERM n 11 (an emulated `show fru`, whose serial numbers
 * carry the index, shows the pairing). A real ES47 7/1300's dual processor
 * module lists nine: VRM0-4.CPU, VRM2-4.RIMM and VRM0.TERM
 * (test/platforms/es47/show-fru.txt), bits 0-4, 8-10 and 11. Every module
 * of every Marvel board reports those nine [decision: the one module whose
 * VRMs are known; a module of another configuration may hold others].
 */
constexpr u16 kVrmPresent = 0x0f1f;
/// The VRMs that are good: the present ones, and bit 12, without which the
/// console takes VRM 11 (TERM) as bad (build_vrm_hw) [inference: a module
/// with every VRM good; what bit 12 stands for is not known].
constexpr u16 kVrmGood = kVrmPresent | 0x1000;

/// The FRUs' part numbers (eerom): made up, in a real ES47's format. A
/// FRU kind added later takes the next 54-990nn-01.A1.
constexpr const char *kPartDocp = "54-99001-01.A1";  ///< drawer control panel
constexpr const char *kPartDuo = "54-99002-01.A1";   ///< dual processor module
constexpr const char *kPartCmm = "54-99003-01.A1";   ///< the module's CMM
constexpr const char *kPartMbm = "54-99004-01.A1";   ///< the drawer's MBM
constexpr const char *kPartIoExp = "54-99005-01.A1"; ///< 2P I/O expander
/// The VRMs by kind: VRM n is a CPU VRM for n 0-5, a RIMM VRM for 6-10 and
/// the TERM VRM for 11 (kVrmPresent).
constexpr const char *kPartVrm[3] = {"20-99006-04.A1", "20-99006-05.A1",
                                     "20-99006-06.A1"};
/// A power supply's: 10 bytes, '.', 2 bytes, as 140641-001.01.
constexpr const char *kPartPs = "999007-001";
constexpr const char *kPartPsRev = "01";

u16 get16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
u32 get32(const u8 *p) { return get16(p) | (u32)get16(p + 2) << 16; }
void put16(u8 *p, u16 v) {
  p[0] = (u8)v;
  p[1] = (u8)(v >> 8);
}
void put32(u8 *p, u32 v) {
  put16(p, (u16)v);
  put16(p + 2, (u16)(v >> 16));
}

} // namespace

/**
 * A CMM for every module the board row's layout can hold, set up as it is
 * when the console starts: free mailboxes, the TOY, the system type, and
 * each processor's start state -- 0 for the partition's primary (the
 * first processor), non-zero for every other [inference: what the CMM
 * writes there is not known beyond zero and non-zero].
 */
CEs47Cmm::CEs47Cmm(CSystem *sys, const char *nvram, s64 toy_offset,
                   const char *serial)
    : m_sys(sys), m_nvram_file(nvram), m_nvram(kNvramSize, 0),
      m_serial(serial ? serial : "") {
  m_toy_offset = toy_offset;
  nvram_load();
  if (const char *fn = getenv("ALPHABOX_GIO_LOG"))
    m_log = fopen(fn, "w");
  m_trace = getenv("ALPHABOX_TRACE_CMM") != nullptr;
  CMarvel *mv = marvel();
  if (!mv)
    FAILURE(Configuration, "the CMM needs the Marvel chipset");
  const CMarvelTopology &t = mv->topology();
  for (int i = 0; i < t.count(); i++) {
    const u32 pid = t.node(i).pid;
    // One port per PID: a 21464 chip's TPUs share theirs (21464 mode).
    if (t.by_pid(pid, t.count()) != &t.node(i))
      continue;
    Module &m = m_modules[CMarvelTopology::module_key(pid)];
    if (m.mem.empty()) {
      m.mem.assign(kMemSize, 0);
      m.read_seen.assign(kMemSize, false);
      const auto saved = m_toy_saved.find(CMarvelTopology::module_key(pid));
      if (saved != m_toy_saved.end())
        for (u32 p = 0; p < 2; p++)
          memcpy(&m.mem[area(p) + A_TOY_NV - kMemBase],
                 &saved->second[p * kToyNvSize], kToyNvSize);
      const u32 sys_type = t.cmm_systype();
      for (u32 b = 0; b < 4; b++)
        mem_write(pid, A_SYSTYPE + b, (u8)(sys_type >> (8 * b)));
    }
    m_port[pid] = Port();
    const u32 n = CMarvelTopology::place(pid);
    for (u32 s = 0; s < kSlots; s++) {
      mem_write(pid, area(n) + A_REQ + s * kSlotSize, REQ_FREE);
      mem_write(pid, area(n) + A_RSP + s * kSlotSize, RSP_TAKEN);
    }
    refresh_toy(pid);
    mem_write(pid, area(n) + A_STATE, i == 0 ? 0 : 1);
  }
}

CMarvel *CEs47Cmm::marvel() const {
  return dynamic_cast<CMarvel *>(m_sys->chipset());
}

int CEs47Cmm::present() const { return m_sys->get_cpu_num(); }

u32 CEs47Cmm::primary() const {
  CMarvel *mv = marvel();
  return mv && mv->topology().count() ? mv->topology().node(0).pid : 0;
}

CEs47Cmm::Module &CEs47Cmm::module_of(u32 pid) {
  return m_modules[CMarvelTopology::module_key(pid)];
}

/// What the CMM knows once the processors exist: each one's clock, which on
/// a real module the CMM set itself (ev7_clocks).
void CEs47Cmm::late_init() {
  m_ready = true;
  CMarvel *mv = marvel();
  for (int i = 0; i < m_sys->get_cpu_num(); i++) {
    CAlphaCPU *c = m_sys->get_cpu(i);
    const u32 pid = c->get_pid();
    const u32 n = CMarvelTopology::place(pid);
    const u32 mhz = (u32)(c->get_speed() / 1000000);
    mem_write(pid, area(n) + A_SPEED, (u8)mhz);
    mem_write(pid, area(n) + A_SPEED + 1, (u8)(mhz >> 8));
    mem_write(pid, area(n) + A_IO_RATIO, (u8)ev7csr::io_clock_code(mhz));
    // The routes from this processor to every PID, in the copy's form: the
    // fields Topology.cpp names, less their low four bits.
    mem_write(pid, area(n) + A_ROUTES, (u8)kRoutes);
    mem_write(pid, area(n) + A_ROUTES + 1, 0);
    mem_write(pid, area(n) + A_IO_ROUTES, 0);
    mem_write(pid, area(n) + A_IO_ROUTES + 1, 0);
    for (u32 to = 0; to < kRoutes && mv; to++) {
      const u32 r = mv->topology().route(pid, to, present()) >> 4;
      for (u32 b = 0; b < 4; b++)
        mem_write(pid, area(n) + A_ROUTE + to * 4 + b, (u8)(r >> (8 * b)));
    }
  }
}

CEs47Cmm::~CEs47Cmm() {
  if (m_log)
    fclose(m_log);
}

void CEs47Cmm::note(const char *fmt, ...) {
  char line[400];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  const u64 pc = t_running_cpu ? t_running_cpu->get_pc() : 0;
  printf("%%MVL-I-CMM: %s (pc %" PRIx64 ")\n", line, pc);
  if (m_log) {
    fprintf(m_log, "%s pc=%" PRIx64 "\n", line, pc);
    fflush(m_log);
  }
}

// --- Memory ------------------------------------------------------------------

u8 CEs47Cmm::mem_read(u32 pid, u32 a) {
  if (a < kMemBase || a >= kMemBase + kMemSize) {
    note("read of CMM address %05x outside the modelled memory", a);
    return 0;
  }
  Module &m = module_of(pid);
  const u8 v = m.mem[a - kMemBase];
  if (!m.read_seen[a - kMemBase]) {
    m.read_seen[a - kMemBase] = true;
    if (m_log)
      fprintf(m_log, "first read %05x = %02x (module of PID %u)\n", a, v, pid);
  }
  return v;
}

void CEs47Cmm::mem_write(u32 pid, u32 a, u8 v) {
  if (a < kMemBase || a >= kMemBase + kMemSize) {
    note("write of CMM address %05x = %02x outside the modelled memory", a, v);
    return;
  }
  u8 &cell = module_of(pid).mem[a - kMemBase];
  const bool nv_changed = in_toy_nv(a) && cell != v && m_ready;
  cell = v;
  if (nv_changed)
    nvram_save(); // the battery: the console's `set os_type` outlives the run
}

bool CEs47Cmm::in_toy_nv(u32 a) {
  for (u32 p = 0; p < 2; p++)
    if (a >= area(p) + A_TOY_NV && a < area(p) + A_TOY_NV + kToyNvSize)
      return true;
  return false;
}

u8 *CEs47Cmm::mem_at(u32 pid, u32 a) {
  return &module_of(pid).mem[a - kMemBase];
}

// --- The state file -------------------------------------------------------

/// The ports, each module's memory (the mailboxes, the TOY and its NVRAM,
/// what the console wrote), the TOY's offset from the host and the
/// console's NVRAM image. The files (the NVRAM's) are not written by a
/// restore: the next change the console makes writes them.
void CEs47Cmm::save_state(FILE *f) {
  std::lock_guard<std::mutex> g(m_lock);
  const u8 ready = m_ready;
  fwrite(&m_toy_offset, sizeof(m_toy_offset), 1, f);
  fwrite(&ready, sizeof(ready), 1, f);
  const u32 ports = (u32)m_port.size();
  fwrite(&ports, sizeof(ports), 1, f);
  for (const auto &kv : m_port) {
    const Port &p = kv.second;
    const u8 kick = p.tx_kick;
    fwrite(&kv.first, sizeof(kv.first), 1, f);
    fwrite(&p.status, sizeof(p.status), 1, f);
    fwrite(&p.data, sizeof(p.data), 1, f);
    fwrite(&p.address, sizeof(p.address), 1, f);
    fwrite(p.regs, sizeof(p.regs), 1, f);
    fwrite(&p.reason, sizeof(p.reason), 1, f);
    fwrite(&kick, sizeof(kick), 1, f);
  }
  u32 modules = 0;
  for (const auto &kv : m_modules)
    modules += kv.second.mem.size() == kMemSize;
  fwrite(&modules, sizeof(modules), 1, f);
  for (const auto &kv : m_modules) {
    if (kv.second.mem.size() != kMemSize)
      continue;
    fwrite(&kv.first, sizeof(kv.first), 1, f);
    fwrite(kv.second.mem.data(), 1, kMemSize, f);
  }
  fwrite(m_nvram.data(), 1, kNvramSize, f);
}

bool CEs47Cmm::restore_state(FILE *f) {
  std::lock_guard<std::mutex> g(m_lock);
  u8 ready = 0;
  u32 ports = 0;
  if (fread(&m_toy_offset, sizeof(m_toy_offset), 1, f) != 1 ||
      fread(&ready, sizeof(ready), 1, f) != 1 ||
      fread(&ports, sizeof(ports), 1, f) != 1 || ports > 1024)
    return false;
  m_ready = ready != 0;
  for (u32 n = 0; n < ports; n++) {
    u32 pid = 0;
    Port p;
    u8 kick = 0;
    if (fread(&pid, sizeof(pid), 1, f) != 1 ||
        fread(&p.status, sizeof(p.status), 1, f) != 1 ||
        fread(&p.data, sizeof(p.data), 1, f) != 1 ||
        fread(&p.address, sizeof(p.address), 1, f) != 1 ||
        fread(p.regs, sizeof(p.regs), 1, f) != 1 ||
        fread(&p.reason, sizeof(p.reason), 1, f) != 1 ||
        fread(&kick, sizeof(kick), 1, f) != 1)
      return false;
    p.tx_kick = kick != 0;
    m_port[pid] = p;
  }
  u32 modules = 0;
  if (fread(&modules, sizeof(modules), 1, f) != 1)
    return false;
  for (u32 n = 0; n < modules; n++) {
    u32 key = 0;
    if (fread(&key, sizeof(key), 1, f) != 1)
      return false;
    const auto m = m_modules.find(key);
    // A module this machine does not have: another machine's file.
    if (m == m_modules.end() || m->second.mem.size() != kMemSize ||
        fread(m->second.mem.data(), 1, kMemSize, f) != kMemSize)
      return false;
  }
  return fread(m_nvram.data(), 1, kNvramSize, f) == kNvramSize;
}

// --- The registers -----------------------------------------------------------

bool CEs47Cmm::gio_write(u32 pid, u32 reg, u64 value) {
  std::lock_guard<std::mutex> g(m_lock);
  if (!m_ready)
    late_init();
  const u32 n = CMarvelTopology::place(pid);
  Port &p = m_port[pid];
  switch (reg) {
  case R_STATUS:
    p.status = value & ST_FLAG;
    if (value & ST_GO)
      window_op(pid, p, value);
    // ST_ATTN: the console rings after changing a mailbox when the CMM asked
    // for it (reg 0xa); the model acts on the mailbox write itself.
    break;
  case R_DATA:
    p.data = value & 0xffff;
    break;
  case R_ADDRESS:
    p.address = value;
    break;
  case R_TX: {
    const u8 c = (u8)value;
    if (CSerial *t = terminal())
      t->WriteMem(0, 0, 8, c);
    else {
      putchar(c);
      fflush(stdout);
    }
    // The model's transmitter is never busy: ready again at once.
    if (p.regs[R_STATE] & tx_bit(n))
      p.tx_kick = true;
    break;
  }
  case R_COMM:
    // smlan_init_comm sets <0> and waits for the CMM to clear it.
    if (value & 1)
      note("PID %u: the console starts its SMLAN link", pid);
    p.regs[reg] = value & ~U64(1);
    break;
  default:
    // Register 8: the PALcode's state word (PAL scratch + 0x1b8), sent
    // whenever it changes: the processor's state [inference: the CMM shows
    // it] and the terminal's interrupt enables (R_STATE above); the others
    // are not known to be written. A booted OpenVMS changes it many times a
    // second, so it is only noted under ALPHABOX_TRACE_CMM.
    if (p.regs[reg & 15] != value || reg != R_STATE)
      if (reg != R_STATE || m_trace)
        note("PID %u: GIO register %u = %" PRIx64 " (stored)", pid, reg, value);
    if (reg == R_STATE && (value & tx_bit(n)) && !(p.regs[R_STATE] & tx_bit(n)))
      p.tx_kick = true; // transmit interrupts enabled with the line idle
    p.regs[reg & 15] = value;
    break;
  }
  return true;
}

bool CEs47Cmm::gio_read(u32 pid, u32 reg, u64 *value) {
  std::lock_guard<std::mutex> g(m_lock);
  if (!m_ready)
    late_init();
  const u32 n = CMarvelTopology::place(pid);
  Port &p = m_port[pid];
  switch (reg) {
  case R_STATUS: {
    u64 v = p.status | (n ? ST_CPU1 : 0) | (p.reason ? ST_INTR : 0);
    if (CSerial *t = terminal())
      if (t->ReadMem(0, 5, 8) & 1)
        v |= ST_RXREADY;
    *value = v;
    break;
  }
  case R_DATA:
    *value = p.data;
    break;
  case R_ADDRESS:
    *value = p.address;
    break;
  case R_REASON: {
    // Read to clear [inference: platform_init2 reads it once and discards
    // it before it unmasks the CMM's interrupt] -- one reason at a time:
    // the PALcode's handler (0x39d14) dispatches only the first bit it
    // finds, in the order below, so a second reason read with it would be
    // lost. Losing a transmit-ready that way left OpenVMS waiting for it
    // with its output stopped, whenever a character arrived while it
    // printed. What stays pending is signalled again (tick).
    static const u64 kOrder[] = {0x01, 0x02, 0x40, 0x80,
                                 0x04, 0x08, 0x10, 0x20};
    *value = 0;
    for (u64 bit : kOrder)
      if (p.reason & bit) {
        *value = bit;
        p.reason &= ~bit;
        break;
      }
    break;
  }
  case R_RX:
    *value = 0;
    if (CSerial *t = terminal())
      if (t->ReadMem(0, 5, 8) & 1)
        *value = t->ReadMem(0, 0, 8) & 0xff;
    break;
  default:
    *value = p.regs[reg & 15];
    if (reg != R_COMM && reg != 0xa)
      note("PID %u: GIO register %u read as %" PRIx64, pid, reg, *value);
    break;
  }
  return true;
}

/**
 * The console terminal's interrupts, for an operating system that asks for
 * them (the console's cb_set_term_int; OpenVMS does): a transmitter that is
 * ready while enabled, and a received character while enabled, are posted
 * in R_REASON and signalled through RBOX_INT<9> of the processor they
 * belong to. Checked once per interval-timer period: the CMM's own register
 * accesses arrive with that processor's register block locked, so the
 * interrupt is raised here, outside both locks.
 */
void CEs47Cmm::tick() {
  std::vector<u32> raise;
  {
    std::lock_guard<std::mutex> g(m_lock);
    if (!m_ready)
      return;
    const u32 console = primary();
    for (auto &kv : m_port) {
      const u32 pid = kv.first, n = CMarvelTopology::place(pid);
      Port &p = kv.second;
      const u64 en = p.regs[R_STATE];
      u64 add = 0;
      if (p.tx_kick && (en & tx_bit(n)))
        add |= tx_bit(n);
      p.tx_kick = false;
      // The terminal is the partition's console, on the primary [the
      // other processors' virtual UARTs carry nothing here].
      if (pid == console && (en & rx_bit(n)) && !(p.reason & rx_bit(n)))
        if (CSerial *t = terminal())
          if (t->ReadMem(0, 5, 8) & 1)
            add |= rx_bit(n);
      // Anything not taken yet is signalled again: the PALcode takes one
      // reason per interrupt (R_REASON).
      p.reason |= add;
      if (p.reason)
        raise.push_back(pid);
    }
  }
  CMarvel *mv = marvel();
  for (u32 pid : raise)
    if (CEv7Csr *c = mv ? mv->csr(pid) : nullptr)
      c->gio_interrupt(); // RBOX_INT<9> (EI0), R_INT_STAT<13> in 21464 mode
}

/// A byte-window access (read_dma/write_dma): R_ADDRESS names a CMM byte,
/// R_DATA carries the 16-bit word holding it, the byte at an odd address in
/// <15:8>; a write stores the lanes ST_LOW/ST_HIGH select.
void CEs47Cmm::window_op(u32 pid, Port &p, u64 control) {
  const u32 a = (u32)p.address & ~1u;
  if (!(control & (ST_LOW | ST_HIGH))) {
    for (u32 m = 0; m < 2; m++) {
      const u32 toy = area(m) + A_TOY;
      if (a + 1 >= toy && a < toy + 12)
        refresh_toy((pid & ~1u) | m);
    }
    p.data = mem_read(pid, a) | (u16)mem_read(pid, a + 1) << 8;
    return;
  }
  // Whether each area's TOY had SET (register B<7>) before this write: the
  // time is taken when the console releases it, not at any write of B.
  bool toy_set[2];
  for (u32 m = 0; m < 2; m++) {
    const u8 *t = mem_at((pid & ~1u) | m, area(m) + A_TOY);
    toy_set[m] = t && (t[11] & 0x80);
  }
  if (control & ST_LOW)
    mem_write(pid, a, (u8)p.data);
  if (control & ST_HIGH)
    mem_write(pid, a + 1, (u8)(p.data >> 8));
  // Either processor of the module may write into the other's area; what
  // is written is the area's processor's (PID<0> is the place).
  for (u32 m = 0; m < 2; m++) {
    const u32 owner = (pid & ~1u) | m;
    const u32 toy = area(m) + A_TOY;
    // Each register the access wrote, low lane then high: register 11 (B,
    // whose SET the console releases) is the high lane of the word at 10.
    for (u32 lane = 0; lane < 2; lane++)
      if ((control & (lane ? ST_HIGH : ST_LOW)) && a + lane == toy + 11 &&
          toy_set[m])
        toy_written(owner, 11);
    for (u32 s = 0; s < kSlots; s++)
      if (a == area(m) + A_REQ + s * kSlotSize && (control & ST_LOW) &&
          a >= kMemBase && a < kMemBase + kMemSize && *mem_at(pid, a) == 0)
        request_posted(owner, s);
  }
}

// --- The TOY -----------------------------------------------------------------

/// The MC146818 registers 0-9 in the CMM's memory, from the host clock and
/// what the console set: the values binary, 24-hour, register B = 0x02.
///
/// Register B says BCD (DM, <2>, clear) although the values are binary.
/// Linux's Marvel code is the oracle (core_marvel.c, __marvel_rtc_io): it
/// passes every byte GET_TOY returns through bin2bcd, register B included,
/// and its MC146818 code honours DM (RTC_ALWAYS_BCD is 0, asm/io.h). Only
/// with DM clear does it decode the binary TOY right; with DM set (0x06,
/// as the model had it) it took the BCD 0x26 of 2026 for 38 and the month
/// for 16, and could not read the clock. OpenVMS reads the values as
/// binary and does not look at DM (checked: vms-es47, SHOW TIME).
void CEs47Cmm::refresh_toy(u32 pid) {
  u8 *t = mem_at(pid, area(CMarvelTopology::place(pid)) + A_TOY);
  if (t[11] & 0x80)
    return; // SET: the console is writing the time
  const auto host = std::chrono::system_clock::now().time_since_epoch();
  const s64 host_us =
      std::chrono::duration_cast<std::chrono::microseconds>(host).count();
  const time_t now = (time_t)(host_us / 1000000) + (time_t)m_toy_offset;
  struct tm tm;
  gmtime_r(&now, &tm);
  t[0] = (u8)tm.tm_sec;
  t[2] = (u8)tm.tm_min;
  t[4] = (u8)tm.tm_hour;
  t[6] = (u8)(tm.tm_wday + 1);
  t[7] = (u8)tm.tm_mday;
  t[8] = (u8)(tm.tm_mon + 1);
  t[9] = (u8)(tm.tm_year % 100);
  // Byte 10, an MC146818's register A, is the CMM's update flag: zero
  // unless the time is being updated. OpenVMS 8.4 (its TOY read at
  // ffffffff8001daf0 in the CD's boot) calls GET_TOY for byte 10 and waits,
  // with a delay between reads, until the whole byte is zero; the console's
  // PALcode tests only <7> (GET_TOY of byte 0 answers -2 while it is set).
  // So <7>, UIP, for the last 2 ms of each second as an MC146818 holds it,
  // and nothing else [inference: the divider bits an MC146818 has there
  // (0x26) made OpenVMS wait for ever].
  t[10] = (host_us % 1000000) >= 998000 ? 0x80 : 0;
  t[11] = (t[11] & 0x70) | 0x02;
  t[12] = 0;
  t[13] = 0x80; // register D: the battery is good
}

/// The console wrote TOY register `idx`; when it releases SET, what it wrote
/// becomes the time, kept as an offset from the host's.
void CEs47Cmm::toy_written(u32 pid, u32 idx) {
  if (idx != 11)
    return;
  u8 *t = mem_at(pid, area(CMarvelTopology::place(pid)) + A_TOY);
  if (t[11] & 0x80)
    return;
  struct tm tm = {};
  tm.tm_sec = t[0];
  tm.tm_min = t[2];
  tm.tm_hour = t[4];
  tm.tm_mday = t[7];
  tm.tm_mon = t[8] - 1;
  tm.tm_year = t[9] < 70 ? t[9] + 100 : t[9];
  const time_t set = timegm(&tm);
  if (set != (time_t)-1)
    m_toy_offset = (s64)(set - time(nullptr));
  note("the console set the TOY (offset %" PRId64 " s from the host)",
       m_toy_offset);
}

// --- The console terminal ---------------------------------------------------

/// The configuration's first serial port carries the console terminal
/// (`serial0 = serial { port = ...; }` inside the system block), as the
/// CMM's own serial port does on a real module.
CSerial *CEs47Cmm::terminal() {
  if (!m_terminal_looked) {
    m_terminal_looked = true;
    for (int i = 0; i < m_sys->component_count() && !m_terminal; i++)
      m_terminal = dynamic_cast<CSerial *>(m_sys->component(i));
    if (!m_terminal)
      printf("%%MVL-W-CMM: no serial port configured: the console terminal "
             "prints to standard output and takes no input.\n");
  }
  return m_terminal;
}

// --- SMLAN mailboxes ---------------------------------------------------------

/// smlan_write filled request slot `s` of processor `n` and cleared its state
/// byte: answer it now and free the slot (state 3, which wait_for_cmm
/// waits for).
void CEs47Cmm::request_posted(u32 pid, u32 s) {
  u8 *slot =
      mem_at(pid, area(CMarvelTopology::place(pid)) + A_REQ + s * kSlotSize);
  u32 len = get16(slot + 2);
  if (len > kMsgMax)
    len = kMsgMax;
  std::vector<u8> req(slot + 4, slot + 4 + kMsgMax);
  answer(pid, req.data(), len);
  *slot = REQ_FREE;
}

/// Put an answer to `req` into a free response slot of processor `n`.
void CEs47Cmm::respond(u32 pid, const u8 *req, u16 status, const u8 *data,
                       u32 len) {
  if (len > kMsgMax - M_DATA)
    len = kMsgMax - M_DATA;
  for (u32 s = 0; s < kSlots; s++) {
    u8 *slot =
        mem_at(pid, area(CMarvelTopology::place(pid)) + A_RSP + s * kSlotSize);
    if (*slot & RSP_FULL)
      continue;
    u8 *msg = slot + 4;
    memset(msg, 0, kMsgMax);
    put32(msg + M_DEST, get32(req + M_ORIG));
    put32(msg + M_ORIG, get32(req + M_DEST));
    put32(msg + M_ID, get32(req + M_ID));
    put16(msg + M_CMD, get16(req + M_CMD));
    put16(msg + M_STATUS, status);
    if (len)
      memcpy(msg + M_DATA, data, len);
    put16(slot + 2, (u16)(M_DATA + len));
    slot[1] = 0;
    slot[0] = RSP_FULL;
    return;
  }
  note("PID %u: no free response slot for command %04x", pid,
       get16(req + M_CMD));
}

// --- What the MBM would answer ----------------------------------------------

void CEs47Cmm::nvram_load() {
  FILE *f = fopen(m_nvram_file.c_str(), "rb");
  if (!f)
    return; // a new machine: the console finds its NVRAM blank
  const size_t got = fread(m_nvram.data(), 1, kNvramSize, f);
  // After the console's 2 KB: a record for each module, its key and the TOY
  // NVRAM of its two places. A file from before has none.
  for (;;) {
    u8 key[4];
    std::vector<u8> toy(2 * kToyNvSize);
    if (fread(key, 1, 4, f) != 4 ||
        fread(toy.data(), 1, toy.size(), f) != toy.size())
      break;
    m_toy_saved[get32(key)] = toy;
  }
  fclose(f);
  printf("%%MVL-I-CMM: console NVRAM read from %s (%zu bytes).\n",
         m_nvram_file.c_str(), got);
}

void CEs47Cmm::nvram_save() {
  // The whole file, then in the old one's place: a save that fails or is
  // cut short must not leave the console's settings blank (replace_file).
  std::vector<u8> out(m_nvram.data(), m_nvram.data() + kNvramSize);
  for (auto &mod : m_modules) {
    if (mod.second.mem.empty())
      continue;
    u8 key[4];
    put32(key, mod.first);
    out.insert(out.end(), key, key + 4);
    for (u32 p = 0; p < 2; p++) {
      const u8 *toy = &mod.second.mem[area(p) + A_TOY_NV - kMemBase];
      out.insert(out.end(), toy, toy + kToyNvSize);
    }
  }
  if (!replace_file(m_nvram_file, out.data(), out.size()))
    printf("%%MVL-W-CMM: cannot write the console NVRAM to %s; the file is "
           "as it was.\n",
           m_nvram_file.c_str());
}

/**
 * The partition database (SMLAN 0x0323, 0x800 bytes), laid out as memconfig
 * walks it and as the console's own built-in database for its simulator
 * (get_partition_database at 0x3095e0) fills it: four lists, each a count
 * byte (in a longword) followed by its entries.
 *
 *   hard partitions, 0x1c each: <0> number, <4> u32 0xff, <8> name
 *   sub partitions, 0x20 each:  <0> hard partition, <1> number (0xff: the
 *                               free pool), <2> 4, <6> name
 *   processors, 12 each:        <0> 0x80 the sub partition's primary,
 *                               0 another member, <1> N/S, <2> E/W,
 *                               <3> PID, <4> hard partition,
 *                               <6> sub partition
 *   I/O, 8 each:                <0> I/O drawer, <1> cabinet, <2> riser
 *                               (show_core_system, 0x2dcdac, prints them
 *                               in the "I/O Drawer" line, as found by
 *                               find_io7_data), <3> N/S, <4> E/W of the
 *                               IO7's EV7 (coord2pid, 0x2e1240, matches
 *                               them with the processors' <1> and <2>),
 *                               <5> present
 *
 * As a real ES47's (its power-up log, test/platforms/es47/power-up.log:
 * "hpcount = 1, spcount = 2", the MBM's HP:Default_HP, SP:Default_SP and
 * SP:Free_Pool): one hard partition, Default_HP, holding the sub partition
 * Default_SP, with every processor and every IO7 at the coordinates the
 * topology gives them (Topology.hpp), and Free_Pool, empty. coord2id turns
 * the coordinates into the Hard ID and CPU number `show config` prints (a
 * real ES47: NS,EW (0,0) and (1,0), Hard ID 0 and 1).
 *
 * A sub partition's <1> is its number, which a processor's <6> names; 0xff
 * marks an entry that is not one: gct_init$platform_tree (0x2f53e0) makes a
 * GCT partition node for every other entry of its hard partition, and
 * memconfig's count of sub partitions (0x2f101c, on a hard partition whose
 * <5> is 1) skips it. Free_Pool is that entry [inference: what else 0xff
 * would mark; its <2> is Default_SP's, which nothing reads for it]: the
 * console counts it in spcount and the GCT, the HWRPB, the memory and the
 * processors are as before (marvel.md, "Captures from a real ES47").
 * Default_SP before Free_Pool, the MBM's order. [guess] the meaning of 0xff
 * and 4, copied from the console's built-in database (0x3095e0, one
 * hard_partition0 and one sub_partition0); the console also takes the hard
 * partition's 0xff as the number of PIDs to size its route table for
 * (start_secondaries), and the MBM's partitions have a "max CPUs".
 */
void CEs47Cmm::partition_database(u8 *db) {
  memset(db, 0, kNvramSize);
  CMarvel *mv = marvel();
  const CMarvelTopology &t = mv->topology();
  u8 *p = db;
  *p = 1; // hard partitions
  p += 4;
  p[0] = 0;
  put32(p + 4, 0xff);
  strcpy((char *)p + 8, "Default_HP");
  p += 0x1c;
  *p = 2; // sub partitions
  p += 4;
  static const char *const kSubPartitions[2] = {"Default_SP", "Free_Pool"};
  for (int i = 0; i < 2; i++, p += 0x20) {
    p[0] = 0;
    p[1] = i == 0 ? 0 : 0xff; // Default_SP is 0, which the processors name
    p[2] = 4;
    strcpy((char *)p + 6, kSubPartitions[i]);
  }
  const int cpus = present();
  *p = (u8)cpus; // processors
  p += 4;
  for (int i = 0; i < cpus; i++, p += 12) {
    const ev7_node &n = t.node(i);
    // The primary: memconfig makes the last 0x80 processor of the sub
    // partition the one that builds the GCT (0x282948), which only the
    // primary's powerup does.
    p[0] = i == 0 ? 0x80 : 0;
    p[1] = n.ns;
    p[2] = n.ew;
    p[3] = (u8)n.pid;
    p[4] = 0;
    p[6] = 0;
  }
  u8 *io_count = p; // I/O: an IO7 on each processor the board cables one to
  p += 4;
  for (int i = 0; i < cpus; i++) {
    const ev7_node &n = t.node(i);
    if (!mv->io7(n.pid))
      continue;
    // The I/O drawer the board row names, the cabinet the PID names (<7:5>,
    // the console's pid2rack), riser 0: a real ES47's "I/O Drawer 0
    // Cabinet 0 Riser 0", a real GS1280's "I/O Drawer 1 Cabinet 0 Riser 0".
    const marvel_layout *layout = m_sys->platform().marvel;
    p[0] = layout && layout->io_drawer ? layout->io_drawer(n.pid)
                                       : (u8)((n.pid >> 3) & 3);
    p[1] = (u8)(n.pid >> 5);
    p[2] = 0;
    p[3] = n.ns;
    p[4] = n.ew;
    p[5] = 1;
    p += 8;
    (*io_count)++;
  }
}

/**
 * The MBM's configuration (SMLAN 0x0321, 0xd8 bytes) -- of the drawer the
 * request goes to, since every drawer has its own MBM (pid2ip: the MBM of
 * the drawer holding a PID is 10.<cabinet * 16 + drawer>.0.1; memconfig
 * asks once per drawer, for the drawer's PIDs, cabinet <7:5> and drawer
 * <4:3>). Four CPU modules, 0x34 bytes apart, as the console's built-in
 * answer for its simulator fills it (get_mbm_configuration at 0x30a210):
 * <4> u16 0xffff for a module that is not there and 0 for one that is;
 * then the module's two processors at <8> and <0x20>, 0x18 bytes each (the
 * second one's last words overlap the next module's first longword, which
 * nothing reads): <0> u16 1 for a processor that is there, and from <4> ten
 * RIMM words, Zbox 0's RIMMs 0-4 then Zbox 1's 5-9, as memconfig copies
 * them into the table `show memory` prints a P (non-zero) or a dot from.
 * Module m holds PIDs drawer base + 2m and + 2m + 1 (PID<2:1>). The console
 * takes the memory sizes from the partition's memory assignment (0x0418);
 * the RIMM words here are each RIMM's size in MB [guess at the unit]: four
 * RIMMs and the fifth (RAID) on Zbox 0, as the real ES47's `show config`
 * lists PPPPP.....
 */
void CEs47Cmm::mbm_configuration(u32 mbm_ip, u8 *c) {
  memset(c, 0, kMbmConfigSize);
  CMarvel *mv = marvel();
  const u32 x = (mbm_ip >> 8) & 0xff; // cabinet * 16 + drawer
  const u32 base = ((x >> 4) & 7) << 5 | (x & 3) << 3;
  const u16 rimm_mb = (u16)(mv->memory_per_pid() / 4 / (1024 * 1024));
  for (u32 m = 0; m < 4; m++) {
    u8 *mod = c + m * 0x34;
    bool here = false;
    for (u32 k = 0; k < 2; k++) {
      // A chip, by the ID the console reads this table with (memconfig:
      // pid2id, from the coordinates): an EV8's TPUs share their chip's,
      // and its RIMMs are TPU 0's (D4).
      if (!mv->topology().chip_by_pid(base + 2 * m + k, present()))
        continue;
      here = true;
      u8 *cpu = mod + 8 + k * 0x18;
      put16(cpu, 1);
      for (int r = 0; r < 5; r++)
        put16(cpu + 4 + 2 * r, rimm_mb);
    }
    put16(mod + 4, here ? 0 : 0xffff);
  }
}

/**
 * The hard partition's memory (SMLAN 0x0418, 0x800 bytes), as
 * build_memory_chunks reads it and the console's simulator answer
 * (0x309f38) fills it: <0> u64 [guess] the partition's total, <8> u32 the
 * number of groups; then each group: <0> u8 sub partition, <1> u8 its
 * chunks, two bytes, and the chunks, 16 bytes each: u64 base, u64 size.
 * Each processor's own memory is one chunk, at its PID's base.
 */
void CEs47Cmm::memory_assignment(u8 *a) {
  memset(a, 0, kNvramSize);
  CMarvel *mv = marvel();
  const CMarvelTopology &t = mv->topology();
  const int cpus = present();
  // The processors with memory: every EV7, an EV8 chip's TPU 0 (D4).
  std::vector<u32> owners;
  for (int i = 0; i < cpus && i < t.count(); i++)
    if (t.has_memory(t.node(i).pid, cpus))
      owners.push_back(t.node(i).pid);
  const u64 each = mv->memory_per_pid();
  const u64 total = each * (u64)owners.size();
  put32(a, (u32)total);
  put32(a + 4, (u32)(total >> 32));
  put32(a + 8, 1);
  u8 *g = a + 0xc;
  g[0] = 0;
  g[1] = (u8)owners.size();
  u8 *chunk = g + 4;
  for (u32 pid : owners) {
    const u64 base = mv->map().memory_base(pid);
    put32(chunk, (u32)base);
    put32(chunk + 4, (u32)(base >> 32));
    put32(chunk + 8, (u32)each);
    put32(chunk + 12, (u32)(each >> 32));
    chunk += 16;
  }
}

/// The micro an IP address names (pid2ip): a drawer's MBM is
/// 10.<cabinet * 16 + drawer>.0.1, a module's CMM 10.<..>.<module + 1>.0
/// (stored least significant byte first).
bool CEs47Cmm::is_mbm(u32 ip) { return (ip >> 16) == 0x0100; }

/// An I/O drawer's backplane manager (phys2ip type 4, 0x2e1610):
/// 10.254.<E/W>.<N/S> of the EV7 its IO7 hangs on.
bool CEs47Cmm::is_pbm(u32 ip) { return (ip & 0xffff) == 0xfe0a; }

const char *CEs47Cmm::micro_name(u32 ip) {
  return is_mbm(ip) ? "the MBM" : is_pbm(ip) ? "the PBM" : "the CMM";
}

/**
 * Environmental readings (SMLAN 0x0901 voltages, 0x0902 temperatures):
 * <0> u32 the count, then records of 0x1c bytes: <0> u16 the sensor's
 * index (0, 1, ...), <2> s16 the reading (<15> set: none), <4> the
 * sensor's subpacket data the console copies into the GCT, 0x18 bytes
 * for a voltage and 0xc for a temperature (build_cmm_hw, build_mbm_hw;
 * locate_voltage_data, locate_temp_data). The console expects a CMM to
 * have 8 sensors and an MBM 17 on an ES47 or ES80 (system type 0x11), 5 on
 * a GS1280, voltages and temperatures together (build_mbm_hw, 0x2f8db0),
 * and an I/O drawer's PBM 17 in a standard I/O drawer (build_pbm_hw,
 * 0x2f9070: 17 for I/O types 0 and 3, 23 for 2; the embedded I/O has none);
 * what each one is, and the reading's unit, are [guess]: six voltages and
 * the two EV7s' temperatures on the CMM, thirteen and four on a 2P
 * drawer's MBM and on a PBM, three and two on an 8P drawer's, readings in mV
 * and degrees C, the subpacket data zero. Returns the count.
 */
int CEs47Cmm::sensor_readings(u32 ip, bool volts, u8 *r) {
  static const s16 cmm_mv[] = {1500, 1500, 1800, 2500, 1500, 1200};
  static const s16 cmm_c[] = {35, 35};
  static const s16 mbm_mv[] = {3300, 3300, 5000, 5000, 12000, 12000, 1500,
                               1500, 2500, 2500, 1800, 1800,  3300};
  static const s16 mbm_c[] = {25, 27, 30, 30};
  const bool mbm = is_mbm(ip) || is_pbm(ip);
  const bool gs = (marvel()->topology().cmm_systype() & 0xff) == 1;
  const s16 *v = volts ? (mbm ? mbm_mv : cmm_mv) : (mbm ? mbm_c : cmm_c);
  int n = volts ? (mbm ? 13 : 6) : (mbm ? 4 : 2);
  if (is_mbm(ip) && gs)
    n = volts ? 3 : 2;
  memset(r, 0, 0x1e0);
  put32(r, (u32)n);
  for (int i = 0; i < n; i++) {
    u8 *rec = r + 4 + i * 0x1c;
    put16(rec, (u16)i);
    put16(rec + 2, (u16)v[i]);
  }
  return n;
}

// --- FRU EEPROMs and the environment (docs/platforms/marvel.md, M10) ---------

u32 CEs47Cmm::systype() const {
  return marvel()->topology().cmm_systype() & 0xff;
}

const char *CEs47Cmm::serial_refusal(const char *value) {
  if (!value)
    return nullptr;
  const size_t n = strlen(value);
  if (n == 0 || n > 12)
    return "the system serial number is 1 to 12 characters (the 12 bytes "
           "at <0x80> of the CMM's EEPROM 1)";
  for (size_t i = 0; i < n; i++)
    if ((unsigned char)value[i] <= 0x20 || (unsigned char)value[i] > 0x7e)
      return "the system serial number takes printable ASCII characters, "
             "no spaces";
  return nullptr;
}

/// The system serial number the console takes as sys_serial_num when its
/// NVRAM holds none: the system block's serial_number, else the board's
/// name and "EM", as the disks' "ES40EM" serials (an invented identity;
/// the console refuses `set sys_serial_num`).
std::string CEs47Cmm::system_serial() const {
  if (!m_serial.empty())
    return m_serial;
  std::string s;
  for (const char *p = m_sys->platform().name; p && *p; p++)
    s += (char)toupper((unsigned char)*p);
  s += "EM";
  s.resize(12, '0');
  return s;
}

/**
 * The FRU EEPROM `index` of the micro at `ip` (get_eerom_data, SMLAN 0x0a01),
 * 256 bytes, false for one that is not there. build_fru_desc (0x2fe790)
 * reads 0x90 bytes from offset 0 and makes the FRU's descriptor of four
 * strings, `show fru` printing the third and fourth:
 *
 *   <0x40> 8 bytes, kept and not printed; the layout below needs <0x40> not
 *          'J', which selects another one (part at <0x49>, serial <0x63>);
 *   <0x63> the part number, 16 bytes; <0x73> the serial number, 10 bytes.
 *
 * Except a RIMM's (a FRU of type 0x21): its part number is the console's
 * own, from a table (0x3b0848) keyed by the size the presence-detect bytes
 * give (<4> row and column bits, <5><2:0> bank bits, <0x63> devices, times
 * 16 bytes) and by bytes <0x0c> and <0x25>; its serial number is <0x80>,
 * 16 bytes. And an ES47/ES80 MBM's EEPROMs 3 and 4, the drawer's power
 * supplies: part <0x3e> 10 bytes, '.', <0x49> 2 bytes; serial <0x4c>, 14.
 *
 * Which EEPROM is which, from the console's builders:
 *
 *   a module's CMM: 0 the CMM (build_cmm_fru), 1 the dual processor module
 *     (build_cpu_module_fru; and the system serial number, read_system_serial
 *     0x2e2360: offset 0x80, 12 bytes), 2 + n RIMM n of the module's first
 *     processor and 12 + n of its second (build_rimm_fru), 0x16 + n VRM n
 *     (build_vrm_fru), for the VRMs of kVrmPresent;
 *   a drawer's MBM: the drawer's control panel, 0 on an ES47/ES80 and 1 on
 *     a GS1280 (build_drawer_ocp_fru); its own, 1 and 2 (build_mbm_fru); 2
 *     the 2P drawer's I/O expander (build_io_exp_fru); 3 + n power supply n
 *     (build_ps_fru).
 *
 * The contents are invented, in the form of a real ES47's (its `show fru`,
 * test/platforms/es47/show-fru.txt: 54-30398-02.D3 for the control panel,
 * 20-50928-04.C1 for a CPU VRM, 140641-001.01 for a power supply)
 * [decision: the owner's, made-up part numbers in the real format]: the
 * module and drawer boards 54-990nn-01.A1, the VRMs one family as the real
 * 20-50928-04, -05 and -06 are (kPart*); serial numbers "EM" and the
 * micro's address and the index in hexadecimal (unique, stable). The
 * RIMMs' presence detect describes 256 Mbit RDRAM devices (9 row bits, 7
 * column bits, 32 banks) [inference: the console's size arithmetic, and
 * its table's 128 MB RIMM having 4 devices], as many as the RIMM size the
 * MBM configuration implies takes, and the first of the table's two
 * variants (<0x0c> 0x0a, <0x25> 0x90). The 8 bytes at <0x40> are zero.
 */
bool CEs47Cmm::eerom(u32 ip, u32 index, u8 *image) {
  memset(image, 0, 0x100);
  char serial[17];
  snprintf(serial, sizeof(serial), "EM%02X%02X%02X%02X", (ip >> 8) & 0xff,
           (ip >> 16) & 0xff, ip >> 24, index & 0xff);
  auto fru = [&](const char *part) {
    strncpy((char *)image + 0x63, part, 16);
    memcpy(image + 0x73, serial, 10);
    return true;
  };
  if (is_pbm(ip))
    return false;
  if (is_mbm(ip)) {
    const bool two_p = systype() == 0x11;
    if (index == (two_p ? 0u : 1u))
      return fru(kPartDocp);
    if (index == (two_p ? 1u : 2u))
      return fru(kPartMbm);
    if (two_p && index == 2)
      return fru(kPartIoExp);
    if (two_p && (index == 3 || index == 4)) {
      memcpy(image + 0x3e, kPartPs, 10);
      memcpy(image + 0x49, kPartPsRev, 2);
      memcpy(image + 0x4c, "EM", 2);
      memcpy(image + 0x4e, serial + 2, 8);
      return true;
    }
    return false;
  }
  // A CMM: 10.<cabinet * 16 + drawer>.<module + 1>.0 (pid2ip).
  const u32 x = (ip >> 8) & 0xff, module = ((ip >> 16) & 0xff) - 1;
  const u32 pid0 = ((x >> 4) & 7) << 5 | (x & 3) << 3 | (module & 3) << 1;
  CMarvel *mv = marvel();
  switch (index) {
  case 0:
    return fru(kPartCmm);
  case 1: {
    fru(kPartDuo);
    const std::string s = system_serial();
    memcpy(image + 0x80, s.data(), std::min<size_t>(s.size(), 12));
    return true;
  }
  default:
    break;
  }
  if (index >= 2 && index < 22) {
    // RIMM r of processor pid0 + place: the MBM configuration lists RIMMs
    // 0-4 of each processor (mbm_configuration).
    const u32 place = index >= 12, r = (index - 2) % 10;
    if (r >= 5 || !mv->topology().chip_by_pid(pid0 + place, present()))
      return false;
    const u64 rimm = mv->memory_per_pid() / 4;
    image[0x04] = 0x97; // 9 row bits, 7 column bits
    image[0x05] = 0x05; // 32 banks
    image[0x0c] = 0x0a;
    image[0x25] = 0x90;
    image[0x63] = (u8)std::min<u64>(rimm >> 25, 0x7f); // 32 MB devices
    memcpy(image + 0x80, serial, 10);
    return true;
  }
  const u32 vrm = index - 0x16;
  if (index >= 0x16 && vrm < 12 && (kVrmPresent >> vrm) & 1)
    return fru(kPartVrm[vrm < 6 ? 0 : vrm < 11 ? 1 : 2]);
  return false;
}

/**
 * get_eerom_data (0x30bd50): the request's data is u16 the EEPROM's index,
 * u16 the offset, u16 the length; the answer u16 the length and the bytes
 * (0x100 at most). Status 3 is "not there", which the console takes
 * quietly and shows as "-".
 */
void CEs47Cmm::eerom_answer(u32 pid, const u8 *req) {
  const u32 ip = get32(req + M_DEST);
  const u32 index = get16(req + M_DATA);
  u32 offset = get16(req + M_DATA + 2), len = get16(req + M_DATA + 4);
  u8 image[0x100];
  const bool there = eerom(ip, index, image);
  note("PID %u: SMLAN 0a01 (EEPROM %u of %s %08x, %u bytes at %x) id %u%s", pid,
       index, micro_name(ip), ip, len, offset, get32(req + M_ID),
       there ? "" : ": not there");
  if (!there) {
    respond(pid, req, 3, nullptr, 0);
    return;
  }
  if (offset > sizeof(image))
    offset = sizeof(image);
  len = std::min<u32>(len, (u32)sizeof(image) - offset);
  u8 d[2 + sizeof(image)];
  put16(d, (u16)len);
  memcpy(d + 2, image + offset, len);
  respond(pid, req, 0, d, 2 + len);
}

/**
 * Fan speeds (SMLAN 0x0903, get_fan_rpm_readings 0x30aa00), of a drawer's
 * MBM: u32 the count, then records of 0x10 bytes: <0> s16 the fan's index,
 * <2> s16 the reading (<15> set: none), <4> 12 bytes the console copies
 * into the fan's GCT entry (build_fan_hw, 0x2fc060; locate_fan_data).
 * build_fan_hw makes room for 7 fans in an ES47/ES80 drawer and 2 in a
 * GS1280's, and a FRU for each fan the count names. A 2P drawer's are
 * seven, the console's own names for them (its table of the drawer's FRUs
 * at 0x3aeb6c: FAN0-FAN3, FAN.PCI, FAN.PS0, FAN.PS1), a GS1280's two
 * [inference: the console's room for them]; readings in RPM [guess] and
 * the 12 bytes zero [unknown]. Returns the count; an I/O drawer's PBM
 * reports none.
 */
int CEs47Cmm::fan_readings(u32 ip, u8 *r) {
  memset(r, 0, 0x74);
  if (!is_mbm(ip))
    return 0;
  const int n = systype() == 0x11 ? 7 : 2;
  put32(r, (u32)n);
  for (int i = 0; i < n; i++) {
    u8 *rec = r + 4 + i * 0x10;
    put16(rec, (u16)i);
    put16(rec + 2, 3000);
  }
  return n;
}

/**
 * Power supplies (SMLAN 0x0908, get_power_supply_state 0x30ac40), of an
 * ES47/ES80 drawer's MBM: u32 the count, then records of 0x10 bytes: <0>
 * s16 the index, <2> s16 the state (<15> set: not there; the rest is
 * copied into the GCT [inference: 0 is a good supply]), <4> s8 a
 * GS1280-only field of the FRU's name, <5> s8 the cabinet, <6> s8 the
 * drawer (build_rosta_hw 0x2fb560, build_ps_hw 0x2fb340, locate_ps_data).
 * Two supplies per 2P drawer (the User Information: "Two power supplies").
 * A GS1280's power comes through the power subrack's tray (0x090e, not
 * modelled), so an MBM there, like a PBM, reports none.
 */
int CEs47Cmm::power_supply_state(u32 ip, u8 *r) {
  memset(r, 0, 0x124);
  if (!is_mbm(ip) || systype() != 0x11)
    return 0;
  const u32 x = (ip >> 8) & 0xff; // cabinet * 16 + drawer
  const int n = 2;
  put32(r, (u32)n);
  for (int i = 0; i < n; i++) {
    u8 *rec = r + 4 + i * 0x10;
    put16(rec, (u16)i);
    rec[5] = (u8)(x >> 4);
    rec[6] = (u8)(x & 0xf);
  }
  return n;
}

/// The SMLAN commands the console sends (docs/platforms/marvel.md, M4).
void CEs47Cmm::answer(u32 n, const u8 *req, u32 len) {
  // `n` is the asking processor's PID.
  const u16 cmd = get16(req + M_CMD);
  const u32 id = get32(req + M_ID);
  switch (cmd) {
  case 0x0323: {
    // get_partition_database: the request names the database (byte 1).
    std::vector<u8> db(kNvramSize);
    partition_database(db.data());
    note("PID %u: SMLAN %04x (partition database) id %u", n, cmd, id);
    respond(n, req, 0, db.data(), kNvramSize);
    return;
  }
  case 0x0321: {
    // get_mbm_configuration
    u8 c[kMbmConfigSize];
    mbm_configuration(get32(req + M_DEST), c);
    note("PID %u: SMLAN %04x (MBM configuration of drawer %u) id %u", n, cmd,
         (get32(req + M_DEST) >> 8) & 0xff, id);
    respond(n, req, 0, c, sizeof(c));
    return;
  }
  case 0x0418: {
    // get_hard_partition_mem_assignment: the hard partition in byte 0.
    std::vector<u8> a(kNvramSize);
    memory_assignment(a.data());
    note("PID %u: SMLAN %04x (memory of hard partition %u) id %u", n, cmd,
         req[M_DATA], id);
    respond(n, req, 0, a.data(), kNvramSize);
    return;
  }
  case 0x0a01:
    // get_eerom_data: a FRU's EEPROM by the IP address of the micro that
    // holds it (request <4>) and its index there.
    eerom_answer(n, req);
    return;
  case 0x0901:
  case 0x0902: {
    // get_voltage_readings / get_temperature_readings, of the micro the
    // request names: a count, then 0x1c-byte records.
    std::vector<u8> r(0x1e0);
    const int count =
        sensor_readings(get32(req + M_DEST), cmd == 0x0901, r.data());
    note("PID %u: SMLAN %04x (%s of %s) id %u: %d sensors", n, cmd,
         cmd == 0x0901 ? "voltages" : "temperatures",
         micro_name(get32(req + M_DEST)), id, count);
    respond(n, req, 0, r.data(), (u32)r.size());
    return;
  }
  case 0x0903: {
    std::vector<u8> r(0x74);
    const int count = fan_readings(get32(req + M_DEST), r.data());
    note("PID %u: SMLAN %04x (fans of %s) id %u: %d fans", n, cmd,
         micro_name(get32(req + M_DEST)), id, count);
    respond(n, req, 0, r.data(), (u32)r.size());
    return;
  }
  case 0x0908: {
    std::vector<u8> r(0x124);
    const int count = power_supply_state(get32(req + M_DEST), r.data());
    note("PID %u: SMLAN %04x (power supplies of %s) id %u: %d supplies", n, cmd,
         micro_name(get32(req + M_DEST)), id, count);
    respond(n, req, 0, r.data(), (u32)r.size());
    return;
  }
  case 0x090f: {
    // get_vrm_status (0x30c6a0), of the module's CMM: 8 bytes, <0> u16 the
    // VRMs there and <6> u16 those that are good, one bit each (VRM 11 is
    // good only with bit 12 as well), as build_vrm_hw (0x2f8990) reads them
    // for the module's 12 VRM slots (the User Information: "12 slots for
    // voltage regulator modules"). The nine of a real ES47's module, all
    // good (kVrmPresent).
    u8 d[8] = {};
    put16(d, kVrmPresent);
    put16(d + 6, kVrmGood);
    note("PID %u: SMLAN %04x (VRMs of %s) id %u: %04x, all good", n, cmd,
         micro_name(get32(req + M_DEST)), id, kVrmPresent);
    respond(n, req, 0, d, sizeof(d));
    return;
  }
  case 0x090e: // get_ps_tray
    // [stub] none reported: the answer the console builds itself on its
    // simulator (a zeroed buffer and success). Only a GS1280 asks
    // (build_power_hw takes the 2P drawer's supplies from 0x0908).
    note("PID %u: SMLAN %04x (power supply tray) id %u: nothing to report "
         "[stub]",
         n, cmd, id);
    respond(n, req, 0, nullptr, 0);
    return;
  case 0x0b05: {
    // get_cdl_error (0x30c000), at `boot` (build_halt_log): the console data
    // log in parts, each answer <0> u64 the position to ask for next, <8>
    // u32 the part's length and the part; a part of length 0 ends it. The
    // log is empty: the first answer has length 0 [inference: what an MBM
    // with no logged errors answers], and the console passes the operating
    // system no log.
    const u8 d[12] = {};
    note("PID %u: SMLAN %04x (console data log) id %u: empty", n, cmd, id);
    respond(n, req, 0, d, sizeof(d));
    return;
  }
  case 0x041c:
    // fetch_sm_nvram: hard and soft partition in the request's data bytes
    // 0 and 1; the answer is the 2 KB image.
    note("PID %u: SMLAN %04x (fetch NVRAM, partition %u.%u) id %u", n, cmd,
         req[M_DATA], req[M_DATA + 1], id);
    respond(n, req, 0, m_nvram.data(), kNvramSize);
    return;
  case 0x041b:
    // save_sm_nvram: partition bytes, then the 2 KB image.
    memcpy(m_nvram.data(), req + M_DATA + 2, kNvramSize);
    nvram_save();
    note("PID %u: SMLAN %04x (save NVRAM) id %u", n, cmd, id);
    respond(n, req, 0, nullptr, 0);
    return;
  case 0x0333: {
    // get_own_partition_number: the hard partition in byte 0, the soft
    // partition in byte 1.
    const u8 d[2] = {0, 0};
    note("PID %u: SMLAN %04x (own partition number) id %u: hard 0, soft 0", n,
         cmd, id);
    respond(n, req, 0, d, sizeof(d));
    return;
  }
  default:
    note("PID %u: SMLAN %04x id %u, %u bytes: not modelled, answered with "
         "status 1",
         n, cmd, id, len);
    respond(n, req, 1, nullptr, 0);
    return;
  }
}
