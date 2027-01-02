# Agy-ShLib (8 MB PSRAM Edition) — Waveshare RP2350-PiZero

Implementation of the architecture specified in [`../agy-shared-lib.md`](../agy-shared-lib.md) ([PDF](../agy-shared-lib.pdf)), [`../agy-sym-db.md`](../agy-sym-db.md) ([PDF](../agy-sym-db.pdf)) and [`../agy-spawn.md`](../agy-spawn.md) ([PDF](../agy-spawn.pdf)) on branch `agy-tlb-smmu-symdb-8.x` for **RP2350B with 16 MB QSPI Flash, 520 KB SRAM, and 8 MB QMI QSPI PSRAM** (CS GP47).

## How 8 MB PSRAM Is Used

| PSRAM Address Range | Size | Purpose |
|---|---:|---|
| `0x11000000`–`0x1107FFFF` | **512 KB** | 256 × 2 KB `libtlb_smmu` L2/L1/VMA page tables → full **256 MB VRAM window** (`0x60000000`–`0x6FFFFFFF`), **0 B SRAM L2 overhead** |
| `0x11080000`–`0x1117FFFF` | **1,024 KB** | **Tier 1 Dynamic PSRAM Pool** (`mem_mgr`): linker `sym_index`, 16-sector (8 KB) FAT32 LRU cache, chunked relocation scratch, and app spill heaps (`mem_tier::any` / `ext_pref`) |
| `0x11180000`–`0x111FFFFF` | **512 KB** | **Direct shared memory between apps** (`agy::shm`) |
| `0x11200000`–`0x117F7FFF` | **~5.97 MB** | **Tier-1 Fast Swap** (`TLB_PSRAM_SWAP_OFF = 0x200000`, DMA alias `0x15200000`, ~130 µs/page) cascading to 1 GB microSD Tier-2 cold swap (`TLB_SWAP_TIERED`) |
| `0x117F8000`–`0x117FFFFF` | **32 KB** | Swap bitmap (1 GB max combined PSRAM + SD swap), **0 B SRAM overhead** |

Because L2 tables (96 KB) and swap bitmap (32 KB) move off internal SRAM, **Tier 0 internal SRAM** keeps **392 KB on ARM (98 elastic 4 KB TLB frames) and 364 KB on RISC-V (91)** strictly for hot app objects, stacks, Adaptive SRAM Veneers, and QMI XIP-off Flash programming buffers (`sector_buf`).

The persistent per-ISA SD-card symbol database (**`agy::symdb::sym_db`** — `SYMA_A/B.IDX` + `SYMA.LOG` for ARM, `SYMR_A/B.IDX` + `SYMR.LOG` for RISC-V) indexes all defined non-local symbols across up to 256 `.lib`/`.elf` modules per ISA, runs fast single-pass in-RAM compaction in Tier 1 PSRAM, acts as last-resort symbol fallback in `agy::reloc`, and exposes interactive `symdb` shell commands (`status`, 30-line paged `dump`, `find`, `sync [--crc]`, `compact`, `rebuild`).

**Unix-Like Multi-App `spawn` & Direct Shared RAM IPC (`agy::shm`):** Background multi-app launcher (`spawn [-w]`, `wait`, `kill`, enhanced `ps`, `agy_should_stop()`) paired with a zero-trap Direct Shared RAM region (**2 KB** SRAM on non-PSRAM Pico 2; **0.5 MB / 512 KB** QMI PSRAM at `0x11180000` on PSRAM boards) exposing both flat (`agy_shm_base`/`size`) and POSIX-like named sub-segments (`agy_shm_open`/`close`/`unlink`), alongside `libtlb_smmu`'s virtual 1 MB SHM (`tlb_shm_*`), inspectable via `shm [rm <name>|clear]`, with example IPC apps `app_prod` + `app_cons`.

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

# Interactive UART0 shell directly at boot (skip auto-run demos and board tests)
cmake --preset agy-shell-arm   && cmake --build --preset agy-shell-arm
cmake --preset agy-shell-riscv && cmake --build --preset agy-shell-riscv
```

Or launch the interactive shell directly in QEMU without running the full test suite:

```sh
make -C agy-shlib/tests qemu-shell-psram  # 8 MB PSRAM Cortex-M33 interactive shell
make -C agy-shlib/tests qemu-shell        # SRAM-only Cortex-M33 interactive shell
```

Copy `build/agy-arm/sdcard/*` (`libdsp-arm.lib`, `app_alpha/beta/gamma-arm.elf`, `app_prod-arm.elf`, `app_cons-arm.elf`, plus the C++20 multi-library template/exception/µOS++ SMP modules `libbroker-arm.lib`, `libcompute-arm.lib`, `app_mt_cpp-arm.elf`, `app_mt_cpp2-arm.elf`) onto FAT32 Partition 1 and flash `build/agy-arm/agy-shlib-arm.elf`.

`sdcard/` also has `libcxx-arm.lib`, the standard C++ library (`std::vector`, `std::string`, `std::map`, ...), one copy for all apps. Copy it too if an app uses it: [`../cpp-agy.md`](../cpp-agy.md), section 5.5.

### 3. Run the Test on a Board

```sh
cmake --preset agy-arm -DAGY_BOARD_TEST=ON && cmake --build --preset agy-arm
```

The modules are inside this firmware: it writes them to the card, syncs `sym_db`, runs them and prints the result on UART0. RP2350-PiZero, 2 January 2027, 0 failed: ARM **65 passed**, RISC-V **64 passed**. All tests in tables: [`../cpp-agy.md`](../cpp-agy.md), section 12. Details, and the rules for libraries: [`../readme-agy-shared.md`](../readme-agy-shared.md), sections 4.3 and 8.1.
