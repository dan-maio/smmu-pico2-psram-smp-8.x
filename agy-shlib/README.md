# Agy-ShLib (8 MB PSRAM Edition) — Waveshare RP2350-PiZero

Implementation of the architecture specified in [`../agy-shared-lib.md`](../agy-shared-lib.md) ([PDF](../agy-shared-lib.pdf)) on branch `agy-tlb-smmu-shared-8.x` for **RP2350B with 16 MB QSPI Flash, 520 KB SRAM, and 8 MB QMI QSPI PSRAM** (CS GP47).

## How 8 MB PSRAM Is Used

| PSRAM Address Range | Size | Purpose |
|---|---:|---|
| `0x11000000`–`0x1107FFFF` | **512 KB** | 256 × 2 KB `libtlb_smmu` L2/L1/VMA page tables → full **256 MB VRAM window** (`0x60000000`–`0x6FFFFFFF`), **0 B SRAM L2 overhead** |
| `0x11080000`–`0x1117FFFF` | **1,024 KB** | **Tier 1 Dynamic PSRAM Pool** (`mem_mgr`): linker `sym_index`, 16-sector (8 KB) FAT32 LRU cache, chunked relocation scratch, and app spill heaps (`mem_tier::any` / `ext_pref`) |
| `0x11180000`–`0x117F7FFF` | **~6.47 MB** | **Tier-1 Fast Swap** (`TLB_PSRAM_SWAP_OFF = 0x180000`, DMA alias `0x15180000`, ~130 µs/page) cascading to 1 GB microSD Tier-2 cold swap (`TLB_SWAP_TIERED`) |
| `0x117F8000`–`0x117FFFFF` | **32 KB** | Swap bitmap (1 GB max combined PSRAM + SD swap), **0 B SRAM overhead** |

Because L2 tables (96 KB) and swap bitmap (32 KB) move off internal SRAM, **Tier 0 internal SRAM** keeps **360 KB on ARM (90 elastic 4 KB TLB frames) and 336 KB on RISC-V (84)** strictly for hot app objects, stacks, Adaptive SRAM Veneers, and QMI XIP-off Flash programming buffers (`sector_buf`).

## Quick Build & Test

### 1. Run Host + Real ARM/RISC-V `ET_REL` + 8 MB PSRAM Integration Suite

```sh
make -C agy-shlib/tests test
```

### 2. Build RP2350-PiZero 8 MB PSRAM Firmware & SD-Card Modules (`.lib` / `.elf`)

```sh
cd agy-shlib

# ARM Cortex-M33 SMP (16 MB Flash, 15.5 MB XIP Store, 8 MB PSRAM, 256 MB VRAM)
cmake --preset agy-arm && cmake --build --preset agy-arm

# RISC-V Hazard3 SMP (16 MB Flash, 15.5 MB XIP Store, 8 MB PSRAM, 256 MB VRAM)
cmake --preset agy-riscv && cmake --build --preset agy-riscv
```

Copy `build/agy-arm/sdcard/*` (`libdsp-arm.lib`, `app_alpha/beta/gamma-arm.elf`, plus the C++20 multi-library template/exception/µOS++ SMP modules `libbroker-arm.lib`, `libcompute-arm.lib`, `app_mt_cpp-arm.elf`, `app_mt_cpp2-arm.elf`) onto FAT32 Partition 1 and flash `build/agy-arm/agy-shlib-arm.elf`.

`sdcard/` also has `libcxx-arm.lib`, the standard C++ library (`std::vector`, `std::string`, `std::map`, ...), one copy for all apps. Copy it too if an app uses it: [`../cpp-agy.md`](../cpp-agy.md), section 5.5.

### 3. Run the Test on a Board

```sh
cmake --preset agy-arm -DAGY_BOARD_TEST=ON && cmake --build --preset agy-arm
```

The modules are inside this firmware: it writes them to the card, runs them and prints the result on UART0. RP2350-PiZero, 1 January 2027, 0 failed: ARM 39 passed, after a restart 40; RISC-V 38, then 39. All tests in tables: [`../cpp-agy.md`](../cpp-agy.md), section 12. Details, and the rules for libraries: [`../readme-agy-shared.md`](../readme-agy-shared.md), sections 4.3 and 8.1.
