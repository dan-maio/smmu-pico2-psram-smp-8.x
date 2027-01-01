---
title: "RP2350-UnixMixt: One OS, Two Roots (ARM or RISC-V)"
subtitle: "A plain-English guide to the ARM root, the RISC-V root, building, flashing, OpenOCD, and writing apps for the virtual environment"
date: "22 December 2026"
---

*This copy belongs to the `cortex-m33-pico2` repository: paths are relative to its top folder, and the OS is built with CMake on µOS++ IIIe SMP, fetched by `scripts/clone-deps.sh` (Section 6.1).*

*Branch `code-in-flash` (22 December 2026): code and libraries run only from flash (XIP); app and `.lib` files stay on the SD card until `exec` links them into the flash app store; big data goes to VMEM. The earlier code-VMEM paging, overlays and RAM code loader were removed (`docs/big_code_and_data.md`). Dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16`.*

*Current configuration: PSRAM swap tier 5.5 MB ARM / 6.5 MB RISC-V; shared SRAM arena 388 KB / 97 frames ARM and 344 KB / 86 frames RISC-V.*


# 1. What This Is, in One Page

The Raspberry Pi **RP2350** chip has a rare feature: each of its two
processor "sockets" contains **two different CPUs**, an **Arm Cortex-M33**
and a **Hazard3 RISC-V** core. At reset, a register called `ARCHSEL` chooses
which of the two each socket runs. Only one CPU per socket runs at a time,
but you can mix them: socket 0 can be Arm while socket 1 is RISC-V.

**RP2350-UnixMixt** is a tiny Unix-like operating system that uses this
feature fully. It runs on the **Waveshare RP2350-PiZero** board (RP2350B,
8 MB QSPI PSRAM, microSD card) at **250 MHz**, and it can boot in two ways:

- **ARM root:** both cores run the OS as **Arm Cortex-M33**. Arm apps run
  directly. When you start a RISC-V app, the OS switches **Core 1** to
  **Hazard3 RISC-V** on the fly, runs the RISC-V app there, and switches
  Core 1 back to Arm when the last RISC-V app ends.
- **RISC-V root:** both cores run the OS as **Hazard3 RISC-V**. RISC-V apps
  run directly. When you start an Arm app, the OS switches **Core 1** to
  **Cortex-M33**, runs the Arm app there, and switches Core 1 back to RISC-V
  when the last Arm app ends.

It is **the same OS** in both cases: the same source file
(`tests/rp2350-unix-lite/main.cpp`), the same shell (prompt
`rp2350-arm:/# ` on the ARM root, `rp2350-riscv:/# ` on the RISC-V root, so
you always see which root you are talking to), the same commands, the same
apps (Section 6.2.1), the same split-screen terminal tool, and the same
boot self-test. Only a
handful of lines differ, selected automatically by the compiler (Section 4).

You pick the root when you start it:

```sh
cd cortex-m33-pico2
xpm install                # once: compilers + OpenOCD (Section 6.1)
scripts/clone-deps.sh      # once: fetch µOS++ (Section 6.1)
./shell.sh --root arm      # build, flash and talk to the ARM root
./shell.sh --root riscv    # build, flash and talk to the RISC-V root
```

What every app gets, whichever ISA it is written for and whichever root is
running:

- its own private **255 MB virtual address space** at `0x60000000`, backed
  by the SRAM frames the processes leave (one arena with the process pool: 388 KB idle on ARM, 344 KB on RISC-V; at least 64 KB), a **QSPI PSRAM fast swap tier** (nominal 5.5 / 6.5 MiB; top 32 KiB bitmap leaves 1,400 / 1,656 usable 4 KB slots; auto-tuned to
  **125.0 MHz** with 32-bit RP2350 DMA: **56 MB/s wr / 45 MB/s rd**), and
  **1 GB of cold swap on the microSD card** (SPI1 @ 41.66 MHz default, or
  opt-in PIO0 4-bit SDIO @ 41.66 MHz), provided by the software MMU library
  `libtlb_smmu` (see `mmu/docs/TLB-SMMU.md` in the old `mmu` tree, in `cortex-m33-mmu.git`);
- **1 MB of shared memory** at `0x6FF00000` for talking to other apps, even
  apps of the other ISA;
- files on the **FAT32** partition of the SD card;
- its own **terminal window** when it prints, and keyboard input;
- a 30-entry **system-call table** (`unix_abi.h`), identical on both ISAs.

# 2. The Hardware and the Words Used Here

## 2.1 The board and the cables

| Part | What it is | Why it matters |
|---|---|---|
| Waveshare RP2350-PiZero | RP2350B (2 sockets × {Cortex-M33, Hazard3}), 520 KB SRAM, 16 MB flash, 8 MB PSRAM | The target |
| microSD card | MBR partition 1 = **FAT32** (apps and files); partition 2 = **1 GB raw swap** | Apps live on partition 1; virtual memory pages out to partition 2 |
| XV-Link CMSIS-DAP probe (`0416:5951`) | SWD debug probe **and** a USB serial bridge | OpenOCD flashes through it; **`/dev/ttyACM0` is its serial bridge**, wired to the board's UART0 (GPIO0 TX, GPIO1 RX, 115200 8N1) |
| GP5 LED | Lights only while the SD card is being read or written | A quick visual "swap is working" signal |

**Important:** `/dev/ttyACM0` (or `/dev/ttyACM1` after replug; `shell.sh`
auto-detects it via `/dev/serial/by-id/*XV-Link*`) belongs to the probe. While
OpenOCD keeps the probe busy (for example during `run.sh`, Section 6.3), a
terminal on `/dev/ttyACMx` shows nothing, although the board is printing.
`shell.sh` releases the probe after flashing, and `term.py`/`mux.py`/`xfer.py`
reset the probe's internal UART ring buffer automatically on open (Section 6.5.8).

## 2.2 Words used in this document

| Word | Meaning |
|---|---|
| **Root** | The ISA the OS kernel runs on, on **both** cores, most of the time |
| **Native app** | An app built for the root's ISA. It runs as normal OS threads, on either core |
| **Guest app** | An app built for the other ISA. It runs only on Core 1, after Core 1 has been switched |
| **Guest supervisor** | Small resident monitor loaded onto Core 1 when Core 1 switches ISA: `rv_sup` 6,144 B in SRAM + `rv_sup_xip` 38,320 B in flash at `0x103F0000` (ARM root), or `arm_sup` 20,232 B in a 20 KB slot (RISC-V root). It runs guest apps and forwards syscalls/VRAM traps to Core 0 over the mailbox |
| **`ARCHSEL`** | The register (`0x40120158`) that chooses the ISA of each socket at its next reset. Bit 0 = Core 0, bit 1 = Core 1; `0` = Arm, `1` = RISC-V. `ARCHSEL_STATUS` (`0x4012015C`) shows what is running now |
| **µOS++ IIIe SMP** | The real-time kernel. "SMP" means one shared list of ready threads, served by both cores |
| **Unpinned** | A thread may run on any core (`AFF=0+1` in `ps`). In this OS **no thread is ever pinned** |
| **Offline core** | A core the scheduler has taken out of service; it runs only its idle thread (Section 5.2) |
| **ASID** | Address-space number. Every process has its own, so two apps can both use `0x60000000` without seeing each other |
| **VRAM** | The virtual window `0x60000000`–`0x6FFFFFFF` managed by `libtlb_smmu` |

# 3. The Two Roots Side by Side

| | **ARM root** | **RISC-V root** |
|---|---|---|
| Kernel cores | 2 × Arm Cortex-M33 | 2 × Hazard3 RV32IMAC |
| Kernel | µOS++ IIIe SMP + `micro-os-plus-iii-cortexm` RP2350 port (kernel `cortexm-pico2` board files) | µOS++ IIIe SMP + `micro-os-plus-iii-riscv` port (kernel `riscv-pico2` board files) |
| Kernel code runs from | XIP flash (16 MB at `0x10000000`); hot `libtlb_smmu` code, `.psram_ram` and the SRAM flash writer are copied to SRAM | XIP flash (16 MB at `0x10000000`); hot `libtlb_smmu` code, `.psram_ram` and the SRAM flash writer are copied to SRAM |
| MMU library | `libtlb_smmu` for Arm (MPU trap window) | `libtlb_smmu` for RISC-V (PMP trap window) |
| `ARCHSEL` normally | `0x0` (Arm + Arm) | `0x3` (RISC-V + RISC-V) |
| `ARCHSEL` with a guest app running | `0x2` (Core 1 = RISC-V) | `0x1` (Core 1 = Arm) |
| Native apps | ARM `.elf` (`*-arm.elf`, `e_machine` 40) | RISC-V `.elf` (`*-riscv.elf`, `e_machine` 243) |
| Guest apps | RISC-V `.elf` (`*-riscv.elf`) | ARM `.elf` (`*-arm.elf`) |
| Guest supervisor | `rv_sup.bin`, 6,144 B, at `0x2007C000`, and `rv_sup_xip.bin`, 38,320 B, in flash at `0x103F0000` (the C/C++ runtime of RISC-V guests) | `arm_sup.bin`, 20,232 B (with the C++ runtime of ARM guests), at `0x2007A000` |
| Wake-up between cores (IPI) | SIO FIFO interrupt | CLINT `msip` software interrupt |
| Shell prompt | `rp2350-arm:/# ` | `rp2350-riscv:/# ` |
| Banner line | `RP2350-UnixLite -- ARM ROOT (2x ARM Cortex-M33, 250 MHz)` | `RP2350-UnixLite -- RISC-V ROOT (2x Hazard3 RV32, 250 MHz)` |
| CMake preset → build folder | `arm` → `build/arm/` | `riscv` → `build/riscv/` |
| ELF | `rp2350-unix-lite.elf` | `rp2350-unix-mixt-rv.elf` |
| Boot self-test with the 20 built-in apps (board, 250 MHz) | **75/75 PASS** before steps 3–5 on the then-32-frame build (`0` SD err, `32/32` frames free; current default is 128 KB = 97 frames); steps 3–5 add 3 checks that need no other app | **75/75 PASS** before steps 3–5 on the then-32-frame build (`0` SD err, `32/32` frames free; current default is 128 KB = 86 frames); the same 3 checks added |
| Boot self-test with all 66 apps and 44 libraries, `--all` (board, 250 MHz) | **471 pass / 0 fail** | **469 pass / 0 fail** |

Both roots share the guest mailbox at `0x2007F000` (1 KB) and the guest
stack top at `0x20080000`.

The 75/75 self-test results in the table were measured with the Makefile
builds of `mmu/tlb_smmu/tests/rp2350-unix-mixt` (old `mmu` tree); the `--all`
row and the SRAM figures below are from the CMake builds of this folder.
The CMake images of this folder were flashed and used on the board with
`./shell.sh --root arm --mux` and `./shell.sh --root riscv --mux`
(16 December 2026).

**SRAM use** (the CMake builds, `--all`). ARM root: RAM is 496 KB
(`0x20000000`–`0x2007C000`; the top 16 KB are for the RISC-V guest
supervisor, 8 KB, the mailbox and its stack). `.data` + `.bss` end at
`0x200716E8`, then the 32 KB µOS++ heap (`0x200716E8`–`0x200796E8`) and
the 8 KB stack (to `0x2007B6E8`): 2,328 B (~2.3 KB) stay free. RISC-V root: RAM is 488 KB
(`0x20000000`–`0x2007A000`; the top 24 KB are `arm_sup`, 20 KB with the C++
runtime of ARM guests, the mailbox and its stack). `.data` + `.bss` end,
then the irq and boot stacks (16 KB), and the rest is the
µOS++ heap: 49,456 B (from `0x2006DED0` to `0x2007A000`; peak use 48,748 B with the 12 KB main-thread stack). The kernel code stays in
flash on both. The apps' memory is the SRAM pool inside `.bss`: one arena with the TLB
frames (`s_sram`, 388 KB on ARM, 344 KB on RISC-V), of which the pool may
take all but the TLB's 64 KB floor; per process a globals + heap block and
a main-stack block and the second-thread stacks; each live process also
takes its descriptor from the pool (896 B on ARM, 848 B on RISC-V;
`s_procs` is 16 pointers).

# 4. One Source File, Two Builds: What Actually Differs

`main.cpp` checks one thing: is the compiler building for RISC-V
(`__riscv` is defined)? If yes, it sets `ROOT_RV = 1`. From that single
switch it derives a set of names, and the rest of the code uses only the
names:

| Name | ARM root | RISC-V root |
|---|---|---|
| `ROOT_NAME` | `"ARM"` | `"RISC-V"` |
| `NATIVE_ARCH` / `GUEST_ARCH` | `"ARM"` / `"RV32"` | `"RV32"` / `"ARM"` |
| `ARCHSEL_NATIVE` / `ARCHSEL_GUEST` | `0x0` / `0x2` | `0x3` / `0x1` |
| `GUEST_SUP_BIN` / `GUEST_SUP_BASE` | `rv_sup` / `0x2007C000` (its flash part: `0x103F0000`) | `arm_sup` / `0x2007A000` |
| `ENTRY_ISA_BIT` | `1` (Thumb bit for Arm entry points) | `0` |
| `cpu_mb()` | `dmb` | `fence rw, rw` |
| `cpu_sync_i()` (before running new code) | `dsb sy; isb` | `fence rw, rw; fence.i` |

Beyond that, only three places have a real `#if ROOT_RV`:

1. **Starting Core 1 through the boot ROM.** Arm uses `sev` to wake the
   other core's boot ROM; Hazard3 uses `h3_unblock()`.
2. **Start-up order.** The ARM root launches Core 1 before
   `tlb_uos_smp_init()` (PSRAM is brought up by the early constructor and
   `tlb_uos_smp_init()` then builds the MMU/swap state); the RISC-V root
   runs `tlb_uos_smp_init()` (including PSRAM/QMI bring-up) before launching
   Core 1. Both roots execute kernel text XIP from flash; only hot
   `libtlb_smmu` code, `.psram_ram` and the SRAM flash writer live in SRAM.
3. **Guest launch details.** The ARM root masks Core 0's SIO FIFO interrupt
   while the FIFO carries the boot-ROM launch words (that FIFO is also its
   IPI); the RISC-V root's IPI is the CLINT, so it does not need to.

The boot self-test names apps by **role**, not by file name: `N_HELLO`,
`N_SMP`, `N_PROD` ... are the native apps; `G_HELLO`, `G_PROD`, `G_CASE` ...
are the guest apps. On the ARM root `N_HELLO` is `hello-arm.elf` and `G_HELLO` is
`hello-riscv.elf`; on the RISC-V root it is the other way round. So the same
checks test native apps natively and guest apps through the Core 1 switch on
both roots.

# 5. How Core 1 Changes ISA While the OS Keeps Running

## 5.1 The story in plain English

Think of Core 1 as a second cashier in a shop. Normally both cashiers serve
the same queue (the shared ready list). When a customer arrives who speaks
another language (a guest app), the shop does not hire a third cashier: it
sends cashier 2 to change into a different uniform (switch ISA), and from
then on cashier 2 serves only the foreign-language customers, while
cashier 1 serves everyone else. When the last foreign customer leaves,
cashier 2 changes back and rejoins the shared queue. Nobody is told "you may
only go to cashier 1": the queue simply has one cashier for a while.

## 5.2 Step by step: entering the guest ISA (`core1_enter_guest()`)

Triggered by `exec`/`spawn` of the first guest app.

1. **Take Core 1 offline.** `os::rtos::scheduler::cpu_online(1, false)`.
   From its next switch Core 1 runs only its idle thread; the thread it was
   running goes back to the shared ready list, where Core 0 picks it up.
   **No thread's affinity changes** — `ps` keeps showing `AFF=0+1`.
2. **Get off Core 1.** If the calling thread itself is on Core 1, it yields
   until it is running on Core 0.
3. **Wait for Core 1 to be idle.** Core 0 sends IPIs to Core 1 until
   `current_thread_[1]` is Core 1's idle thread (up to 40 ms, otherwise the
   switch is cancelled with an error and Core 1 goes back online).
4. **Load the guest supervisor** (`rv_sup` or `arm_sup`) into its reserved
   SRAM and clear the mailbox at `0x2007F000`.
5. **Write `ARCHSEL`** (`0x2` on the ARM root, `0x1` on the RISC-V root).
6. **Reset Core 1** by pulsing `PSM_FRCE_OFF.PROC1` (bit 24 of
   `0x40018004`) and hand it to the boot ROM with the standard 6-word SIO
   FIFO launch sequence `{0, 0, 1, vector table, stack top, entry}`.
7. **Wait for the guest supervisor to say hello**: it writes its magic word
   into the mailbox (`"RV32"` = `0x52563332` or `"ARM3"` = `0x41524D33`)
   within about 1 ms.
8. A Core 0 thread called **`guest-proxy`** now serves the guest's
   requests (memory accesses to VRAM, printing, files, shared memory).

## 5.3 Step by step: going back (`core1_leave_guest()`)

Triggered when the last guest app exits or is killed.

1. Ask the guest supervisor to stop (`sup_halt_req = 1`) and wait until it
   reports `sup_halted`.
2. **Relaunch Core 1 as a native core**: restore `ARCHSEL` to the native
   value, rebuild Core 1's idle thread context, reset Core 1 into the
   kernel's secondary-core start, reinstall its MMU trap window (MPU on Arm,
   PMP on RISC-V), and re-enable IPIs.
3. **Bring Core 1 back online**: `cpu_online(1, true)` plus an IPI. Core 1
   immediately starts taking threads from the shared ready list again.

The boot self-test does this **8 times** and checks every time that no
native thread was pinned and that Core 1 really comes back into the
scheduler.

## 5.4 Which core runs a woken thread (wake placement)

Only Core 0 runs the system clock, so every "sleep is over" event happens on
Core 0. Older µOS++ code then simply rescheduled Core 0, which usually had
nothing to do and grabbed the thread at once: Core 1 almost never got work,
and light apps always printed `cpu=0`. The kernel now checks whether another
online core allowed for that thread is idle; if so, it sends that core an
IPI and lets it take the thread. Two self-test checks prove it on the board:
two busy threads run one per core, and `smp-arm.elf`'s sleeping threads report
`cpu=1` in 23 of 25 steps (5 of 25 before the change).

# 6. Building, Flashing and Using It

## 6.1 What you need, and building with CMake

| Tool | Where it comes from |
|---|---|
| Arm GCC `15.2.1-1.1.1` | xPack `@xpack-dev-tools/arm-none-eabi-gcc`, in `xpacks/.bin/` |
| RISC-V GCC `15.2.0-1.1` | xPack `@xpack-dev-tools/riscv-none-elf-gcc`, in `xpacks/.bin/` |
| OpenOCD `0.12.0-7.1` (RP2350 support) | xPack `@xpack-dev-tools/openocd`, in `xpacks/.bin/` |
| CMake `3.31.9`, Ninja `1.13.1` | xPacks `@xpack-dev-tools/cmake`, `ninja-build`, in `xpacks/.bin/` |
| xpm, Git | `PATH` |
| Python 3 | `cmake/seed-apps.py`, `mux.py`, `xfer.py`, `term.py`, `test-shell.py` |
| µOS++ IIIe SMP | cloned by `scripts/clone-deps.sh` (below) |

Both roots need both compilers: each root also builds the other ISA's apps
and guest supervisor.

**Installing the tools (once).** The three xPacks are pinned in
`package.json`:

```sh
xpm install          # links them into xpacks/.bin/
```

`xpm` keeps xPacks in its global store (`~/.local/xPacks`), so a version
already there is only linked, not downloaded.
- **Builds:** the presets put `xpacks/.bin` first in `PATH`, and the
  configure step stops if the compiler does not come from there.
- **Flashing:** `shell.sh` uses `xpacks/.bin/openocd`, and runs
  `xpm install` itself if the folder is incomplete.

The project has no machine-specific paths.

**Fetching µOS++ (once).** `scripts/clone-deps.sh` clones only the four
µOS++ packages the two roots use, from `https://github.com/dan-maio`. They go into
`build/xpacks/@micro-os-plus/`, the folder layout `xpm run link-deps` makes in
the µOS++ tests (it also clones SCL, the `.ELF` loader, into
`build/xpacks/@dan-maio/SCL-shared-new` with the patches of
`patches/SCL-shared-new/` and `patches/elf32_read_parse-new/` (on SCL's `master` since 30 December 2026: history, not applied)):

| Package | Branch | CMake target used |
|---|---|---|
| `micro-os-plus-iii` | `smp-development-8.1` | `micro-os-plus::iii` (kernel) and its `tests/platforms/` board files |
| `micro-os-plus-iii-cortexm` | `smp-development-8.1` | `micro-os-plus::cortexm-rp2350` (ARM root) |
| `micro-os-plus-iii-devices-rp2xxx` | `smp` (no 8.1 branch) | `micro-os-plus::soc-rp2350` (ARM root) |
| `micro-os-plus-iii-riscv` | `smp-development-8.1` | `micro-os-plus::riscv` (RISC-V root) |

History (cortex-m33-pico2, no longer used here): kernel `smp-2026-11-27`,
ports `smp`.

It applies no patch: these branches hold all of this project's changes since 1
January 2027, and the files in the `merged/` folders of `patches/` are history
(`patches.md`). The CMake configure runs `clone-deps.sh`. These changes are:
- `scheduler::cpu_online()`, CPU hot-plug: Core 1 leaves scheduling for a
  guest app and joins it again afterwards (Section 5);
- wake placement (Section 5.4);
- two fixes of the platforms' PSRAM code: no `++` on a volatile delay
  counter (`-Wvolatile`), and the ARM root really drains the direct-mode
  RX FIFO;
- the ARM Core 1 launch's guard counter: no `++` on a volatile;
- a mutex built before the scheduler starts takes no kernel lock
  (README §5.1).

Running the script again changes nothing. The branches and the URL can be
changed with `UOS_KERNEL_BRANCH`, `UOS_CORTEXM_BRANCH`, `UOS_RISCV_BRANCH`,
`UOS_RP2XXX_BRANCH` and `UOS_GIT_BASE`.

**Building.** One CMake preset per root selects the toolchain file (from the
µOS++ tests) and the build folder:

```sh
cmake --preset arm   && cmake --build --preset arm     # build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # build/riscv/rp2350-unix-mixt-rv.elf
```

The options are given with `-D` at configure time. `shell.sh` passes them from
its own options:

| Option | Default | Meaning |
|---|---|---|
| `SYS_KHZ` | `250000` | system clock, kHz |
| `SD_SPI_MHZ` | `42` | SD clock (`--sd-mhz`) |
| `SD_PIO_SDIO` | `OFF` | `ON` = PIO0 4-bit SDIO instead of SPI1 (`--sdio`) |
| `INTERACTIVE_SHELL` | `ON` in the presets | `OFF` = the self-test build (6.3) |
| `EXTRA_DEFS` | empty | extra definitions, a `;` list (e.g. `UNIX_SWAP_KIND=TLB_SWAP_SDCARD`) |
| `UOS_XPACKS_DIR` | `build/xpacks` | where `@micro-os-plus/` is |
| `ARM_GCC`, `RV_GCC` | `xpacks/.bin` | the compilers for the apps |
| `APPS` | `all` (`shell.sh`: `none`) | built-in apps in the image and on the card: `all`, `none`, or names (`--all`, `--apps`, 6.2.1) |
| `EXTRA_APPS` | empty | your own prebuilt apps, absolute paths, a `;` list (`--app`, 6.2.1) |

The OS's sizes (`frames_kb`, `max_procs`, the SRAM pool, the default
stacks and heap, the guest tasks, the PSRAM app area, the flash and app store)
are not `-D` options: they are in `os_config.json`, turned into
`gen/os_config.h` at configure time (README §6.6).

The image is made of µOS++-style INTERFACE libraries. Their sources are
compiled into the one ELF, with its flags:

| Target | Defined in | What |
|---|---|---|
| `micro-os-plus::iii` | the kernel clone | µOS++ IIIe SMP kernel |
| `micro-os-plus::cortexm-rp2350`, `micro-os-plus::soc-rp2350` / `micro-os-plus::riscv` | the port clones | the port of each root |
| `micro-os-plus::board` | `cmake/board-rp2350-arm.cmake` / `cmake/board-rp2350-riscv.cmake` | the kernel's `cortexm-pico2` / `riscv-pico2` files, pins, clock, CPU flags |
| `tlb-smmu::tlb-smmu` | `tlb_smmu/CMakeLists.txt` | `libtlb_smmu` for the root's ISA and SD backend |

The apps, the solvers and the guest supervisor are built by
`cmake/guest-apps.cmake` with both compilers (Section 8.9). Because
`libtlb_smmu` is not an archive here, the linker scripts (`unix.ld`,
`root-rv/unix_rv.ld`) find its code by object path (`*/tlb_smmu/src/*`), to
place it in SRAM as before.

Dynamic process admission is implemented up to `MAX_PROC_SLOTS = 16`:
descriptors from the SRAM pool, runtime library windows (`lib_area_kb /
lib_window_kb`, 8 by default), guest tasks decoupled from slots, optional
`max_procs` cap (default 0).

## 6.2 The everyday way: `shell.sh`

`shell.sh` is at the top of `cortex-m33-pico2`. The host tools it calls
are in `tests/rp2350-unix-mixt/`.

```sh
cd cortex-m33-pico2

./shell.sh --root arm            # build + flash ARM root (default: 5.5 MB PSRAM swap + SPI1 41.66 MHz)
./shell.sh --root riscv          # build + flash RISC-V root (default: 6.5 MB PSRAM swap + SPI1 41.66 MHz)
./shell.sh --root riscv --mux    # ... then the split-screen terminal (6.5)
./shell.sh --root arm --pty      # ... then real Linux pseudo-terminals (6.5)
./shell.sh --root arm --sdio --sd-mhz 42   # opt-in PIO0 4-bit SDIO @ 41.66 MHz (needs 1 USB power-cycle)
./shell.sh --root arm --spi --sd-mhz 25    # optional stock SPI1 @ 25.00 MHz
./shell.sh --dev /dev/ttyACM1 --attach     # optional explicit serial device (otherwise auto-detected via /dev/serial/by-id)

./shell.sh --attach              # talk to the board that is already running
./shell.sh --mux                 # split-screen on the running board (no flash)
./shell.sh --pty                 # Linux PTYs on the running board (no flash)
./shell.sh --push myapp-arm.elf      # copy a file to the SD card over UART0
./shell.sh --pull HELLO.LOG      # copy a file from the SD card to the PC
./shell.sh --cmd "ls"            # run one shell command and print the reply
```

What `./shell.sh --root ...` does, in order:

1. **Builds** the interactive version of the chosen root with CMake (6.1):
   `cmake --preset <root> -DSYS_KHZ=... -DSD_SPI_MHZ=... -DSD_PIO_SDIO=...
   -DINTERACTIVE_SHELL=ON -DAPPS=... -DEXTRA_APPS=...`, then
   `cmake --build --preset <root>`, in
   `build/arm` or `build/riscv`. If µOS++ is not there yet, it first runs
   `scripts/clone-deps.sh`. Changing `--sdio` or `--sd-mhz` reconfigures the
   same folder, and CMake recompiles what the change affects.
   If the built image is the same as the one `shell.sh` flashed last (same
   root, same SHA-256 of the ELF, kept in `build/.flashed`), the flash is
   skipped: the board is only reset (step 2, then `reset run` without
   `program`), so it boots again and the boot self-test runs. `--flash`
   flashes anyway, e.g. after `run.sh` flashed the board.
2. **Rescue reset** through OpenOCD (`set RESCUE 1`): brings the chip back
   into a known state, whatever it was running (even RISC-V).
3. **Flashes** the ELF (Section 7.2) and starts it.
4. Opens `/dev/ttyACM0` with `term.py` (plain shell), `mux.py` (split
   screen) or `mux.py --pty`.

After every reset the board first runs its whole **boot self-test**
(about **6 s** with the default tiered PSRAM fast swap, nominal 5.5/6.5 MiB, down from ~40 s on
SD-only swap) and then prints `Interactive shell ready on UART0`. With
`--mux`/`--pty`, `mux.py` waits quietly for that idle prompt before it
switches to framed mode.

Close your own serial terminal before using `--mux` or `--pty`: two programs
reading the same port split the bytes between them.

### 6.2.1 Choosing the apps on the SD card: `--all`, `--apps`, `--app`

**By default, `shell.sh` puts no app on the SD card.** An app gets there
only when you ask for it: with `--push` (copied once over the serial line,
no reflash, Section 6.5.7), or with one of these options at flash time. They
build the apps into the image, and `main.cpp` writes them at every boot:

```sh
./shell.sh --root arm                                   # no app
./shell.sh --root arm --all                             # all files (104: 60 .elf + 44 .lib)
./shell.sh --root arm --apps "hello-arm mat-arm mat-riscv"     # only these 3 built-in apps
./shell.sh --root riscv --app ../myapp-arm.elf              # only your app
./shell.sh --root arm --apps "hello-arm hello-riscv" --app ~/x/a-arm.elf --app ~/x/b-arm.elf
```

- **`--all`**: all apps. These are the 20 built-in apps, plus the
  standalone examples CALC (`calc-arm.elf`), OPER (`oper-arm.elf`, `oper-riscv.elf`),
  TPC (`tpc-arm.elf`, `tpc-riscv.elf`) and TPC-SPLIT (`tsnd-arm.elf`, `trcv-arm.elf`,
  `tsnd-riscv.elf`, `trcv-riscv.elf`), and the C++ `.ELF` apps CPPDEMO and CPPEH
  (`cppdemo-arm.elf`, `cppeh-arm.elf`: native on the ARM root, guests with `arm_sup`'s C++ runtime on the RISC-V root), `uosapi-arm.elf` (the µOS++ API, ARM root), FMAP (`fmap-arm.elf`, `fmap-riscv.elf`), BIG (`big-arm.elf`, `big-riscv.elf`: a big app) and BIGCPP (`bigcpp-arm.elf`, `bigcpp-riscv.elf` with the `bcsha`, `bclz`, `bcmath` libraries: a C++ app, `docs/big_code_and_data.md`): 38 apps, plus the libraries of `libs/` and their test apps (46 `.lib` files and 24 `.elf` files, `docs/libraries.md`). The optional `huge` fixture (`huge-arm.elf`, `huge-riscv.elf`, >300 KB code / >500 KB file) is built by its Makefile and added with `--app` for streamed-relocation tests, not in `--all`. `shell.sh`
  runs `make` in `tests/rp2350-unix-mixt/calc/`, `oper/`, `tpc/`,
  `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `big/`, `bigcpp/` and `libs/` first, then adds their `.ELF` files as with `--app`. Combined with `--app`, a file of the
  same name is refused as given twice.
- **`--test` with `--root` implies `--all`**: the board tests run the
  built-in apps. `--test` without `--root` builds nothing; it tests the
  running board as it is.
- **`--apps "LIST"`** (CMake `APPS`): names of built-in apps, separated by
  spaces or commas. Case and the `.elf` extension do not matter. `all` means all 20, and
  `none` (the `shell.sh` default) means none. The names are
  `hello-arm vmem-arm smp-arm prod-arm cons-arm quiet-arm case-arm` (ARM),
  `hello-riscv prod-riscv cons-riscv case-riscv vmem-riscv smp-riscv quiet-riscv` (RISC-V) and
  `mat-arm mat-riscv`, `smp_mat_cpp_arm smp_mat_cpp_rv` (the solvers) and
  `shm_cpp_prod-arm shm_cpp_cons-riscv` (the C++ shared-memory pair). An unknown name stops the configure step,
  which then lists the known names.
- **`--app FILE`** (CMake `EXTRA_APPS`, a `;` list of absolute paths; can be
  repeated): a prebuilt app or library, written to the card under its file
  name. A relative path is taken from the folder `shell.sh` is called
  from. The name is at most 63 characters of letters, digits, `-` and `_`,
  with one dot (`myapp-arm.elf`), and must not be one of
  the chosen built-in apps or `README.TXT`, and the file must be 1 byte to
  the app store size (12 MB; the kernel image must stay below the store).
  Otherwise the build stops with a message. The build doesn't check
  the app itself: `exec` does (an ARM or RISC-V ELF relocatable object).
- **Only the chosen apps are compiled** and put in flash. The boot log
  lists them under `Installed apps (N):` (`N = 0` by default).
- **They are rewritten at every boot.** Building without them does not
  delete anything: files already on the card (from an earlier `--all` or
  `--push`) stay until you `rm` them. `rm` takes several names and the
  wildcards `*` and `?` (e.g. `rm *.LOG`). The apps built
  into the image come back at the next boot, as they are written at every
  boot.
- **`README.TXT`** (a one-line banner) is still written by `main.cpp` at
  every boot. It is not an app.
- **The boot self-test** runs a group of checks only if all the apps it uses
  are in the image. Otherwise it prints `[SKIP] <group>: <APP> not in the
  image (N checks)`. The summary line is `checks P pass / F fail / S
  skipped`, and `RESULT: PASS` means no check failed. By default (no app),
  most app checks are skipped; with `--all`, none is.
- `shell.sh` always passes `-DAPPS=... -DEXTRA_APPS=...` (`none` and empty
  by default), so a list from an earlier build does not stay in the CMake
  cache. When you call `cmake --preset` yourself, the CMake default is
  `APPS=all`, and the cached value stays until you give a new one.

## 6.3 Automated testing: `run.sh` (ARM root)

```sh
cmake --preset arm -DINTERACTIVE_SHELL=OFF -DAPPS=all -DEXTRA_APPS= \
  && cmake --build --preset arm                       # self-test build, 20 built-in apps
git clone -q -b micro-os-tlb-smmu-code-reloc-dyn \
  ~/Downloads/GIT/cortex-m33-mmu.git /tmp/mmu-old     # the old tree, once
UOS_TESTS=$PWD/build/xpacks/@micro-os-plus/micro-os-plus-iii/tests \
OPENOCD=$PWD/xpacks/.bin/openocd \
  /tmp/mmu-old/tlb_smmu/tests/rp2350-unix-lite/run.sh $PWD/build/arm/rp2350-unix-lite.elf
```

`run.sh` is not part of this folder. It is in
`tlb_smmu/tests/rp2350-unix-lite/` of the old `mmu` tree (its working folder was removed on 23 December 2026; its history is in `~/Downloads/GIT/cortex-m33-mmu.git`), so the commands
above check that tree out first. It takes the ELF
as its argument; give an absolute path, because the script changes to its own
folder. Set its two variables for your machine:
- `UOS_TESTS`: it reads the OpenOCD config
  `$UOS_TESTS/platforms/cortexm-pico2-pizero/openocd.cfg`, which the kernel
  clone has;
- `OPENOCD`: its default is under the Desktop µOS++ build.

`-DAPPS=all -DEXTRA_APPS=` matter: the build folder keeps the values of
the last `shell.sh` run (no apps, by default), and the built-in apps'
checks need the 20 built-in apps.

The self-test build uses the same `build/arm` folder as the interactive one.
To go back, configure with `-DINTERACTIVE_SHELL=ON` again, or run
`shell.sh`.

`run.sh` flashes the self-test build and keeps OpenOCD attached with
**semihosting** on Core 0, so the board's output appears in your terminal and
in `run.log` next to the ELF. Two things to know:

- While it runs, `/dev/ttyACM0` is silent (the probe is busy).
- No thread is pinned, so the shell may finish the self-test **on Core 1**.
  Core 1's lines are not copied to semihosting (only to the UART), so the log
  may end without a `RESULT:` line although everything passed. The final
  verdict is in SRAM; read it over SWD (Section 7.4): `s_fail` must be `0` and
  `s_pass` must be `71` (`0x47`).

The RISC-V root has no `run.sh`: the xPack OpenOCD cannot debug the Hazard3
cores over the Arm debug port. Use `./shell.sh --root riscv --apps all` and
read the self-test result on the UART (the last lines are `Totals: checks ...
pass / 0 fail ...` and `RESULT: PASS`; with `--all`, CPPDEMO, CPPEH and the
ARM library test apps run as ARM guests on Core 1, with `arm_sup`'s C++
runtime).

## 6.4 The shell

Prompt `rp2350-arm:/# ` (ARM root) or `rp2350-riscv:/# ` (RISC-V root), full line editing (arrows, Home/End, Delete,
16-entry history, `Ctrl-C`, `Ctrl-L`). Commands:

| Command | What it does |
|---|---|
| `help` | list the commands, one command per line |
| `uname` | OS name, root ISA, clock, and active SD driver mode/clock |
| `arch` | live `ARCHSEL_STATUS`, which ISA each core runs, switch count, CPUs online |
| `ls`, `cat <f>`, `write <f> <text>`, `rm <f> [...]` | FAT32 files on partition 1; `rm` takes several names and the wildcards `*` / `?` (`rm *.LOG`) |
| `echo <text>` | print the text |
| `rx <f> <size>`, `tx <f>` | CRC32-checked file transfer (used by `xfer.py`) |
| `exec [-u] <bin> [arg]` | start one app in the background (native or guest, decided by its header); `-u`: in user mode (Section 6.4) |
| `spawn <b1> [b2..]` | start several apps at once; admission is OS-decided up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap, default 0) |
| `ps` | processes: PID, ARCH, TTY, threads, affinity, ASID, state |
| `maps <pid or name>` | the memory of a process: code, globals, heap, stacks, and each mapping in the window with how much of it is in SRAM frames and in the swap |
| `kill <pid>`, `kill <name>`, `kill all` (several allowed), `kill -9 ...` | ask apps to stop (they see `should_stop()`), then reap them; one that has not ended after 10 s, or any with `-9`, is ended by force |
| `wait` | wait until all apps have finished (`Ctrl-C` aborts) |
| `shm`, `shm rm <name>`, `shm clear` | list / remove shared-memory segments |
| `flash` (or `flash ls`), `flash rm <name> [...]`, `flash clear`, `flash put <file> [name]`, `flash test`, `flash stress` | the flash app store: list the cached apps and data files (and the cache hits / misses), drop entries, store a FAT32 file as a data file, run the flash writer's self-test on the scratch sector (`stress`: 50 times) |
| `free` | TLB frames, the SRAM process pool (`Proc Pool`), VRAM, flash (kernel image, app store and its cached entries), the PSRAM app area and the cached apps' globals (`Cache Data`), the PSRAM heap area (ARM), tiered swap (PSRAM 5.5 MB on ARM / 6.5 MB on RISC-V, vs SD cold spill), and TLB statistics |
| `memstat` | per app: the most of its main stack, second thread's stack and heap it used over its runs, and what its next run gets (used + 50%, at least 1 KB more; a killed run: used + at least 2 KB first; learned in RAM, lost at reboot; `dynamic_design.md` §10) |
| `sdbench` | live 256 KB (`64 × 4 KB`) microSD write/read + word-verify + 4 KB PSRAM benchmark (Section 6.6) |
| `vtest` | 16 MiB `new[]`/`delete[]` + 16 MiB `.vram_bss` test of the kernel's own virtual memory |
| `mux on`, `mux off` | framed multi-terminal mode (used by `mux.py`) |
| `exit` | leave the shell (the board keeps running; `--attach` again later) |

The 20 built-in apps (both roots), on the SD card when built in with `--all`
or `--apps` (Section 6.2.1):

| Arm (`.ELF`) | RISC-V (`.ELF`) | What it shows |
|---|---|---|
| `hello-arm.elf` | `hello-riscv.elf` | maps 4 MB of VRAM, checks it, writes `HELLO.LOG` / `HELLORV.LOG` |
| `quiet-arm.elf` | `quiet-riscv.elf` | headless (never prints, gets no window), writes `/XXX.TXT` |
| `case-arm.elf` | `case-riscv.elf` | keyboard: swaps the case of what you type in its window |
| `smp-arm.elf` | `smp-riscv.elf` | two threads verifying 8 MB of VRAM (threads only when native) |
| `prod-arm.elf` | `prod-riscv.elf` | shared-memory producer on segment `ipc0` |
| `cons-arm.elf` | `cons-riscv.elf` | shared-memory consumer on `ipc0` |
| `vmem-arm.elf` | `vmem-riscv.elf` | 16 MB VRAM loop that forces SD swap traffic |
| `mat-arm.elf` | `mat-riscv.elf` | 1000x1000 float linear solvers: block LU on the Arm FPU / SOR in software float (Section 8.9) |
| `smp_mat_cpp_arm.elf` | `smp_mat_cpp_rv.elf` | portable C++ two-thread block solver (same N=1000, B=40 system), both ISAs built from `solver/smp_mat_cpp.cpp`; host Linux build/run covered by the host gate |
| `shm_cpp_prod-arm.elf` | `shm_cpp_cons-riscv.elf` | portable C++ shared-memory loop: ARM single producer, RISC-V consumer replies `ok, received` or `!ok, not received` after its short timeout; exits when `'x'` is sent or received |

Example session on either root (shown with the ARM root's prompt):

```text
rp2350-arm:/# arch
rp2350-arm:/# exec hello-riscv.elf                      # native on the RISC-V root, guest on the ARM root
rp2350-arm:/# spawn prod-arm.elf cons-riscv.elf         # Arm producer -> shared memory -> RISC-V consumer
rp2350-arm:/# ps
rp2350-arm:/# kill all
rp2350-arm:/# shm rm ipc0
rp2350-arm:/# spawn mat-arm.elf mat-riscv.elf       # the two solvers together, one window each
```

### Files, pipes and redirection

A command line can send an app's descriptor 1 to a file or to another app:

| Form | Meaning |
|---|---|
| `cmd > file`, `cmd >> file` | write its output to a new file, or add it to the end of one |
| `exec app < file` | descriptor 0 reads the file |
| `cmd \| app \| app` | a 1 KB pipe between each two; native and guest apps can be mixed; the first may be a shell command (`cat F \| app`) |

Leave a space on both sides of `|`, `<`, `>` and `>>`. A file has many readers or one
writer (else `EBUSY`), and an open file cannot be removed. An app that writes to a pipe
nobody reads any more is asked to stop.

### When an app misbehaves

An access outside its memory, an illegal instruction, a stack overflow or a
bad pointer given to the OS ends **that app**, with a line such as

```text
[guard-arm.elf] fault: bus error at 0x65432100, pc 0x1031724a (its code + 0x24a): ended (pid 3)
```

The exit code is -11 (0xfffffff5), for a guest -99 (0xffffff9d), after `kill -9` it is -9.
`kill` asks; an app that has not ended after 10 s is ended by force. `kill -9` does not ask.
Limits: a fault while the kernel is locked, or in OS code that holds a mutex, still stops
the system (what the mutex protects may be half changed). Except the files' locks: a
privileged app that gives a file transfer a bad buffer faults in the OS while it holds the
file system's mutex (`s_fs_mtx`), maybe the descriptors' (`s_fd_mtx`), and for a transfer
straight to the card the card's own lock (SIO spinlock 30, interrupts masked; the port
notes which core holds it). The app ends with -11 and gives them back: the file system is
mounted again (its cached FAT sector dropped), the card is initialised again before its
next transfer. What the transfer was changing may be half written (a file, lost clusters).
An app that runs privileged (all,
unless they ask for user mode, below) can write into the OS's own SRAM, and that is not
caught. The test app is `tests/rp2350-unix-mixt/guard`.

A stack overflow is caught at once on both roots, in each thread of a native app: on ARM
by `PSPLIM`, on RISC-V by a PMP guard. The guard is PMP entry 2, which Hazard3's
`PMPCFGM0` applies to M-mode too: it refuses the 64 bytes at the bottom of the running
thread's stack. Below them is the area where that thread's trap frame goes (kernel patch
riscv-0002), so the fault does not write on the stack that overflowed. That costs about
230 bytes of each stack. A function with more than about 200 bytes of locals may still
jump over the guard; µOS++'s magic word at the very bottom then still shows it at the next
thread switch.

A guest's stack is checked too, by its supervisor: `arm_sup` runs each task on `PSP` with
`PSPLIM` at its stack's bottom (the scheduler and the handlers stay on `MSP`); `rv_sup`
refuses the 64 bytes at its stack's bottom with PMP entry 1 (also applied to M-mode) and
takes traps on a stack of its own (`mscratch`). Either way the task ends with -99.

### User mode: an app without privilege

`exec -u app` runs a native app (ARM or RISC-V root) in **user mode**. An app can also ask for
it itself: `UNIX_APP_NEEDS (.flags = UNIX_NEEDS_USER);`. The other apps run as before.

Such an app can use only:

| Memory | Access |
|---|---|
| the flash | read, execute (it can read the OS's code, not change it) |
| its globals, heap, stack and library window | read, write |
| its mappings in the 256 MB window | as mapped, through the usual trap |

Everything else ends the app with exit code -11: the OS's SRAM, other apps, the
peripherals, the MPU, the boot ROM.

```text
rp2350-arm:/# exec -u guard-arm.elf poke 20070ffc
[guard-arm.elf] fault: access to memory that is not its own at 0x20070ffc, pc 0x104671d0 (its code + 0x1d0): ended (pid 78)
```

How it works (`tests/rp2350-unix-lite/user_mode.hpp`):

- **Privilege, ARM root:** the app's thread has `CONTROL.nPRIV = 1`. The MPU gives it regions 2 to 7
  (the flash and up to five blocks); regions 0 and 1 are the window's trap. The kernel's
  switch hook changes both at each thread switch.
- **Privilege, RISC-V root:** the app runs in U-mode. Hazard3's 8 PMP entries are NAPOT
  only (a power of two each): entry 0 traps the window, 1 shuts µOS++'s code (see below),
  6 opens the flash, 7 refuses everything else (also the peripherals and the boot ROM,
  which the chip opens to U-mode by itself). Entries 2 to 5 are for the app's blocks. A
  block has any size: so the OS loads the largest fitting piece when the app first touches
  it, as a TLB does. No SRAM is lost to alignment.
- **System calls, ARM root:** the app gets its own `unix_api_t`, whose functions all go through one
  `svc` instruction. The handler gives privilege only to a thread that comes from that
  address. The call then runs on a separate 4 KB stack that the app cannot reach.
- **System calls, RISC-V root:** the same, with `ecall`. Every trap from U-mode saves the
  registers on the OS's stack of that thread (`RISCV_USER_MODE` in the port's `trap.S`), never on the app's. This code runs from SRAM
  (`root-rv/unix_rv.ld`), for speed.
- **Pointers:** the OS checks each pointer it is given against the app's own memory, so an
  app cannot make the OS read or write for it what it may not touch itself.

`malloc`, `calloc`, `realloc`, `free`, `new`, `delete`, `atexit` and C++ static guards
work in user mode: each is a small stub in flash, which goes through the gate when the code
runs without privilege (ARM `CONTROL.nPRIV`, RISC-V `tp`) and straight to the OS's function
otherwise, so the cached code of an app serves both. The OS checks the pointers they get
(the block to free, the guard word, the strings of a failed `assert`). When the heap grows,
the new block becomes one more of the app's regions (at most 5 in all: stack, globals and
heap, cached globals, library window, grown heap blocks); `atexit` functions run in user
mode.

A second thread (`sys_thread_create`) runs in user mode too. It has its own state and OS
stack, and its own stack in the app's heap, so it needs no region of its own. Both threads
see the same regions: when one grows the heap, the other gets the new region at its next
switch; on ARM a fault on it in the meantime loads the MPU again and runs the instruction
again (`tlb_port_user_access`). An overflow of the second thread's stack runs into the app's
own memory below it (other heap blocks, the main stack) before it faults: only the app's
memory is damaged.

The **µOS++ API** (`uosapi`) works in user mode too, on both roots, through a fault gate:

- µOS++'s code, with the OS's functions an app reaches through it (the import wrappers, the
  memory resource's and `app_thread`'s virtual functions), is linked into one range
  (`__uos_gated_start`..`__uos_gated_end`, `unix.ld`, `unix_rv.ld`). The MPU leaves that range
  out of what the app may execute; on RISC-V, PMP entry 1 shuts it: the range starts at the
  flash and is padded to a power of two (128 KB).
- A jump there from user mode is an instruction fault. If the address is the start of one of
  those functions (a sorted table built at boot from `gen/uos_exports.S`), the handler sends
  the thread to the gate as an `svc` (RISC-V: `ecall`) does, and the call runs with privilege
  on the OS stack: ARM r0-r3 and 4 words of the app's stack, RISC-V a0-a7; the result in
  r0-r1 / a0-a1.
- Inline µOS++ code in the app reads µOS++'s objects (`sysclock`,
  `memory::default_resource`): such a read, and the counters of the memory resource, are done
  by the fault handler for it (`tlb_port_user_mem`, RISC-V `tlb_port_user_access`), nothing
  else of the OS. On RISC-V its `interrupts::critical_section` (`csrrci`/`csrrsi mstatus`)
  does nothing, as on ARM, and `mhartid` reads the hart (`tlb_port_user_csr`); the trap
  nesting that `in_handler_mode ()` reads is 0 for it.
- `scheduler::lock ()` / `locked ()` called from user mode only keep the state for that
  thread: an app never holds the kernel's spinlock with interrupts masked. What it calls
  inside takes the lock itself.
- A µOS++ thread the app makes runs in user mode, with its own state and OS stack; its stack
  must be in the app's memory.
- Timers are refused (their function would run in the tick interrupt), with a message.
- The arguments are not checked (the gate does not know how many a function takes): this
  stops mistakes, not an attack.
- Each heap block is one MPU region, so in user mode the heap grows in steps 4 times bigger.

**C++ exceptions** work in user mode too (`cppeh` on ARM, `eh-cppeh-ehx` on RISC-V, thrown
across library modules). libsupc++ and the unwinder run in the app's thread, without
privilege, as they must unwind its stack. The four functions that use the OS's data go
through the gate: `__cxa_get_globals` (the exception state of a thread in user mode is in
its own stack block, `user_t::eh`), `__cxa_allocate_exception`, `__cxa_free_exception` (the
app's heap), and the unwinder's table lookup (ARM `__gnu_Unwind_Find_exidx`, RISC-V
`_Unwind_Find_FDE`, wrapped at link time). A throw reads libsupc++'s terminate and
unexpected handlers, and on RISC-V the unwinder's table of register sizes (filled at boot):
the fault handler does those reads for it. An uncaught exception ends the app through the
gate.

A **guest** runs in user mode too (`exec -u guard-riscv.elf mem` on the ARM root, `-arm.elf`
on the RISC-V root, `exec -u cppeh-arm.elf` with C++ exceptions, `exec -u eh-cppeh-ehx-riscv.elf` with
libraries). Its supervisor does it, with what fits in its small SRAM:

- **What it may touch:** its code (the app store), its block (globals, heap), its stack, its
  cached globals block, its libraries' window (PSRAM builds) and the regions its heap grew
  by; Core 0 puts the bounds of the first four in the task's mailbox slot
  (`rv_task_slot_t::user`). Its command line is copied to the top of its stack, as for a
  native app. Everything else ends it with -99, the window's trap works as before.
- **`arm_sup`:** `CONTROL.nPRIV`; MPU region 0 is the app store, 1 to 3 its blocks (loaded
  at each switch through the `RBAR_A1..A3` aliases, with `RNR` 0), 4 the C++ runtime
  (libsupc++, libgcc's unwinder, `.ARM.extab/exidx`: `__arm_urt_start..end` in
  `arm_sup.ld`), which it runs and reads but never writes. Region 5 is loaded at a fault
  with the library window or a grown heap region (the supervisor keeps the grown regions),
  and cleared at each switch. `arm_sup`'s table of tasks (`g_rt`) lives below its stack, at
  `0x2007F400` (`.bss_stk`), to fit.
- **`rv_sup`:** U-mode; PMP entry 6 is the whole flash (the app store and the C++ runtime in
  `rv_sup`'s flash part), 5 ahead of it refuses `rv_sup`'s own flash code (`.xip_text`,
  alone in a power of two at `0x103F0000`), 7 refuses the rest (and the hardwired ROM and
  peripheral entries), 2 to 4 hold the pieces of its blocks, window and grown heap regions it
  touched, loaded at its faults as for a native app and cleared at each switch.
- **C++:** the runtime runs in the guest's own thread; what in it uses the supervisor's
  data is a gate function (the supervisor's export table): `__cxa_get_globals` (the
  exception state is on the task's stack), `malloc` / `new`, and the unwinder's table
  lookup (ARM `__gnu_Unwind_Find_exidx`, RISC-V `_Unwind_Find_FDE`, wrapped). On RISC-V the
  reads of the unwinder's register-size table (filled at start) and of libsupc++'s handler
  words are done for it. Its constructors, destructors and `atexit` functions run with
  privilege, the constructors before the drop, the rest after its return. An exception's
  end (`_Unwind_DeleteException`, wrapped) runs through the gate too: its cleanup's `amoadd`
  on the reference count, run by a RISC-V guest in U-mode on Core 1 of the ARM root, did
  not complete (Core 1 could not even be halted), but it does in M-mode; that hang was in
  SRAM and its cause is not known.
- **Atomics of apps:** the same hang came back on the WeAct (mmu-pico2, `guard amo c`: an
  `amoadd` on a global right after a system call). So RISC-V apps are built without the A
  extension (`rv32imc`): an atomic is a call of `__atomic_fetch_add_4` and the like. A guest
  gets `rv_sup`'s (exported, so a task in U-mode runs them in M-mode through the gate; their
  bodies are in flash): no hardware atomic, interrupts off, a load and a store (all of a
  guest's threads run on Core 1; PSRAM needs no trap then), and on the VMEM window Core 0
  does them (`RV_RPC_VMEM_AMO`). A native app on the RISC-V root gets the kernel's
  (`g_app_exports`).
- **Atomics on PSRAM:** PSRAM has no exclusive access: a hardware AMO there never ends (the
  core retries its write for ever). So a piece of PSRAM is loaded read only into a PMP entry
  for an app in U-mode (`rv_sup`, and a native app on the RISC-V root): its stores and AMOs
  fault and the trap does them, the AMOs under the SIO spinlock. The self-test runs an
  `amoadd` in U-mode on a global, the heap and the stack, native and guest (`guard amo`).
  `errno` is per task, on its stack.
- **System calls:** a call of the supervisor's `unix_api_t` (a copy on the app's stack) is an
  instruction fault; if the address is one of its functions, the call runs with privilege
  and returns through a small stub that drops it again. Its return from `app_entry` faults
  the same way and ends it with its exit code.
- **Pointers:** each pointer it passes is checked against its own regions (block, stack,
  globals block, window, the regions its heap grew by; the flash to read). Those its
  supervisor uses itself (`puts`, `atomic_add`, the size words of `read_file` and
  `flash_map`) it checks, and ends it with -99; those Core 0 uses (files, pipes, `shm_*`,
  `flash_map` names, `vread`/`vwrite` buffers) Core 0 checks, and ends it with -9. The
  runtime's own messages (`rt_fatal`) are copied to the task's stack first.
- `arm_sup` drops the privilege with `msr control`, then an `isb` and the branch into the
  app. It may not run its own code any more, so the branch faults and the fault handler
  makes it. An interrupt right after the `msr` returns to the `isb` without privilege: then
  that one faults. Until 1 January 2027 the handler knew only the branch, and the guest
  ended with -99 (seen once, `guard atomic`, `pc` at the `isb`); it takes both now.
- Its heap grows in user mode as with privilege; the self-test runs a guest with libraries
  in it and makes its heap grow until `new` fails.

- On the ARM root a switch saves 100 bytes below the stack pointer of a thread in user mode
  with privilege only if `TTT` shows they are in one MPU region it may write (patches.md,
  Cortex-M 0001); if not, it saves nothing and the thread goes on at `0xF0000000`, where it
  faults and ends (`guard spblk`: its stack pointer at the start of one of its own blocks).
- On the RISC-V root a stack overflow of a thread in user mode is seen when it touches the
  64 bytes at the bottom of its stack that no PMP entry covers (`user_guard`), and also when
  its `sp` is below them at its next fault or switch-out (`user_floor`, `guard spjump`).

A choice, not a gap left open: on the RISC-V root, a frame of more than about 64 bytes that
jumps past the guard, writes only the app's own memory and returns before the next fault or
switch is not seen (Hazard3 has no stack limit register). Closing it would need 4 KB without
access below every stack of an app in user mode (GCC's smallest stack-probe guard,
`-fstack-clash-protection`), up to about 24 KB of the Pico 2's 128 KB pool; it was judged not
worth that SRAM.

## 6.5 Terminals per app: the serial line, multiplexing and `mux.py`

### 6.5.1 One serial line, many terminals

The board has exactly **one** text connection to the PC:

- **On the board:** UART0 (pins GPIO0 = TX, GPIO1 = RX), 115200 baud, 8 data
  bits, no parity, 1 stop bit.
- **In between:** the debug probe (XV-Link, CMSIS-DAP) has a built-in
  USB-to-serial bridge wired to those two pins.
- **On the PC:** that bridge appears as **`/dev/ttyACM0`**.

The shell, every app, and the boot self-test all share this one line. Up to
16 apps can run at once (8 of them with a terminal) and each may print and read the keyboard, so the
output must be kept apart and every key must reach the right program.
**Multiplexing** ("muxing") does that: each piece of text that crosses the
line carries a small label that says which terminal it belongs to.

There are two modes, switched by a shell command:

| Mode | Shell command | What travels on the line | Host tool |
|---|---|---|---|
| **plain** (default after boot) | `mux off` | ordinary text; everything (shell and apps) is mixed into one stream | `term.py` (`./shell.sh`), any serial terminal, `xfer.py` |
| **multiplexed** | `mux on` | every piece of text wrapped in a small frame with a channel number | `mux.py` (`./shell.sh --mux` or `--pty`) |

You never type `mux on` yourself: `mux.py` does it when it connects, and it
sends `mux off` when it quits, so the board is back in plain mode for the
next tool.

### 6.5.2 Channels

| Channel | Belongs to | When it exists |
|---|---|---|
| `0` | the root shell (`rp2350-arm:/# ` / `rp2350-riscv:/# `) and all kernel messages | always |
| `1` ... `8` | one app each | handed out **on demand**, see below |

An app starts **without** a terminal. The kernel gives it the lowest free
channel the **first time** the app prints (`puts`, `put_hex`, `put_dec`) or
reads the keyboard (`getc`, `getc_nonblock`). An app that never does either
(for example `quiet-arm.elf`) never gets a channel and never opens a window. All
threads of an app share its channel, on whichever core they run. A guest app
gets its channel the same way: its `puts` goes through the mailbox to
`guest-proxy` on Core 0, which writes it to the line.

When the app ends (it returns, or `kill` stops it) the kernel releases the
channel and the next app can reuse the number.

### 6.5.3 The frames on the wire

Two ASCII control characters mark a frame: **RS** (`0x1E`, "record
separator") starts it, **US** (`0x1F`, "unit separator") ends it. They never
occur in normal text: the kernel removes them from anything an app prints,
and `mux.py` removes them from anything you type.

**Board to PC:**

| Frame | Meaning | Example (shown with `<RS>`/`<US>`) |
|---|---|---|
| `RS` *ch* *text* `US` | output *text* for channel *ch* (`0`..`8`) | `<RS>0rp2350-arm:/# <US>` |
| `RS` `O` *ch* *pid*`:`*name* `US` | **open**: channel *ch* now belongs to app *name* with process id *pid* | `<RS>O13:mat-arm.elf<US>` |
| `RS` `C` *ch* *code* `US` | **close**: the app on channel *ch* ended with exit code *code* (hex) | `<RS>C10x0<US>` |
| `RS` `C` *ch* `K:`*code* `US` | **close, killed**: it was stopped by `kill` | `<RS>C2K:0x...<US>` |

Long output is cut into frames of up to about 300 bytes. Every frame is
written to the UART in one piece while holding the UART lock, so two apps
printing at the same moment on Core 0 and Core 1 can never mix their bytes
inside a frame; frames of different channels simply follow each other.

**PC to board:**

| Bytes | Meaning |
|---|---|
| plain bytes (outside any frame) | keyboard input for the **shell** (channel 0) |
| `RS` `I` *ch* *bytes* `US` | keyboard **input** for the app on channel *ch* (`1`..`8`) |

On the board, a small state machine reads the UART receive FIFO and sorts
the bytes: shell bytes go into the shell's 64-byte input buffer, app bytes
into the 64-byte input buffer of the process that owns that channel (bytes
for a channel nobody owns are dropped). It runs whenever the shell waits for
a key and whenever an app asks for one, so no interrupt is needed.

### 6.5.4 How an app uses its terminal

Output:

```c
sys->puts ("hello\n");              /* first call opens the window */
sys->put_dec ("step=", 7u);          /* prints "step=7" */
sys->put_hex ("val=0x", 0xBEEFu);
```

Input:

```c
int c = sys->getc ();               /* waits for a key typed in the app's window;
                                       returns -1 if the app is being killed */
int k = sys->getc_nonblock ();      /* a key, or -1 if none is waiting */
```

There is no line editing or echo for apps: `getc` returns every byte as it
is typed (`Enter` arrives as `\r`). If the app wants the user to see what
was typed, it prints it back itself; `case-arm.elf` is the example (it echoes
each key with its case swapped).

In plain mode (`mux off`) the same calls still work: output goes straight to
the UART mixed with everything else, and keys typed are all delivered to the
shell, so apps that wait for input see nothing. Use `--mux` or `--pty` for
interactive apps.

### 6.5.5 Using `mux.py`: split screen (`--mux`)

```sh
./shell.sh --root arm --mux      # build, flash, boot, then split screen
./shell.sh --mux                 # board already running: only attach
```

`mux.py` opens `/dev/ttyACM0` in exclusive mode (after that, no other
program can open it and steal bytes), waits until the board shows an idle shell prompt (the
boot self-test runs first, up to 600 s), sends `mux on`, and draws:

- the **shell** window on the left (about half of the width, full height);
- one window per app on the right, stacked, **appearing automatically**
  when the app opens its channel. Its title shows the channel, process id
  and name; when the app ends it shows the exit code (`[EXIT ...]`) and
  stays visible so you can read the last lines.

| Key | Action |
|---|---|
| typing | goes to the **focused** window (highlighted border): to the shell, or to that app's `getc` |
| `Ctrl-W` or `F2`, or a mouse click on a window | move the focus to the next / clicked window |
| `PgUp` / `PgDn`, or the mouse wheel over a window | scroll that window's own scrollback (up to 500 lines; the title shows `[SCROLL n/max]`; new output stays anchored while scrolled up) |
| `Ctrl-K` | remove the windows of apps that have ended |
| left drag in a window | select text (reverse video); on release it is copied to the clipboard |
| middle or right click on a window | paste the last text copied into that window |
| the terminal's paste (e.g. `Ctrl-Shift-V`) | paste into the focused window |
| `Ctrl-]` | quit: `mux off` is sent, the board keeps running |

**Copy and paste.** A copy goes to the clipboard through the terminal
(OSC 52: kitty, foot, alacritty, wezterm, tmux with `set-clipboard`; xterm
needs `allowWindowOps`) and through `wl-copy`, `xclip` or `xsel` when one
is installed. Pasted text is typed into the window like keys: a line end
becomes RETURN, and it goes 16 bytes at a time (the board's input rings
are 64 bytes). In the shell window each pasted line waits for the prompt
before the next is sent (at most 5 s), so several commands can be pasted
at once. The terminal's paste arrives as a bracketed paste, so pasted
text is never taken for `Ctrl-W`, `Ctrl-K` or `Ctrl-]`. Most terminals
still do their own selection with `Shift` held while dragging.

Example with the two solvers:

```text
rp2350-arm:/# spawn mat-arm.elf mat-riscv.elf
```

Two windows open on the right, `mat-arm.elf` and `mat-riscv.elf`, each showing
only its own progress lines, while the shell on the left stays usable (`ps`,
`kill`, `ls` ...).

### 6.5.6 Using `mux.py`: real Linux terminals (`--pty`)

```sh
./shell.sh --root riscv --pty    # or ./shell.sh --pty to attach
```

Instead of drawing windows, `mux.py` creates Linux **pseudo-terminals**
(PTYs) and keeps running as a bridge between them and the board:

- `/tmp/rp2350-root` (alias `/tmp/rp2350-shell`): the shell, channel 0;
- `/tmp/rp2350-tty1`, `/tmp/rp2350-tty2`, ...: one per app channel, created
  when the board sends the open frame (`--slots N` creates `tty1`..`ttyN` in
  advance, so you can open them before starting the apps).

Open each one in its own terminal window with any serial program, for example
`screen /tmp/rp2350-root` and `screen /tmp/rp2350-tty1`, or just
`cat /tmp/rp2350-tty1` to watch output. What you type in a PTY is sent to the
board as input for that channel. A line `--- [EXIT code] ---` is written
when the app ends. `Ctrl-C` in the window running `mux.py` stops the bridge,
sends `mux off` and removes the `/tmp/rp2350-*` links.

### 6.5.7 Other tools on the same line

- **`term.py`** (`./shell.sh` and `./shell.sh --attach`): a plain terminal for
  plain mode. `Ctrl-]` or `exit` quits.
- **`xfer.py`** (`./shell.sh --push FILE [NAME]`, `--pull NAME [file]`,
  `--cmd "command"`): copies files to and from the SD card's FAT32 with a
  CRC32 check, through shell commands. It needs plain mode.
- **`mux.py --test`**: an automated check of the multiplexer itself (windows
  open and close, keyboard routing, shared memory, `kill`).

**Getting files onto the board without reflashing.** `xfer.py` uses two shell commands of the
board:
- **push:** `rx NAME SIZE`. It sends the file in 64-byte chunks, each with a
  CRC32 and ACK/NAK retry. The board checks a CRC32 of the whole file before
  it writes it to FAT32.
- **pull:** `tx NAME`, the same way back.
- **cmd:** runs one shell command and prints the reply.

The OS keeps running meanwhile: a pushed app can be run with `exec` at once.

| Way | Reflash? | Notes |
|---|---|---|
| `xfer.py push` (`./shell.sh --push FILE [NAME]`) | no | over the serial line; the card stays in the board; at most **216 KB** (221,184 B) per file (`xfer.py`: the board receives into the largest free block of its SRAM pool; running apps can leave less) |
| SD card in a PC card reader | no | partition 1 is ordinary FAT32: copy the files, put the card back, reset the board; no size limit |
| built into the firmware (`./shell.sh --root … --app FILE`, 6.2.1) | yes | the way `hello-arm.elf` … `mat-riscv.elf` get there |

- **Long names.** The board's FAT32 code reads and writes long names (up
  to 63 characters) in the root folder; a name matches in any case, and a
  file can also be named by its 8.3 short name (`HELLO-~1.ELF`). Apps are
  `name-arm.elf` / `name-riscv.elf`, libraries `name-arm.lib` /
  `name-riscv.lib` (`docs/libraries.md`). Wildcards in `rm` match the long
  name and are case-insensitive: `rm *.ELF` also removes `hello-arm.elf`.
- **Not the names of apps built into the image.** At every boot `main.cpp`
  writes the apps built into the image (`--all`, `--apps`, `--app`) again,
  without checking first. A file with one of those names is replaced at the
  next boot. Other names stay, whichever way they got there. By default the
  image has no apps, so nothing is replaced.
- **Partition 2 is swap.** It is the 1 GB swap area, not a file system: do
  not format or write it from the PC.
- **One program on the serial port.** `xfer.py` needs the port for itself
  and the board in plain mode: quit `--mux` / `--pty` first.

Only **one** program should have `/dev/ttyACM0` open. `term.py`, `mux.py`
and `xfer.py` open it in exclusive mode, so once one of them has it, the
others (and `screen`, `minicom`...) cannot open it. The other way round is
not protected: if your own serial terminal already has the port open, the
tools still open it but the two programs split the incoming bytes between
them (with `mux.py` this shows as `ERROR: board did not respond`, see
Section 9). Close your terminal first. While `run.sh` or a flash is using the
probe, the serial line is silent.

On the wire, framed mode uses `\x1e<ch>text\x1f` for output,
`\x1eO<ch>pid:name\x1f` to open a window, `\x1eC<ch>...\x1f` to close it and
`\x1eI<ch>...\x1f` for keyboard input to an app.

### 6.5.8 XV-Link Probe (`0416:5951`) USB-UART Findings & Fixes

During high-speed testing (after the 6.5 MB PSRAM tier shortened boot from ~40 s
to ~6 s), we uncovered and fixed a subtle hardware/driver quirk of the
**Winbond/Nuvoton XV-Link CMSIS-DAP probe (`0416:5951`)**:

1. **1,024-byte UART-RX ring-buffer wrap bug:** The probe's USB-CDC firmware
   buffers incoming UART0 bytes in a 1 KB circular buffer. If the RP2350
   transmits more than 1,024 bytes while `/dev/ttyACMx` is closed (for example,
   during OpenOCD `reset run; shutdown` right before a terminal opens), the
   probe's ring wraps by 1 KB. From that moment on, every `N` new bytes sent by
   the RP2350 push out `N` stale bytes from **1,024 bytes earlier**: boot output
   appears to stop mid-line until you press Enter repeatedly, and `mux.py` times
   out waiting for `mux: ON`.
2. **Why reopening at 115200 does not clear it:** Linux's `cdc_acm` driver
   caches the port's last line coding (`115200 8N1`). Reopening `/dev/ttyACMx`
   at `115200` does **not** send a USB `SET_LINE_CODING` control transfer to the
   probe, so its wrapped 1 KB ring buffer is never reset.
3. **Why unplugging only one USB cable may not reset it:** Because the
   RP2350-PiZero and XV-Link share `3.3V`, `GND`, SWD, and UART TX (`GP0` idles
   HIGH at 3.3 V), unplugging only one USB cable can back-power the other MCU
   through its I/O protection diodes, preventing a true power-on reset unless
   both USB cables are disconnected.
4. **Why `/dev/ttyACM0` changes to `ttyACM1`, `ttyACM2`...:** Suspending a
   terminal with **`Ctrl-Z`** (instead of quitting with `Ctrl-C` or `Ctrl-]`)
   leaves the background `T`-state process holding the old device node open, so
   Linux assigns the next number on USB re-enumeration.

**Permanent fixes built into the tools and OS:**

- **Automatic `9600 → 115200` baud bounce on open** (`mux.py`, `term.py`,
  `xfer.py`): forces Linux `cdc_acm` to send two real USB `SET_LINE_CODING`
  control transfers (30 ms apart), which causes XV-Link's CDC firmware to reset
  its internal 1 KB UART ring buffer to **0 bytes lag** immediately — no cable
  unplugging needed.
- **2.0 s `INTERACTIVE_SHELL=ON` startup pause** (`main.cpp`) + no `sleep 1` in
  `shell.sh`: ensures `term.py` / `mux.py` opens the port and completes the
  baud bounce *before* byte #1 of the boot log is sent.
- **Immediate `FATAL:` detection** (`mux.py`): if the board prints a `FATAL:`
  boot error, `mux.py` prints it and exits immediately instead of waiting 600 s.
- **Automatic probe device discovery** (`shell.sh`): resolves
  `/dev/serial/by-id/*XV-Link*` automatically (or accepts `--dev /dev/ttyACMx` /
  `DEV=...`), so `ttyACM0` → `ttyACM1` renumbering works seamlessly, also with
  another CMSIS-DAP probe plugged in (used only when there is no XV-Link).

**Tip for third-party terminals (`tio`, `minicom`, `screen`):** If an external
serial terminal ever shows stale/lagged output on the XV-Link probe, bounce the
baud rate once before opening it:

```sh
stty -F /dev/ttyACM0 9600 && stty -F /dev/ttyACM0 115200
```

## 6.6 Storage Speedups & Measured Benchmarks

At `clk_sys = 250 MHz`, the Waveshare RP2350-PiZero memory buses run at:

| Bus / Memory | Controller & Divider | Clock | Role in `RP2350-UnixMixt` |
|---|---|---|---|
| **QSPI Flash (16 MB)** | `QMI_M0_TIMING`, `CLKDIV = 5` | **50.0 MHz** | Firmware code (XIP on both roots), embedded seed apps, the 12 MB app store (apps' and libraries' code, XIP) |
| **QSPI PSRAM (8 MB, APS6404, GP47)** | `QMI_M1_TIMING`, auto-tuned `CLKDIV = 2` (fallback `3`/`4`), centered `RXDELAY`, `DMA CH0` | **125.0 MHz** (64 KB DMA-verified at boot) | `512 KB` L2 page-table pool (`0x11000000`) + app area, library windows, ARM's 1 MB app heap area + **fast swap tier**: nominal 5.5 MiB on ARM (`0x15280000`–`0x157FFFFF`, 1,400 usable 4 KB slots) / 6.5 MiB on RISC-V (`0x15180000`–`0x157FFFFF`, 1,656 usable slots), minus the top 32 KiB swap bitmap |
| **microSD Card (GP30/31/40–43)** | `SPI1` (`SD_PIO_SDIO=0`) or **`PIO0` 4-bit SDIO** (`SD_PIO_SDIO=1`) | **25.0 / 31.25 / 41.66 MHz** | FAT32 apps/files (Partition 1) + **1 GB cold swap tier** (Partition 2) |

### Three Complementary Swap Speedups

1. **2-Tier Swap + 125 MHz QMI PSRAM + 32-Bit RP2350 DMA (`TLB_SWAP_TIERED`, default):**
   - `tlb_smmu/src/backends/backend_tiered.c` layers a fast **PSRAM** tier
     (nominal regions 5.5 / 6.5 MiB; after the top 32 KiB swap bitmap:
     1,400 × 4 KB slots from uncached `0x15280000` on the ARM root and 1,656
     slots from `0x15180000` on the RISC-V root; the first 1 MB holds the
     `512 KB` L2 page-table pool and other PSRAM areas) in front of the
     **1 GB microSD** Partition 2 backing store (the slots after the PSRAM ones, up to `262,143`).
   - `backend_memory.c` copies aligned 4 KB swap pages via **RP2350 DMA
     Channel 0** (32-bit unthrottled burst, `1,024` words/page) — eliminating
     CPU loop overhead and Hazard3 XIP-flash QMI contention.
   - At boot, both roots run `psram_tune_qmi()` / `psram_bringup()` which tests
     `CLKDIV = 2` (**125.0 MHz**) → `3` (`83.3 MHz`) → `4` (`62.5 MHz`), scans
     `RXDELAY` `0..5` to pick the **center** of the passing window, and requires
     a **64 KB (`16 × 4 KB` DMA) PRNG + walking-bit verification** before
     locking the divider (`125.0 MHz` passes cleanly on both ARM and RISC-V!).
   - `swap_alloc_l()` in `tlb_core.c` always scans the fast PSRAM bitmap first
     (`__builtin_ctz(~word)`) and spills transparently to the microSD card only
     when swapped-out working sets exceed the PSRAM tier (nominal **5.5 MiB** ARM / **6.5 MiB** RISC-V; 1,400 / 1,656 usable 4 KB slots after the top bitmap). If a board has no PSRAM,
     `TLB_SWAP_TIERED` automatically falls back to SD-only swap.
   - `free` reports both tiers live (`PSRAM 5.5 MB: rd/wr | SD: rd/wr, err` on ARM, `6.5 MB` on RISC-V).
2. **SPI1 Clock Boost (`--sd-mhz 42`, now the default, `41.66 MHz`):**
   - At `clk_sys = 250 MHz`, RP2350 PL022 `SPI1` integer dividers produce exact
     clocks of **25.00 MHz** (`div=10`), **31.25 MHz** (`div=8`,
     `--sd-mhz 32`), and **41.66 MHz** (`div=6`, `--sd-mhz 42`, default).
3. **Native RP2350 PIO0 4-bit SDIO (`--sdio --sd-mhz 42`, opt-in, `backend_sdio_pio.cpp`):**
   - Uses RP2350's extended **`PIO0` `GPIOBASE = 16`** (`0x50200168`) to drive
     the Pi-Zero's 4-bit microSD wiring directly (`CLK = GP30` / PIO pin 14,
     `CMD = GP31` SIO, `DAT0..3 = GP40..43` / PIO pins 24..27) with a compact
     9-instruction PIO program, full 4-lane bitsliced CRC-16-CCITT checking on
     RX and generation on TX, `ACMD6(2)` 4-bit bus width, `ACMD23` pre-erase,
     and `CMD6` High-Speed mode switching for `--sd-mhz 42` (`41.66 MHz`).
   - The exact same `backend_sdio_pio.cpp` driver compiles and runs natively on
     **both ARM Cortex-M33 and Hazard3 RISC-V roots**.

**Important SD-Spec Note (SPI to SDIO transition):** Per the SD Physical Layer
Specification, once a microSD card enters SPI mode it stays locked in SPI mode
until power is removed. When switching from an `--spi` build to an `--sdio`
build, **power-cycle the board once** (unplug/replug USB or eject/re-insert the
microSD card). Switching between SDIO clocks (`25` ↔ `42 MHz`) or between ARM
and RISC-V roots while already in SDIO mode requires **no** power cycle.

### Measured `sdbench` & Boot Self-Test Results (Waveshare RP2350-PiZero, 250 MHz)


The built-in `sdbench` shell command writes **64 × 4 KB = 256 KB** to the top
scratch tail of Partition 2, reads all 64 pages back, verifies every 32-bit word
(`65,536` words), and times a 4 KB PSRAM write/read for direct comparison. All
rows below passed **`71/71` boot self-test checks** with **`0` SD errors**,
**`0` bad words**, and **`32/32` SRAM frames free** (measured on the earlier 32-frame default; the current 128 KB default is 97/97 ARM, 86/86 RISC-V):

| Configuration (250 MHz `clk_sys`) | Boot 71/71 | 4 KB Write | Write KB/s | 4 KB Read | Read KB/s | Speedup vs SPI1 25 MHz |
|---|---:|---:|---:|---:|---:|---|
| **PSRAM DMA fast tier (125.0 MHz, ARM)** | — | **71 µs** | **56,338** | **89 µs** | **44,943** | **36.0× wr / 20.1× rd** |
| **PSRAM DMA fast tier (125.0 MHz, RV32)** | — | **74 µs** | **54,054** | **92 µs** | **43,478** | **34.6× wr / 19.5× rd** |
| PSRAM CPU memcpy (62.5 MHz, ARM, before DMA) | — | 199 µs | 20,100 | 258 µs | 15,503 | 12.9× wr / 6.9× rd |
| PSRAM CPU memcpy (62.5 MHz, RV32, before DMA) | — | 270 µs | 14,815 | 358 µs | 11,173 | 9.5× wr / 5.0× rd |
| SD-only SPI1 25.00 MHz (baseline) | ~40 s | 2,559 µs | 1,563 | 1,791 µs | 2,233 | 1.00× (baseline) |
| Tiered + SPI1 25.00 MHz (ARM) | **6.39 s** | 2,559 µs | 1,563 | 1,791 µs | 2,233 | **6.3× faster boot** (0 SD swap) |
| Tiered + SPI1 31.25 MHz (`--sd-mhz 32`, ARM) | 6.55 s | 2,290 µs | 1,746 | 1,476 µs | 2,710 | 1.12× wr / 1.21× rd |
| Tiered + SPI1 41.66 MHz (`--sd-mhz 42`, ARM) | 6.12 s | 2,143 µs | 1,866 | 1,160 µs | 3,448 | 1.19× wr / 1.54× rd |
| Tiered + SPI1 41.66 MHz (`--sd-mhz 42`, RV32) | 5.72 s | 2,020 µs | 1,980 | 1,162 µs | 3,442 | 1.27× wr / 1.54× rd |
| Tiered + PIO 4-bit SDIO 25.00 MHz (ARM / RV32) | ~6.3 / ~5.5 s | — | — | — | — | `71/71 PASS` both roots (`0` err) |
| **Tiered + PIO 4-bit SDIO 41.66 MHz (ARM)** | **~6.1 s** | **1,449–1,907 µs** | **2,097–2,760** | **811 µs** | **4,932** | **1.34–1.77× wr / 2.21× rd** |
| **Tiered + PIO 4-bit SDIO 41.66 MHz (RV32)** | **~5.5 s** | **1,479 µs** | **2,704** | **927 µs** | **4,314** | **1.73× wr / 1.93× rd** |

### Measured 1000×1000 Float Solver Benchmarks (ARM Root, 7 MB PSRAM DMA @ 125 MHz + 41.66 MHz SPI1 SD)

Measured with the Makefile build of the original tree; the solvers' code
(`solver/mat_arm.c`, `mat_rv.c`) is the same in `mat-arm.elf` and
`mat-riscv.elf`.

| Workload | Working Set | Measured Time | Accuracy | Swap Traffic (PSRAM / SD) |
|---|---:|---:|---|---|
| `exec mat-riscv.elf` (Hazard3 Core 1 guest, soft-float SOR) | 4.0 MB | **13.44 s** (10 sweeps; was 15.23 s @ 62.5 MHz) | `max|x-x_true| = 4.172e-06` **PASS** | **100% PSRAM**: `10,000 rd / 1,000 wr` \| **SD: `0 rd / 0 wr`** |
| `exec mat-arm.elf` (Cortex-M33 native, hw FPU Block LU) | 6.4 MB | **23.63 s** (39 steps; was 33.73 s @ 62.5 MHz) | `max|x-x_true| = 4.768e-06` **PASS** | **100% PSRAM**: `42,604 rd / 22,840 wr` \| **SD: `0 rd / 0 wr`** |
| `spawn mat-arm.elf mat-riscv.elf` (concurrent ARM + RV32) | **10.4 MB** (`> 6.5 MB` fast tier!) | **`mat-riscv`: 35.87 s** (measured @ 62.5 MHz while `mat-arm` ran to step 12/39) | `mat-riscv` **PASS**; clean `kill all` | Automatic cold spill to microSD: **SD `8,090 rd / 809 wr` (`0 err`)**, `32/32` frames free |

Every solo solver (`4.0 MB` and `6.4 MB`) fitted completely inside the 6.5 MB
PSRAM fast swap tier with **zero microSD wear** (measured before the ARM
root's tier became 5.5 MB: `mat-arm`'s 6.4 MB now spills about 0.9 MB to
the SD card on the ARM root), slashing solve time from
several minutes down to **13.4 s** (`mat-riscv`) and **23.6 s** (`mat-arm`, 30%
faster again with 125 MHz PSRAM DMA). Note: we also tested RP2350 DMA for
`SPI1` 41.66 MHz, which gave zero gain over the pipelined PL022 loop (`1,163`
vs `1,164 µs` read), so `backend_sdcard.cpp` keeps the simpler, overrun-free
pipelined loop.

# 7. The OpenOCD Scripts, Explained

All commands use the CMSIS-DAP probe and the RP2350 target script:

```sh
OCD=xpacks/.bin/openocd             # the xPack OpenOCD (package.json)
COMMON='-f interface/cmsis-dap.cfg -c "cmsis-dap vid_pid 0x0416 0x5951"
        -c "adapter speed 2000" -c "set FLASHSIZE 0x1000000"
        -c "gdb port disabled" -c "telnet port disabled" -c "tcl port disabled"'
```

## 7.1 Rescue reset

```sh
$OCD $COMMON -c "set RESCUE 1" -f target/rp2350.cfg -c "init; shutdown"
```

The RP2350 "rescue" debug reset stops the chip in its boot ROM before any
user code runs. Use it first whenever the board might be running RISC-V or
might have locked up: afterwards the Arm debug ports are reachable again.

## 7.2 Flashing (what `shell.sh` does)

```sh
$OCD $COMMON -c "set USE_CORE { cm0 cm1 }" -c "set USE_SMP 0" \
  -f target/rp2350.cfg -c "init" \
  -c "targets rp2350.cm0; halt; mww 0x40120158 0; mww 0x40018004 0x01000000; mww 0x40018004 0; rp2350.cm1 arp_examine" \
  -c "reset init" -c "program <ELF> verify" -c "reset run" -c "shutdown"
```

Line by line:

| Command | Why |
|---|---|
| `targets rp2350.cm0; halt` | stop Core 0 (Arm) so the chip is quiet |
| `mww 0x40120158 0` | `ARCHSEL = 0`: both sockets Arm at their next reset |
| `mww 0x40018004 0x01000000`, then `0` | pulse `PSM_FRCE_OFF.PROC1`: reset Core 1 so it really becomes Arm |
| `rp2350.cm1 arp_examine` | let OpenOCD find the (now Arm) Core 1 |
| `reset init` | clean reset into a halted state |
| `program <ELF> verify` | write and verify flash (works for both ARM and RISC-V images: the boot ROM reads the image's `IMAGE_DEF` and picks the ISA) |
| `reset run` | boot the new image |

**RISC-V image note:** after `reset run` a RISC-V image takes the Arm debug
ports away, and OpenOCD prints `[rp2350.cm1] DP initialisation failed` and
exits with code 1, **although the image was written, verified and is
running**. `shell.sh` therefore checks for `** Verified OK **` in OpenOCD's
log, not its exit code, and prints the whole log only if verification really
failed.

## 7.3 `run.sh` (self-test with semihosting)

`run.sh` does the same as 7.2 up to `program ... verify`, then `reset init`,
`targets rp2350.cm0`, `arm semihosting enable`, `resume`, and keeps reading
OpenOCD's output until it sees `RESULT:` (or its `TIMEOUT`, default 120 s).
The firmware prints with `aprintf()`, which writes every line to UART0 and,
on Core 0 when a debugger is attached, also to semihosting. At the end it
calls `app_exit()`, which tells the debugger "exit with code 0/1".

## 7.4 Reading the board's state over SWD (without stopping it)

Find addresses in the ELF, then read them with `mdw` while the board runs:

```sh
arm-none-eabi-nm build/arm/rp2350-unix-lite.elf | grep -E "s_pass|s_fail|g_guest_switches"
#   2003e4d0 b _ZL6s_fail      2003e4d4 b _ZL6s_pass   (addresses change per build)
$OCD $COMMON -c "set USE_CORE { cm0 }" -c "set USE_SMP 0" -f target/rp2350.cfg \
  -c "init" -c "mdw 0x2003e4d0 2" -c "shutdown"
#   0x2003e4d0: 00000000 00000047      -> 0 fail, 71 pass (20 built-in apps, before steps 3-5)
```

Other useful reads:

| Address | What |
|---|---|
| `0x4012015C` | `ARCHSEL_STATUS` (`0` = both Arm, `2` = Core 1 RISC-V) |
| `0x40070024`, `0x40070028`, `0x40070030` | UART0 baud divisors and control (115200 at 250 MHz: `IBRD = 135`, `FBRD = 41`, `CR = 0x301`) |
| `0xE000E010` (on `cm0` or `cm1`) | that core's SysTick: `0x10007` = enabled and ticking |
| `os::rtos::scheduler::current_thread_` | which thread each core runs (compare with `os_idle_thread_core`) |
| `os::rtos::scheduler::cpu_online_mask_` | which cores are in scheduling |

Halting a core (`halt; reg pc; resume`) shows exactly where it is; map the
address with `arm-none-eabi-addr2line -f -C -e <ELF> <pc>`.

## 7.5 Limits of this OpenOCD with RISC-V

The xPack OpenOCD in this setup cannot reach the Hazard3 debug module over
the Arm debug port (its RISC-V target rejects `-dap`), and Arm memory reads
fail while the cores run RISC-V. So on the RISC-V root: flash with 7.2,
judge results on the UART. The Raspberry Pi build of OpenOCD
(`~/.pico-sdk/openocd`, `target/rp2350-riscv.cfg`) can debug the Hazard3
cores, as the `micro-os-plus-iii-riscv` board tests do.

# 8. Writing Apps for the Virtual Environment

## 8.1 What an app is

**Every app is an `.ELF` file**: the compiler's relocatable object (`gcc
-r`), placed and linked by the OS at `exec` (SCL's `scl::reloc`, with its
ARM and RISC-V relocation appliers). It is written as a normal C program
(`main (argc, argv)`, `printf`) with libunix, or in C++. The same source
builds for both ISAs (`name-arm.elf`, `name-riscv.elf`), and **the same file runs
on both roots**: on one root natively, on the other as a guest on Core 1.
The OS decides by the file (the ELF `e_machine`); your app does not have
to know. The return value of `main` becomes the exit code shown by `ps`,
`wait` and `kill`. Step by step: `docs/new_app.md`; the design:
`docs/cpp_apps_design.md`; the four ARM/RISC-V cases and the limits:
`docs/elf_combinations.md`.

Underneath, libunix's start code defines the entry the loader looks for,

```c
int app_entry (const unix_api_t* sys, uint32_t arg);
```

keeps `sys` (the system-call table, Section 8.3) for libunix's functions,
and calls `main` with the argument block `arg` points to (`unix_args_t`,
from `exec NAME args`).

## 8.2 The rules (both ISAs)

- **Global and static variables are fine:** `.data` and `.bss` are placed
  in the app's PSRAM `Cache Data` block (Section 8.10).
- **No C library** from the toolchain linked in: libunix gives `printf`,
  the string functions and the calls into the OS (`new_app.md` §4). All of
  newlib is available as a library instead (`libc-arm.lib`,
  `libc-riscv.lib`, `docs/libraries.md`). Shared libraries are found by
  symbol; ordinary ones are linked per process slot, while a self-contained
  library marked `.unix_share` becomes one global fixed-VA `FK_LIBSHARE`
  entry mapped privately per process in `0x6F000000`–`0x6FEFFFFF`
  (`docs/libraries.md`; `PIC.md` §8.8).
- **Size limit:** with PSRAM and the flash cache, app files are opened as
  FAT byte sources and code/exports are streamed directly into a flash
  extent (SCL patch 0007); the 12 MB app store, not the 256 KB PSRAM code
  part, is the limit. Globals go to PSRAM `Cache Data`; the heap and the main stack still take
  blocks of the SRAM pool. Code never runs from RAM: an app that cannot be placed in
  flash is refused (`docs/big_code_and_data.md`).
- **Streamed-loader limits:** SCL patch 0007 is freestanding and
  fixed-table (`MAX_SECTIONS = 64`, `MAX_SET = 16`: app + at most 15
  libraries), writes one contiguous code range in ascending run-address
  order (`.ARM.exidx` appended at the end; no scatter/back-patch), and
  needs caller scratch (`scratch` ≥32 B, `exidx` 8 B per entry, writable
  data area). The caller keeps the `byte_source` alive for later queries,
  registers unwind tables, runs constructors, and commits/rolls back the
  flash transaction. Sources are random-access (FAT with one sector cache
  or flash XIP view), non-PIC `ET_REL` with supported relocations only.
  Globals/heap/stacks/workspace still use SRAM/PSRAM, the
  store is 12 MB / two 16 KB directory copies of 256 × 64 B slots including
  the superblock (255 usable entries each) with max 48 cached apps and fixed
  256 KB `Cache Data`, pushed files are ≤216 KB, seeded `.lib` ≤1 MB, and
  closure is ≤15 libraries. Loads are serialized; cache misses write flash
  (Core 1 parked, up to ~81 ms/sector, typed UART can drop). The RISC-V board
  was confirmed working with the final streaming fix (user report); its boot
  self-test/full test run is slow.
- **Stack:** 16 KB for the app's main thread (on a guest too), 4 KB for the
  second thread of a native app, unless it declares other sizes
  (`UNIX_APP_NEEDS`, `new_app.md` §13). Bigger data goes to VRAM, not the stack.
- **Float:** Arm apps have the hardware FPU (single precision,
  `-mfloat-abi=hard -mfpu=fpv5-sp-d16`). **Hazard3 has no FPU**: a RISC-V app
  is linked with `-lgcc`, which adds the software float routines; libunix's
  `printf` (with `%f`) needs them, so every RISC-V app that prints carries
  them (about 7 KB placed).
- **Code:** apps and their libraries run only from flash (XIP), one copy
  per running instance; see §8.10.
- **File names** for `sys_write_file` / `sys_read_file` are file names
  (`"hello.log"`, long names too). An 11-character name without a dot is
  the padded 8.3 form, which older apps use: `"hello-arm   LOG"` is
  `HELLO.LOG`.
- **Long loops must check `sys_should_stop()`** so `kill` and `Ctrl-C` can
  stop them, and should call `usleep()` or `sched_yield()` now and then
  (guest apps share Core 1 cooperatively).

## 8.3 The system calls (`unix_abi.h`)

| Group | Calls | Notes |
|---|---|---|
| Terminal | `puts`, `put_hex(prefix, v)`, `put_dec(prefix, v)`, `getc()` (blocking, `-1` on kill), `getc_nonblock()` | the first use opens the app's own window |
| Virtual memory | `mmap(addr, len, prot, flags)`, `munmap`, `mprotect`, `vmalloc(bytes)`, `vfree` | private space `0x60000000`–`0x6FEFFFFF`; flags `U_MAP_ANON` plus `U_MAP_FIXED` with an address, or address `NULL` to let the OS choose |
| Shared memory | `shm_open(name, bytes, U_SHM_CREAT)`, `shm_close`, `shm_unlink` | global window `0x6FF00000`–`0x6FFFFFFF` (1 MB), same address in every app |
| Atomics | `atomic_add(addr, delta)` | correct between Arm and RISC-V apps; use it for counters in shared memory |
| Block copy | `vread(va, dst, len)`, `vwrite(va, src, len)` | copy a whole block between VRAM and a stack buffer in **one** call; returns 0 on success (Section 8.4) |
| Files | `write_file(name83, data, len)`, `read_file(name83, dst, max, &got)` | FAT32 partition 1 |
| Files and pipes | `call(op, a, b, c)`: open, close, read, write, lseek, pipe, unlink, size, madvise | descriptors shared by native and guest apps, 8 per process; 0 and 1 are the terminal unless the shell gave a file or a pipe; a negative result is `-errno`. libunix has them as `open`, `read`, ... |
| Identity | `getpid`, `getcpu`, `getasid`, `cycles` | `getcpu` tells which core runs you now |
| Threads | `thread_create(fn, arg)` (returns 1), `thread_join(1)` | one extra thread per app, **native apps only**; a guest app gets `-1` |
| Time / control | `sleep_ms`, `yield`, `should_stop` | |
| Flash data files | `flash_map(name, &size)`, `flash_mmap(name, &size)`, `flash_mmap_rw(name, &size)` | data files of the flash app store (`flash put`): a direct XIP pointer, a read-only private VRAM view, or a copy-on-write VRAM view; `0` if there is no such file |

## 8.4 How the virtual memory works for your app

Your app sees 255 MB of private memory, but the chip has only 520 KB of
SRAM. The OS makes the window `0x60000000`–`0x6FFFFFFF` **untouchable** in
hardware (an MPU region on Cortex-M33, a PMP region on Hazard3). Every
load or store your app makes there **traps**; the OS decodes the faulting
instruction, finds (or creates) the page through a 2-level page table and a
per-core software TLB, brings it into one of the arena's SRAM frames (up to
97 on ARM / 86 on RISC-V when the process pool is empty, with a floor of
16 frames / 64 KB; paging older pages out to PSRAM or the SD card if
needed), performs the load or store, and resumes
your app after that instruction. You write ordinary C:

```c
uint32_t* a = sys->mmap ((void*)0x60000000u, 4u << 20, U_PROT_RW,
                         U_MAP_ANON | U_MAP_FIXED);
a[0] = 42;            /* trapped, emulated, written to a virtual page */
```

Each such access costs about **2.1 µs** when the page is resident, and about
**2.3 ms** when it must come back from the SD card (measured, `mmu/docs/TLB-SMMU.md`
§1.1). So VRAM is for **big data**, not for hot loop variables (keep those in
registers or on the stack).

For big data that is worked on in blocks (matrices, images), use
**`sys->vread()` / `sys->vwrite()`**: one call copies a whole block (for
example 4 KB) between VRAM and a buffer on your stack, at the cost of a
single page lookup per page instead of one trap per value. Then compute on
the stack buffer at full CPU speed and write it back. The two solver apps in
Section 8.9 work this way.

Native apps are trapped by the root's own MMU library on whichever core they
run. Guest apps are trapped by the guest supervisor on Core 1, which sends the
access to `guest-proxy` on Core 0 through the mailbox; the result is the same
memory, the same ASID and the same swap.

## 8.5 A complete app, built for both ISAs

`docs/new_app.md` goes through this step by step, with four example apps in
`tests/rp2350-unix-mixt/`, each with its own source and `Makefile`:

| Folder | Apps | Shows |
|---|---|---|
| `oper/` | `oper-arm.elf`, `oper-riscv.elf` | the smallest app (C++): `add()` / `prod()` templates, ARM hard float vs RISC-V soft float |
| `tpc/` | `tpc-arm.elf`, `tpc-riscv.elf` | two threads of one process, a mailbox in `mmap` memory |
| `tpc-split/` | `tsnd-arm.elf`, `trcv-arm.elf`, `tsnd-riscv.elf`, `trcv-riscv.elf` | two apps, any ISA pair, two mailboxes in named shared memory |
| `calc/` | `calc-arm.elf` | ARM build only: a C program with `main` and `printf` (libunix); an FPU sum over 8 MB of virtual memory |
| `bigcpp/` | `bigcpp-{arm,riscv}.elf`, `bcsha`/`bclz`/`bcmath-{arm,riscv}.lib` | a C++ app with three shared C++ libraries: an interpreter, 2 MB of records and 256 KB of text in VMEM, SHA-256, LZ77, FFT, LU; also builds on host Linux (`docs/big_code_and_data.md`) |
| `cppdemo/`, `cppeh/` | `cppdemo-arm.elf`, `cppeh-arm.elf` | ARM C++ with a runtime: global objects, `new` / `delete`; exceptions and RTTI (both roots) |
| `libs/` | 19 libraries per ISA (`*-arm.lib`, `*-riscv.lib`) and 11 test apps per ISA | shared libraries (per-slot and `.unix_share` fixed-VA), C++ with exceptions on both ISAs, newlib (`docs/libraries.md`) |

In short: copy a folder, rename the source and the names in the Makefile,
run `make` there (it uses the compilers in `xpacks/.bin`, libunix and
the flags of `elf-app.mk`), then `./shell.sh --push myapp-arm.elf` and
`exec myapp-arm.elf`. See `new_app.md`.

## 8.6 What the linker scripts do

- **`apps/app_elf.ld`** (both ISAs, with `-r`): merges the many sections
  of a C/C++ object into a few, so the loader's section limit holds; puts
  RISC-V's small-data sections (`.sdata`, `.sbss`, `.srodata`) with the
  others (apps do not own `gp`) and drops `.eh_frame`. The output stays
  relocatable: the loader places it and applies its relocations.
- **`apps/app_elf_eh.ld`**: the same, but keeps `.eh_frame`, for RISC-V
  code built with exceptions (its DWARF frame tables, registered by
  crtbegin at start).

## 8.7 Native and guest: what changes for your app

| | Native app | Guest app |
|---|---|---|
| Runs on | either core, moves between them | Core 1 only |
| Scheduling | µOS++ threads, preemptive | guest supervisor, cooperative round-robin (up to `guest_max_tasks` guest apps, 6) |
| `thread_create` | works (1 extra thread) | returns `-1` |
| C++ runtime (constructors, `new`, exceptions) | from the root's OS (both ISAs) | ARM guests: from `arm_sup`; RISC-V guests: from `rv_sup` |
| Heap | grows from the SRAM pool (ARM root: then the PSRAM heap area) | grows the same way, by up to 4 regions the supervisor asks Core 0 for (`RV_RPC_HEAP_GROW`) |
| VRAM access | trapped locally | trapped on Core 1, served by `guest-proxy` on Core 0 (slower) |
| Everything else | identical | identical |

Write long-running guest loops so they sleep or yield regularly, otherwise
other guest apps on Core 1 wait.

## 8.8 Talking between Arm and RISC-V apps

Both ISAs see the shared window at the same address. A minimal pattern
(see `apps/prod.c`, `apps/cons.c`, `apps/ipc_ring.h`):

```c
volatile uint32_t* shm = (volatile uint32_t*)sys->shm_open ("ipc0", 4096u, U_SHM_CREAT);
/* producer */  shm[1] = value;  sys->atomic_add (&shm[0], 1u);
/* consumer */  while (shm[0] == seen) sys->sleep_ms (5u);  seen = shm[0];
```

Use `atomic_add` for anything both sides update. Plain loads and stores are
fine for data that only one side writes.

## 8.9 Example: two 1000x1000 float solvers running together

`mat-arm.elf` and `mat-riscv.elf` are two real number-crunching apps. Each one
solves a system of **1000 linear equations in 1000 unknowns**, single
precision `float`, with the matrix in the app's virtual memory (far bigger
than the chip's SRAM, so it pages to the SD card). They are meant to run **at
the same time**, one Arm and one RISC-V, each in its own window:

```sh
./shell.sh --root arm --mux        # or: --root riscv --mux
# rp2350-arm:/# spawn mat-arm.elf mat-riscv.elf
```

On the ARM root, `mat-arm` is native and `mat-riscv` runs on Core 1 as a
guest; on the RISC-V root it is the other way round. `kill <pid>` stops
either one cleanly (both check `should_stop()`). Both call `sys->yield()`
after every tile or row: guest apps share Core 1 **cooperatively**, so
without it a guest solver would keep Core 1 to itself and a second guest app
(for example `spawn mat-riscv.elf mat-riscv.elf` on the ARM root) would only start
when the first one ends. Native apps do not need it (µOS++ switches them on
its own), but the same binary is a guest on the other root.

**The system.** Both apps build the same matrix, the one used by the
300x300 solver of `mmu/tlb_smmu/tests/rp2350-smp-demo` (Stage 6, old `mmu` tree, in `cortex-m33-mmu.git`), scaled to 1000x1000:

- off-diagonal value `a(r,c)`: a pseudo-random number in [-5, +5],
  computed from a hash of `r` and `c` (no table needed);
- diagonal value `a(r,r)`: the sum of `|a(r,c)|` over the rest of row `r`,
  plus 5. This makes the matrix strongly diagonally dominant, so both
  methods below are numerically safe;
- the answer is known in advance: `x_true(i) = 1 + 0.01 * ((i mod 200) - 100)`;
- `b = A x_true`, so at the end each app compares its `x` with `x_true` and
  prints the largest difference. **PASS** means it is below `1e-3`.

**`mat-arm.elf`: block LU, hardware FPU** (`solver/mat_arm.c`; 9,144 B, 5,474 B placed)

- The matrix is cut into 40 x 40 **tiles** of 25 x 25 floats (2,500 B). Each
  tile sits in its own 4 KB virtual page: 1,600 pages = 6.4 MB, plus one page
  for `b` and one for `x`.
- Four tiles at a time live on the app's 16 KB stack. Every tile is fetched
  with one `vread`, computed at full FPU speed, and stored back with one
  `vwrite`.
- Step `k` (39 steps): factor the diagonal tile `A(k,k)` (LU with partial
  pivoting); for every tile below it compute `M = A(i,k) A(k,k)^-1`; then
  update the rest of the row, `A(i,j) -= M A(k,j)`, and `b(i) -= M b(k)`.
- Then block back-substitution gives `x`.
- Window output: a header, `build rows 250 ... 1000 / 1000`,
  `eliminate step 1 ... 39 / 39`, then
  `done: x[0]=... max|x-x_true|=...  PASS`.
- Measured time (Section 6.6): **23.63 s** solo with the 125 MHz DMA
  PSRAM fast swap tier of the time (7 MB; now 5.5 MB ARM / 6.5 MB RISC-V) (was 33.73 s @ 62.5 MHz CPU memcpy; several minutes
  on SD-only swap; `42,604` PSRAM reads / `22,840` writes, `0` SD swaps,
  `max|x-x_true| = 4.768e-06 PASS`). `mat-riscv.elf` finishes solo in **13.44 s**
  (10 sweeps, `max|x-x_true| = 4.172e-06 PASS`). When spawned concurrently
  (10.4 MB combined), pages beyond the PSRAM tier spill transparently to microSD.

**`mat-riscv.elf`: iterative SOR with under-relaxation, software float**
(`solver/mat_rv.c`; 29,824 B, 10,890 B placed, much of it libgcc's float code)

- Each matrix row is in its own 4 KB virtual page: 1,000 floats, then
  `b(i)`. 1,000 pages = 4 MB.
- The solution `x` (4 KB) and one row (4 KB) live on the stack.
- One **sweep** goes through all 1,000 rows. Each row is fetched with one
  `vread`, then

  `x(i) = x(i) + 0.8 * (b(i) - sum_j a(i,j) x(j)) / a(i,i)`

  using the newest `x` values (successive over-relaxation with `omega = 0.8`,
  that is under-relaxation).
- It stops when no `x(i)` changes by more than `1e-5` in a sweep, or after at
  most **500 sweeps**. For this matrix a few dozen at most are expected.
- Window output: a header, `build rows ... / 1000`, one
  `sweep N  max|dx|=...` line per sweep, then
  `done: sweeps=N x[0]=... max|x-x_true|=...  PASS`.

**Portable C++ solver (`smp_mat_cpp`).** `solver/smp_mat_cpp.cpp` is one C++
source built for both ISAs as `smp_mat_cpp_arm.elf` / `smp_mat_cpp_rv.elf`:
the same N=1000, B=40 block LU in 50x50 tiles (10 MB anonymous `mmap`
memory), with two threads on a native root or one thread on a guest, atomic
barriers, and `[SMP-MAT]` progress lines. On host Linux it builds standalone
with `g++ -O2 -std=gnu++20 -pthread solver/smp_mat_cpp.cpp` and is part of
the host gate (`make -C tests/rp2350-unix-mixt/host test`).

**C++ shared-memory producer/consumer (`shm_cpp`).** `tests/rp2350-unix-mixt/shm_cpp/`
has `prod.cpp` (ARM single producer), `cons.cpp` (RISC-V consumer) and the
shared portable header `shm_cpp.h`. The producer loops publishing numbered
requests in the `shmcpp` segment; for each one the consumer waits up to a
short timeout (default 1000 ms, overridable as argv[1]) and replies
`"ok, received"` if it arrived, otherwise `"!ok, not received"`. The loop
exits when `'x'` is sent or received on either side (type `x` in either app's
mux window, or kill it). Both build as CMake built-ins
(`shm_cpp_prod-arm.elf`, `shm_cpp_cons-riscv.elf`), compile on host Linux via
`unix_host.h`, and are covered by the host gate and `test-shell.py`.

**Where they are built, and how they get onto the SD card.**

1. The sources are in `tests/rp2350-unix-mixt/solver/`
   (`mat_arm.c`, `mat_rv.c`, `smp_mat_cpp.cpp` and the shared
   `mat_common.h`: matrix generator, `fabs`, number printing).
2. Building a root (`shell.sh` does it; the rules are in
   `cmake/guest-apps.cmake`, `app_elf()`) compiles each with libunix into a
   relocatable `.ELF`:
   - ARM root: `build/arm/apps/mat_arm.ELF`, `mat_rv.ELF`,
     `smp_mat_cpp_arm.ELF`, `smp_mat_cpp_rv.ELF`;
   - RISC-V root: `build/riscv/apps/mat_arm.ELF`, `mat_rv.ELF`,
     `smp_mat_cpp_arm.ELF`, `smp_mat_cpp_rv.ELF` (the same files).
3. `cmake/seed-apps.py` turns every app `.ELF` into a C byte array in
   `build/arm/gen/seed_apps.h` (`build/riscv/gen/seed_apps_rv.h` for the
   RISC-V root), with the table `g_seed_apps[]` that names them
   (`"mat-arm.elf"`, `"mat-riscv.elf"`, ...).
4. `main.cpp` includes that header, so the apps become part of the firmware
   image, and `shell.sh` writes that image into the RP2350's **QSPI flash**
   with OpenOCD.
5. When they are built in (`--all`, or `--apps` naming them), `main.cpp`
   copies them at every boot from flash onto the **FAT32 partition of the
   SD card** as `/mat-arm.elf` and `/mat-riscv.elf` (two of the install
   checks of the self-test). `spawn` and `exec` link apps from the SD card into
   the flash app store and run them there (Section 8.10).

The solvers are on the card only with `--all`, or with `--apps` naming
`mat-arm`, `mat-riscv`, `smp_mat_cpp_arm` or `smp_mat_cpp_rv` (by default,
`shell.sh` puts no app there; 6.2.1). A new app can be built in
from source (one entry in `BUILTIN_APPS` of `cmake/guest-apps.cmake`), added
prebuilt with `--app FILE.ELF`, or simply copied to a running board with
`./shell.sh --push FILE.ELF`. `main.cpp` needs no change.

## 8.10 Code runs from flash; data in VMEM

App files (`.elf`) and libraries (`.lib`) are kept on the SD card. At the
first `exec` the OS stream-links the app and the libraries it imports into
the 12 MB flash app store and runs them there (XIP); globals go to a fixed
PSRAM `Cache Data` block, heap and stack to the SRAM pool. Later runs start
from the flash copy. A second instance of a running app gets its own copy;
copies that are not running are dropped, oldest first, when the store
needs room. An app that cannot be placed in flash is refused with the
reason (`exec: cannot run 'X' from flash: ...`). There is no RAM loader,
no code paging and no overlays. Big data goes to VMEM, worked on in blocks
with `sys_vread` / `sys_vwrite`. The `bigcpp` test (Section 8.9) and its
benchmarks: `docs/big_code_and_data.md`.

# 9. Troubleshooting

| Symptom | Likely cause | What to do |
|---|---|---|
| `cmake --preset`: `... is missing: run scripts/clone-deps.sh first.` | µOS++ not fetched yet | run `scripts/clone-deps.sh` |
| `cmake --preset`: `xpacks/.bin/... is missing` or `The compiler is ..., not the xPack` | tools not installed, or an old build folder | run `xpm install`, then `cmake --fresh --preset <root>` |
| `shell.sh` stops right after "Flashing..." (older versions) | RISC-V image: OpenOCD exit code 1 after `reset run` | fixed: `shell.sh` now checks `Verified OK` |
| `--mux`: `ERROR: board did not respond` | your own serial terminal is also open on `/dev/ttyACM0` | close it and retry; `mux.py` waits up to 600 s for the idle prompt |
| Nothing on `/dev/ttyACM0` during `run.sh` | the probe is busy with OpenOCD | expected; read `run.log` or `s_pass`/`s_fail` over SWD |
| `run.sh` ends without `RESULT:` | the shell finished on Core 1 | read `s_fail`/`s_pass` over SWD (7.4) |
| OpenOCD cannot flash after a RISC-V run | Arm debug ports unavailable | rescue reset (7.1), then flash |
| RISC-V root hangs at SD initialisation | Hazard3 cycle counter stopped (`mcountinhibit`) | fixed in the RISC-V port (cleared on both harts) |
| `tlb_sd_init failed (rc=-10)` or `(rc=-11)` at boot, after a flash or a reset | the reset came in the middle of a card transfer: the card still sent a read or was busy with a write | fixed in `backend_sdcard.cpp`: the start ends it (CMD12), waits until the card is free and tries up to 8 times |
| `exec: '...' is not an .ELF app` | a file that is not an ELF relocatable object | rebuild it with `elf-app.mk` (`new_app.md`) |
| `exec: all 16 process descriptors busy` | all `MAX_PROC_SLOTS = 16` slots are live, or the optional `max_procs` cap is reached | `ps`, then `kill` |
| `cache: no SRAM pool block`, then `exec: cannot run 'X' from flash: no SRAM pool block` | the SRAM pool is too full for this app | `ps`, then `kill`; or declare smaller needs (`new_app.md` §13) |
| An app's thread call returns `-1` | it runs as a guest | threads exist only for native apps |
| `tlb_sd_init` returns `-5` (`TLB_E_IO`) right after switching to `--sdio` | microSD card is still latched in SPI mode from an earlier `--spi` run (SD spec) | power-cycle the board once (unplug/replug USB or re-insert the microSD card); subsequent SDIO flashes need no power cycle |
| UART output lags by ~1 KB or stops mid-line until Enter is pressed | XV-Link (`0416:5951`) internal 1 KB CDC-ACM ring buffer overflowed while `/dev/ttyACMx` was closed (Section 6.5.8) | fixed automatically in `mux.py`, `term.py`, and `xfer.py` (`9600 -> 115200` `SET_LINE_CODING` bounce on open + 2 s startup pause in `main.cpp`); for external tools like `tio`, run `stty -F /dev/ttyACMx 9600 && stty -F /dev/ttyACMx 115200` |
| `/dev/ttyACM0` changed to `ttyACM1`/`ttyACM2` after replug | previous terminal suspended (`Ctrl-Z`) or USB re-enumerated (Section 6.5.8) | quit terminals with `Ctrl-C`/`Ctrl-]` (never `Ctrl-Z`); `shell.sh` auto-detects `/dev/serial/by-id/*XV-Link*` automatically |
| App prints `cpu=0` only | light app, or Core 1 is a guest right now | `arch` shows whether Core 1 is online |

# 10. Where Everything Is

| Path | What |
|---|---|
| `tests/rp2350-unix-lite/main.cpp` | **the OS** (both roots) |
| `tests/rp2350-unix-lite/unix_abi.h` | the app ABI |
| `tests/rp2350-unix-lite/apps/`, `apps_rv/` | Arm and RISC-V apps + linker scripts |
| `tests/rp2350-unix-mixt/solver/` | the two 1000x1000 float solver apps (`mat-arm.elf`, `mat-riscv.elf`) and the portable C++ block solver shared source `smp_mat_cpp.cpp` (`smp_mat_cpp_arm.elf`, `smp_mat_cpp_rv.elf`) |
| `tests/rp2350-unix-mixt/shm_cpp/` | portable C++ shared-memory ARM producer/RISC-V consumer example (`prod.cpp`, `cons.cpp`, `shm_cpp.h`, `shm_cpp_prod-arm.elf`, `shm_cpp_cons-riscv.elf`) |
| `tests/rp2350-unix-lite/rv_sup/` | RISC-V guest supervisor (`rv_bridge.h` = mailbox) |
| `tests/rp2350-unix-mixt/arm_sup/` | Arm guest supervisor |
| `tests/rp2350-unix-mixt/shared/guest_bridge.h` | mailbox layout used by `arm_sup` |
| `CMakeLists.txt`, `CMakePresets.json` | the CMake build: options, the OS image, presets `arm` / `riscv` |
| `cmake/` | toolchain files, `board-rp2350-arm.cmake` / `board-rp2350-riscv.cmake`, `guest-apps.cmake`, `seed-apps.py` |
| `package.json`, `xpacks/.bin/` | the pinned xPack tools (`xpm install`; `xpacks/` not in git) |
| `scripts/clone-deps.sh`, `patches/micro-os-plus-iii/`, `patches/micro-os-plus-iii-riscv/` | fetching µOS++; its former patches (history) |
| `build/xpacks/@micro-os-plus/` | the µOS++ clones (not in git) |
| `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld` | memory maps of the ARM and RISC-V roots |
| `tests/rp2350-unix-mixt/root-rv/include/` | the RISC-V root's `os-app-config.h` |
| `shell.sh`; `tests/rp2350-unix-mixt/mux.py`, `xfer.py`, `term.py` | host tools |
| `run.sh` (original tree only, see 6.3) | automated ARM-root self-test |
| `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp` | `libtlb_smmu` ports for the two roots (`TLB_SWAP_TIERED`, `TLB_SWAP_SDCARD`, `TLB_SWAP_PSRAM`) |
| `tlb_smmu/src/backends/backend_tiered.c` | 2-tier swap backend (PSRAM fast tier, nominal 5.5/6.5 MiB = 1,400/1,656 usable 4 KB slots, + 1 GB microSD cold spill) |
| `tlb_smmu/src/backends/backend_sdcard.cpp`, `backend_sdio_pio.cpp` | microSD backends: `SPI1` (25–41.66 MHz) and native RP2350 `PIO0` 4-bit SDIO (25–41.66 MHz) |
| µOS++ `src/rtos/os-core.cpp`, `os-thread.cpp`, `include/cmsis-plus/rtos/os-sched.h` (in `build/xpacks/@micro-os-plus/micro-os-plus-iii/`) | `cpu_online()` hot-plug and wake placement (once patches 0001 and 0002, `patches/micro-os-plus-iii/merged/`) |
| `mmu/docs/TLB-SMMU.md` (old `mmu` tree, in `cortex-m33-mmu.git`) | the MMU library in depth (§8.6 hetero, §8.7 two roots) |
