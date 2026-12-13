/* Alphabox Alpha Emulator
 *
 * Ported from: the ALi M7101 power management unit of ES40-Emu
 * Copyright (C) 2026 gdwnldsKSC and the ES40-Emu contributors
 * Website: https://github.com/ES40-Emu/es40
 *
 * Copyright (C) 2026 Artur Goulão
 * Website: https://github.com/artur/alphabox
 *
 * SPDX-License-Identifier: BSD-1-Clause
 *
 * ES40-Emu distributes this module under the BSD 1-Clause licence, and this
 * fork's changes to it are distributed under the same licence, so that they
 * can go back to ES40-Emu:
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice,
 *    this list of conditions and the following disclaimer.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDERS AND CONTRIBUTORS BE
 * LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

/**
 * \file
 * Stub PMU/ACPI device at PCI 0:17:0 for the ALi M1543C bridge.
 *
 **/
#include "AliM1543C_pmu.hpp"
#include "StdAfx.hpp"
#include "System.hpp"
#include <chrono>

// PCI config-space defaults.
//   CFID  = 0x710110b9 : ALi M7101 power-management function
//   CFCS  = 0x02000000 : DEVSEL=medium; command bits all clear at reset
//   CFRV  = 0x06800000 : class 0x06 / subclass 0x80 (bridge / other)
//   CFIT  = 0x00000000 : 30h-3Fh reserved on the M7101 (M1543C datasheet p. 78)
//   BAR0  = 0x00000001 : 64-byte I/O region (PM1 + GPE0 block)
//   BAR1  = 0x00000001 : 32-byte I/O region (SMBus host)
static u32 pmu_cfg_data[64] = {
    /*00*/ 0x710110b9,
    /*04*/ 0x02000000,
    /*08*/ 0x06800000,
    /*0c*/ 0x00000000,
    /*10*/ 0x00000001,
    /*14*/ 0x00000001,
    /*18*/ 0x00000000,
    /*1c*/ 0x00000000,
    /*20*/ 0x00000000,
    /*24*/ 0x00000000,
    /*28*/ 0x00000000,
    /*2c*/ 0x00000000,
    /*30*/ 0x00000000,
    /*34*/ 0x00000000,
    /*38*/ 0x00000000,
    /*3c*/ 0x00000000,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0};

// PCI config-space write masks.
//   CFCS  bit 0x1 only : I/O Space Enable is the sole R/W command bit; MEM
//         and BME read as 0 (M1543C datasheet p. 77)
//   CFLT  bits 0xff00 : latency-timer field
//   BAR0  mask 0xffffffc0 : 64-byte alignment, low bit (IO type) read-only
//   BAR1  mask 0xffffffe0 : 32-byte alignment
//   CFIT  read-only zero (reserved range)
static u32 pmu_cfg_mask[64] = {
    /*00*/ 0x00000000,
    /*04*/ 0x00000001,
    /*08*/ 0x00000000,
    /*0c*/ 0x0000ff00,
    /*10*/ 0xffffffc0,
    /*14*/ 0xffffffe0,
    /*18*/ 0x00000000,
    /*1c*/ 0x00000000,
    /*20*/ 0x00000000,
    /*24*/ 0x00000000,
    /*28*/ 0x00000000,
    /*2c*/ 0x00000000,
    /*30*/ 0x00000000,
    /*34*/ 0x00000000,
    /*38*/ 0x00000000,
    /*3c*/ 0x00000000,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    0};

// SMBus host, the M7101's own register block (not the PIIX4's, whose layout
// the first version of this copied). A transaction is set up in the address,
// command and data registers, started by a write to SMB_START, and its
// outcome read back in SMB_STS: IDLE while nothing runs, BUSY during a
// transfer, DONE when it finished, DEV when no device acknowledged the
// address. The bus behind this host on the emulated board carries no
// device, so every transaction completes at once with DEV set -- which is
// what a probing driver takes as "nothing at that address" and moves on
// from, instead of waiting on a BUSY that never clears or trusting a
// success that returned zeros.
enum {
  SMB_STS = 0x00,   // status: write 1 to clear a bit
  SMB_CNT = 0x01,   // control: bits 6:4 the protocol, bit 7 kill
  SMB_START = 0x02, // any write starts the transaction
  SMB_ADDR = 0x03,  // slave address << 1 | read
  SMB_DAT0 = 0x04,
  SMB_DAT1 = 0x05,
  SMB_BLK = 0x06,
  SMB_CMD = 0x07,
};
enum {
  SMB_STS_IDLE = 0x04,
  SMB_STS_BUSY = 0x08,
  SMB_STS_DONE = 0x10,
  SMB_STS_DEV = 0x20,  // device error: no acknowledge
  SMB_STS_COLL = 0x40, // bus collision
  SMB_STS_TERM = 0x80, // terminated by the kill bit
};

CAliM1543C_pmu::CAliM1543C_pmu(CConfigurator *cfg, CSystem *c, int pcibus,
                               int pcidev)
    : CPCIDevice(cfg, c, pcibus, pcidev) {
  add_function(0, pmu_cfg_data, pmu_cfg_mask);

  for (int i = 0; i < (int)sizeof(state.pm_block); i++)
    state.pm_block[i] = 0;
  for (int i = 0; i < (int)sizeof(state.smb_block); i++)
    state.smb_block[i] = 0;

  state.smb_block[SMB_STS] = SMB_STS_IDLE; // the bus is idle

  state.pm_timer_anchor_us = 0;

  ResetPCI();

  printf("%s: $Id$\n", devid_string);
}

CAliM1543C_pmu::~CAliM1543C_pmu() {}

u32 CAliM1543C_pmu::ReadMem_Bar(int func, int bar, u32 address, int dsize) {
  switch (bar) {
  case 0:
    return pm_io_read(address, dsize);
  case 1:
    return smb_io_read(address, dsize);
  default:
    printf("%%PMU-W-READBAR: bad BAR %d.\n", bar);
    return 0;
  }
}

void CAliM1543C_pmu::WriteMem_Bar(int func, int bar, u32 address, int dsize,
                                  u32 data) {
  switch (bar) {
  case 0:
    pm_io_write(address, dsize, data);
    return;
  case 1:
    smb_io_write(address, dsize, data);
    return;
  default:
    printf("%%PMU-W-WRITEBAR: bad BAR %d.\n", bar);
  }
}

// Free-running 32-bit timer at 3.579545 MHz, the ACPI-fixed PM-timer rate.
// It starts at 0 the first time anyone looks and advances monotonically
// thereafter, across a save and restore too: the microseconds it has run
// are what a state file keeps (see SaveState), and a restore goes on from
// them on this process's clock.
static u64 steady_us() {
  return (u64)std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

u64 CAliM1543C_pmu::pm_timer_us() {
  std::lock_guard<std::mutex> guard(m_pm_lock);
  const u64 now = steady_us(); // under the lock: never before m_pm_t0
  if (!m_pm_running) {
    m_pm_running = true;
    m_pm_t0 = now;
  }
  return m_pm_base_us + (now - m_pm_t0);
}

u32 CAliM1543C_pmu::pm_timer_value() {
  // 3.579545 MHz: 3579545 ticks a second. Seconds and the rest apart: the
  // product of the whole count of microseconds leaves 64 bits after 59.6
  // days of run time, which a machine kept through state files reaches, and
  // the timer then jumped in place of wrapping.
  const u64 us = pm_timer_us();
  return (u32)((us / 1000000ull) * 3579545ull +
               ((us % 1000000ull) * 3579545ull) / 1000000ull);
}

// PM I/O block, 64 bytes wide.  Layout the OS expects:
//   0x00-0x01  PM1_STS    (RW1C in real silicon, plain RW here)
//   0x02-0x03  PM1_EN
//   0x04-0x05  PM1_CNT
//   0x08-0x0B  PM1_TMR    (32-bit, the only register with live behaviour)
//   0x18-0x19  GPE0_STS
//   0x1A-0x1B  GPE0_EN
u32 CAliM1543C_pmu::pm_io_read(u32 address, int dsize) {
  const u32 off = address & 0x3f;

  if (off == 0x08 && dsize == 32) {
    u32 v = pm_timer_value();
#ifdef DEBUG_PMU
    printf("%%PMU-I-PMTMR: read %08x\n", v);
#endif
    return v;
  }

  // PM1_TMR, 08h-0Bh, is read only and returns the running count (ALi
  // M1543C data sheet v1.10, PDF p.197): a byte or word of it is that part
  // of the count, not a stored byte.
  u32 v = 0;
  u32 tmr = 0;
  bool have_tmr = false;
  const int bytes = dsize / 8;
  for (int i = 0; i < bytes && (off + i) < (int)sizeof(state.pm_block); i++) {
    u32 b = state.pm_block[off + i];
    if (off + i >= 0x08 && off + i <= 0x0b) {
      if (!have_tmr) {
        tmr = pm_timer_value();
        have_tmr = true;
      }
      b = (tmr >> (8 * (off + i - 0x08))) & 0xff;
    }
    v |= b << (8 * i);
  }

#ifdef DEBUG_PMU
  printf("%%PMU-I-PMRD: off=%02x dsize=%d -> %08x\n", off, dsize, v);
#endif
  return v;
}

void CAliM1543C_pmu::pm_io_write(u32 address, int dsize, u32 data) {
  const u32 off = address & 0x3f;

#ifdef DEBUG_PMU
  printf("%%PMU-I-PMWR: off=%02x dsize=%d data=%08x\n", off, dsize, data);
#endif

  const int bytes = dsize / 8;
  for (int i = 0; i < bytes && (off + i) < (int)sizeof(state.pm_block); i++)
    if (off + i < 0x08 || off + i > 0x0b) // PM1_TMR is read only
      state.pm_block[off + i] = (u8)(data >> (8 * i));
}

// SMBus I/O block, 32 bytes wide.  Stub: stores writes, returns last
// written value on read.  No transactions are actually performed.
u32 CAliM1543C_pmu::smb_io_read(u32 address, int dsize) {
  const u32 off = address & 0x1f;

  u32 v = 0;
  const int bytes = dsize / 8;
  for (int i = 0; i < bytes && (off + i) < (int)sizeof(state.smb_block); i++)
    v |= ((u32)state.smb_block[off + i]) << (8 * i);

#ifdef DEBUG_PMU
  printf("%%PMU-I-SMBRD: off=%02x dsize=%d -> %08x\n", off, dsize, v);
#endif
  return v;
}

void CAliM1543C_pmu::smb_io_write(u32 address, int dsize, u32 data) {
  const u32 off = address & 0x1f;

#ifdef DEBUG_PMU
  printf("%%PMU-I-SMBWR: off=%02x dsize=%d data=%08x\n", off, dsize, data);
#endif

  const int bytes = dsize / 8;
  for (int i = 0; i < bytes && (off + i) < (int)sizeof(state.smb_block); i++) {
    const u8 b = (u8)(data >> (8 * i));
    switch (off + i) {
    case SMB_STS: // write 1 to clear; IDLE is not a latched bit
      state.smb_block[SMB_STS] &= (u8)~(b & ~SMB_STS_IDLE);
      state.smb_block[SMB_STS] |= SMB_STS_IDLE;
      break;
    case SMB_START: // no device answers: done, with a device error
      state.smb_block[SMB_STS] =
          (state.smb_block[SMB_CNT] & 0x80)
              ? (u8)(SMB_STS_IDLE | SMB_STS_TERM)
              : (u8)(SMB_STS_IDLE | SMB_STS_DONE | SMB_STS_DEV);
      break;
    default:
      state.smb_block[off + i] = b;
    }
  }
}

static u32 pmu_magic1 = 0x71011533;
static u32 pmu_magic2 = 0x33151071;

int CAliM1543C_pmu::SaveState(FILE *f) {
  long ss = sizeof(state);
  int res;

  if ((res = CPCIDevice::SaveState(f)))
    return res;

  // The PM timer's anchor is a time on this process's clock, meaningless in
  // another run: the file keeps how long the timer has run instead, plus
  // one (0: it has not started).
  SPMU_state saved = state;
  {
    std::lock_guard<std::mutex> guard(m_pm_lock);
    saved.pm_timer_anchor_us =
        m_pm_running ? m_pm_base_us + (steady_us() - m_pm_t0) + 1 : 0;
  }

  fwrite(&pmu_magic1, sizeof(u32), 1, f);
  fwrite(&ss, sizeof(long), 1, f);
  fwrite(&saved, sizeof(saved), 1, f);
  fwrite(&pmu_magic2, sizeof(u32), 1, f);
  printf("%s: %d bytes saved.\n", devid_string, (int)ss);
  return 0;
}

int CAliM1543C_pmu::RestoreState(FILE *f) {
  long ss;
  u32 m1, m2;
  int res;
  size_t r;

  if ((res = CPCIDevice::RestoreState(f)))
    return res;

  r = fread(&m1, sizeof(u32), 1, f);
  if (r != 1) {
    printf("%s: unexpected end of file!\n", devid_string);
    return -1;
  }
  if (m1 != pmu_magic1) {
    printf("%s: MAGIC 1 does not match!\n", devid_string);
    return -1;
  }

  r = fread(&ss, sizeof(long), 1, f);
  if (r != 1) {
    printf("%s: unexpected end of file!\n", devid_string);
    return -1;
  }
  if (ss != sizeof(state)) {
    printf("%s: STRUCT SIZE does not match!\n", devid_string);
    return -1;
  }

  r = fread(&state, sizeof(state), 1, f);
  if (r != 1) {
    printf("%s: unexpected end of file!\n", devid_string);
    return -1;
  }

  r = fread(&m2, sizeof(u32), 1, f);
  if (r != 1) {
    printf("%s: unexpected end of file!\n", devid_string);
    return -1;
  }
  if (m2 != pmu_magic2) {
    printf("%s: MAGIC 2 does not match!\n", devid_string);
    return -1;
  }

  // The timer goes on from the time it had run. (A file from before this
  // holds the host's clock at the timer's start instead: the timer then goes
  // on from that, a large count but a monotonic one.)
  {
    std::lock_guard<std::mutex> guard(m_pm_lock);
    m_pm_running = state.pm_timer_anchor_us != 0;
    m_pm_base_us = m_pm_running ? state.pm_timer_anchor_us - 1 : 0;
    m_pm_t0 = steady_us();
  }

  printf("%s: %d bytes restored.\n", devid_string, (int)ss);
  return 0;
}
