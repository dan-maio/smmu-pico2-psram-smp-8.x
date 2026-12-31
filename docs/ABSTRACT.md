---
title: "RP2350 Software MMU, Soft-TLB & Dual-Root Heterogeneous Unix-Lite OS"
subtitle: "Plain-English Technical Abstract: Virtual Memory, POSIX Shell, Multiplexed Terminals, OpenOCD Workflow, and Userland App Development"
date: "22 December 2026"
---

*Paths are relative to the repository root (branch `code-in-flash`), and the OS is built with CMake on µOS++ IIIe SMP, fetched by `scripts/clone-deps.sh` (Section 5.3).*

*Branch `code-in-flash` (22 December 2026): code and libraries run only from flash (XIP); app and `.lib` files stay on the SD card until `exec` links them into the flash app store; big data goes to VMEM. The earlier code-VMEM paging, overlays and RAM code loader were removed (`docs/big_code_and_data.md`). OS-decided dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16`: process descriptors come from the SRAM pool, library windows (`lib_area_kb / lib_window_kb`, 8 by default) are allocated per library-using process, guest mailbox task IDs are decoupled from slots, `max_procs` is an optional cap (default 0), and `exec` returns clean errors for exhausted resources.*

*Current configuration: PSRAM swap tier 5.5 MB ARM / 6.5 MB RISC-V; shared SRAM arena 388 KB / 97 frames ARM and 344 KB / 86 frames RISC-V.*


# 1. Executive Summary

This project turns a **Raspberry Pi RP2350B microcontroller** (Waveshare
RP2350-PiZero: 520 KB SRAM, 16 MB QSPI Flash, 8 MB QSPI PSRAM, microSD slot,
**no hardware MMU**) running at **250 MHz** into a Linux-style virtual-memory
operating system (**RP2350-UnixMixt**) that boots from a **single C++ codebase**
as either **2× Arm Cortex-M33 SMP** or **2× Hazard3 RISC-V SMP**, while
transparently running apps compiled for the **other** architecture by
hot-switching Core 1 on the fly without rebooting.

Every process — whether Arm or RISC-V — sees a **255 MB private virtual
address space** (`0x60000000`–`0x6FEFFFFF`), **1 MB of global POSIX shared
memory** (`0x6FF00000`–`0x6FFFFFFF`), a **FAT32 filesystem**, and its own
**interactive terminal window** over a single 115200-baud UART wire.

Every app is an **`.ELF` file**, the compiler's relocatable object, written
as a normal C or C++ program (`main (argc, argv)`, `printf`) with the small
C library libunix. The OS places and links it at `exec` (SCL's
`scl::reloc`). C++ apps of both ISAs get global objects, `new` / `delete`,
exceptions and RTTI on both roots. Apps share libraries (`.lib` files)
that `exec` finds from their symbols and links once per process slot into
flash, among them all of newlib (`libc-arm.lib`, `libc-riscv.lib`); a
self-contained library marked `.unix_share` is instead one global
fixed-VA SMMU-aliased library per ISA (Section 6).

Code runs only from flash: app and library files stay on the SD card
until `exec` stream-links them into the flash app store, where they run
in place (XIP) and stay cached until room is needed. Big data goes to
VMEM. Section 2.8 and `docs/big_code_and_data.md` explain it, with the
`bigcpp` C++ test and its benchmarks.

| Capability | Design | Hardware-Verified Result (250 MHz) |
|---|---|---|
| Virtual address window | 256 MB (`0x60000000`–`0x6FFFFFFF`), 4 KB pages | 255 MB private / ASID + 1 MB global SHM |
| Page tables & Soft-TLB | 2-level demand `L1 → L2` (PSRAM) + per-core 32-entry 2-way ASID TLB | `~2.12 µs` TLB hit (`2.13×` vs 1-entry cache), `0 B` SRAM for L2 |
| 3-tier memory backing | 64–388 KB SRAM cache ARM / 64–344 KB RISC-V (97/86 frames idle) + **5.5 / 6.5 MiB PSRAM swap** (1,400/1,656 usable 4 KB slots after top bitmap) + **1 GB microSD** | PSRAM **56.3 / 44.9 MB/s** (ARM), **54.1 / 43.5 MB/s** (RV32); SD **3.44 MB/s** SPI1 (default) / **4.93 MB/s** opt-in PIO 4-bit SDIO |
| Dual-root SMP + cross-ISA | Unpinned µOS++ IIIe SMP; live `ARCHSEL` Core 1 switch | boot self-test with all 66 apps and 44 libraries: 471 checks pass on ARM, 469 on RISC-V |
| Code in flash | Apps and libraries linked from the SD card into the 12 MB flash app store at the first `exec`, run XIP, one copy per running instance | `bigcpp` (C++ app + 3 shared libraries, 2 MB of data in VMEM): 24/24 checks native and guest on both roots; benchmarks in `docs/big_code_and_data.md` |
| Real 1000×1000 float solvers | `mat-arm.elf` (6.4 MB, hw FPU) & `mat-riscv.elf` (4.0 MB, soft-float) | **23.6 s** (`mat-arm`) & **13.4 s** (`mat-riscv`), `max\|x-x_true\| < 5e-6 PASS`, `0` SD wear |

# 2. Virtual Memory: Software MMU (`libtlb_smmu`) & Soft-TLB Techniques

## 2.1 Hardware Trap Tripwire (No Hardware MMU Required)

The RP2350 has no hardware MMU, so `libtlb_smmu` turns hardware memory
protection into an invisible trap window covering `0x60000000`–`0x6FFFFFFF`:

- **On Arm Cortex-M33:** two overlapping ARMv8-M MPU regions cover the 256 MB
  window; every load, store, FPU load/store (`vldr`/`vstr`), or exclusive atomic
  (`ldrex`/`strex`) raises a synchronous **`MemManage`** fault before hitting
  the bus.
- **On Hazard3 RISC-V:** a NAPOT PMP entry (not locked; Hazard3's
  `PMPCFGM0` applies it to M-mode too) marks the same 256 MB window
  No-Access, raising synchronous Load/Store access faults
  (`mcause = 5` / `7`).

Inside the fault handler, `libtlb_smmu` decodes the faulting Thumb-2 or
RV32I/RV32C instruction, translates the virtual address to a resident 4 KB SRAM
frame (paging in from PSRAM or microSD if needed), emulates the exact memory
access, advances `PC`, and returns seamlessly to user C/C++ code.

## 2.2 2-Level Demand Page Tables (`L1 → L2`)

A flat page table for 256 MB (`65,536 × 8 B`) would consume 512 KB of SRAM —
almost the entire chip. Like Linux and Arm Cortex-A, `libtlb_smmu` splits the
table into two levels:

- **L1 Directory (`1 KB` per address space):** 256 pointers, each representing
  a 1 MB chunk.
- **L2 Page Tables (`2 KB` each, 256 PTEs):** allocated **lazily on first
  touch** from a shared pool of 256 L2 tables (`512 KB`) placed in external
  QSPI PSRAM (`0x11000000`). Result: **0 bytes of SRAM** spent on L2 tables,
  and a `192 MB` sparse `tlb_mmap()` completes in microseconds.

## 2.3 Per-Core 32-Entry ASID Software TLB & Zero-IPI Shootdown

Walking `L1 → L2` in PSRAM on every trapped access costs ~4 µs. Each CPU core
therefore keeps a **32-entry, 2-way set-associative Software TLB** (`16 sets ×
2 ways`) in zero-wait-state SRAM, tagged with **`(ASID, VPN)`**:

- **No TLB flush on context switch:** because each process carries a unique
  16-bit ASID, µOS++ IIIe SMP thread switches leave both cores' TLBs intact.
- **Zero-IPI cross-core shootdown:** all page-table mutations (`tlb_munmap`,
  `tlb_mprotect`, Clock-LRU eviction) hold RP2350 hardware **SIO spinlock 31**.
  Because both cores' Software TLBs live in shared SRAM, the mutating core
  clears stale entries in **both** Core 0 and Core 1 TLBs directly — no
  inter-processor interrupts required.

## 2.4 Three-Tier Physical Memory Hierarchy

| Tier | Physical Medium | Capacity | Role & Throughput |
|---|---|---:|---|
| **Tier 1 (Hot)** | Internal SRAM | the SRAM arena's frames the pool leaves: 388 KB (97 × 4 KB) idle on ARM, 344 KB (86) on RISC-V, at least 64 KB | Resident active pages, Clock-LRU eviction |
| **Tier 2 (Fast Swap)** | Uncached QSPI PSRAM | **`5.5 MiB`** ARM / **`6.5 MiB`** RISC-V (32 KiB top bitmap leaves 1,400 / 1,656 usable 4 KB slots) | Auto-tuned **125.0 MHz** QMI (`CLKDIV=2`, centered `RXDELAY`, 64 KB DMA-verified at boot) + **RP2350 32-bit DMA CH0**: **56.3 MB/s wr (`71 µs`) / 44.9 MB/s rd (`89 µs`)** on ARM; **54.1 / 43.5 MB/s** on RISC-V |
| **Tier 3 (Cold Swap)** | microSD MBR Partition 2 (`0x82`) | **`1 GB`** (`262,080` slots) | Automatic spill when working sets exceed the PSRAM tier; **SPI1 @ 41.66 MHz** default (**3.44 MB/s rd / ~2.0–2.5 MB/s wr**), or opt-in **PIO0 4-bit SDIO @ 41.66 MHz** (**4.93 MB/s rd / 2.7 MB/s wr**) |

`swap_alloc_l()` always fills the PSRAM part of the bitmap first (`__builtin_ctz`) and
spills to microSD only when it is full. Workloads that fit it (nominal 5.5/6.5 MiB) run with **zero microSD
wear**. `PSRAM_SWAP_MB_STR` is generated from `TLB_PSRAM_SWAP_OFF` by
`cmake/os-config.cmake`.

## 2.5 Kernel C++ Virtual Memory & POSIX Virtual-Memory API

- **Linker-placed globals (`TLB_VRAM_BSS` / `TLB_VRAM_DATA`):** linker scripts
  define a `VRAM` region (`0x60000000`, `256M`, `NOLOAD` for `.vram_bss`),
  allowing multi-megabyte C/C++ arrays (e.g. `static float A[2000][2000]`)
  without overflowing Flash or SRAM.
- **Transparent `new[]` / `delete[]`:** a hybrid µOS++ `pmr::memory_resource`
  routes small allocations (`< 8 KB`) to SRAM and large allocations (`>= 8 KB`)
  to `tlb_vmalloc_global()` with automatic trailing 4 KB guard pages.
- **POSIX VM & Shared Memory IPC (`tlb_smmu/include/tlb_smmu/posix.h`):** `tlb_mmap`,
  `tlb_munmap`, `tlb_mprotect`, `tlb_msync`, `tlb_madvise`, `tlb_vmalloc`,
  `tlb_vfree`, plus **named shared memory** (`tlb_shm_open`/`close`/`unlink`)
  in the global ASID-0 window `0x6FF00000`–`0x6FFFFFFF` (1 MB) visible at the
  exact same virtual address to all Arm and RISC-V apps. The 15 MB below it
  (`0x6F000000`–`0x6FEFFFFF`) is reserved for globally shared fixed-VA
  library data mapped privately per process (Section 6.6).

## 2.6 Mechanics & Operation Diagram (With a Real Worked Example)

Every virtual address inside `0x60000000`–`0x6FFFFFFF` splits cleanly into an
8-bit L1 index, an 8-bit L2 index, and a 12-bit byte offset inside a 4 KB page:

![The 32-bit virtual address: L1 index, L2 index, page offset](figures/va-bits.svg){width=100%}

End-to-end operation from hardware trap through Soft-TLB, 2-level walk,
Clock-LRU eviction, zero-IPI shootdown, and 3-tier swapping:

![One VRAM access: trap, Soft-TLB, page walk, eviction, swap](figures/trap-flow.svg){width=85%}

**Real worked example (`mat-arm.elf`, `ASID = 3`, Core 0, `va = 0x60205028`):**

1. **Bit split:** `rel = 0x00205028` → `VPN = 0x0205` (page 517), `L1 = 2`,
   `L2 = 5`, `offset = 0x028` (byte 40), `tag = 0x00030205`,
   `set = (0x0205 ^ 0x0020 ^ 0x0003) & 0xF = 6`.
2. **Fast path (TLB hit, `~2.12 µs`):** `G.tlb[0][6]` matches `0x00030205` →
   SRAM frame #16 (`0x20017000`). The handler reads 4 bytes from
   `0x20017028` into `s0`, advances `PC += 4`, and returns with zero PSRAM or
   SD traffic.
3. **Cold swap path (TLB miss + all available SRAM arena frames full):**
   - Page walk reads `space->l1[2]` (SRAM) → L2 table at `0x11001800` (PSRAM)
     → `pte[5]` = `SWAPPED(slot 412)` (`412 < 1,400`, ARM root → PSRAM `0x1541C000`).
   - Clock-LRU picks dirty victim frame #16 (`0x20017000`, `VPN = 0x0014`),
     shoots down `0x00030014` in both Core 0 and Core 1 TLBs, allocates free
     fast-tier PSRAM slot #519 (`0x15487000`), and **DMA CH0** writes 4 KB at
     125 MHz in **`71 µs`** (or spills to microSD Partition 2 slot `>= 1,400`
     if more than 5.5 MB is swapped out).
   - **DMA CH0** reads slot #412 (`0x1541C000 → 0x20017000`) in **`89 µs`**,
     marks `pte[5]` resident, inserts `0x00030205` into `G.tlb[0][6]`, loads
     `s0` from `0x20017028`, and resumes (`~160 µs` total vs `~3.3 ms` on SD).
   - When `mat-arm.elf` calls `sys_vread (TILE (k, k), C, sizeof (tile_t))` for a tile at `0x60205000`, this
     lookup runs **once** for the whole 2,500-byte tile instead of 625 traps.

## 2.7 How the 1 GB microSD Swap Works

When total swapped-out memory exceeds the PSRAM fast tier (for example
during `vtest` 16 MiB or `vmem-arm.elf` 16 MB), `libtlb_smmu` seamlessly spills
cold 4 KB pages onto a dedicated raw partition on the onboard microSD card:

![The microSD card: FAT32 partition, raw swap partition, the swap slots](figures/sd-layout.svg){width=100%}

**How it operates step by step:**

1. **Zero-FS-corruption MBR discovery at boot (`backend_sdcard.cpp`):** the
   driver reads Sector 0 (MBR), checks `0x55AA`, and scans the four primary
   entries for Linux swap (`type == 0x82`, `>= 16 MiB`). It locks onto
   that partition's first sector (`swap_lba`, then `base_lba` of the
   backend; capped at `1,024 MiB`), leaving Partition 1 (`FAT32`, mounted
   by `fat32.cpp`) completely untouched by paging traffic.
2. **Unified swap bitmap (`g_swap_bitmap`, 32 KB for 1 GB, at the top of PSRAM, sized from the swap found at boot):** tracks all
   `262,144` × 4 KB slots (`1 bit/slot`). On every dirty eviction,
   `swap_alloc_l()` always checks PSRAM slots `0..1,399` first (ARM; `0..1,655` on RISC-V) via
   `__builtin_ctz`. Only when the PSRAM tier is full does a **circular
   rover** (`G.swap_hand`) allocate across the SD slots after it (to `262,143`), spreading
   writes evenly across the partition on top of the card's internal FTL.
3. **One multi-block transfer per 4 KB page:** each 4 KB page equals exactly
   **8 consecutive 512-byte sectors** (`LBA = base_lba + (soff >> 9)`),
   transferred in a single SD transaction:
   - **Swap-in (read):** `CMD18` (Read Multiple Block) + `CMD12` (Stop) —
     `~1.16 ms` (`3.44 MB/s`) on default 41.66 MHz SPI1, or `~0.81 ms`
     (`4.93 MB/s`) on opt-in PIO0 4-bit SDIO.
   - **Swap-out (write):** `CMD25` (Write Multiple Block) + `0xFD` stop token —
     `~1.6–2.1 ms` (`~2.0–2.5 MB/s`) on SPI1, or `~1.5 ms` (`2.7 MB/s`) on
     PIO0 4-bit SDIO.
   - **Zero XIP stall & live LED:** the microSD slot sits on dedicated
     Waveshare RP2350-PiZero pins (`GPIO 30=SCK`, `31=CMD/MOSI`, `40=D0/MISO`,
     `41=D1`, `42=D2`, `43=D3/CS`) driven by hardware `SPI1` (`0x40088000`) —
     completely independent of QSPI Flash/PSRAM. `GPIO 5` flickers at `~20 Hz`
     strictly during SD transfers and stays dark whenever workloads fit inside
     the PSRAM tier.
4. **Immediate reclamation, reboot reset & one-time card setup:** when an app
   calls `munmap`/`vfree` or exits, `swap_free_l()` clears its bitmap bits in
   both tiers (`free` returns to `0 KB` used). On every reboot, `tlb_init()`
   zeroes the entire 32 KB swap bitmap (freeing all 1 GB instantly) and
   `tlb_sd_clean_swap()` scrubs the first and last 64 KB of Partition 2
   without touching Partition 1 (FAT32). To prepare a blank card once on Linux:

```sh
sudo scripts/format-sdcard.sh /dev/sdX 1024
```

## 2.8 Executable Code: Flash Only

Code and libraries run only from flash (XIP). App files (`.elf`) and
libraries (`.lib`) are kept on the SD card. At the first `exec` the OS
links the app and the libraries it imports straight into the 12 MB flash
app store (SCL streams the relocated code into a flash extent; no copy of
the code in RAM), writes the directory entry last, and runs the app from
there; its globals go to a fixed PSRAM block, its heap and stack to the
SRAM pool. Later runs start from the flash copy without reading the card
(the key is the file's size, CRC-32, ISA and the OS build). A second
instance of a running app gets its own copy; copies that are not running
are dropped, oldest first, when the store needs room. An app that cannot
be placed in flash is refused with the reason: there is no RAM loader, no
code paging and no overlays. Big data goes to VMEM (Sections 2.1–2.7).
The plain explanation, the `bigcpp` test (a C++ app with three shared C++
libraries and 2 MB of data in VMEM) and its benchmarks are in
`docs/big_code_and_data.md`.

# 3. Dual-Root Heterogeneous SMP OS & POSIX-Style Shell

## 3.1 One Source File, Two Boots (`ARM Root` or `RISC-V Root`)

`tests/rp2350-unix-lite/main.cpp` compiles for either ISA (`__riscv`
selects `ROOT_RV = 1`):

- **ARM root (`rp2350-arm:/# `):** 2× Cortex-M33 running µOS++ IIIe SMP from
  SRAM. Arm apps (`.ELF`, `e_machine` = ARM) run natively as unpinned SMP
  threads across both cores (`AFF=0+1`). Launching a RISC-V app takes Core 1
  offline via
  `scheduler::cpu_online(1, false)`, loads the Hazard3 guest supervisor
  (`rv_sup.bin`, 6,144 B at `0x2007C000`; its C++ runtime runs from flash at
  `0x103F0000`), sets `ARCHSEL = 0x2`, resets Core 1, and
  serves its syscalls/VRAM traps through the shared `0x2007F000` mailbox. When
  the last RISC-V app exits or is killed, Core 1 automatically switches back to
  Cortex-M33 SMP.
- **RISC-V root (`rp2350-riscv:/# `):** 2× Hazard3 RV32 running µOS++ IIIe SMP
  from XIP Flash. RISC-V apps run natively on both cores; Arm apps hot-switch
  Core 1 to Cortex-M33 via the `arm_sup.bin` supervisor (`0x2007A000`,
  20 KB, with the C++ runtime of ARM guests; `ARCHSEL = 0x1`) and switch back automatically when done.
- **Zero thread pinning:** no user or kernel thread is ever pinned to Core 0;
  µOS++ wake placement dispatches woken threads to idle peer cores via IPI.

## 3.2 Interactive Shell Commands

The shell provides full line editing (arrow keys, Home/End, Delete, 16-entry
history, `Ctrl-C`, `Ctrl-L`) and non-blocking multitasking for many
concurrent processes (OS-decided admission up to `MAX_PROC_SLOTS = 16`;
`max_procs` is an optional cap, default 0):

The process pool now admits apps dynamically up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` default);
the `s_procs[16]` pointer table is the trap-safe index and
descriptors are allocated from the SRAM pool.

| Group | Commands | Purpose |
|---|---|---|
| Files (FAT32 Part 1) | `ls`, `cat <f>`, `write <f> <txt>`, `rm <f>` | Inspect and edit files on the SD card |
| Host file transfer | `rx <f> <sz>`, `tx <f>` | CRC32-checked UART0 upload/download (`xfer.py`) |
| Process control | `exec [-u] [-l lib]... <app> [args]`, `spawn <a1> [a2..]`, `ps`, `kill <id\|name\|all>`, `wait` | Launch any mix of ARM + RV32 `.ELF` apps; prompt returns immediately; `-u`: a native app in user mode |
| Memory & IPC | `free`, `shm [rm\|clear]`, `vtest`, `sdbench`, `flash [ls\|test\|check\|put <f> [name]\|rm <name>\|clear\|evtest\|pctest]`, `lib [ls\|rm <name.lib>]`, `bench <app> [runs]`, `memstat` | Live SRAM/PSRAM/SD/TLB counters, per-app stack/heap use (`memstat`), SHM segments, 16 MiB `new[]` test, 256 KB SD + PSRAM DMA benchmark, the flash app store (code cache, data files) |
| System & terminals | `uname`, `arch`, `echo <txt>`, `mux [on\|off]`, `help`, `exit` | Root ISA/clocks, live `ARCHSEL_STATUS` & switch count, framed mux mode |

# 4. Multiplexed Multi-Window Terminals (`mux.py`, `term.py`, `xfer.py`)

## 4.1 One UART Wire, Up to 8 Dynamic App Windows

The RP2350 has a single 115200 8N1 serial link (UART0 on `GPIO0`/`GPIO1`)
bridged to Linux via the XV-Link CMSIS-DAP probe (`/dev/ttyACMx`). Terminal
channels are completely decoupled from CPU count:

- **Channel `0`:** always the root shell (`rp2350-arm:/# ` or
  `rp2350-riscv:/# `).
- **Channels `1..8`:** assigned lazily on the **first** `puts`/`getc` call of
  an app (ARM or RISC-V) and closed automatically on exit or `kill`. Headless
  apps (like `quiet-arm.elf`) open **zero** windows.
- **Atomic framing (`mux on`):** frames are bracketed by ASCII `RS` (`0x1E`)
  and `US` (`0x1F`) under RP2350 SIO spinlock 1 so dual-core prints never
  interleave:
  - Board → PC: `<RS><ch><text><US>` (data), `<RS>O<ch><pid>:<name><US>`
    (open pane), `<RS>C<ch>[K:]<exit><US>` (close pane).
  - PC → Board: plain bytes go to the root shell; `<RS>I<ch><keys><US>` routes
    keystrokes directly into app `<ch>`'s 64-byte stdin ring (`sys->getc()`).

## 4.2 Host Views & XV-Link Probe Reliability Fixes

- **Split-screen TUI (`./shell.sh --root arm --mux`):** left pane = shell,
  right stack = live app windows; switch keyboard focus with `Ctrl-W`, `F2`, or
  mouse click; `PgUp`/`PgDn` or the mouse wheel scrolls each pane's own
  scrollback; `Ctrl-K` clears exited panes; a mouse drag copies text
  (OSC 52 / `wl-copy` / `xclip`), a middle or right click or the terminal's
  paste types it into a window, paced; `Ctrl-]` quits cleanly (sends
  `mux off`).
- **Linux PTYs (`./shell.sh --root riscv --pty`):** exposes `/tmp/rp2350-root`
  and dynamic `/tmp/rp2350-tty1..N` for standard terminal tools (`screen`,
  `tio`, `cat`).
- **Plain terminal (`./shell.sh --root arm` / `--attach`) & file transfer
  (`--push` / `--pull` / `--cmd`):** exclusive `TIOCEXCL` serial access via
  `term.py` and `xfer.py`.
- **XV-Link (`0416:5951`) 1 KB ring-buffer fix:** if >1 KB arrives while
  `/dev/ttyACMx` is closed, XV-Link's internal CDC-ACM ring wraps by 1 KB
  because Linux `cdc_acm` skips USB `SET_LINE_CODING` when reopening at cached
  `115200`. All host tools (`mux.py`, `term.py`, `xfer.py`) automatically
  bounce **`9600 → 115200`** on open to force `SET_LINE_CODING` and reset the
  probe to 0-byte lag, `main.cpp` pauses 2 s before printing in `INTERACTIVE_SHELL=ON`
  builds, and `shell.sh` auto-detects `/dev/serial/by-id/*XV-Link*`.

# 5. Building, Flashing & OpenOCD Workflow

## 5.1 Everyday Launcher (`shell.sh`)

```sh
cd cortex-m33-pico2
xpm install                          # once: compilers + OpenOCD (Section 5.3)
scripts/clone-deps.sh                # once: fetch µOS++ (Section 5.3)

./shell.sh --root arm --mux          # ARM root (PSRAM DMA + SPI1 42M)
./shell.sh --root riscv --mux        # RISC-V root (same defaults)
./shell.sh --root arm                # plain terminal (full boot log)
./shell.sh --root arm --sdio         # opt-in PIO 4-bit SDIO @ 41.66M
./shell.sh --mux                     # attach split-screen UI (no flash)
./shell.sh --push myapp-arm.elf          # upload custom app over UART0
```

## 5.2 How OpenOCD Safely Flashes Both ARM and RISC-V Images

Switching between ARM and RISC-V firmware uses a **two-step OpenOCD sequence**
through the XV-Link CMSIS-DAP probe (`0416:5951`, SWD 2 MHz, `FLASHSIZE
0x1000000`, executed automatically by `shell.sh`):

```sh
# Step 1: Hardware rescue reset (works even if board is running RISC-V)
openocd \
  -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
  -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
  -c "set RESCUE 1" \
  -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
  -f target/rp2350.cfg -c "init; shutdown"

# Step 2: Force ARCHSEL=0, pulse PROC1 reset, program + verify, run
openocd \
  -f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951" \
  -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000" \
  -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" \
  -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled" \
  -f target/rp2350.cfg \
  -c "init" \
  -c "targets rp2350.cm0; halt; mww 0x40120158 0; \
      mww 0x40018004 0x01000000; mww 0x40018004 0; \
      rp2350.cm1 arp_examine" \
  -c "reset init" -c "program $ELF verify" -c "reset run" -c "shutdown"
```

**What each step does:**

1. **Rescue reset (`set RESCUE 1`):** halts RP2350 in its boot ROM so the Arm
   debug ports are reachable even if the chip was previously running Hazard3
   RISC-V.
2. **Clean dual-core program:** halts `rp2350.cm0`, forces `ARCHSEL = 0`
   (`mww 0x40120158 0`), pulses `PSM_FRCE_OFF.PROC1` (`0x40018004` bit 24) so
   Core 1 re-attaches cleanly (`rp2350.cm1 arp_examine`), then runs
   `reset init; program $ELF verify; reset run; shutdown`.
   - *RISC-V note:* right after `reset run`, a RISC-V `IMAGE_DEF` switches the
     cores to Hazard3 and drops the Arm DAP, so OpenOCD exits with status 1
     even though flashing succeeded; `shell.sh` checks for `Verified OK` in
     OpenOCD's log.
3. **Automated semihosting run & live SWD inspection:** `run.sh` of the old `mmu` tree (its working folder was removed on 23 December 2026; its history is in `~/Downloads/GIT/cortex-m33-mmu.git`) (`mmu/tlb_smmu/tests/rp2350-unix-lite/run.sh`;
   not in this folder) replaces `-c "reset run"` with `-c "reset init" -c "targets rp2350.cm0"
   -c "arm semihosting enable" -c "resume"` for `INTERACTIVE_SHELL=OFF` ARM tests.
   Live status can also be read non-intrusively via `mdw` on `ARCHSEL_STATUS`
   (`0x4012015C`) or `UART0` registers (`0x40070018..30`).

## 5.3 Configuration & Building (Board Shell, Kernel & Userland Apps)

Everything builds with CMake. µOS++ IIIe SMP comes from
`scripts/clone-deps.sh`: it clones, once, only the packages the two roots use
from `github.com/dan-maio` into `build/xpacks/@micro-os-plus/`:
- the kernel `micro-os-plus-iii` (branch `smp-development-8.1`), which holds
  `cpu_online()`, the wake placement and the PSRAM, multicore and mutex fixes,
  with the local patches of `patches/micro-os-plus-iii/` (switch hooks, Core 1's
  `mscratch`, the weak C++ exception globals), applied at each build (the CMake configure runs
  `clone-deps.sh`);
- `micro-os-plus-iii-cortexm` and `-riscv` (branch `smp-development-8.1`,
  with `patches/micro-os-plus-iii-cortexm/` and `-riscv/`), and
  `-devices-rp2xxx` (branch `smp`, no 8.1 branch);
- SCL (`SCL-shared-new`, branch `master`, the `.ELF` loader) into
  `build/xpacks/@dan-maio/`, with `patches/SCL-shared-new/` and, for its
  common-elf-reader submodule, `patches/elf32_read_parse-new/` (on SCL's
  `master` since 30 December 2026: those two are history, not applied).
  History (cortex-m33-pico2, no longer used here): kernel `smp-2026-11-27`
  and ports `smp`, all patches upstream (`patches.md`).

The compilers and OpenOCD are xPacks, pinned in `package.json`: Arm GCC
`15.2.1-1.1.1`, RISC-V GCC `15.2.0-1.1` and OpenOCD `0.12.0-7.1`. `xpm
install` links them into `xpacks/.bin/`, so the project has no
machine-specific paths. One preset per root selects the toolchain and the
build folder, with `xpacks/.bin` first in `PATH`:

```sh
cmake --preset arm   && cmake --build --preset arm     # build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # build/riscv/rp2350-unix-mixt-rv.elf
```

`shell.sh` runs these commands itself. The options are CMake cache variables,
given with `-D` at configure time. Changing one reconfigures the root's
folder, and CMake recompiles only what the change affects:

| Option (`-D`) | Default | Effect |
|---|---|---|
| `SYS_KHZ` | `250000` | RP2350 system clock (`250 MHz`); PSRAM QMI auto-tunes to `125 MHz` |
| `SD_PIO_SDIO` | `OFF` (`--spi`) | `OFF` = hardware `SPI1` (default, zero power-cycle quirks); `ON` = opt-in `PIO0` 4-bit SDIO (`--sdio`) |
| `SD_SPI_MHZ` | `42` (`41.66 MHz`) | microSD bus clock (`25`, `32`, or `42` MHz) |
| `INTERACTIVE_SHELL` | `ON` (presets, `shell.sh`) | `ON` = run the boot self-test (471 checks pass on ARM, 469 on RISC-V) then open interactive board shell; `OFF` = automated exit via `run.sh` |
| `frames_kb` (`os_config.json`, not `-D`) | `128` | TLB frames; with the pool, one SRAM arena the TLB uses except what the pool holds (`frames_min_kb`, 64: the TLB's floor) |
| `UNIX_SWAP_KIND` | `TLB_SWAP_TIERED` | PSRAM fast swap (nominal 5.5/6.5 MiB, 1,400/1,656 usable 4 KB slots) + 1 GB microSD cold spill (override with `-DEXTRA_DEFS=UNIX_SWAP_KIND=TLB_SWAP_SDCARD` or `TLB_SWAP_PSRAM`) |

**What one root build compiles (µOS++-style INTERFACE libraries):**

1. **µOS++ IIIe SMP:** `micro-os-plus::iii` (the kernel), plus
   `micro-os-plus::cortexm-rp2350` and `micro-os-plus::soc-rp2350` (ARM root)
   or `micro-os-plus::riscv` (RISC-V root). The board target
   `micro-os-plus::board` is in `cmake/board-rp2350-arm.cmake` /
   `cmake/board-rp2350-riscv.cmake`. It holds the kernel's
   `tests/platforms/cortexm-pico2` / `riscv-pico2` files, the pins, the clock
   and the CPU flags.

2. **MMU library `tlb-smmu::tlb-smmu`** (`tlb_smmu/CMakeLists.txt`): the
   sources for the root's ISA (`tlb_mpu.c` + `tlb_fault_m33.S`, or
   `tlb_pmp_rv.c`), plus the SD backend chosen by `SD_PIO_SDIO`. They are
   compiled into the image; there is no `.a`. The linker script finds their
   objects by path (`*/tlb_smmu/src/*`) and puts that code in SRAM.
   Dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16`
   (pool-allocated descriptors, runtime library-window bitmap, dynamic
   guest tasks, optional `max_procs` cap default 0).

3. **Opposite-ISA guest supervisor:** compiles `rv_sup.bin` (with
   `riscv-none-elf-gcc`, for ARM root) or `arm_sup.bin` (with
   `arm-none-eabi-gcc`, for RISC-V root) and embeds it as a C array.

4. **The apps:** `cmake/guest-apps.cmake` (`app_elf()`) builds libunix for
   both ISAs, then the 20 built-in apps of `apps/`, `apps_rv/`, `solver/` and
   `shm_cpp/` into relocatable `.ELF`s (at most the 12 MB app store size; the kernel image must fit below it);
   the other apps and libraries are built by their own Makefiles (`shell.sh --all`)
   and added with `EXTRA_APPS`.
   Then `cmake/seed-apps.py` packs them into `build/<root>/gen/seed_apps.h`
   (`seed_apps_rv.h` for the RISC-V root), so the board seeds FAT32
   Partition 1 at boot. Only the apps chosen with `APPS` / `EXTRA_APPS` are
   built in (`shell.sh`: none by default; `--all`: all 66 apps and 44 libraries).

5. **Board OS & shell ELF:** compiles `main.cpp` and `fat32.cpp` together
   with the libraries above. The result is `build/arm/rp2350-unix-lite.elf`
   (ARM root) or `build/riscv/rp2350-unix-mixt-rv.elf` (RISC-V root).

**Standalone app iteration without reflashing:** once the board shell is
running, you only rebuild your app (Section 6.4) and upload its `.ELF` live
over UART0 with `./shell.sh --push myapp-arm.elf`, then run `exec myapp-arm.elf`
immediately in the shell.

## 5.4 Board OS / Shell Linker Scripts (`unix.ld` & `unix_rv.ld`)

Both roots (`rp2350-unix-lite/unix.ld` for ARM, `root-rv/unix_rv.ld` for
RISC-V) declare **three** `MEMORY` regions instead of the usual two, adding a
`256M` virtual region (`VRAM`) and reserving top SRAM for the opposite-ISA
guest supervisor + `0x2007F000` mailbox:

```ld
/* ARM root (unix.ld) — RISC-V root (unix_rv.ld) differs only in sizes */
MEMORY {
  FLASH (rx)  : ORIGIN = 0x10000000, LENGTH = 16M
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 496K /* RV32 root: 488K */
  VRAM  (rw)  : ORIGIN = 0x60000000, LENGTH = 256M /* virtual window! */
}

SECTIONS {
  .text : ALIGN(4) {
    KEEP(*(.vectors)) KEEP(*(.embedded_block))      /* IMAGE_DEF      */
    *(EXCLUDE_FILE(*/tlb_smmu/src/*) .text*)       /* cold code->XIP */
    *(.rodata*)                                     /* + seed_apps.h  */
  } > FLASH

  /* Hot trap/Soft-TLB engine & .psram_ram copied to 0-wait SRAM!     */
  .data : ALIGN(4) {
    __data_start__ = .;
    *(.data*) *(.sram_text*) *(.psram_ram)
    */tlb_smmu/src/*(.text .text.*)                 /* hot MMU in RAM */
    __data_end__ = .;
  } > RAM AT > FLASH

  .bss  : ALIGN(4)  { *(.bss*) *(COMMON) } > RAM
  .heap (NOLOAD)    : ALIGN(8) { . += 0x8000; } > RAM /* 32 KB ARM; RISC-V uses rest of RAM */
  .stack (NOLOAD)   : ALIGN(8) { . += 0x2000; } > RAM /* RV32: 2x8 KB */

  /* Virtual memory sections: 4 KB aligned, 0 bytes of SRAM at boot!  */
  .vram_data : ALIGN(4096) { *(.vram_data*) } > VRAM AT > FLASH
  .vram_bss (NOLOAD) : ALIGN(4096) {
    __vram_bss_start__ = .;
    *(.vram_bss*)                                   /* e.g. 16 MiB!   */
    __vram_bss_end__ = .;
  } > VRAM
}
```

**Why each piece matters:**

- **`.embedded_block` in `FLASH`:** carries the RP2350 `IMAGE_DEF` block telling
  the boot ROM whether to start both cores as Arm Cortex-M33 or Hazard3 RISC-V.
- **Top-of-SRAM reservation:** `RAM` stops at `496K` (`0x2007C000`) on the ARM
  root (leaving 16 KB: 8 KB `rv_sup` slot (6,144 B; its C++ runtime is the
  separate `rv_sup_xip` in flash), 4 KB gap, mailbox, and guest stack) and at
  `488K` (`0x2007A000`) on the RISC-V root (leaving 24 KB: 20 KB `arm_sup`
  slot (20,220 B), mailbox, and guest stack).
- **Hot `libtlb_smmu` & `.psram_ram` in `RAM AT > FLASH`:** `EXCLUDE_FILE`
  moves `libtlb_smmu`'s fault handler and Soft-TLB into zero-wait-state SRAM
  for `~2.12 µs` TLB hits, and keeps `psram::init()` in SRAM so QMI direct-mode
  setup never stalls RISC-V Flash XIP.
- **`.vram_bss (NOLOAD) > VRAM`:** marks multi-megabyte virtual globals
  (`TLB_VRAM_BSS`, e.g. `16 MiB` in `vtest`) so OpenOCD never flashes 16 MiB of
  zeroes; at boot `tlb_uos_smp_init()` registers `[__vram_bss_start__ ..
  __vram_bss_end__]` as demand-zero virtual memory (`0 B` SRAM until touched).
- **Small `.heap`:** 32 KB on the ARM root and the rest of RAM above the boot
  stacks (~53 KB) on the RISC-V root; serves small RTOS/C++ objects (`< 8 KB`).
  Kernel allocations `>= 8 KB` from `new[]` are routed automatically to `VRAM`
  by the hybrid `pmr::memory_resource`; app allocations use the app heap,
  which grows from the SRAM pool (and, on ARM, the 1 MB PSRAM heap area).

# 6. Userland App Development (`.ELF` apps, ARM & RISC-V)

## 6.1 The App File & Rules

Every app on FAT32 Partition 1 is an **`.ELF` file**: the relocatable object
the compiler makes with `-r` (`ET_REL`), with no packer and no host tool. At
`exec`, the OS:

- runs it from the flash code cache when it is there; on a miss it opens
  the `.elf` as a FAT `byte_source` and streams relocated code directly
  into the flash extent (SCL patch 0007 `measure_split_set_no_init` /
  `load_split_set_stream_no_init`), so file and code are not limited by the
  256 KB PSRAM app-area code part; an app that cannot be placed in flash
  is refused with the reason (there is no RAM loader);
- runs it natively if its `e_machine` is the root's ISA, else as a guest on
  Core 1 — the app source does not need to know which root is booted;
- places its code in flash; its globals go to a PSRAM `Cache Data` block (or library window/fixed VA) while
  heap (starts at 8 KB) and main stack are separate SRAM pool blocks (sizes
  from `UNIX_APP_NEEDS` or the defaults). Heaps grow (native up to 7 regions,
  guests up to 4 via RPC); admission is OS-decided up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap); it resolves its imports
  by name and applies its relocations (SCL's `scl::reloc`; ARM `SHT_REL`,
  RISC-V `SHT_RELA`);
- calls `app_entry (sys, arg)`: libunix's `crt0` keeps `sys` and calls
  `main (argc, argv)`. The value `main` returns is the exit code.

The version-2 28-byte `.unix_needs` record (`UNIX_APP_NEEDS` in libunix)
holds magic/version, stack, heap, thread_stack, flags (0) and a reserved
field (version 1 is accepted).

**Stacks & float:** 16 KB main stack (4 KB for a native app's optional second
thread, taken from the pool when the app creates it; an app can ask for
other sizes with `UNIX_APP_NEEDS`). Arm apps use the hardware single-precision FPU (`-mfloat-abi=hard
-mfpu=fpv5-sp-d16`); Hazard3 has no FPU, so RISC-V apps link libgcc's soft
float into the app (`-lgcc`).

**C++:** apps of both ISAs may use global objects, `new` / `delete`,
exceptions and RTTI. The runtime is not in the app. It is in the OS of
each root for native apps, in `arm_sup` for ARM guests on the RISC-V root
(100 exported names, `arm_sup_exports.h`) and in `rv_sup` for RISC-V
guests on the ARM root (85 names, `rv_sup_exports.h`; its libsupc++ and
unwinder run from flash at `0x103F0000`). RISC-V unwinds with DWARF frame
tables: RISC-V code built with exceptions links the toolchain's
crtbegin/crtend, which register the module's tables at start.

## 6.2 How an App Is Built (`elf-app.mk`, `apps/app_elf.ld`)

`tests/rp2350-unix-mixt/elf-app.mk` holds the tools and the flags of both
ISAs; CMake builds the built-in apps the same way. The main points:

| | ARM | RISC-V |
|---|---|---|
| CPU flags | `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls` | `-march=rv32imc_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32 -mcmodel=medany -mno-relax -msmall-data-limit=0` |
| link | `-r -nostdlib -Wl,--force-group-allocation -T apps/app_elf.ld` + libunix-arm | same + libunix-rv + `-lgcc` |
| after | `objcopy --strip-unneeded` | same |

- **`-fno-pic`, `-r`:** plain code with relocations; the OS fixes the
  addresses when it places the app, so there is no GOT and no PLT.
- **`-mlong-calls`** (ARM): an imported function is reached through a
  literal word, at any address.
- **`-mno-relax`** (RISC-V): the loader does not shrink code like a linker.
- **`apps/app_elf.ld`** merges the sections into a few (SCL loads at most 64
  per object, and C++ makes one per inline function), puts RISC-V's
  small-data sections into `.data` / `.bss` (apps do not own `gp`) and drops
  `.eh_frame`; `apps/app_elf_eh.ld` keeps it, for RISC-V code built with
  exceptions.
- **libunix** calls the OS only through `sys`, so a C app imports nothing.

## 6.3 The 30-Entry System-Call ABI (`unix_abi.h`)

| Category | Calls | Highlights |
|---|---|---|
| Terminal | `puts`, `put_hex`, `put_dec`, `getc`, `getc_nonblock` | First call opens an on-demand `mux.py` window |
| Virtual memory | `mmap`, `munmap`, `mprotect`, `vmalloc`, `vfree` | Up to 255 MB private space at `0x60000000`, auto-freed on exit |
| Bulk VRAM copy | `vread(va, dst, len)`, `vwrite(va, src, len)` | Copies whole 4 KB tiles/rows between VRAM and stack in one call (1 page lookup per page instead of 1 trap per float) |
| Shared memory & atomics | `shm_open`, `shm_close`, `shm_unlink`, `atomic_add` | Coherent 1 MB `0x6FF00000` IPC between Arm and RISC-V apps (under SIO spinlock 31) |
| Files, threads & control | `write_file`, `read_file`, `thread_create`/`join` (native), `getpid`/`getcpu`/`getasid`/`cycles`, `sleep_ms`, `yield`, `should_stop` | Check `should_stop()` for clean `kill`; yield/sleep in loops so guest apps share Core 1 cooperatively |
| Flash data files | `flash_map`, `flash_mmap`, `flash_mmap_rw` | Data files of the flash app store: a direct XIP pointer, or a private read-only or copy-on-write VRAM view |

## 6.4 Build & Deploy a Custom App

```sh
cd tests/rp2350-unix-mixt/oper     # an example: one C++ source, both ISAs
make                               # oper-arm.elf (ARM) + oper-riscv.elf (RISC-V)
cd ../../..                        # back to the repository root
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-arm.elf
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-riscv.elf
# rp2350-arm:/# spawn oper-arm.elf oper-riscv.elf
```

A new app: copy the folder, rename, and change the source and the Makefile's
names; step by step in `docs/new_app.md`.

## 6.5 Built-In Apps and Libraries (64 `.elf` and 44 `.lib` files)

When built in (`shell.sh --all`, or `--apps`), every boot seeds these apps
onto FAT32 Partition 1:

- the 20 built-in apps, from `rp2350-unix-lite` (`mat-arm`, `mat-riscv`, `smp_mat_cpp_arm`, `smp_mat_cpp_rv`: `rp2350-unix-mixt/solver`; `shm_cpp_prod-arm`, `shm_cpp_cons-riscv`: `rp2350-unix-mixt/shm_cpp`): `hello-arm`/`hello-riscv` (4 MB VRAM + file
  I/O), `quiet-arm`/`quiet-riscv` (headless, zero windows), `case-arm`/`case-riscv`
  (interactive per-window keyboard case-swap), `smp-arm`/`smp-riscv` (8 MB SMP
  verifier; two threads when native), `prod-arm`+`cons-arm` / `prod-riscv`+`cons-riscv`
  (cross-ISA lock-free POSIX SHM ring on `ipc0`), `vmem-arm`/`vmem-riscv` (16 MB
  swap stress), `mat-arm` (6.4 MB tiled Block LU on the Cortex-M33 FPU,
  **23.6 s**) + `mat-riscv` (4.0 MB SOR on Hazard3 soft float, **13.4 s**), plus the portable C++ two-thread solvers `smp_mat_cpp_arm`/`smp_mat_cpp_rv` (same N=1000, B=40 system; one source, both ISAs) and the portable C++ shared-memory producer/consumer loop pair `shm_cpp_prod-arm`/`shm_cpp_cons-riscv` (exits on `'x'` sent or received);
- 11 from `rp2350-unix-mixt`: `oper-arm`/`oper-riscv` (C++ templates),
  `tpc-arm`/`tpc-riscv` (two threads), `tsnd-arm`+`trcv-arm` / `tsnd-riscv`+`trcv-riscv` (two
  processes over shared memory), `calc-arm` (FPU sum over 8 MB of virtual
  memory), `cppdemo-arm` (global objects, `new`) and `cppeh-arm` (exceptions, RTTI);
- 7 more from `rp2350-unix-mixt`: `uosapi-arm` (the µOS++ API),
  `fmap-arm`/`fmap-riscv` (data files of the flash app store),
  `big-arm`/`big-riscv` (1,000 functions, over 40 KB), `bigcpp-arm`/
  `bigcpp-riscv` (a C++ app with three shared libraries and 2 MB of data in
  VMEM, `docs/big_code_and_data.md`); the optional
  `huge` fixture (>300 KB code, >500 KB file) exercises streamed relocation
  and is added with `--app`;
- the 22 library test apps and the 38 libraries of `libs/` (11 apps and 19
  libraries per ISA, Section 6.6), plus the 6 `bigcpp` libraries.

## 6.6 Shared Libraries (`.lib` files)

A library (`name-arm.lib`, `name-riscv.lib`) is built like an app, an ELF
relocatable object with libunix and libgcc linked in and made local, but
without crt0. Its defined globals are its exports, its undefined ones its
imports. Nothing is declared ahead of time:

- **Finding:** `exec` takes the app's imports that the OS (or the guest
  supervisor) doesn't give, and looks for them in the card's library files
  of the app's ISA; each library found brings its own imports, until
  nothing more is missing (at most 15 libraries per app). Links go every
  way: app → library, library → library, library → app.
- **Sharing:** a library that imports nothing from the app is **shared**:
  linked once per process slot into the flash app store, its code run from
  flash, its globals in the slot's PSRAM window (64 KB), fresh for each
  process. A self-contained library marked with `.unix_share` is a global
  fixed-VA SMMU-aliased library: one flash code copy for every slot, its
  writable data at a fixed VRAM VA (`0x6F000000`–`0x6FEFFFFF`) mapped
  privately per process (`docs/libraries.md`, `PIC.md` section 8.8). One
  that imports from the app (a callback) is linked with that app. A cycle
  of libraries is linked as one unit.
- **Running:** the libraries' constructors run before the app's, a library
  after those it imports from; destructors in reverse at exit. C++
  exceptions cross libraries on both ISAs.
- **newlib:** `libc-arm.lib` and `libc-riscv.lib` are all of newlib-nano's
  libc, with system calls on libunix's API: an app built with crt0 and
  libgcc only gets `printf`, `fopen`, `strtod` and the rest from them.
- **Shell:** `lib ls` lists the files and what is linked per slot;
  `lib rm` drops a library with what was linked against it.

The fixtures (`tests/rp2350-unix-mixt/libs/`): a cycle (`c1`, `c2`,
`cpp3`), exceptions thrown in one library and caught in another (`cppeh`,
`ehx`), a per-slot library shared by two apps (`shp`, used by `sa` and
`sb`), fixed-VA globally shared libraries (`shc`, used by `sb`, `cb` and
`shx`, and `cppsh`), one that calls back into its app (`cbk`), libm (`m-arm.lib`,
`m-riscv.lib`) and newlib. Details: `docs/libraries.md`.

# 7. Performance Optimizations & Measured Impact

Every major bottleneck between the initial single-tier prototype and the final
`hetero-mixt` build was measured on the Waveshare RP2350-PiZero (250 MHz) and
optimized step by step:

| Optimization | Before → Final Measured | Impact |
|---|---|---|
| **32-entry ASID Soft-TLB + PSRAM L2 pool + zero-IPI shootdown** | `4.52 µs` (1-entry), 64 KB SRAM flat PT → **`2.12 µs` hit**, `0 B` SRAM for L2 | **2.13×** faster hit; full 256 MB window |
| **Unpinned µOS++ SMP wake placement** (`AFF=0+1`) | `5/25` steps on Core 1 → **`23/25` steps** on Core 1 | True dual-core utilization |
| **Bulk VRAM copy (`vread`/`vwrite`) + Arm hw FPU** | 1 fault trap per `float` → 1 page lookup per 4 KB tile/row | Orders of magnitude fewer traps |
| **2-tier swap (`TLB_SWAP_TIERED`: 6.5 MB PSRAM + 1 GB SD)** | ~40 s boot, minutes/solver → **~6 s boot**, `0` SD wear `<= 6.5 MB` | **6.5×** faster boot |
| **Auto-tuned 125 MHz QMI PSRAM + 32-bit DMA CH0** | ARM `199/258 µs` → **`71/89 µs` (`56.3 / 44.9 MB/s`)**; RV32 `271/358 µs` → **`74/92 µs` (`54.1 / 43.5 MB/s`)** | **2.8–2.9×** ARM / **3.7–3.9×** RV32 (**36×** vs 25 MHz SD) |
| **1000×1000 float solvers (`mat-arm` / `mat-riscv`)** | `33.7 s` / `15.2 s` (@ 62.5 MHz) → **`23.63 s` / `13.44 s`** (@ 125 MHz DMA) | **-30%** (`mat-arm`), `0` SD wear |
| **microSD `SPI1` 41.66 MHz (default) & opt-in `PIO0` 4-bit SDIO** | `2.23 MB/s` rd (@ 25 MHz SPI1) → **`3.44 MB/s`** SPI1 / **`4.93 MB/s`** PIO-SDIO | **1.54×** default / **2.21×** opt-in SDIO |
| **XV-Link `9600 → 115200` baud bounce + 2 s pause + auto-detect** | 1 KB CDC ring lag on fast 6 s boots → **0-byte lag** on `--mux` / `--pty` / plain | Reliable every flash & attach |

**Engineering notes from hardware testing:**

- **Why `SPI1` 41.66 MHz is default (with `--sdio` opt-in):** for any workload
  that fits the PSRAM tier (boot, `mat-arm`, `mat-riscv`, normal apps), 100% of swap stays in the
  **56 MB/s** PSRAM tier so SD speed makes no difference; for a bigger cold
  spill, 41.66 MHz SPI1 delivers `3.44 MB/s` reads with zero power-cycle
  quirks, while `--sdio` remains available whenever `4.93 MB/s` cold SD reads
  are wanted.
- **Why SPI1 DMA was not kept:** we benchmarked RP2350 DMA on `SPI1` 41.66 MHz
  and measured `1,163 µs` vs `1,164 µs` read — the hand-tuned pipelined PL022
  FIFO loop already saturates the SPI bus without RX-DREQ overrun risk.
- **What remains if pushing even further later:** adding DMA + table-driven
  4-lane CRC-16 to `backend_sdio_pio.cpp` (expected `~9–11 MB/s` cold SDIO
  reads) and background LRU cold-demotion from PSRAM to SD for working
  sets bigger than the PSRAM tier.

# 8. Further Reading in `docs/`

`mmu/...` paths name files of the old `mmu` tree. Its working folder was removed on
23 December 2026; its history is in `~/Downloads/GIT/cortex-m33-mmu.git` (branch
`micro-os-tlb-smmu-code-reloc-dyn`: `docs/`, `bench/`, `smmu/`, `tlb_smmu/tests/`).

| Document | Focus |
|---|---|
| `mmu/docs/SOFTWARE-MMU.md` | Original Cortex-M33 fault-trap SMMU design, instruction decoder, and single-tier benchmarks |
| `mmu/docs/TLB-SMMU.md` | Full `libtlb_smmu` architecture: 2-level tables, 32-entry ASID Soft-TLB, POSIX VM/SHM API, SMP shootdown, and branch roadmap |
| `docs/TLB-SMMU-MIXT.md` | Complete plain-English handbook for `RP2350-UnixMixt`: ARM/RISC-V roots, `mux.py`, XV-Link probe notes, storage benchmarks, OpenOCD scripts, and writing apps |
| `mmu/docs/RP2350-PIZERO-SDSWAP.md` | microSD MBR Partition 1 (FAT32) + Partition 2 (1 GB swap) formatting and hardware wiring |
| `docs/new_app.md` | Writing, building and pushing an app: rules, `UNIX_APP_NEEDS` v2, the flash code cache and data files |
| `docs/big_code_and_data.md` | Plain-English model (code and libraries on the SD card, linked into flash at `exec`, run XIP; big data in VMEM), the `bigcpp` test and its benchmarks |
| `docs/libraries.md` | Libraries: building them, finding and sharing them per slot, newlib, the fixtures |
| `docs/cpp_apps_design.md` | The C++ runtime of apps on both roots and in the guest supervisors |
| `docs/elf_combinations.md` | Every app/root combination (native, guest, C, C++) and what it needs |
| `docs/psram_flash_apps_design.md` | Design record: apps in PSRAM, the flash code cache, the SRAM pool |

# 9. Glossary

- **`ARCHSEL`:** RP2350 register (`0x40120158`) that chooses whether each of the two CPU sockets boots as Arm Cortex-M33 (`0`) or Hazard3 RISC-V (`1`) at its next reset; live state is read from `ARCHSEL_STATUS` (`0x4012015C`).
- **ASID (Address Space ID):** A 16-bit tag identifying a process's private virtual address space (`0` = global kernel/SHM, `1..65535` = private app). Lets both cores keep cached TLB entries across context switches without flushing.
- **Clock-LRU:** The page-replacement algorithm that picks which of the arena's SRAM frames (up to 97 ARM / 86 RISC-V when the process pool is empty, with a 16-frame floor) to evict to swap when all available frames are full, scanning frames in a ring and giving recently accessed pages a "second chance."
- **CMSIS-DAP / XV-Link:** The USB debug probe (`0416:5951`) providing both SWD flashing/debugging and a USB-to-UART serial bridge (`/dev/ttyACMx`).
- **DMA (Direct Memory Access):** RP2350 hardware engine (`0x50000000`) that copies blocks of memory without CPU loops. Channel 0 copies 4 KB swap pages between SRAM and 125 MHz PSRAM at up to 56 MB/s.
- **FAT32 (Partition 1):** Standard file-system partition on the microSD card storing the seeded `.ELF` apps, user files, and logs (`ls`, `cat`, `write`, `rm`, `--push`, `--pull`).
- **Guest Supervisor:** A small resident monitor (`rv_sup.bin`, 6,144 B, or `arm_sup.bin`, 20,220 B with the C++ runtime of ARM guests) loaded into top SRAM when Core 1 switches to the opposite ISA; it runs guest apps cooperatively and forwards their syscalls and VRAM traps through the shared `0x2007F000` mailbox.
- **ISA (Instruction Set Architecture):** The machine-language "vocabulary" a CPU understands (its instructions, registers, and binary encoding). The RP2350 supports two different ISAs on the same silicon: **Arm Thumb-2** (Cortex-M33) and **RISC-V RV32** (Hazard3).
- **L1 / L2 Page Tables:** Two-level virtual-to-physical translation hierarchy: a 1 KB L1 directory per space points to 2 KB L2 tables (allocated lazily on first touch in PSRAM, `0 B` SRAM overhead), each mapping 1 MB (256 × 4 KB pages).
- **MMU / SMMU:** Memory Management Unit / Software MMU. Because RP2350 lacks a hardware MMU, `libtlb_smmu` emulates one in software by trapping accesses to `0x60000000`–`0x6FFFFFFF` and translating them in software.
- **MPU / PMP:** Hardware memory-protection units on Arm Cortex-M33 (MPU) and Hazard3 RISC-V (PMP), used here as an invisible "tripwire" that traps every access inside the 256 MB virtual window.
- **`mux` / `RS` & `US`:** Framed serial multiplexing mode (`mux on`) wrapping per-app terminal traffic in ASCII Record Separator (`0x1E`) and Unit Separator (`0x1F`) bytes so up to 8 app windows plus the root shell share one 115200 UART line cleanly.
- **`NOLOAD` / `.vram_bss`:** Linker-script section attribute placing multi-megabyte zero-initialized globals in the `0x60000000` virtual window without writing megabytes of zeroes into Flash or SRAM.
- **OpenOCD & `RESCUE`:** Host flashing/debugging tool talking SWD through the probe. Passing `set RESCUE 1` triggers RP2350's hardware rescue reset so Arm debug ports are reachable even after running a RISC-V image.
- **ET_REL (relocatable ELF object):** What `gcc -r` produces: sections, symbols and relocations, not yet at a fixed address. Every app is one; the OS places it (code in the flash app store, globals in the PSRAM app area, heap and stack in the SRAM pool) and fixes its addresses at `exec`.
- **PIO 4-bit SDIO:** Opt-in RP2350 `PIO0` (`GPIOBASE=16`) driver (`--sdio`) driving all 4 microSD data lines (`DAT0..3`) in parallel at up to 41.66 MHz (`4.93 MB/s` read); requires one board power cycle when switching from SPI mode.
- **POSIX `mmap` / `shm`:** Unix-style virtual-memory API (`tlb_mmap`, `tlb_vmalloc`, `tlb_shm_open`) giving processes isolated 255 MB mappings plus a 1 MB named shared-memory region at `0x6FF00000` coherent across Arm and RISC-V.
- **PSRAM & QMI:** External 8 MB Quad-SPI pseudo-static RAM (APS6404 on GP47) driven by RP2350's QMI controller (`M1`), auto-tuned at boot to 125 MHz for L2 page tables (512 KB), the app area, the library windows, the 1 MB app heap area (ARM) and the fast swap tier (5.5 MB ARM, 6.5 MB RISC-V).
- **PTE (Page Table Entry):** An 8-byte record inside an L2 page table storing a 4 KB page's permissions, state (unmapped, resident in SRAM frame, or paged out to a swap slot), and backing location.
- **PTY (Pseudo-Terminal):** A virtual Linux terminal device (`/tmp/rp2350-root`, `/tmp/rp2350-tty1..N`) created by `mux.py --pty` so standard Linux terminal programs (`screen`, `tio`, `cat`) can attach to individual RP2350 apps.
- **`SET_LINE_CODING`:** USB CDC-ACM control request sent when serial baud/framing changes. Bouncing `9600 → 115200` on open forces Linux `cdc_acm` to send it, resetting XV-Link's internal 1 KB UART-RX ring buffer to 0-byte lag.
- **SIO Spinlock:** RP2350 hardware atomic lock (`0xD0000100 + 4*n`) shared by both cores across both ISAs: lock 0 = µOS++ scheduler, lock 1 = UART0 console, lock 31 = `libtlb_smmu` page tables & cross-ISA atomics.
- **SMP & Unpinned Threads:** Symmetric Multi-Processing (µOS++ IIIe SMP): one shared ready list served by both cores. Every thread has affinity `0+1` (unpinned) and migrates freely; wake placement dispatches woken threads to idle peer cores via IPI.
- **Soft-TLB & Shootdown:** Per-core 32-entry 2-way SRAM translation cache (`~2.12 µs` hit). On unmap/evict/mprotect, the mutating core clears stale entries directly in both cores' SRAM TLBs under SIO spinlock 31 (**zero-IPI shootdown**).
- **SPI1:** RP2350 PL022 hardware SPI controller driving microSD at 41.66 MHz (default: `3.44 MB/s` read, zero reset quirks).
- **SWD (Serial Wire Debug):** Two-wire debug interface (`SWCLK`/`SWDIO`) used by OpenOCD for flashing, semihosting (`run.sh`), and live memory reads (`mdw`).
- **VPN (Virtual Page Number):** Upper bits of a virtual address (`(va - 0x60000000) >> 12`), identifying one 4 KB page inside the 256 MB virtual window (`0..65535`).
- **`vread` / `vwrite`:** Bulk syscalls copying a whole block (e.g. a 4 KB matrix row/tile) between VRAM and stack in one call, avoiding per-element traps.
- **XIP (Execute-In-Place):** Executing code directly from external QSPI Flash (`0x10000000`, via RP2350's XIP cache), keeping SRAM free for frames and apps.
