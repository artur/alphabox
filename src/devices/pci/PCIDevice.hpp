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

/**
 * \file
 * Contains the definitions for the PCI Device base class.
 *
 **/
#if !defined(__PCIDEVICE_H__)
#define __PCIDEVICE_H__

/// Range ids a device may give its legacy and hose ranges: 0 to
/// MAX_DEV_RANGES - 1 (the ALi's ISA PnP ports use 50-52).
#define MAX_DEV_RANGES 64

#define PCI_RANGE_BASE 0x0800

#define PCI_IO_ADDRESS_MASK 0xFFFFFFFCu    // IO BAR: bits[31:2] addr
#define PCI_MEM_ADDRESS_MASK 0xFFFFFFF0u   // MEM BAR: bits[31:4] addr
#define PCI_ROM_ADDRESS_ENABLE 0x00000001u // ROM BAR bit 0
#define PCI_ROM_ADDRESS_MASK 0xFFFFF800u   // ROM BAR: bits[31:11] addr

#include "SystemComponent.hpp"
#include <atomic>
#include <mutex>
#include <string>

/**
 * \brief Abstract base class for devices on the PCI-bus.
 **/
class CPCIDevice : public CSystemComponent {
public:
  CPCIDevice(class CConfigurator *cfg, class CSystem *c, int pcibus,
             int pcidev);
  ~CPCIDevice(void);
  virtual int SaveState(FILE *f);
  virtual int RestoreState(FILE *f);
  virtual void ResetPCI();
  virtual u64 ReadMem(int index, u64 address, int dsize);
  virtual void WriteMem(int index, u64 address, int dsize, u64 data);

  virtual u32 ReadMem_Legacy(int index, u32 address, int dsize);
  virtual void WriteMem_Legacy(int index, u32 address, int dsize, u32 data);

  virtual u32 ReadMem_Bar(int func, int bar, u32 address, int dsize);
  virtual void WriteMem_Bar(int func, int bar, u32 address, int dsize,
                            u32 data);

  u32 config_read(int func, u32 address, int dsize);
  void config_write(int func, u32 address, int dsize, u32 data);
  void record_config(int func, u32 address, int dsize, bool write, u32 value);

  virtual u32 config_read_custom(int func, u32 address, int dsize, u32 data) {
    return data;
  };
  virtual void config_write_custom(int func, u32 address, int dsize,
                                   u32 old_data, u32 new_data, u32 data){};
  void register_bar(int func, int bar, u32 data, u32 mask);
  /// Take the range of a BAR that no longer holds an address (written to
  /// zero, a ROM BAR with its enable clear, a reset) out of the address
  /// space. Left registered, it went on answering at its old address, and
  /// shadowed whatever the console placed there afterwards.
  void withdraw_bar(int func, int bar);

  /// Bus-master access to memory, issued by function `func` of this device.
  /// That function's Bus Master Enable governs it: with the bit clear a read
  /// returns all ones and a write is dropped (PCI 2.2 6.2.2).
  void do_pci_read(int func, u32 address, void *dest, size_t element_size,
                   size_t element_count);
  void do_pci_write(int func, u32 address, void *source, size_t element_size,
                    size_t element_count);

  /// Whether function `func` may master the bus: command bit 2 (Bus Master
  /// Enable) is set. When it is clear this counts the attempt and reports
  /// the first one (every tenfold count too with ALPHABOX_TRACE_BME).
  bool bus_master(int func, u32 address, bool write);

  /// How many times function `func` tried to master the bus with Bus Master
  /// Enable clear.
  u64 bme_clear_count(int func) const { return bme_clear_dma[func & 7]; }

  int pci_bus() const { return myPCIBus; }
  int pci_dev() const { return myPCIDev; }

  /// The PCI-PCI bridge this device sits behind, or nullptr on a hose's
  /// root bus. myPCIBus is always the hose (Pchip) number; the bus number
  /// a configuration cycle carries is the bridge's secondary bus.
  class CPCIBridge *upstream_bridge() const { return myBridge; }

  /// Where this device sits, as digits: the hose and the slot on the
  /// hose's root bus, two digits each ("0003" for pci0.3; a hose past 99
  /// takes three), then "B" and the slot on each bridge's secondary bus on
  /// the way down ("0003B02" for pci.2 behind a bridge in pci0.3). The same
  /// for a given place whatever else the machine holds: the SCSI adapters
  /// number their disks' serials with it (CDisk::get_serial).
  std::string place_digits() const;

  /// (Re)place the configuration-space windows at the current bus number:
  /// 0 on the root bus, the upstream bridge's secondary bus otherwise
  /// (unmapped while the firmware has not numbered it yet).
  void map_config_space();

protected:
  bool do_pci_interrupt(int func, bool asserted);
  /// The chipset interrupt input function `func`'s pin reaches, or -1.
  int interrupt_input(int func) const;
  void add_function(int func, u32 data[64], u32 mask[64]);
  void add_legacy_io(int id, u32 base, u32 length);
  void add_legacy_mem(int id, u32 base, u32 length);

  /// Place a range on this device's hose whatever bus the device sits on,
  /// because it is the machine that answers there on the card's behalf.
  /// An option ROM is the case that matters: the card offers it through
  /// its expansion ROM, and it is the firmware that leaves a copy in low
  /// memory -- which is why a PCI-PCI bridge in between never forwards
  /// those addresses, and why this must not go through one.
  void add_hose_io(int id, u32 base, u32 length);
  void add_hose_mem(int id, u32 base, u32 length);

  /// Where `base` on this device's bus lands in the hose's address space.
  /// A transparent bridge forwards an address unchanged, so this is the
  /// same wherever on the hose the device sits.
  u64 bus_address(bool is_io, u32 base) const;

  /// Place one of this device's ranges at `base` on the bus it lives on,
  /// or withdraw it with a length of 0. On a hose's root bus that is a
  /// range registered with the system; behind a bridge the range is the
  /// bridge's to forward, and is only reachable while one of its windows
  /// covers it. Returns the address the range would answer at on the hose,
  /// which a transparent bridge does not change.
  u64 map_range(int id, bool is_io, u32 base, u64 length);

  /// A type 1 (PCI-PCI bridge) header: two BARs, then bus numbers and
  /// forwarding windows instead of BARs 2-5, and the ROM BAR at 0x38.
  bool bridge_header(int func) const;

  std::atomic<u64> bme_clear_dma[8] = {};

  int myPCIBus;
  int myPCIDev;
  class CPCIBridge *myBridge = nullptr;

  u32 std_config_data[8][64];
  u32 std_config_mask[8][64];
  bool device_at[8];

  bool dev_range_is_io[MAX_DEV_RANGES];
  bool pci_range_is_io[8][8];
  /// Which BARs have a range registered (register_bar, withdraw_bar). Not
  /// in the state file: a restore registers them again from the BARs.
  bool pci_bar_mapped[8][8] = {};

  /// The PCI state structure contains all elements that need to be saved to the
  /// statefile.
  struct SPCI_state {
    u32 config_data[8][64];
    u32 config_mask[8][64];
  } pci_state;
};
#endif //! defined(__PCIDEVICE_H__)
