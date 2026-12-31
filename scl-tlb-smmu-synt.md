---
title: "SCL, TLB, SMMU and the Linux-like OS: a loud-and-clear synthesis"
subtitle: "What each subsystem is for, where it lives, how it works, and its dimensions, measurements and hard limits in cortex-m33-pico2 (branch code-in-flash)"
date: "21 December 2026"
---

# How to read this document

This is a synthesis, not another design diary. It pulls the whole
`cortex-m33-pico2` tree (branch `code-in-flash`) into one picture:
the **TLB**, the **SMMU**, the **Linux-like OS layer**, and **SCL** (the
runtime ELF linker/loader), plus the memory and storage system they all use.

The four questions answered for each part are:

1. **What for / why does it exist?**
2. **Where is it in the code?**
3. **How does it work?**
4. **Where does its data live — Flash, SRAM, PSRAM or microSD — and what
   are its dimensions, measurements and limits?**

All numbers below are for the current board and build in this folder:
**Waveshare RP2350-PiZero**, RP2350B, 250 MHz, 520 KB SRAM, 16 MB QSPI
Flash, 8 MB QSPI PSRAM, microSD with FAT32 Partition 1 and a 1 GB raw-swap
Partition 2. Where older prose in the repository disagrees with the current
code, `os_config.json`, linker maps or built binaries, the code and the
build artifacts win; the main reconciliations are listed at the end.

> **In plain English — what this project does.**
> The RP2350 is a fast microcontroller with ordinary RAM (SRAM) and Flash,
> but no hardware unit that translates program addresses (an MMU) and no
> hardware SMMU. `libtlb_smmu` creates a *software* memory manager: a
> protected “fake memory” range is set aside, every access to it makes the
> CPU stop and ask the library to do the load/store, and the library keeps
> the real data in 4 KB pieces of SRAM, moving cold pieces to PSRAM and
> then to the microSD card when SRAM is full. On top of that, µOS++ provides
> threads and scheduling, and `main.cpp` provides a small Unix-like shell
> that can load relocatable `.elf` applications from the SD card, link
> them at the right addresses, and run them. Both ARM and RISC-V programs
> can run: the OS boots as one ISA, and can hot-switch Core 1 to the other
> ISA for guest apps. Throughout this document, **plain-English notes**
> like this one explain the jargon at the point where it is used.

## The system in one page

- **The RP2350 has no hardware MMU and no hardware SMMU.** `libtlb_smmu`
  supplies a software MMU: a hardware-protected trap window, a 2-level page
  table, a software translation cache (the “Soft-TLB”), page-in/page-out
  and a POSIX-style virtual-memory API.
- **VRAM is a view, not a memory chip.** The 256 MB virtual window
  `0x60000000`–`0x6FFFFFFF` is backed by 4 KB pages that are alive only in
  **SRAM frames**. Cold pages are saved to **PSRAM** and, if that tier is
  full, to **microSD**. Code never executes from VRAM.
- **µOS++ IIIe SMP is the real-time kernel underneath.** It provides two
  cores, threads, scheduler, mutexes and an SMP ready list. The RP2350's
  second core can be hot-switched between the Arm and RISC-V sockets.
- **`tests/rp2350-unix-lite/main.cpp` is the Unix-like OS layer.** It adds
  the shell, process table and lifecycle, FAT32 file access, terminals,
  shared memory, the flash app store, the µOS++ API for apps and the
  per-process C/C++ runtime. It is a Unix-like environment, not a Linux
  kernel and not binary-compatible with Linux ELF executables.
- **One source builds two roots.** The ARM root runs both cores as
  Cortex-M33; the RISC-V root runs both cores as Hazard3. An app of the
  other ISA runs as a guest on Core 1 under a small supervisor: `rv_sup`
  on the ARM root or `arm_sup` on the RISC-V root.
- **Every app is an ELF relocatable object (`ET_REL`), not a linked
  executable.** Every library is also an `ET_REL` `.lib` file. **SCL's
  `scl::reloc`** measures, places, resolves, relocates, sorts unwind
  tables and streams linked code and exports into the flash app store at
  `exec` time.
- **Flash (16 MB)** holds the kernel image, the RISC-V guest C++ runtime
  at `0x103F0000`, and the **12 MB app store** at `0x10400000` (cached
  app/library code, library-file copies, data files, two directory
  copies).
- **SRAM (520 KB)** holds the hot MMU engine, kernel data/stacks/heap,
  the process table, guest supervisor/mailbox, and one **shared arena**
  (388 KB ARM / 344 KB RISC-V) divided at run time between TLB frames and
  the variable-size process pool.
- **PSRAM (8 MB)** holds the 512 KB L2 page-table pool, the 512 KB app
  area (temporary link workspace in its first half, 256 KB `Cache
  Data` in its second half), a runtime pool of eight 64 KB library data
  windows (512 KB `lib_area_kb` / 64 KB `lib_window_kb`), a 1 MB PSRAM
  heap on the ARM root only, and the fast swap tier (5.5 / 6.5 MB; before
  the top 32 KB swap bitmap is reserved).
- **microSD** holds the apps, libraries and user files on FAT32 Partition
  1, and the 1 GB cold-swap raw partition on Partition 2.
- **Two kinds of shared library exist.** Ordinary shared libraries are
  linked once per process slot into flash (`FK_LIBUNIT`), with globals in
  that process's dynamically allocated 64 KB PSRAM window (one copy per
  live slot, up to `MAX_PROC_SLOTS = 16`). A self-contained
  library marked `.unix_share` becomes one global `FK_LIBSHARE` entry per
  ISA: one flash code copy and data template, with private copy-on-write
  data at fixed VRAM addresses in `0x6F000000`–`0x6FEFFFFF`. That uses the
  SMMU trap mechanism, so every writable library-global access is slow and
  trapped; it is deliberately opt-in for cold, state-light libraries.

## Words used below

| Word | Meaning here |
|---|---|
| **Root** | The ISA the kernel image runs on most of the time: ARM root (2 × Cortex-M33) or RISC-V root (2 × Hazard3) |
| **Native app** | An app whose ISA matches the root; µOS++ runs it as normal threads on either core |
| **Guest app** | An app of the other ISA; it runs only on Core 1 under the guest supervisor |
| **VRAM** | The 256 MB trapped virtual window `0x60000000`–`0x6FFFFFFF` |
| **PSRAM** | External 8 MB QSPI pseudo-static RAM at cached `0x11000000` / uncached `0x15000000` |
| **XIP** | Execute In Place: code runs directly from QSPI Flash through its cache |
| **Page / frame** | 4 KB virtual page / 4 KB physical SRAM frame holding it |
| **VMA** | Virtual Memory Area descriptor: one mapped virtual range with protection and source |
| **PTE** | Page Table Entry: 8 bytes in an L2 page table |
| **ASID** | Address-Space ID: 16-bit tag distinguishing processes in the TLB and page tables |
| **Soft-TLB** | The software translation cache, two cores × (16 sets × 2 ways) |
| **SMMU** | Here, the software memory-management unit in `libtlb_smmu`; **not** Arm hardware SMMU |
| **ET_REL** | Relocatable ELF object produced by the compiler and partial link `-r` |
| **Slot** | One of the process-table entries (OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16`, `max_procs` optional cap default 0; descriptors from the SRAM pool); not a fixed memory partition |
| **Extent** | One 4 KB-aligned block in the 12 MB flash app store |
| **`FK_*`** | Flash-store entry kind: app, data file, per-slot library unit, library file copy, global fixed-VA library |
| **vmem / virtual memory** | The 256 MB range of *fake* addresses `0x60000000`–`0x6FFFFFFF` that every process sees. Programs use these addresses; the OS maps each 4 KB page to a real SRAM frame (or swap). `vmem-arm.elf` / `vmem-riscv.elf` are the stock stress apps that touch a large VRAM working set to exercise swapping. |
| **Page table / PTE** | A table recording, for each virtual page, where its data is: an SRAM frame, a swap slot, or “not mapped yet”. A **PTE** (Page Table Entry) is one 8-byte row of that table. |
| **Swap page / swap slot** | A 4 KB copy of a dirty VRAM page stored outside SRAM: first in PSRAM fast swap, then in a raw slot on microSD Partition 2. A swap **slot** is one numbered parking place for one page. |
| **Swap bitmap** | A tiny array of **bits**, one bit per 4 KB swap slot: 1 = slot is occupied, 0 = free. It records allocation only; the actual page data is in PSRAM/SD. |
| **CPU vs DMA** | **CPU** is the program executing load/store instructions; **DMA** is a separate hardware copy engine that moves bytes without CPU instructions. On this board PSRAM swap pages are copied by DMA (channel 0); the CPU uses the cached PSRAM alias for ordinary reads/writes. |
| **Shared region** | A virtual range mapped at the same address in more than one process. Named **SHM** at `0x6FF00000`–`0x6FFFFFFF` is truly shared (same physical pages, writes visible to all). The fixed-VA library window at `0x6F000000`–`0x6FEFFFFF` uses the same **virtual** address in every process but each process gets private copy-on-write pages. |
| **Copy-on-write (CoW)** | Sharing one read-only page/template until someone writes. The first writer gets a private copy; later writes stay private. |
| **Cache Data** | The last 256 KB of the PSRAM app area, where cached apps' writable globals live. It is ordinary writable RAM, separate from the flash code cache. |

> **In plain English — “bitmap”, “region”, “frame”, “slot”.**
> A **bitmap** is just a row of on/off bits; here each bit answers one
> yes/no question (“is this 4 KB swap slot in use?”). A **region** is a
> named range of addresses (e.g. the fixed library window or the SHM
> window). A **frame** is a real 4 KB physical SRAM block. A **slot** is a
> numbered entry in a table — process slot, library slot, or swap slot —
> and the context says which table. **vmem** is short for virtual memory,
> the software-managed address space described above.

# 1. Hardware and fixed platform numbers

| Item | Value | Why it matters |
|---|---|---|
| Board | Waveshare RP2350-PiZero (RP2350B) | Target board |
| Cores | 2 sockets, each {Cortex-M33 with FPU, Hazard3 RV32} | One root ISA on both cores; other ISA available on Core 1 after reset |
| Clock | 250 MHz (`SYS_KHZ = 250000`) | CPU, UART, timers and bus dividers |
| SRAM | 520 KB at `0x20000000` | Hot frames, pool, tables, stacks, heap; top 8 KB unused |
| QSPI Flash | 16 MB at `0x10000000` | Kernel XIP image + 12 MB app store + `rv_sup_xip` slot |
| QSPI PSRAM | 8 MB: APS6404 on GP47, cached `0x11000000`, uncached `0x15000000` | Tables, app area, library windows, ARM heap, fast swap |
| QSPI clocks | Flash 50 MHz; PSRAM auto-tuned 125 MHz | One 16 KB XIP cache is shared by Flash and PSRAM reads |
| microSD | GP30 = CLK, GP31 = CMD/MOSI, GP40 = DAT0/MISO, GP41–43 = DAT1–3/CS | Hardware `SPI1` default at 41.66 MHz; optional PIO0 4-bit SDIO |
| Serial | UART0 GPIO0/1, 115200 8N1 through XV-Link CMSIS-DAP probe | One terminal wire shared by shell + up to 8 app windows |
| LED | GP5 flickers during SD activity | Visual signal that cold swap / SD access is happening |
| Virtual window | 256 MB at `0x60000000`–`0x6FFFFFFF` | Per-process private range plus shared regions |

## 1.1 SRAM: 520 KB total, lower 512 KB used

| Region | ARM root | RISC-V root | Purpose |
|---|---:|---:|---|
| `.data` + hot MMU code + `.psram_ram` + pad to `0x20007000` | 28,672 B (`.data` 27,248 B) | 32 KB, to `0x20008000` (32,260 B used, with the kernel's trap entry) | `.data`, hot `libtlb_smmu` code, PSRAM init and SRAM flash writer; `libtlb_smmu` code is copied to zero-wait SRAM |
| `s_sram` shared arena | 397,312 B = 388 KB (97 × 4 KB) | 352,256 B = 344 KB (86 × 4 KB) | TLB frames + process pool; pool can take all but the 64 KB floor |
| other `.bss` before process table | 9,072 B | included in `.bss` | guest-proxy stack 4 KB, spin stack 2 KB, scan/area tables |
| `s_procs[MAX_PROC_SLOTS]` pointer table + pool descriptors | 64 B table at `0x2006A370`; descriptors (`~900 B` each) allocated from `s_sram` pool per live process | 64 B table at `0x2000CBE4`; descriptors from pool | Descriptor pool: ~896 B ARM / ~848 B RISC-V each, freed on reap; VRAM tables in PSRAM allocated lazily |
| other `.bss` after process table | ~28.1 KB (incl. pool/area block tables, `tlb_g`, stacks, cache/store state) | included in `.bss` | `tlb_g` ~7.9 KB, Core 1/shell stacks, SHM table, block tables, cache/store state, loader state |
| µOS++ heap | 32,768 B at `0x200716E8`–`0x200796E8` (peak ~30.3 KB) | 49,456 B (`0x2006DED0`–`0x2007A000`, 12 KB main-thread stack from it; peak 48,748 B) | Thread stacks and kernel `new`; RISC-V link asserts ≥ 48 KB |
| boot stack / irq stack | 8,192 B boot stack (`0x200796E8`–`0x2007B6E8`) | 8 KB irq + 8 KB boot = 16 KB (`0x20069ED0`–`0x2006DED0`) | Fixed stacks |
| spare before top reserve | ~2,328 B to `0x2007C000` | none separately; heap is the remainder | Limited room for enlarging pool/frames |
| top reserve | 16 KB `0x2007C000`–`0x20080000`: `rv_sup` 8 KB slot (uses 6,144 B), 4 KB gap, mailbox 1 KB at `0x2007F000`, 3 KB guest stack | 24 KB `0x2007A000`–`0x20080000`: `arm_sup` 20 KB slot (uses 20,220 B), mailbox 1 KB, 3 KB guest stack | Guest supervisor and Core 0↔Core 1 RPC |
| top 8 KB | `0x20080000`–`0x20081FFF` unused | same | untouched |

![SRAM map: ARM and RISC-V roots](docs/figures/mem-sram.svg){width=100%}

> **In plain English — why SRAM is split into an “arena” and a “pool”.**
> Everything in the table is in the same physical SRAM chip, but only
> some of it is fixed forever. The kernel `.data`, page-table pool, cache
> state and stacks are ordinary static memory. The **`s_sram` arena** is a
> clever shared region: at boot, when no app is running, all 388 KB (or
> 344 KB; 388 KB / 344 KB) acts as 4 KB TLB page frames; when apps need heap or stack
> memory, the process pool borrows whole 4 KB pages from the TLB down to
> a guaranteed **64 KB floor**. The line between “TLB frame memory” and
> “process memory” therefore moves at run time; the total is fixed.
>
> A **heap** is where `malloc`/`new` gets memory; a **stack** holds local
> variables and call frames. A stack cannot move or grow in place because
> SRAM has no address translation. **Link headroom** is the unused gap
> after the kernel's static data, before the reserved top-of-SRAM area;
> a new static array has to fit in that gap.

## 1.2 PSRAM: 8 MB mapped in two aliases

The cached alias `0x11000000`–`0x117FFFFF` is used by the CPU for page
tables, app globals, library windows and heap. The uncached alias
`0x15000000`–`0x157FFFFF` is used by DMA for the swap tier.

| PSRAM offset | Size | Cached address | Uncached / DMA address | Use |
|---:|---:|---|---|---|
| 0–512 KB | 512 KB | `0x11000000` | — | L2 page-table pool: 256 tables × 2 KB (covers full 256 MB) |
| 512 KB–1 MB | 512 KB | `0x11080000` | — | App area: first 256 KB = temporary stream workspace; last 256 KB = `Cache Data` (globals blocks of up to 48 cached apps) |
| 1–1.5 MB | 512 KB | `0x11100000` | — | Library data windows: runtime pool of 8 × 64 KB by default (allocated only for library-using processes; header + per-slot library globals) |
| 1.5–2.5 MB | 1 MB | `0x11180000` | — | ARM root only: PSRAM heap where native app heaps grow; RISC-V root keeps it as swap |
| 2.5–8 MB (ARM) | 5.5 MB nominal | `0x11280000` | `0x15280000` | ARM PSRAM fast-swap tier (actual usable slots after top bitmap: 1,400 × 4 KB) |
| 1.5–8 MB (RISC-V) | 6.5 MB nominal | `0x11180000` | `0x15180000` | RISC-V PSRAM fast-swap tier (actual usable slots after top bitmap: 1,656 × 4 KB) |
| top of PSRAM | up to 32 KB | top of `0x11000000` range | — | Swap bitmap, sized at boot (32 KB for 1 GB / 262,144 slots); the PSRAM swap backend gives up this many bytes |

> **In plain English — the two PSRAM addresses are two doors to one chip.**
> `0x11000000` and `0x15000000` are not two chips or two 8 MB zones; they
> are two hardware aliases to the **same physical APS6404 PSRAM**. An
> access through `0x11000000` goes through the RP2350's 16 KB cache
> (shared with Flash XIP); an access through `0x15000000` bypasses that
> cache and goes straight to QMI. The CPU uses the cached door for page
> tables, globals, library windows and heap. DMA channel 0 uses the
> uncached door for 4 KB swap-page copies because DMA bypasses the CPU
> cache: using the cached alias would need cache clean/invalidate around
> every transfer and would pollute the shared XIP cache. The two aliases
> are kept on disjoint PSRAM offsets, so the same byte is never touched
> through both paths at the same time.
>
> A **swap page** is one 4 KB dirty VRAM page saved in PSRAM (or later on
> SD). The **swap bitmap** does not hold page data; it is only one bit per
> 4 KB swap slot saying whether that slot is free (0) or occupied (1).
> The allocator scans the fast PSRAM bits first, then spills to SD. The
> 32 KB bitmap itself sits at the very top of PSRAM and therefore takes
> 32 KB away from the usable fast-swap region.

**Swap-bitmap nuance.** Earlier documentation rounded the fast tier to
5.5 MB / 1,408 slots (ARM) and 6.5 MB / 1,664 slots (RISC-V); those figures
are superseded here. The code places the boot-sized swap bitmap at the top
of PSRAM and subtracts its bytes from the PSRAM swap backend: with the full
1 GB partition the bitmap is 32 KB, so the exact fast backends are 5.5 MiB − 32 KiB = **1,400** 4 KB slots on ARM
and 6.5 MiB − 32 KiB = **1,656** slots on RISC-V. Use 1,400/1,656 as the
exact code result for the current full-size card.

![PSRAM map](docs/figures/mem-psram.svg){width=100%}

## 1.3 Flash: 16 MB, kernel XIP + 12 MB app store

| Flash range | Size / end | Use |
|---|---|---|
| `0x10000000`–`0x10269fe0` (ARM) / `0x1027d5c8` (RISC-V) | ~2.41 MB ARM with the 108-file `--all` build | Kernel image: vectors, `IMAGE_DEF`, OS text/rodata, µOS++ export table, embedded seed arrays for built-in apps/libraries |
| up to `0x103F0000` | 64 KB slot | ARM root: `rv_sup_xip` = RISC-V guest C++ runtime (libsupc++ + DWARF unwinder), **38,320 B used** |
| `0x10400000`–`0x10404000` | 16 KB | App-store directory copy 0 (256 × 64 B slots; slot 0 is the superblock, 255 usable entries) |
| `0x10404000`–`0x10408000` | 16 KB | App-store directory copy 1 (alternate copy; newer valid generation wins) |
| `0x10408000`–`0x10FFF000` | ~11.97 MB | Extents: 4 KB aligned, first-fit; cached app/library code, initial globals templates, raw `.lib` copies, data files |
| `0x10FFF000`–`0x11000000` | 4 KB | Last flash sector: writer scratch/test sector |

Flash code executes XIP through the shared 16 KB XIP cache. Cache misses
erase and program flash through the SRAM-resident flash writer; Core 1 is
parked while XIP is off, and an erase can take tens of milliseconds
(measured up to about **81 ms** for one sector). The writer cleans the XIP
cache, saves QMI Flash+PSRAM settings, uses boot-ROM erase/program calls,
restores settings and re-enters XIP through a boot-RAM stub.

![Flash map](docs/figures/mem-flash.svg){width=100%}

> **In plain English — XIP, app store, directory, extent, superblock.**
> **XIP** (execute in place) means the CPU fetches instructions directly
> from QSPI Flash through a small 16 KB cache; code does not need a copy
> in SRAM. Flash can only be erased in 4 KB sectors and programmed in
> 256 B pages, and wears out after many writes, so the OS writes it
> rarely and carefully.
>
> The **app store** is a reserved slice of Flash used as a persistent
> cache (and, on the upstream board, a data store). Cached linked code
> lives in a contiguous 4 KB-aligned **extent** of flash sectors. The
> first sector of the extent has a small **header** describing the code,
> initial globals, entry point, constructors and CRCs. The **directory**
> is the index of all extents: two 16 KB copies are kept so a power cut
> while writing one leaves a valid copy. Each copy is 256 slots of 64
> bytes; slot 0 is the **superblock** (generation number + checksum of
> each of the copy's four sectors), slots 1–255 are entries. A **CRC32**
> is a checksum; if sectors/entry bytes do not match it, the copy is
> considered torn/invalid and ignored. **Seed arrays** are the built-in
> app/library binaries compiled into the kernel image; boot copies them
> out to the SD card's FAT32 filesystem so they behave like ordinary SD
> files.

## 1.4 microSD: two partitions

| Partition | Type | Use | Access details |
|---|---|---|---|
| Partition 1 | FAT32 (`RP2350DATA`) | Apps `*-arm.elf` / `*-riscv.elf`, libraries `*-arm.lib` / `*-riscv.lib`, user files, flash-data source files | Long file names up to 63 chars (`FAT32_NAME_MAX = 64`); SPI1 default 41.66 MHz, optional PIO0 4-bit SDIO 41.66 MHz; MBR-discovered |
| Partition 2 | raw Linux-swap type `0x82`, 1 GB default (16–1024 MB script range) | Cold VRAM swap pages | First/last 64 KB cleaned at boot; top 256 KB reserved for persistent demo data; 4 KB page = 8 consecutive sectors in one multi-block transaction |

The two SD partitions and the QSPI Flash/PSRAM are independent buses. SD
traffic locks the shared TLB/SD port lock so File I/O and swap do not
corrupt each other.

![SD card layout](docs/figures/sd-layout.svg){width=100%}

> **In plain English — filesystem vs raw swap, and what the bitmap is for.**
> Partition 1 is a normal FAT32 filesystem: you can read/write `.elf`,
> `.lib` and user files with a PC card reader. Partition 2 is **not** a
> filesystem; it is one big raw parking lot for 4 KB pages evicted from
> SRAM. The OS finds it from the MBR (the small partition table in sector
> 0) and never mounts it. A **swap slot** is one 4 KB parking space in
> that partition; the **swap bitmap** in PSRAM has one bit per slot (0 =
> free, 1 = used). At boot the OS clears the bitmap and scrubs the first
> and last 64 KB of Partition 2, so old contents are never trusted.
> If Partition 2 is missing, the OS still boots and runs with only the
> resident SRAM frames. The card's FAT32 filesystem and the raw swap
> partition share the same SD card and SPI pins, so the driver serializes
> file I/O and swap accesses.

# 2. Module A — TLB: the fast translation cache

## 2.1 What for / why

The CPU has no hardware page-table walker. Every VRAM access already
traps into software. A complete 2-level walk through tables stored in
PSRAM costs roughly **4 µs** per trapped access; a hit in a small
software cache costs about **2.1 µs**. The TLB exists to avoid walking
the page tables on every access and to make repeated accesses to the same
virtual page much cheaper.

It is a **software TLB**, not a hardware TLB. Its arrays are ordinary SRAM
data structures consulted by the fault handler after the hardware
MPU/PMP has already trapped the instruction.

> **In plain English — what a translation cache is.**
> A program asks for a **virtual address** (a page number in its fake
> memory). The real data sits in a 4 KB **SRAM frame**. Walking a table
> to find that frame takes time, so the core keeps a small cheat sheet of
> recent answers: `(which process, which virtual page) → which SRAM frame`.
> That cheat sheet is the **TLB**. A **hit** means the answer is already on
> the cheat sheet; a **miss** means walk the page table and add the answer.
> Because the table is in ordinary SRAM, the fault handler can search it
> in C; no hardware lookup unit is involved.

## 2.2 Where it is

| Piece | Source | Where it lives |
|---|---|---|
| Soft-TLB entries and per-core arrays | `tlb_smmu/src/tlb_core.c`, `tlb_smmu/src/tlb_internal.h` | Inside `tlb_g` in SRAM (~7.9 KB total for TLB state) |
| TLB lookup / insert / shootdown | `tlb_lookup_l`, `tlb_insert_l`, `tlb_shootdown_page_l`, `tlb_flush_*` in `tlb_core.c` | Hot `libtlb_smmu` code copied to SRAM by linker script |
| Frame metadata and lending | `tlb_frame_meta_t`, `tlb_frames_lend`, `tlb_frames_return` in `tlb_core.c` | SRAM metadata + SRAM arena frames |
| Page tables (the data the TLB caches) | `tlb_core.c`, `tlb_vma.c` | L1/VMA/L2 tables all in PSRAM table pool (512 KB) |
| Page data | `tlb_core.c` | SRAM arena frames; swapped to PSRAM/SD when evicted |

## 2.3 How it works

- **Geometry:** each core has **16 sets × 2 ways = 32 entries**.
- **Tag:** `((ASID << 16) | VPN)`; a hit also stores the PTE pointer, the
  4 KB SRAM frame base, owner ASID and effective protection.
- **Set index:** `set = (VPN ^ (VPN >> 4) ^ ASID) & 15`.
- **Context switches:** each process gets a unique 16-bit ASID, so a
  thread switch does not flush the TLB.
- **Hit:** the handler gets the frame pointer and emulates the access
  (about **2.12 µs** measured on the board).
- **Miss:** the SMMU page-table walk finds/creates the PTE, brings the
  page into an SRAM frame, then inserts the entry into the TLB.
- **Shootdown:** any PTE/TLB mutation takes RP2350 **SIO spinlock 31**
  and clears stale entries in **both cores'** SRAM TLB arrays directly —
  zero IPI. Global ASID-0 entries are found by scanning all sets.
- **Invalidation:** page unmap/protect, Clock-LRU eviction and process
  destruction clear matching entries; process exit flushes the ASID.
- **Thread binding:** a small table in `rp2350_uos_smp*.cpp` maps each
  µOS++ thread to its `tlb_space_t`; default capacity is
  `MAX_PROC_SLOTS × (2 + uos_threads_per_proc) = 16 × 4 = 64` binds
  (configure caps at 64).

> **In plain English — ASID and shootdown.**
> The **ASID** is the process's tag on each cheat-sheet line. Without it,
> two processes using the same virtual address could accidentally use each
> other's cached frame. A **shootdown** means “erase stale cheat-sheet
> lines when a page moves or its permissions change”. Because both cores'
> cheat sheets are plain SRAM arrays, the core making the change writes
> over the other core's entries directly while holding a hardware
> spinlock (a tiny lock that only one core can hold at a time). That is
> why there is **zero IPI**: no inter-processor interrupt message is sent.

## 2.4 Dimensions, measurements and limits

| Item | Value |
|---|---:|
| Entries per core | 32 (16 sets × 2 ways) |
| Cores | 2 |
| Tag width | 16-bit ASID + 16-bit VPN |
| Maximum address-space descriptors (`TLB_MAX_SPACES`) | 16 (including global space tracking) |
| Processes (`max_procs`) | dynamic OS-decided admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0; descriptors from SRAM pool) |
| Thread-to-space binds (`TLB_MAX_THREAD_BINDS`) | 64 (`MAX_PROC_SLOTS × (2 + uos_threads_per_proc)`; checked on bind) |
| SRAM frames capacity compile-time (`TLB_MAX_FRAMES`) | 512 |
| Actual arena frames at boot | 97 ARM / 86 RISC-V (388 / 344 KB) |
| TLB minimum kept (`frames_min_kb`) | 64 KB = 16 frames |
| Pool maximum after floor | 324 KB ARM / 280 KB RISC-V |
| Measured Soft-TLB hit | **~2.12 µs** |
| Measured/full page-walk cost | **~4 µs** (PSRAM table walk) |
| Cross-core shootdown | Direct SRAM invalidation under SIO spinlock 31; no IPI |

# 3. Module B — SMMU: trap window, page tables, POSIX VM and swap

## 3.1 What for / why

The name “SMMU” here means the **software memory-management subsystem**
inside `libtlb_smmu`, not an Arm hardware System MMU. It gives the
RP2350 what its hardware lacks:

1. a 256 MB **virtual address window** per process;
2. **isolation** between apps through separate page tables and ASIDs;
3. **demand paging** from zero pages, flash files, PSRAM or SD;
4. **copy-on-write** private pages from shared templates;
5. a **POSIX-like API** (`mmap`, `munmap`, `mprotect`, `msync`,
   `madvise`, `vmalloc`, `vfree`) and named shared memory;
6. a **fixed-VA window** used by SMMU-aliased globally shared libraries;
7. a 3-tier physical memory hierarchy: SRAM frames → PSRAM fast swap →
   microSD cold swap.

> **In plain English — virtual memory and trapping.**
> Programs use **virtual addresses** (`0x60000000` and above). Those
> addresses are not physical RAM; they are page numbers in a per-process
> map. The OS's page tables say for each page: “currently in SRAM frame
> F”, “saved in swap slot S”, or “untouched (return zeros)”. This gives
> every process a large, isolated address space, while the real data
> moves between SRAM, PSRAM and SD as needed.
>
> The RP2350 lacks a hardware page-table walker, so the OS marks the whole
> window “forbidden” using the MPU/PMP. When the program touches it, the
> CPU **traps** into the fault handler instead of doing the access. The
> handler decodes the instruction, finds the real SRAM frame, performs the
> load/store itself, skips the instruction and returns — that is
> **emulation**. The program never knows, except for the ~2 µs cost.
> Ordinary SRAM/Flash accesses outside the window do not trap and run at
> full speed.

## 3.2 Where it is

| Piece | Source file(s) | Notes |
|---|---|---|
| Core state, Soft-TLB, page tables, frame allocator, Clock-LRU, swap allocator | `tlb_smmu/src/tlb_core.c` | `tlb_g` is ~7,932 B in SRAM |
| VMA list and `mmap`/`munmap`/`mprotect`/`vmalloc` | `tlb_smmu/src/tlb_vma.c` | Tables allocated from PSRAM pool |
| Named POSIX shared memory | `tlb_smmu/src/tlb_shm.c` | 16-slot table `s_shm` in SRAM; data in SRAM frames / swap |
| Public headers | `tlb_smmu/include/tlb_smmu/tlb_smmu.h`, `posix.h`, `backend.h`, `port.h`, `uos_smp.h` | Types, flags, limits |
| ARM fault entry and decoder | `tlb_smmu/src/tlb_fault_m33.S`, `tlb_emulate.c` | Thumb-2 / VFP / exclusive emulation |
| RISC-V fault decoder | `tlb_smmu/src/tlb_emulate_rv.c` | RV32I/C/A load/store/AMO emulation |
| Trap window hardware setup | `tlb_smmu/src/tlb_mpu.c` (ARMv8-M MPU), `tlb_smmu/src/tlb_pmp_rv.c` (PMP) | Installed on both cores |
| Platform port, PSRAM bring-up, QMI tuning, binding, initialization | `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp` | Sets up PSRAM, swap bitmap, backends, TLB init |
| Swap backends | `backend_memory.c` (PSRAM/DMA), `backend_sdcard.cpp` (SPI1 SD), `backend_sdio_pio.cpp` (PIO0 4-bit SDIO), `backend_tiered.c` | Fast PSRAM tier in front of SD |
| Flash writer used by apps/store | `tlb_smmu/src/ports/flash_rp2350.cpp` | SRAM-resident XIP-off writer, QMI save/restore |

## 3.3 How it works

### 3.3.1 Hardware trap

- **ARM root:** two overlapping ARMv8-M MPU regions cover the whole window
  with `XN=1, AP=00`. A load, store, FPU access or exclusive access raises
  a synchronous **MemManage** fault before reaching the bus.
- **RISC-V root:** a NAPOT PMP entry (not locked; `PMPCFGM0` applies it to M-mode
  too) marks the window No-Access; accesses raise load/store access faults (`mcause = 5` or `7`).
- **Guests:** the guest supervisor sets the same trap window on Core 1.
  When a guest app touches VRAM, the supervisor decodes the instruction
  and sends a mailbox request to the Core 0 proxy; Core 0 performs the
  same translation and access.

### 3.3.2 Fault path in order

1. Trap entry saves registers (and FPU registers when needed on ARM) and
   calls the dispatch routine.
2. The instruction is decoded: virtual address, access size, read/write,
   registers, PC; the current thread's `tlb_space_t` (ASID) is found.
3. The TLB is checked. A hit gives the SRAM frame pointer; emulate the
   instruction, advance PC and return.
4. On a miss, the handler walks **L1 → L2** page tables. The L1 table
   (256 entries, 1 MB per entry), VMA table and L2 table (256 PTEs, 2 KB)
   all come as 2 KB slots from the shared PSRAM table pool, allocated on
   demand.
5. If the PTE is `SWAPPED`, the page is read back from the tiered swap
   backend into a free/lent SRAM frame. If it is `ANON`, zero it. If it is
   `DIRECT`/`COW`, copy from the direct source (flash template, `.vram_data`,
   or file) and mark CoW. A write to a private read-only/direct page turns
   it into a private anonymous page.
6. If no frame is free, **Clock-LRU** sweeps reference bits; a dirty victim
   is written to PSRAM swap or, when that is full, to SD; a clean direct
   page is simply dropped.
7. The handler installs the TLB entry, performs the access in the SRAM
   frame, advances PC and returns. Unaligned cross-page accesses are split
   into two page operations.

> **In plain English — page table walk, swap in/out, Clock-LRU.**
> To translate one virtual page, the handler follows **L1 → L2**: the L1
> table points to an L2 table for a 1 MB chunk, and the L2 entry (PTE)
> says whether the page is in SRAM, saved in swap, or backed by a Flash
> file/template. If it is in swap, “swap in” copies the saved 4 KB page
> back into an SRAM frame. If SRAM is full, **Clock-LRU** scans frame
> reference bits, gives recently used pages a second chance, and picks a
> victim. A dirty victim is copied out (“swap out”) to PSRAM or SD; a
> clean victim can simply be dropped because it can be re-read from its
> Flash source. **Copy-on-write** means a read-only shared/flash page is
> shared until someone writes; the writer gets a private copy, which can
> then be swapped like ordinary memory.

### 3.3.3 Page-table geometry and address-space regions

```text
32-bit VA: [31:28] 0x6 | [27:20] L1 index | [19:12] L2 index | [11:0] offset
VPN = (VA - 0x60000000) >> 12   (16 bits = 65,536 pages)
L1  = VPN >> 8                  (one 1 MB region per entry)
L2  = VPN & 0xFF                (one 4 KB page per PTE)
```

| Virtual range | Size | Role |
|---|---:|---|
| `0x60000000`–`0x6EFFFFFF` | 240 MB | Automatic per-process virtual range (`mmap`, `vmalloc`, `.vram_bss`) |
| `0x6F000000`–`0x6FEFFFFF` | 15 MB | Fixed-VA shared-library data window (`TLB_LIB_FIXED_BASE/SIZE`, `TLB_MAP_LIB`); page `0x6F000000` is each process's `__unix_sys` word, library data starts at `0x6F001000` |
| `0x6FF00000`–`0x6FFFFFFF` | 1 MB | Global named shared memory (ASID 0, visible to all processes/ISAs) |
| **Total** | **256 MB** | One VRAM window |

- **L1 table:** 1.5 KB payload in a 2 KB PSRAM table, 256 entries.
- **L2 table:** 2 KB = 256 × 8-byte PTEs. The pool has 256 such tables
  (512 KB PSRAM); each table covers 1 MB. A space that never touches VRAM
  costs only its 16-byte `tlb_space_t` pointers until first map/fault.
- **VMA table:** also one 2 KB PSRAM table, holding up to **85 VMAs** per
  address space (`TLB_MAX_VMAS`). A lookup scans only up to the highest
  used index.
- **PTE fields:** `VALID`, `PRESENT`, `READ`, `WRITE`, `DIRTY`, `ACCESSED`,
  `SWAPPED`, `COW`; source kind (`ANON`, `DIRECT`, `BACKEND`); frame index
  0..31-style index into the configured frame area (capacity 512 max);
  backing slot or source offset.

> **In plain English — virtual address vs physical frame, and why tables
> are allocated on demand.**
> A **virtual address** is what the program prints or computes; a **frame**
> is the actual 4 KB block of SRAM holding the bytes. The page table is
> the translator. L1 has one entry per 1 MB slice, L2 has 256 entries for
> the 4 KB pages inside one slice, and a VMA records a whole mapped range
> (start, end, protection, source) so `munmap`/`mprotect` can work on
> ranges. Instead of permanently reserving all tables for every process,
> the OS allocates a 2 KB table slot only when a space first maps or
> faults a page in that region. That is why a space that never uses VRAM
> costs only a 16-byte descriptor, and why the shared table pool can serve
> several processes with a few tables.

### 3.3.4 Mapping sources and copy-on-write

| Source kind | Meaning | On write | On eviction |
|---|---|---|---|
| `ANON` | Demand-zero anonymous memory | normal writable page | dirty page → swap |
| `DIRECT` | Direct flash/ROM/`.vram_data`/file pointer | first write makes private CoW copy, then behaves as anonymous | clean page dropped; dirty CoW page goes to swap |
| `BACKEND` | Block-device/backend-backed shared mapping | writes sync back via `msync`/eviction | written to its backend |

`tlb_read` / `tlb_write` and the app helpers `sys_vread` / `sys_vwrite`
access a block through the explicit fault path once instead of trapping
per element; guests use `VREAD`/`VWRITE` mailbox RPCs for bulk copies.

> **In plain English — copy-on-write.**
> A read-only file or shared-library data template can be mapped into many
> processes without copying it. On first read it is brought into an SRAM
> frame as a clean copy. If the program only reads, the data can be
> re-read from its Flash source whenever evicted. The first write must not
> change the shared source or another process's copy, so the handler
> duplicates the page into a private writable frame and marks it dirty.
> From then on it behaves like anonymous memory and can be swapped. The
> same idea is used by `fork` in Linux, but here it is explicit for mapped
> files/templates and shared-library data.

### 3.3.5 The 3-tier RAM hierarchy and swap

| Tier | Physical medium | Capacity / geometry | Measured speed |
|---|---|---|---|
| 1 (hot) | SRAM frames | Shared arena: 97 frames ARM / 86 RISC-V idle; floor 64 KB (16 frames); pool may take up to 324 / 280 KB | Soft-TLB hit ~2.12 µs; SRAM access at CPU speed |
| 2 (fast swap) | Uncached PSRAM, QMI 125 MHz, DMA channel 0 | Nominal 5.5 MB ARM / 6.5 MB RISC-V; exact fast slots after top bitmap: **1,400 / 1,656** × 4 KB | ARM **71 µs write / 89 µs read** (56.3 / 44.9 MB/s); RV **74 / 92 µs** (54.1 / 43.5 MB/s) |
| 3 (cold swap) | microSD Partition 2, SPI1 default 41.66 MHz or opt-in PIO0 4-bit SDIO | Raw partition 1 GB; top 256 KB reserved, usable ~1,023.75 MiB; bitmap caps total tracked slots at **262,144** (1 GB) | SPI1 ~2,143 µs write / ~1,160 µs read per 4 KB (1.87 / 3.44 MB/s); SDIO ~1,449–1,907 µs / ~811 µs (2.1–2.76 / 4.93 MB/s) |

- `swap_alloc_l()` always tries PSRAM slots first and spills to SD only
  when the PSRAM tier is full. A working set that fits the PSRAM tier
  produces **zero SD wear**.
- The swap bitmap lives at the top of PSRAM, sized at boot from the swap
  found (32 KB for 1 GB). `tlb_init` zeroes it at boot; `tlb_sd_clean_swap`
  scrubs the first and last 64 KB of Partition 2.
- The loopback/LRU frame count can be lent to the OS process pool: pool
  allocation calls `tlb_frames_lend` and evicts/clears the frames under a
  pool block; freeing gives frames back. The TLB always keeps the
  configured floor (16 frames / 64 KB).
- If a board has no PSRAM, `TLB_SWAP_TIERED` falls back to SD-only swap;
  current `os_config.json` and hardware have 8 MB PSRAM.

> **In plain English — tiers, swap pages and the bitmap.**
> Tier 1 is the hot data: live VRAM pages in SRAM frames. Tier 2 is the
> **fast swap** in PSRAM: evicted dirty pages are copied there first so a
> later page-in is quick and the SD card is not worn. Tier 3 is **cold
> swap** on microSD Partition 2: used only when the PSRAM slots are full.
> The **swap bitmap** has one bit per 4 KB slot: 1 means occupied, 0
> means free. It is only an occupancy map; the page contents live in the
> PSRAM region or on the SD card itself. The allocator finds a free bit
> in PSRAM first; only when every fast bit is 1 does it move to the SD
> circular rover. The bitmap is sized at boot (32 KB for 1 GB) and placed
> at the top of PSRAM, so the fast tier loses 32 KB of usable capacity.

### 3.3.6 POSIX VM API and named shared memory

- `mmap` / `munmap` / `mprotect` / `msync` / `madvise`; `vmalloc` /
  `vfree` return demand-zero virtual memory with a trailing 4 KB guard
  page (`tlb_vmalloc` per-process or `tlb_vmalloc_global` global).
- `tlb_shm_open` gives a named segment in the global ASID-0 1 MB region
  at `0x6FF00000`–`0x6FFFFFFF`; up to 16 segments, names < 24 bytes, each
  with a trailing 4 KB guard page. All processes, threads and both ISAs
  resolve the same VA to the same physical frames; ARM LDREX/STREX and
  RISC-V LR/SC/AMO are emulated coherently under SIO spinlock 31.
- Linker attributes `TLB_VRAM_BSS` (`.vram_bss`, NOLOAD) and
  `TLB_VRAM_DATA` (`.vram_data`, stored in flash, CoW on first touch)
  support multi-megabyte global arrays without using SRAM or flash for
  live data. `.vram_bss` costs 0 bytes SRAM until touched.
- The µOS++ hybrid `pmr` resource sends allocations `< 8 KB` to the SRAM
  heap and `>= 8 KB` to `tlb_vmalloc_global()` (VRAM + guard page).

> **In plain English — named shared memory vs fixed-VA shared data.**
> Named **SHM** (`tlb_shm_open`/`shm_open`, the `shm` shell command) is
> truly shared memory: one set of physical pages is mapped at the same
> virtual address in every process, so if A writes, B sees the new value.
> It is used as an IPC mailbox between apps and between ARM and RISC-V
> code; DMA is not involved, and atomics (`atomic_add`, LDREX/STREX,
> LR/SC) are emulated under one lock to stay coherent across cores.
> By contrast, the **fixed-VA shared-library window** gives every process
> the same *virtual* address for a library's global variables, but each
> process's page is private copy-on-write — a write in A does not change
> B's variable. Code and initial data template are shared in Flash; only
> the virtual address is common.

### 3.3.7 Fixed-VA shared libraries: SMMU-aliased data

This is the implemented answer for self-contained libraries that want one
code copy for every process slot without a GOT/PIC ABI:

- The library source carries a non-empty `.unix_share` ELF section marker.
- The loader links it once per ISA as **`FK_LIBSHARE`**: code, sorted
  unwind table, export table and a page-aligned initial data template are
  stored in one flash extent.
- `share_va` is allocated page-aligned from `0x6F001000` upward inside
  the 15 MB fixed window, avoiding live `FK_LIBSHARE` entries.
- At process launch, `share_map_process()` maps that same VA range with
  `TLB_MAP_FIXED | TLB_MAP_PRIVATE | TLB_MAP_DIRECT | TLB_MAP_LIB` from
  the flash template; page `0x6F000000` is mapped anonymous and patched
  with `__unix_sys` via `tlb_write`.
- Every process gets private copy-on-write data pages. All apps in all
  slots share the same code and template, but each process sees its own
  initial state and its own writes.
- **Cost:** every read/write of a library global traps in the SMMU
  (~2.1 µs on a native hit, plus page faults/swap; guest accesses add a
  mailbox RPC). Use only for cold/state-light libraries, not libc, libm,
  `printf`, `malloc` or C++ exception-heavy hot state.

> **In plain English — why one library code copy can serve all processes.**
> Normal shared libraries need position-independent code (PIC) or a GOT:
> every process places the code at a different address, so pointers inside
> it must be adjusted. Here a `.unix_share` library is linked **once** at
> one fixed Flash code address and one fixed **virtual** data address, so
> the compiler's normal absolute addresses work unchanged in every
> process. Every process maps that same virtual data address to its own
> private copy-on-write pages made from the Flash template. “One copy of
> the code and template, one private copy of writable variables per
> process” is the whole trick. Because library globals sit inside the
> trapped VRAM window, every variable read/write pays a ~2 µs trap (more
> for guests or page-ins) — fine for a small cold library, bad for hot
> state or libc.

## 3.4 SMMU placement on the four media

| Medium | What the SMMU/TLB subsystem keeps there |
|---|---|
| **Flash** | `libtlb_smmu` code/rodata in the kernel image (hot parts also copied to SRAM); `.vram_data` initial images; `FK_LIBSHARE` code + initial data templates for `.unix_share` libraries |
| **SRAM** | Hot trap/Soft-TLB/emulation code; `tlb_g` (~7,932 B) and frame metadata; live 4 KB VRAM frames in the shared arena; `s_shm` table; guest supervisor trap code and stack |
| **PSRAM** | 512 KB L2/L1/VMA table pool; swap bitmap at top; PSRAM fast-swap pages (nominal 5.5 / 6.5 MB); library windows are controller use, not SMMU tables; ARM PSRAM heap |
| **microSD** | Cold-swap pages on Partition 2; FAT32 files are read/mapped via `DIRECT`/`BACKEND`, but live copies live in SRAM frames |

## 3.5 SMMU dimensions, measurements and limits

| Item | Value / limit |
|---|---|
| Virtual window | 256 MB, `0x60000000`–`0x6FFFFFFF` |
| Page size | 4 KB |
| Pages per 256 MB | 65,536 |
| Address-space table descriptors | 16 (`TLB_MAX_SPACES`) |
| L1 entries | 256 (1 MB each), 1.5 KB payload in a 2 KB table |
| L2 entries | 256 × 8 B = 2 KB, covers 1 MB |
| L2/L1/VMA table pool | 256 × 2 KB = **512 KB PSRAM** |
| VMAs per space | **85** (`TLB_MAX_VMAS` = entries in one 2 KB table) |
| Fixed-VA library window | 15 MB at `0x6F000000`–`0x6FEFFFFF` |
| Automatic `mmap` range | 240 MB (256 − 15 − 1 MB) |
| Named SHM | 1 MB global region, **16** segments max, names < 24 chars, trailing 4 KB guard per segment |
| Swap slots maximum | 262,144 × 4 KB = **1 GB** tracked by one bitmap |
| PSRAM fixed pool / app area / library windows / ARM heap | 512 KB / 512 KB / 512 KB / 1 MB |
| Native frame array capacity | `TLB_MAX_FRAMES = 512` metadata entries; actual arena 97 / 86 frames (388 / 344 KB) |
| TLB floor | 64 KB = 16 frames |
| Measured hit / walk | ~2.12 µs / ~4 µs |
| PSRAM DMA page copy | 71 / 89 µs ARM; 74 / 92 µs RV |
| SD page copy | ~1.16 ms read / ~2.0–2.1 ms write SPI1; ~0.81 ms / ~1.45–1.91 ms SDIO |
| Code execution from VRAM | **forbidden**: MPU XN / PMP no-X; handler only handles data faults; app and library code runs only from flash (XIP) |
| Memory protection between apps | **VRAM is isolated by ASID**; apps run privileged and can write other SRAM/PSRAM memory, except native apps started with `exec -u` (user mode) |

# 4. Module C — the Linux-like OS layer (RP2350-UnixMixt)

## 4.1 What for / why

A bare RTOS offers threads and mutexes, not a Unix user experience. This
layer turns µOS++ IIIe SMP + `libtlb_smmu` + SCL into a small Unix-like
multi-process OS:

- a prompt and interactive shell (`rp2350-arm:/#` or `rp2350-riscv:/#`),
- processes (`exec`, `spawn`, `ps`, `kill`, `wait`) with arguments and
  exit status,
- a FAT32 filesystem on the SD card and a flash cache/data store,
- per-app virtual terminals multiplexed over one UART,
- POSIX-style memory, shared-memory IPC and file access through a
  30-entry syscall table,
- dynamic loading of apps and libraries at run time,
- two root ISAs in one source, with transparent guest execution on Core 1.

It is “Linux-like” in interfaces and concepts (process table, file
descriptors/files, `mmap`, `printf`, shell, terminals), not a Linux kernel:
there is no hardware MMU, no fork/execve binary compatibility, no Linux
syscall ABI, and privilege isolation in SRAM only for native apps in user
mode (`exec -u`).

## 4.2 Where it is

| Piece | File(s) | Role |
|---|---|---|
| OS core, shell, process manager, allocators, flash store, cache, runtime | `tests/rp2350-unix-lite/main.cpp` (~12,550 lines) | Everything around µOS++ and SCL |
| FAT32 driver | `tests/rp2350-unix-lite/fat32.cpp` / `.h` | MBR Partition 1, long names, random access with one-sector cache, synchronous sector API |
| App C library | `tests/rp2350-unix-lite/libunix/` (`crt0.c`, `stdio.c`, `string.c`, `sys.c`, `unix.h`) | `main(argc, argv)`, `printf`, string functions, `mmap`, `sys_*` wrappers |
| App ABI | `tests/rp2350-unix-lite/unix_abi.h` | 30-entry `unix_api_t`, `UNIX_APP_NEEDS`, flags, `unix_args_t` |
| Guest supervisors | `tests/rp2350-unix-lite/rv_sup/` (`rv_sup.c`, `rv_rt.c`, `rv_entry.S`, bridge header) and `tests/rp2350-unix-mixt/arm_sup/` (`arm_sup.c`, `arm_rt.c`, `arm_entry.S`) | Run guest tasks on Core 1, decode guest traps, forward RPC, run guest constructors/C++ runtime |
| Shared mailbox definition | `tests/rp2350-unix-mixt/shared/guest_bridge.h` | 1 KB mailbox layout at `0x2007F000`, 116 B per task slot, `lib_hdr_t` 528 B |
| Build configuration | `CMakeLists.txt`, `CMakePresets.json`, `cmake/*.cmake`, `os_config.json` | Profiles, validated compile-time constants, seed-app embedding, board/toolchain setup |
| Host tools/scripts | `shell.sh`, `scripts/clone-deps.sh`, `scripts/format-sdcard.sh`, `tests/rp2350-unix-mixt/{mux.py,term.py,xfer.py,test-shell.py}` | Build/flash/attach, dependency cloning, SD formatting, serial mux/transfer/test automation |
| Tests | `tests/rp2350-unix-mixt/host/`, `tests/rp2350-unix-mixt/{test-shell.py,mux.py}`, `tests/rp2350-unix-mixt/bigcpp/`, built-in boot self-test | Host portability gate, `bigcpp` (big code, big data, 3 libraries) + board tests |

## 4.3 How it works

### 4.3.1 Boot / root selection

1. RP2350 boot ROM reads the `IMAGE_DEF` at Flash `0x10000000`. It selects
   ARM Cortex-M33 on both sockets for the ARM root, or Hazard3 RV32 on
   both sockets for the RISC-V root.
2. Startup configures clocks, UART, Flash and PSRAM/QMI. PSRAM is
   auto-tuned to 125 MHz via DMA stress checks; SD swap and FAT32 are
   brought up; the flash app store directory is loaded/validated; hot
   `libtlb_smmu` code and `.psram_ram`/flash-writer code are in SRAM.
3. `tlb_uos_smp_init()` builds the SW MMU config (256 tables in PSRAM,
   arena allocation for frames/pool, PSRAM/SD tiered swap, swap bitmap at
   top of PSRAM) and installs the MPU/PMP trap window on both cores.
   PSRAM partitioning comes from `os_config.json`: the swap tier starts
   right after the heap/library area.
4. Built-in seed apps and libraries (if compiled in with `--all` /
   `--apps` / `--app`) are written from flash seed arrays to FAT32 at
   boot; `README.TXT` is written too.
5. Boot self-test runs if the required apps are in the image, then the
   interactive shell starts on UART0.

### 4.3.2 Two roots, one source

`main.cpp` compiles for either ISA (`__riscv` sets `ROOT_RV = 1`). The
differences are a small set of names and a few startup/launch details:

| Property | ARM root | RISC-V root |
|---|---|---|
| Kernel cores | 2 × Cortex-M33 | 2 × Hazard3 RV32 |
| `ARCHSEL` normal | `0x0` (Arm + Arm) | `0x3` (RV + RV) |
| `ARCHSEL` with guest | `0x2` (Core 1 = RISC-V) | `0x1` (Core 1 = Arm) |
| Guest supervisor | `rv_sup.bin` 6,144 B at `0x2007C000`; its C++ runtime `rv_sup_xip.bin` 38,320 B at `0x103F0000` | `arm_sup.bin` 20,220 B at `0x2007A000` |
| Kernels' hot code/Data | `.text`/rodata XIP from Flash; `.data`, hot MMU code, PSRAM init, SRAM flash writer in SRAM | same pattern (XIP from Flash; hot code/data in SRAM) |
| Native apps | `*-arm.elf` | `*-riscv.elf` |
| Guest apps | `*-riscv.elf` | `*-arm.elf` |

**Important correction to older prose:** both current CMake roots execute
the main kernel from Flash XIP; only the hot `libtlb_smmu`/trap code,
`.psram_ram`, flash-writer routines and small hot data are copied to
SRAM. Some older text says the ARM root runs everything from SRAM; that is
not what the current linker script and map show.

### 4.3.3 Core 1 ISA hot-switch (native ↔ guest)

When the first guest app starts:

1. `cpu_online(1, false)` takes Core 1 offline; Core 1 returns to its idle
   loop and native threads remain unpinned (`AFF=0+1`).
2. Core 0 waits until Core 1 is idle, loads the supervisor binary into
   its SRAM slot, clears the mailbox at `0x2007F000`, writes `ARCHSEL`
   and resets Core 1 into the guest ISA through the PSRM/PSM and SIO
   boot-ROM launch sequence.
3. Core 1 boots `rv_sup` or `arm_sup`, signals `RV32`/`ARM3` magic into
   the mailbox, and starts serving guest task slots from Core 0's
   `guest-proxy` thread.
4. Every guest syscall or VRAM access goes through the single mailbox:
   `guest-proxy` executes it on Core 0 against the guest process's space
   and returns the result. Max burst is 16 requests before Core 0 lets
   other threads run.
5. When the last guest exits or is killed, Core 0 asks the supervisor to
   halt, switches `ARCHSEL` back to the native ISA, relaunches Core 1 as a
   native secondary core, reinstalls the trap window/MPU/PMP and brings it
   online again. The self-test does this 8 times and verifies no native
   thread was pinned.

Guest limits are structural: guests are cooperative (yield/sleep/blocking
I/O), have one thread, all share Core 1, and each VRAM trap is a cross-core
mailbox round trip (use `sys_vread`/`sys_vwrite` for bulk data).

> **In plain English — guest, supervisor, mailbox, RPC.**
> A **guest** app is compiled for the ISA that is not the root. Core 0
> must keep running the root kernel, so Core 1 is temporarily reset into
> the guest ISA and runs a tiny **supervisor** (`rv_sup` or `arm_sup`) plus
> the guest app. The supervisor cannot call Core 0 functions directly, so
> it writes a request into a shared **1 KB mailbox** in SRAM and signals;
> Core 0's `guest-proxy` thread executes the syscall or VRAM operation and
> writes the result back. That request/response exchange is an **RPC**
> (remote procedure call). It is much slower than a direct call, so guest
> apps should use bulk `vread`/`vwrite` and avoid tight `printf` loops.
> When the last guest exits, Core 1 is reset back to the root ISA.

### 4.3.4 µOS++ SMP kernel glue

- µOS++ IIIe SMP provides the preemptive scheduler, thread objects,
  mutexes, clocks and memory resources; both cores share one ready list.
- Nine changes made for this project (`patches/micro-os-plus-iii/`; the first six
  are in µOS++ since 31 December 2026, their files in `merged/`) add CPU hot-plug
  (`cpu_online`), wake placement to an idle allowed core, PSRAM reset
  fixes (volatile loops, RX FIFO drain, multicore guard), a mutex
  pre-scheduler fix, hooks at a context switch to end a faulty app, Core 1's `mscratch` at start (RISC-V), and weak C++ exception globals. More, in
  `patches/micro-os-plus-iii-riscv/`, let apps run in U-mode.
- Woken-thread placement: Core 0 runs the clock and wake events; if
  another allowed core is idle it sends an IPI so that core takes the
  thread. On the ARM board test, `smp-arm` sleeping threads reported
  `cpu=1` in 23 of 25 steps (up from 5 of 25).

### 4.3.5 Process model and memory ownership

- OS-decided dynamic process admission is implemented up to
  `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0): each process
  gets a ~896 B ARM / ~848 B RISC-V descriptor allocated from the SRAM pool
  on admission and freed on reap; `s_procs[16]` is only a 64 B trap-safe
  pointer table. Admission checks the descriptor, SRAM pool blocks, TLB
  space/thread bind, a runtime library window if the app uses `.lib` files,
  a dynamically allocated guest mailbox task; partial allocations are
  released on failure.
- A process's memory is assembled from several places:
  - **Code and constants:** only Flash XIP, in the app's `FK_APP` extent
    (one per running instance); there is no RAM code path.
  - **Globals/data/bss:** PSRAM `Cache Data` block for cached apps; the
    process's dynamically allocated 64 KB PSRAM library window for per-slot
    library unit globals (8-window pool by default); fixed-VA VRAM CoW pages
    for `.unix_share`.
  - **Heap and stacks:** SRAM pool blocks; native heap can grow by up to
    7 extra blocks from the pool and then the ARM-only 1 MB PSRAM heap;
    guest heap can grow by up to 4 regions via `RV_RPC_HEAP_GROW`.
  - **Large buffers:** VRAM via `mmap`, `sys_vmalloc`, `.vram_bss`, or
    C++ `new[]` ≥ 8 KB (hybrid allocator routes to global VRAM).
- **Default needs:** 16 KB main stack, 8 KB heap, 4 KB second-thread
  stack. `UNIX_APP_NEEDS` can override stack/heap/thread_stack (each
  rounded up to 32 B; stacks capped at 64 KB). Arguments are capped at
  8 words / 128 string bytes.
- **Threads:** native apps get a main thread and one extra µOS++ thread
  (`thread_create`/`thread_join`); ARM root also exposes 2 µOS++ API
  threads (stacks from app heap). Guests have one task and no threads.
- **Exit/kill:** destructors/atexit run, threads/objects stop, TLB space
  and pool blocks are freed, and the slot is reaped. Cached flash entry
  and its PSRAM globals block stay for reuse.

> **In plain English — process memory in one picture.**
> A cached app has four pieces: (1) code/constants in a Flash extent,
> shared as a persistent cache entry; (2) writable variables (globals)
> in its PSRAM `Cache Data` block, or in a slot library window/fixed-VA
> window for shared libraries; (3) heap and main stack as SRAM pool
> blocks; (4) optionally large buffers as VRAM pages via `mmap`/`vmalloc`.
> `malloc`/`new` grows into the heap; function calls use the stack; a
> region that is entirely free is returned to the pool so other apps can
> use it. A second thread gets a separate stack block.
> “Reaped” means the process slot is marked free after its memory and
> unwind registrations are released.

### 4.3.6 Files, shell, terminals, syscalls

- **FAT32:** MBR Partition 1; long names up to 63 characters; root
  directory operations; one 512-byte data-sector cache; file transfer
  `rx`/`tx` uses the largest free SRAM pool block; `--push` limit is
  **216 KB = 221,184 B** (the smaller configured pool), and the board's
  actual free block may be smaller.
- **Shell commands:** `help`, `uname`, `arch`, `ls`, `cat`, `write`,
  `rm`, `echo`, `rx`, `tx`, `exec`, `spawn`, `ps`, `kill`, `wait`, `shm`, `bench`,
  `flash` (`ls`/`rm`/`clear`/`put`/`test`/`check`/`stress`/`pctest`/
  `evtest`), `lib` (`ls`/`rm`), `free`, `memstat`, `sdbench`, `vtest`,
  `mux on|off`, `exit`.
- **Terminals:** one UART0 line at 115200 8N1; shell channel 0 plus up to
  8 dynamic app channels `1..8`; mux mode frames data with ASCII RS
  (`0x1E`) / US (`0x1F`), output frames up to ~300 bytes, per-process
  64-byte input rings; apps get a channel only when they first print or
  read input.
- **Syscall table:** 30 entries: output/debug (3), `mmap`, `munmap`,
  `mprotect`, `vmalloc`, `vfree`, `getpid`, `getcpu`, `getasid`, `cycles`,
  file `write_file`/`read_file`, `yield`, `thread_create`/`join`,
  `sleep_ms`, `should_stop`, `shm_open/close/unlink`, `getc`,
  `getc_nonblock`, `atomic_add`, `vread`/`vwrite`, `flash_map`,
  `flash_mmap`, `flash_mmap_rw`.
- **Shared memory IPC:** 1 MB global region `0x6FF00000`; up to 16 named
  segments; works across native/guest and ARM/RISC-V with coherent
  emulated atomics.
- **C/C++ runtime:** per-slot heap, `new`/`delete`, function-local static
  guards, constructors/destructors, exceptions and RTTI for both ISAs;
  native runtime is in the OS, guest runtime in `rv_sup`/`arm_sup`.
  Newlib-nano is available as libraries `libc-arm.lib` / `libc-riscv.lib`
  (`215,408 B` / `560,692 B` files; `libc-arm` links about 122 KB of code,
  `libc-riscv` about 176 KB). Apps can also import the ARM µOS++ API
  (`uosapi`).
- **Flash app store:** see SCL section below; the OS owns the directory,
  cache keys, eviction, flash writer, data-file commands and persistence.

## 4.4 OS layer placement on the four media

| Medium | What the Linux-like OS layer puts there |
|---|---|
| **Flash** | Kernel text/rodata/vector table/IMAGE_DEF and embedded seed arrays (XIP); `rv_sup_xip` 38,320 B; 12 MB app store directory/extents/data; flash-writer scratch sector |
| **SRAM** | Kernel `.data`/hot MMU code, `.bss`, process table, `s_sram` arena/pool, OS heap/stacks, supervisors and mailbox, TLB/SHM tables, loader/scan/cache state |
| **PSRAM** | L2/app area/library windows/ARM heap/swap as described above; cached app globals (`Cache Data`); link workspace; per-slot library globals |
| **microSD** | FAT32 apps, libraries, user/data source files; 1 GB raw cold-swap partition |

## 4.5 OS dimensions, measurements and limits

| Item | Default / limit |
|---|---:|
| Processes (`max_procs`) | OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0; descriptors from SRAM pool, runtime library windows, decoupled guest tasks); `--all` spawns 12 concurrent apps on both roots; 8 terminals (extra apps headless) |
| Guest tasks (`guest_max_tasks`) | 6 default (1..8; mailbox max 8, `72 B + 116 B` per task must fit 1 KB); task IDs allocated dynamically and decoupled from process slots |
| Threads per process | Native: 2 app-visible threads (main + one `thread_create`) + 2 µOS++ API threads on ARM root; guest: 1 |
| TLB thread binds | 64 (`MAX_PROC_SLOTS × (2 + uos_threads_per_proc)`); checked on bind |
| App terminals | 8 dynamic app channels + shell channel 0 |
| Process descriptor | ~896 B ARM / ~848 B RISC-V, allocated from SRAM pool on admission and freed on reap; 16-entry pointer table (64 B) |
| Default stack / heap / thread stack | 16 KB / 8 KB / 4 KB; stack cap 64 KB; rounded 32 B |
| Heap growth | Native up to 7 extra regions (pool then ARM PSRAM heap), guest up to 4 regions |
| Args / string buffer | Up to 8 words, 128 bytes |
| Return/atexit list | Dynamic list from app heap (40-handler test; old 16-entry fixed table gone) |
| Unwind tables | ARM: fixed registry `DL_EXIDX_MAX = 4 × MAX_PROC_SLOTS = 64`; RISC-V: dynamic list from process heap |
| Shared memory | 16 named segments, 1 MB total region, names < 24 chars |
| FAT32 names / transfer | 63-char long names; push limit 216 KB (221,184 B) per file; seeded `.lib` ≤ 1 MB; seeded app ≤ 12 MB |
| UART | 115200 8N1; one line; 8 app windows; 64 B input ring per app |
| Boot self-test `--all` (110 seeded files) | ARM: 471 pass / 0 fail; RISC-V: 469 pass / 0 fail |
| Host portability gate | **44 passed / 0 failed**, including stream-reloc and `huge` fixture |
| `bigcpp` (native + guest, cold + cached) | 24 checks, 0 failed on host and on both roots; timings in `docs/big_code_and_data.md` |

# 5. Module D — SCL: the runtime ELF linker/loader

## 5.1 What for / why

Apps and libraries are **not linked executables**. They are `ET_REL`
relocatable ELF objects produced by `gcc -r`. SCL's `scl::reloc` is a
small freestanding C++ ELF loader/linker built into the OS (running on
Core 0). It exists because:

- the OS must load and link arbitrary apps/libraries **at `exec` time** on
  a microcontroller with no host linker present;
- libc/imports must resolve against the OS/supervisor export tables and
  against other libraries discovered on the SD card;
- multiple libraries and cyclic dependency groups must be linked together
  in one module set;
- code must be streamed directly into Flash XIP without a whole-code RAM
  buffer;
- the loader must work identically for both ARM and RISC-V relocations
  and on both roots;
- it must be **freestanding and allocation-free** (no `malloc`, no heap,
  no OS file I/O inside SCL; the OS supplies byte sources, scratch,
  flash sink, directory entries).

`scl::static` (hosted, RAM copy, `ET_DYN`, no R-X flash) and standard PIC
`-fPIC -shared` (not workable for this toolchain/architecture) are not
used. The detailed PIC alternative is analysed in `PIC.md`; the current
implemented design is ET_REL + SCL and `.unix_share` fixed-VA libraries
for global sharing.

> **In plain English — linking on the microcontroller.**
> Normally a PC linker combines `.o` files and libraries into an
> executable with fixed addresses before you run it. Here, every `.elf`
> is still an `ET_REL` object: sections of code/data plus symbols and
> **relocations** (records saying “after placing this section at address
> X, patch word Y to point at symbol Z”). At `exec`, SCL finds the
> libraries the app needs, scans their exported symbols, chooses run
> addresses for code and data, and applies all relocation patches itself.
> That is why the same app file runs on either root, can be cached in
> Flash, and can use fixed-VA shared-library data. SCL is **freestanding**
> — it has no `malloc` and no file I/O of its own; the OS hands it a byte
> reader, scratch buffers and a Flash sector writer.

## 5.2 Where it is

| Piece | Location | Role |
|---|---|---|
| SCL library | `build/xpacks/@dan-maio/SCL-shared-new/` (cloned by `scripts/clone-deps.sh`) | `scl::reloc` source, ELF reader, ARM/RISC-V relocation appliers |
| SCL patches | `patches/SCL-shared-new/0001`–`0007` | `load_no_init`, `section_ranges`, `module::used` end, RISC-V RV32 relocations, `load_split_no_init`, `load_split_set_no_init`, `ext_first`, streamed split-set (`measure_split_set_no_init` / `load_split_set_stream_no_init`), `MAX_SECTIONS = 64` |
| ELF fix patch | `patches/elf32_read_parse-new/0001-...` | ARM `R_ARM_THM_JUMP24` tail-call check fix |
| App/library linker scripts | `tests/rp2350-unix-lite/apps/app_elf.ld`, `app_elf_eh.ld`, `tests/rp2350-unix-mixt/elf-app.mk` | Merge sections to ≤ 64, keep `.unix_share`, RISC-V `.eh_frame` variant |
| OS integration | `tests/rp2350-unix-lite/main.cpp` (`proc_spawn`, `lib_scan`, `cache_*`, `unit_get`, `app_link_stream`, `elf_needs`, `share_map_process`, flash store, runtime constructors) | Policy, filesystem, storage, process and runtime around SCL |
| Guest side | `rv_sup.c`/`arm_sup.c` and their `*_rt.c` | Run already-linked guest app, provide guest C/C++ runtime and trap/RPC bridge; loading itself is always on Core 0 |

## 5.3 How it works

### 5.3.1 The file format and build contract

- App: `main(argc, argv)` via libunix `crt0`, file `name-arm.elf` or
  `name-riscv.elf`; **ET_REL**; `-fno-pic` (no GOT/PLT); no TLS.
  - ARM flags: `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard
    -mfpu=fpv5-sp-d16 -mlong-calls`.
  - RISC-V flags: `-march=rv32imc_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
    -mcmodel=medany -mno-relax -msmall-data-limit=0`.
  - Common: `-Os -ffreestanding -nostdlib -r -Wl,--force-group-allocation
    -T app_elf.ld`; strip unused symbols after partial link.
- Library: same but **no `crt0`/main**; `name-arm.lib` / `name-riscv.lib`;
  libunix and libgcc (without the unwinder) linked in, then libunix/libgcc
  symbols localized so only the library's own globals are exports.
- `app_entry` must exist; apps receive a pointer to `unix_args_t` (max 8
  args / 128 chars) and a `unix_api_t*` syscall table in `__unix_sys`.
- C++ with exceptions/RTTI uses the OS runtime for native apps and the
  supervisor runtime for guests; RISC-V exception modules use
  `app_elf_eh.ld` and `crtbegin`/`crtend` so `.eh_frame` registers each
  module. ARM uses sorted `.ARM.exidx` tables.
- `.unix_share`: a non-empty ELF section marker in one source of a
  self-contained library opts that unit into global fixed-VA sharing.

### 5.3.2 `exec` end to end

1. **Open and validate:** shell `exec` (or `spawn`) picks a free process
   slot, opens `APP.elf` from FAT32 as a random-access `byte_source`,
   checks ELF magic/ISA (`e_machine` 40 ARM or 243 RISC-V), reads
   `.unix_needs` (`UNIX_APP_NEEDS`: stack/heap/thread stack/flags;
   defaults 16/8/4 KB; 32 B rounding; stack cap 64 KB).
2. **Discover libraries:** `lib_scan` examines the app's undefined
   symbols not supplied by the OS or guest supervisor. It lists the
   ISA's `*-arm.lib` / `*-riscv.lib` files dynamically from FAT32, reads
   each needed file (caching raw copies in the flash store as
   `FK_LIBFILE`), and builds the closure, following each library's
   imports recursively. Caps: **15 libraries per app** (`kMaxLibs = 16`
   including the app) and **64 sections per module**. A library that
   imports from the app (directly or transitively) is **per-app** and
   links with the app; the rest are shared. Cycles are grouped into one
   unit.
3. **Look up cache:** compute keys from app name/size/CRC, ISA, build id
   and library CRCs; look for a valid `FK_APP` entry in the 12 MB flash
   app store. On a hit, code is already in Flash and only globals need
   copying/restoring; no linking or card read of code is needed.
4. **On a miss — stream to flash:**
   - `measure_split_set_no_init()` computes exact code/data/exidx sizes
     without copying.
   - `load_split_set_stream_no_init()` reads and relocates code in
     scratch-sized chunks in ascending run-address order and writes it
     through a 4 KB sector sink directly into a flash extent; it streams
     exports and sorts `.ARM.exidx`; writable sections go to a RAM data
     area (`Cache Data` PSRAM block, slot library window, or fixed-VA
     template).
   - The loader is freestanding; caller supplies `scratch` (≥ 32 B),
     `exidx` scratch (8 B per entry, 4-byte aligned), RAM for writable
     data, FAT/byte source, and flash transaction/retry handling. It does
     not register unwind tables, run constructors, or commit directory
     metadata; the OS does.
   - On success, the OS writes the object header + code/data and then the
     directory entry last (power-cut-safe alternating copies).
5. **No RAM fallback:** if the app cannot be placed in flash (no PSRAM,
   no store, no room after dropping copies that are not running), `exec`
   refuses it with the reason. The cache path does not hold a whole-file
   or whole-code copy in RAM.
6. **Allocate process memory and launch:** allocate pool blocks (with
   PSRAM: globals+heap block and separate main-stack block; second-thread
   stack later at `thread_create`); set up TLB space (`tlb_space_init`),
   `lib_hdr_t` (528 B rounded to 8), `__unix_sys`, constructor/unwind
   metadata; map fixed-VA `.unix_share` units via `share_map_process`;
   run constructors dependency-first, then `app_entry` → `libunix crt0`
   → `main`; native apps run in µOS++ threads, guests are filled into
   mailbox task slots and run by Core 1 supervisor. Destructors and
   `atexit` run in reverse on exit.

Dynamic process admission up to `MAX_PROC_SLOTS = 16` (`max_procs`
optional cap default 0; pool descriptors, runtime library windows,
decoupled guest tasks) is implemented. A second instance of a running app
gets its own flash copy.

> **In plain English — cache hit vs cache miss, and what a relocation
> pass writes.**
> A **cache hit** in this document does not mean a CPU cache; it means
> “the flash app store already has a valid linked copy of this app with
> the same file CRC, ISA, firmware build id and library CRCs”. On a hit,
> `exec` only restores the initial globals into RAM and starts the entry
> point. A **cache miss** reads the ELF from FAT32, computes section
> sizes, allocates a Flash extent, streams the relocated code into it
> through a 4 KB sector buffer, writes the header/initial globals, and
> adds a directory entry. The first execution (or after changing an app
> or rebuilding the kernel) therefore writes Flash and is slower; later
> runs are hits. Relocations are simply the fix-up instructions/data
> words that turn a relocatable object into runnable code at its chosen
> Flash/RAM addresses.

### 5.3.3 Shared-library families

| Kind | Where code is linked | Code execution | Writable globals | Flash store entry | Copies |
|---|---|---|---|---|---|
| Per-app library (imports app symbol or depends on one) | With app in one `FK_APP` group | Flash XIP | App's `Cache Data` PSRAM block | `FK_APP` | Per app |
| Ordinary shared self-contained library | Once per slot (`FK_LIBUNIT`) | Flash XIP extent | Fixed range in slot's 64 KB PSRAM library window + 528 B header | `FK_LIBUNIT` | Up to 16, one per slot |
| `.unix_share` self-contained marked library | Once globally per ISA (`FK_LIBSHARE`) | Flash XIP extent | Private CoW pages at fixed `share_va` in 15 MB VRAM window | `FK_LIBSHARE` | One per ISA, all apps/slots share code/template |

- Each unit's **initial data image** is stored in the flash extent; on
  cache hit/exec the OS copies it into the destination globals block and
  zeroes `.bss`. For `FK_LIBSHARE`, the template is mapped CoW; code and
  exports are already final.
- A raw `.lib` file is cached once per ISA as `FK_LIBFILE`. It is read
  from flash XIP to link; `lib rm NAME` drops units and dependent apps,
  and refuses while any such entry is running.
- `lib_hdr_t` holds `__unix_sys`, per-library constructor/destructor
  ranges and unwind ranges; `LIB_HDR_MAX = 16`.
- Shared libraries require all `.unix_share` dependencies to be marked
  themselves; mixing a per-slot or app-importing dependency falls back to
  ordinary linking. The marker is ignored when no flash store is
  available.

> **In plain English — per-slot library vs global fixed-VA library.**
> An ordinary shared library is linked once into a `FK_LIBUNIT` extent
> and can be used by one process slot at a time; its writable variables
> live in a dedicated 64 KB PSRAM window belonging to that slot, so
> accessing them is fast direct PSRAM. A `.unix_share` library is linked
> once globally per ISA into a `FK_LIBSHARE` extent; all processes run
> the same code from Flash, and each process maps the same fixed virtual
> data address to its own private CoW pages. That saves one flash copy
> and works without PIC, but every mutable global access traps. The
> `.unix_share` ELF section is just a marker; the loader checks that all
> members and imported units of a group are marked before choosing this
> global path.

### 5.3.4 Flash app store, cache policy and persistence

| Property | Value |
|---|---|
| Store base / size | `0x10400000`, **12 MB** (`0x10400000`–`0x10FFFFFF`) |
| Directory | Two alternating copies of 16 KB at `0x10400000` and `0x10404000`; each 256 × 64 B slots (slot 0 superblock, entries 1..255 usable); generation + per-sector CRC32 + entry CRC |
| Extent area | `0x10408000`–`0x10FFF000` (~11.97 MB), 4 KB aligned, first-fit; last 4 KB sector is scratch/test |
| Entry kinds | `FK_APP`, `FK_DATA`, `FK_LIBUNIT`, `FK_LIBFILE`, `FK_LIBSHARE` |
| Extent header | `flash_obj_hdr` ≤ 4 KB inside the first sector: names/keys/offsets/code/data/runtime metadata/needs/libfiles/units/exports/share VA/CRC |
| Cache keys | App/name hash, file size + CRC32, ISA, build ID (FNV-1a of OS exports + supervisor + object-header format tag), library CRCs and unit extents/generations |
| Cached apps cap | `kMaxCachedApps = 48` PSRAM `Cache Data` blocks; fixed 256 KB `Cache Data` region |
| Concurrent instance rule | One running instance per cached `FK_APP` entry; a second concurrent instance gets its own flash copy (another `FK_APP` entry) |
| Eviction/invalidation | Changed file/library CRC or build ID misses; old same-name non-running entries replaced; oldest unused entries evicted when store/dir full; `lib rm`/`flash rm`/`flash clear`; stale object-header format entries dropped at boot |
| Persistence | Cache entries and data files survive reset/power cycle while firmware build ID and SD files match; flash `put` data files live until erased/removed |
| Flash writer | SRAM-resident `.text.ramfunc`; cleans 16 KB XIP cache; saves QMI Flash+PSRAM settings; ROM erase/program/flush; restores; Core 1 parked per XIP-off section; SRAM 4 KB staging from pool; up to ~81 ms sector erase |
| Data files | `flash put FILE [NAME]` streams FAT32 file in 4 KB chunks into `FK_DATA`; `sys_flash_map` returns XIP pointer; `sys_flash_mmap` read-only VRAM view; `sys_flash_mmap_rw` private CoW VRAM view |

> **In plain English — how the store survives power cuts and eviction.**
> The directory has two 16 KB copies. To add/drop an entry, the OS always
> writes the *other* copy completely (four 4 KB sectors), writes its
> superblock last (the superblock carries CRC32 of each sector), then
> switches to it. If power fails mid-write, the previous copy still
> validates and the half-written one is ignored. Each extent has its own
> header CRC. When the store or directory is full, the oldest unused
> entries (apps, raw library copies, shared units, data files) are dropped
> to make room; a changed file or rebuilt kernel causes a cache miss and a
> new entry. A **cache key** is the set of identity checks (file CRC/size,
> ISA, build id, library CRCs/unit generations) that must match for a hit;
> if anything changed, the old entry is not reused. **Pinned** entries
> (a shared unit still mapped by a running process, or a unit needed by a
> running app) cannot be evicted until released.

### 5.3.5 SCL placement on the four media

| Medium | What SCL/app-loading uses |
|---|---|
| **Flash** | SCL code is part of kernel XIP image; app store holds `FK_LIBFILE` raw `.lib` copies, `FK_APP` linked app+lib code/initial globals, `FK_LIBUNIT` per-slot unit code/templates, `FK_LIBSHARE` global code/templates, `FK_DATA`; directory copies and scratch sector |
| **SRAM** | SCL static workspace/scan arrays and caller-provided scratch/exidx/stack; linker/loader runs on Core 0; SRAM pool blocks for app heap/main stack; SRAM staging for flash writer |
| **PSRAM** | 512 KB table pool for VM; 512 KB app area: first 256 KB temporary streaming workspace, last 256 KB `Cache Data` globals image; runtime pool of 8 × 64 KB library windows for per-slot unit globals/headers; ARM 1 MB PSRAM heap for growing native heaps; the swap follows |
| **microSD** | Source `.elf` and `.lib` files on FAT32 Partition 1; user/data files fed to `flash put`; raw Partition 2 used only by VM cold swap |

### 5.3.6 SCL dimensions, measurements and limits

| Item | Value / limit |
|---|---:|
| ELF input | `ET_REL` only, non-PIC (`-fno-pic`), no GOT/PLT, no TLS |
| Modules per set | `MAX_SET = 16` (app + **15 libraries max**) |
| Sections per module | `MAX_SECTIONS = 64` (linker script merges C++ sections) |
| Streaming sink | One contiguous final run-address range, **ascending order**, no scatter/back-patch; `.ARM.exidx` appended at end |
| Caller scratch | `scratch` ≥ 32 B; `exidx` scratch = 8 B per entry, 4-byte aligned; writable data needs RAM area |
| Symbol resolution order | OS/supervisor exports first, then shared units/global fixed-VA, then the app group, then app last (patch 0006 `ext_first`) |
| App/library file limits | Seeded `.lib` ≤ 1 MB (`LIB_MAX`); seeded app ≤ 12 MB (kernel image must fit below store); push over serial ≤ 216 KB (221,184 B) and free pool block |
| App store | 12 MB; 256 × 64 B directory slots incl. superblock (255 usable entries); 4 KB extents; 48 cached app entries; fixed 256 KB `Cache Data`; runtime pool of 8 × 64 KB library windows (allocated only for library-using processes); 64 KB process window minus 528 B header |
| Max libraries cached per app group | 16 entries (15 libraries + app); dynamic library files on card (no fixed 24-file cap) |
| `huge` fixture | Optional, not in `--all`: 8,000 functions + 32,768-word table; loaded ~306,944 B ARM / ~363,614 B RISC-V; files **587,388 B / 687,192 B**; can be added with `--app`; not default-seeded |
| Small app size examples | `oper` 4,808/20,976 B file, 3,068/7,940 B placed; `tpc` 6,972/24,136, 3,336/8,912; `mat` 9,144/29,824, 5,464/10,880; `cppdemo` 6,268/3,000; `cppeh` 7,608/3,592 |
| Validation | Host gate **44 passed/0 failed** (includes host `huge` and stream-reloc byte-for-byte tests); `bigcpp` 24/0 on host and both roots; board `--all` self-test ARM 471 pass / 0 fail, RISC-V 469 pass / 0 fail |

# 6. How the four modules cooperate during one `exec`

1. **OS / shell (Module C)** receives `exec APP.elf`. It chooses a free
   slot, opens the FAT32 file as a random-access byte source, validates
   the ELF machine and reads `.unix_needs`.
2. **SCL / OS library scan (Module D)** finds missing imports and their
   library closure. The OS caches missing `.lib` files as `FK_LIBFILE`,
   decides per-app vs ordinary shared vs `.unix_share`, and groups cycles.
3. **OS cache lookup** checks the flash directory. A hit points directly
   at an `FK_APP` extent; a miss lets SCL measure and stream relocations
   into a new flash extent, with globals staged in PSRAM/VRAM/SRAM.
4. **SMMU (Module B)** supplies the process address space: `tlb_space_init`
   creates the ASID/space; page tables/VMA tables come from PSRAM on
   demand; the fixed-VA `.unix_share` mappings are installed per process.
5. **TLB (Module A)** begins translating the process's VRAM accesses as
   soon as code touches `0x60000000`–`0x6FFFFFFF`. On misses, the SMMU
   walks tables, allocates SRAM frames, evicts to PSRAM/SD and inserts
   the Soft-TLB entry.
6. **OS launch** allocates SRAM pool blocks for heap/stacks, builds
   `lib_hdr_t`, registers unwind tables, sets `__unix_sys`, runs library
   and app constructors, then starts native µOS++ threads or a Core 1
   guest supervisor task.
7. **Runtime:** native code executes XIP from flash; VRAM
   data access traps/emulates; syscalls go direct (native) or through
   mailbox RPC (guest); flash data files and FAT32 files stay accessible;
   shared memory coordinates cross-ISA apps.
8. **Exit/kill:** destructors and `atexit` run in reverse; TLB space,
   frames and pool blocks are returned; the cached flash entry and its
   `Cache Data` globals block persist for the next run.

# 7. Memory and storage roles — one master table

| Medium | What lives there | Who uses it | Persistence / concurrency | Capacity / limit |
|---|---|---|---|---:|
| **Flash (16 MB)** | Kernel image XIP, embedded seed arrays, `rv_sup_xip`, 12 MB app store (directory, cached app/lib extents, raw `.lib`, data files, scratch) | CPU XIP / Core 0 loader / Core 1 guest runtime | Persistent; written on cache miss, `flash put`, directory commit; Core 1 parked during write | 16 MB total; current `--all` image ends `0x10269fe0` / `0x1027d5c8` (~2.27/2.34 MiB); `rv_sup_xip` 38,320 B of 64 KB; store 12 MB |
| **SRAM (520 KB)** | Hot MMU/TLB/flash-writer code, kernel `.data/.bss`, stacks, heap 32 KB / 49,456 B (RISC-V with 12 KB main-thread stack), `s_procs[16]` pointer table + pool-allocated descriptors (~900 B each), `s_sram` arena 388/344 KB (frames + pool), supervisors + mailbox, TLB/SHM/store state | Both cores; SMMU frames; process pool; supervisors | Volatile; hot code/data copied from flash at boot; pool/frames dynamic | 520 KB total; lower 512 KB used; top 8 KB unused; floor 64 KB frames; pool max 324/280 KB |
| **PSRAM (8 MB)** | 512 KB L2/L1/VMA tables, 512 KB app area (256 KB temp workspace + 256 KB Cache Data), 512 KB library-window pool (8 × 64 KB runtime), ARM 1 MB heap; PSRAM fast swap 5.5/6.5 MB nominal and top 32 KB swap bitmap | CPU cached alias + DMA uncached alias | Persistent only while powered (contents invalid after power); swap pages hold dirty VRAM state | 8 MB; default fast slots 1,400/1,656 after bitmap; ARM heap 0 on RV; 8 × 64 KB library windows; arena/metadata taken from swap |
| **microSD** | Partition 1 FAT32: `.elf` apps, `.lib` libraries, user/log/data source files; Partition 2 raw cold swap up to 1 GB | OS FAT32 driver and SMMU SD backend, both under TLB/SD lock | Persistent across reboot; swap content invalid/reset at boot; FAT files persist | FAT names up to 63 chars; swap 1 GB nominal, ~1,023.75 MiB minus guard; bitmap max 262,144 slots total; SD 41.66 MHz default |

# 8. The limits that matter most

## 8.1 Hard / software limits

| Area | Limit | Where it comes from | Consequence |
|---|---:|---|---|
| Processes | OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0); descriptors from SRAM pool; runtime library windows; guest tasks decoupled (max 8) | `os_config.json`, `main.cpp`, pool, 8 terminals | More apps share one pool; >8 have no mux window; `exec` reports clean resource errors |
| Address spaces | 16 (`TLB_MAX_SPACES`) | `tlb_smmu.h` | Matches `MAX_PROC_SLOTS = 16` |
| Threads/binds | 64 binds (`MAX_PROC_SLOTS × (2 + uos_threads_per_proc)`); checked on bind | `os_config.json`; TLB port | More bind slots cost SRAM; native thread stacks from heap |
| Stack/heap | Defaults 16 / 8 / 4 KB; stack cap 64 KB; heap can grow by 7 native regions or 4 guest regions | `UNIX_APP_NEEDS`, `unix_abi.h`, `kHeapGrowRegions`, `RT_HEAP_RGNS` | Overflow not caught by guard on main stack in all paths; big buffers belong in VRAM |
| VMAs per space | 85 | one 2 KB PSRAM VMA table | Each `mmap`/region consumes a VMA; no dynamic chaining beyond table |
| Page tables | 256 × 2 KB tables total | 512 KB PSRAM table pool | Shared among L2 tables (1 MB each) and L1/VMA tables; 256 MB coverage max |
| Fixed-VA window | 15 MB (`0x6F000000`–`0x6FEFFFFF`) | SMMU design | Reduces auto `mmap` to 240 MB; shared library data templates + per-process CoW pages use it |
| SHM | 1 MB global region, 16 named segments, name < 24 chars | `posix.h`, `tlb_shm.c` | Each segment has 4 KB guard; segment + guard ≤ 1 MB |
| Swap | PSRAM fast 5.5/6.5 MB nominal (1,400/1,656 exact slots); SD partition 1 GB; total bitmap max 262,144 slots (1 GB) | `os_config`, `tlb_core`, `TLB_MAX_SWAP_SLOTS` | Excess spills to SD; SD is ~20–40× slower than PSRAM per page |
| Flash app store | 12 MB; 256 directory slots incl. superblock; 4 KB extents; last 4 KB scratch; max 48 cached apps; each running instance has its own flash copy | `main.cpp`, `os_config`, `kMaxCachedApps` | Full store evicts oldest unused; changed file misses; data files consume entries/extents |
| App/library modules | <=15 libraries/app, `MAX_SET=16`, `MAX_SECTIONS=64` | SCL patches 0005 (`MAX_SET`) and 0007 (`MAX_SECTIONS`) | More libraries/sections refused at link |
| ELF features | non-PIC `ET_REL`, no TLS, no GOT/PLT; no `std::string`/iostreams unless exported/library | SCL/app build contract | `-fno-pic` required; C++ header-only templates work; broader C++ library code must be in a `.lib` |
| Seeded files | `.lib` ≤ 1 MB; app ≤ 12 MB; pushed file ≤ 216 KB; kernel must stay < store | `cmake/seed-apps.py`, `xfer.py`, linker asserts | App store and RAM pool bound sources; push borrows largest free pool block |
| Flash writes | Core 1 parked while XIP off; sector erase up to ~81 ms; typed UART can be lost; cache miss slow | flash writer | Avoid unnecessary misses; cached exec is fast |

## 8.2 What is *not* a fixed partition

- The process table has 16 entries (`MAX_PROC_SLOTS`), but app memory is **not** a fixed slot:
  code, globals, heap and stacks are placed in the relevant PSRAM/SRAM
  blocks at `exec`; the pool is shared and first-fit with size classes
  (small blocks < 8 KB from top, larger from bottom). **First-fit** means
  scan free gaps and use the first that is big enough; **fragmentation**
  is the leftover tiny gaps that cannot hold a request because blocks
  cannot move without an MMU.
- The SRAM arena is shared: TLB frames and process pool borrow/give pages
  dynamically down to the 64 KB TLB floor.
- The flash app store is a cache not a partition: entries are created on
  first use, evicted when full, and persist across reboots.
- PSRAM swap and SD swap are tiered: the SMMU uses PSRAM slots first and
  spills to SD only when needed.

# 9. Measured behavior (what was actually observed)

All timings below are from the Waveshare RP2350-PiZero at 250 MHz unless
noted. They are measurements recorded in the project docs/builds, not
guarantees for every workload.

| Measurement | Result |
|---|---:|
| Soft-TLB hit (native SMMU trap + emulate) | **~2.12 µs** |
| Full page-table walk miss (PSRAM tables) | **~4 µs** |
| PSRAM fast swap 4 KB write / read, ARM (125 MHz DMA) | **71 µs / 89 µs** = **56.3 / 44.9 MB/s** |
| PSRAM fast swap 4 KB write / read, RISC-V | **74 µs / 92 µs** = **54.1 / 43.5 MB/s** |
| PSRAM CPU memcpy (62.5 MHz, before DMA) ARM / RV32 | 199/258 µs / 270/358 µs |
| microSD SPI1 41.66 MHz 4 KB write / read, ARM | **2,143 / 1,160 µs** = **1.87 / 3.44 MB/s** |
| microSD SPI1 41.66 MHz 4 KB write / read, RV32 | **2,020 / 1,162 µs** = **1.98 / 3.44 MB/s** |
| microSD opt-in PIO 4-bit SDIO 41.66 MHz ARM | **1,449–1,907 / 811 µs** = **2.1–2.76 / 4.93 MB/s** |
| microSD opt-in PIO SDIO 41.66 MHz RV32 | **1,479 / 927 µs** = **2.70 / 4.31 MB/s** |
| Boot with tiered swap + SPI1 41.66 MHz ARM / RV32 | **~6.12 s / ~5.72 s** (SD-only 25 MHz ~40 s) |
| `mat-arm` solo 1000×1000, 6.4 MB working set, ARM native | **23.63 s** (was 33.73 s @ 62.5 MHz); **0 SD wear** when tier ≥ 6.4 MB; current ARM 5.5 MB tier spills ~0.9 MB to SD |
| `mat-riscv` solo 1000×1000, 4.0 MB working set, guest on ARM root | **13.44 s** (was 15.23 s); **0 SD wear** fits 5.5/6.5 MB PSRAM tier |
| `spawn mat-arm mat-riscv` concurrent 10.4 MB | `mat-riscv` ~35.87 s (measured at 62.5 MHz while mat-arm ran); automatic SD spill **8,090 reads / 809 writes, 0 errors** |
| Flash sector erase | up to **~81 ms** per sector (Board spin/park cost) |
| Boot self-test `--all` (110 seeded files) | ARM 471 pass / 0 fail; RISC-V 469 pass / 0 fail |
| Host portability + stream-reloc gate | **44 passed / 0 failed** |

# 10. Why the design is shaped this way

- **Why not put live VRAM data in PSRAM?** Every VRAM access already
  traps and is emulated in software. If the emulated access also crossed
  the QMI bus to PSRAM, the hit cost would rise sharply. PSRAM is also
  already carrying page tables, app globals, library windows, heap and
  swap; using it as the hot page store would destroy the cache hierarchy
  and complicate DMA/cache coherency. SRAM frames are the fast tier.
- **Why 4 KB pages and two-level tables in PSRAM?** A flat 256 MB page
  table would be 65,536 × 8 B = 512 KB of SRAM. A two-level table costs
  only 2 KB per touched 1 MB region and uses PSRAM so SRAM stays for hot
  frames and process blocks. Sparse 192 MB mappings allocate tables only
  when touched.
- **Why a software TLB with ASIDs and zero-IPI shootdown?** Without a
  hardware TLB every access walks PSRAM tables; the 32-entry cache gives
  the ~2.12 µs hit and ASID tags avoid flushing on every thread switch.
  Both cores share SRAM, so clearing both arrays under one hardware
  spinlock is faster than an IPI.
- **Why two roots and Core 1 hot-switch?** RP2350 lets each socket choose
  Arm or RISC-V at reset (`ARCHSEL`). Booting the OS natively in either ISA
  and switching only Core 1 lets the same image run both ISA apps without
  reflashing. The cost is guest cooperation (one thread, one core,
  mailbox round trips, slow VRAM traps).
- **Why ET_REL + SCL instead of linked executables?** The RP2350 has no
  external MMU/host linker; apps/libraries must be findable on FAT32,
  movable, relocatable and shared; C/C++ exception/RTTI metadata and
  per-app state need runtime placement. SCL is freestanding, small and
  patched for ARM and RISC-V. Streaming patch 0007 removes the old 256 KB
  PSRAM code-staging ceiling by writing code directly into flash sectors.
- **Why non-PIC and why fixed-VA `.unix_share` for global sharing?**
  Non-PIC ET_REL is simple and fast; ordinary libraries share code per
  slot with fast PSRAM globals. A global library with fixed virtual data
  addresses can share one code copy across slots without GOT/PIC ABI
  changes, but every writable access traps; it is therefore restricted to
  cold/state-light self-contained libraries. Full PIC/GOT analysis is in
  `PIC.md`, not implemented.
- **Why a flash app store with two directory copies?** Flash is 50 MHz
  QSPI XIP, much larger than SRAM/PSRAM and persistent. Caching linked
  code there removes repeated SD reads/relocations. Alternating 16 KB
  directory copies with superblock/sector/entry CRCs make power-cut
  writes safe; old entries survive until the new commit; eviction keeps
  the newest working set. The writer must park Core 1 and disable XIP,
  so writes are deliberately rare.
- **Why tiered swap and SPI1 default?** PSRAM fast swap is ~20–40× faster
  per page than SD and wears no card; SD Partition 2 is a 1 GB safety
  net. SPI1 41.66 MHz is the robust default; PIO 4-bit SDIO is faster but
  opt-in and requires a one-time power cycle after SPI mode.
- **Why variable SRAM pool and dynamic object lists?** Fixed 24+16+4 KB
  slots wasted memory and rejected large apps. The current pool shares
  SRAM across apps; small blocks pack at the top, large blocks first-fit
  from the bottom, and the TLB lends/borrows frames with the pool. Per-app
  atexit/unwind lists and dynamic library lists remove several old fixed
  caps.

# 11. Source and documentation map

| Intended reader / task | Best files |
|---|---|
| Build, flash, tools, options, os_config validation | `README.md`, `tests/rp2350-unix-mixt/host/README.md` |
| Virtual memory, SMMU, TLB, swap, shell, terminals, benchmarks | `docs/ABSTRACT.md`, `docs/ABSTRACT_explained.md`, `docs/TLB-SMMU-MIXT.md`, `example.md` |
| Step-by-step `exec`, library scan, cache, launch, kill | `execution_steps.md` |
| Code in flash, data in VMEM; `bigcpp` benchmarks | `docs/big_code_and_data.md` |
| App/Library store and shared-library design | `docs/libraries.md`, `docs/psram_flash_apps_design.md`, `PIC.md` |
| Writing/building apps and libs; ABI and syscalls | `docs/new_app.md`, `docs/cpp_apps_design.md`, `docs/elf_combinations.md`, `tests/rp2350-unix-lite/unix_abi.h` |
| Dynamic memory analysis and implemented dynamic changes | `docs/dynamic_design.md` |
| Actual SMMU/OS code | `tlb_smmu/src/`, `tlb_smmu/include/`, `tests/rp2350-unix-lite/main.cpp`, `tests/rp2350-unix-lite/fat32.cpp`, `tests/rp2350-unix-lite/libunix/`, `tests/rp2350-unix-lite/rv_sup/`, `tests/rp2350-unix-mixt/{arm_sup,shared}/` |
| Current compiled sizes/headroom | `build/arm/rp2350-unix-lite.map`, `build/riscv/rp2350-unix-mixt-rv.map`, `build/*/gen/os_config.h` |
| Changes/patches | `patches/SCL-shared-new/`, `patches/micro-os-plus-iii/`, `patches/elf32_read_parse-new/` |
| PDF build | `docs/build-pdf.sh` |

# 12. Reconciliation notes: where older docs disagree with current code

These are common stale numbers/facts in the long docs; this synthesis uses
the code/build values:

| Older statement / confusion | Current code/build truth |
|---|---|
| "ARM root kernel runs from SRAM" | Both roots execute kernel `.text`/rodata from Flash XIP; only hot `libtlb_smmu` code, `.psram_ram`, flash writer/hot data are copied to SRAM |
| "32 VMAs per address space" | **85 VMAs** (one 2 KB PSRAM table); `TLB_MAX_VMAS` derives from table size |
| "32 frames / 64 KB fixed frame pool" | Arena is **388 KB / 97 frames** ARM, **344 KB / 86 frames** RISC-V |
| "rv_sup 5,404 B / arm_sup 18,740 B" | Current binaries: `rv_sup.bin` **6,144 B** (SRAM) + `rv_sup_xip.bin` **38,320 B**; `arm_sup.bin` **20,220 B** |
| "process entry 900 B always / VRAM tables in SRAM" | **896 B ARM / 848 B RISC-V**; L1/VMA/L2 tables are in the 512 KB PSRAM pool, allocated lazily |
| "fixed 16-entry atexit table" | Dynamic list nodes from the app's heap (40-handler self-test); no 16 cap |
| "guest heap fixed / only ARM grows" | Native heap grows up to 7 regions; guest heap grows up to 4 regions via `RV_RPC_HEAP_GROW` |
| "0x6F000000 is library data start / 15 MB private" | Fixed library window is 15 MB `0x6F000000`–`0x6FEFFFFF`; page `0x6F000000` is each process's `__unix_sys` word, library data starts at `0x6F001000`; SHM is `0x6FF00000`–`0x6FFFFFFF` |
| "PSRAM fast swap is exactly 5.5/6.5 MB, 1,408/1,664 slots" | Nominal region 5.5/6.5 MiB; boot-sized swap bitmap (up to 32 KB) is taken from PSRAM top, leaving **1,400/1,656** exact 4 KB fast slots for a 1 GB card |
| "Dynamic process admission is design-only / `max_procs = 6` is fixed" | Implemented on this branch: OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default `0`), pool-allocated descriptors, runtime library-window bitmap (8 × 64 KB default), guest tasks decoupled from slots |
| "Big code needs paging or overlays" | No: code and libraries run only from flash (up to the 12 MB store); app files wait on the SD card; big data goes to VMEM (`docs/big_code_and_data.md`) |
| "App store directory 253/256 entries" | Each 16 KB copy = 256 × 64 B slots, slot 0 is superblock, entries 1..255 usable (255 entries per copy; two copies) |
| "Flash code staging limited to 256 KB" | That was the old PSRAM code cap; streamed SCL patch 0007 writes code directly to flash extents. The first 256 KB of the app area is now only link workspace |
| "Pushed/transfer limit is fixed 40 KB or fixed buffer" | `rx`/`tx` borrow the largest free SRAM pool block; `xfer.py` caps at **216 KB (221,184 B)** for the smaller configured pool; actual limit may be smaller |
| "VMAs 32 / 6 slots / 8 terminals / 16 libraries" | 85 VMAs; dynamic process admission up to 16 slots (`MAX_PROC_SLOTS`); 8 app terminals; 15 libraries per app (16 module-set max); 16 TLB spaces; 16 SHM segments; 8 runtime library windows by default |
| "The old 5.5/6.5 MB tier fits mat-arm 6.4 MB" | The ARM root has only 5.5 MB nominal (less after bitmap), so `mat-arm` 6.4 MB spills about 0.9 MB to SD; RISC-V 6.5 MB still fits solo solvers |

# 13. Closing summary in ten plain sentences

1. The RP2350 is a dual-ISA microcontroller with plenty of Flash and PSRAM
   but no MMU; this project creates a Unix-like multiprocess system on it.
2. `libtlb_smmu` turns a protected 256 MB window into software-managed
   virtual memory: every access traps, the handler walks 2-level tables in
   PSRAM, loads a 4 KB page into an SRAM frame and emulates the instruction.
3. A 32-entry per-core software TLB with ASID tags and direct cross-core
   shootdown makes repeated accesses fast (~2.12 µs) and avoids flushing on
   thread switches.
4. Live virtual pages are always in SRAM frames; PSRAM is the fast swap and
   page-table tier, and microSD is the cold-swap tier. Code never runs
   from VRAM.
5. µOS++ IIIe SMP and `main.cpp` form the Linux-like layer: two roots,
   hot-switched Core 1 guests, processes, shell, FAT32 files, terminals,
   shared memory, syscalls and runtime.
6. Apps and libraries are compiler-produced relocatable ELF objects; SCL
   links them at `exec`, streams code directly into a 12 MB persistent
   Flash app store, and runs cached code XIP.
7. The process memory split is: code only in Flash (XIP); globals in
   PSRAM `Cache Data`, library windows or fixed-VA VRAM; heap/stacks in the
   SRAM pool with PSRAM heap growth on ARM; big data in VMEM.
8. Ordinary shared libraries are linked once per slot with fast PSRAM
   globals; `.unix_share` libraries share one code copy globally and put
   private CoW data at fixed VRAM addresses, paying a trap per global access.
9. The design keeps explicit trap-safe bounds but admits work dynamically:
   `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0; pool
   descriptors, runtime library windows, decoupled guest tasks),
   85 VMAs, 16 tables/SHM/process spaces, 15 libraries/app, 64 sections,
   64 KB stack cap, 12 MB app store, 48 cached apps, 1 GB swap total.
10. The system is verified by a 44-test host gate, the `bigcpp` suite and
    board self-tests (ARM 471 pass / 0 fail, RISC-V 469 pass / 0 fail with `--all`);
    measured PSRAM DMA is ~71–92 µs per 4 KB page and SD SPI1 ~1.2–2.1 ms,
    which explains why the fast tier is PSRAM and SD is only the cold safety
    net.
