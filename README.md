---
title: "micro-os-tlb-smmu-code-reloc-dyn"
subtitle: "How it is built: xpm tools, cloning µOS++, patching, building with CMake, flashing and running (code in flash, data in VMEM)"
date: "21 December 2026"
---

> **This tree, cortex-m33-pico2-smp-8.x (30 December 2026):** the same
> project on µOS++ 8.1, the `smp-development-8.1` branches of the kernel
> and the ports. `scripts/clone-deps.sh` applies the local patches in
> `patches/` that µOS++ does not hold yet; those it holds are in the
> `merged/` folders, as history. What changed and why: `patches.md`, first
> section. The CMake configure runs `clone-deps.sh`, so the patches are
> applied at each build. Notes marked "history" describe cortex-m33-pico2's
> setup (the `smp` branches, patches upstream), no longer used here.

# 1. What this is

`micro-os-tlb-smmu-code-reloc-dyn` runs **code from flash only** (XIP).
Apps and their shared libraries are files on the SD card; at `exec` the
OS links the app and the libraries it imports into the 12 MB **flash app
store** and runs them there. Later runs start at once from that copy; a
copy that is not running is dropped only when the store needs its room
(oldest first). A second instance of a running app gets its own flash
copy (each copy is linked for its own globals block). Code never runs
from SRAM or PSRAM. **Big data** goes to VMEM (the 256 MB per-process
window, paged in SRAM frames, swapped to PSRAM and the SD card). See
[`docs/big_code_and_data.md`](docs/big_code_and_data.md) for the plain
explanation, the `bigcpp` test (a C++ app with three shared libraries)
and its benchmarks. Process admission is OS-decided at run time up to
`MAX_PROC_SLOTS = 16`: descriptors are allocated from the SRAM pool,
library windows (`lib_area_kb / lib_window_kb`, 8 by default) are
allocated per library-using process, guest mailbox task IDs are decoupled
from process slots, and `max_procs` is only an optional cap (default 0 =
no cap).
The parent tree was the copy of
`micro-os-tlb-smmu-elf-opt-dyn-share` with **streamed SCL relocation**:
the flash-cache miss path opens the app as a FAT byte source and streams
relocated code directly into the flash extent
(`measure_split_set_no_init` / `load_split_set_stream_no_init`, SCL patch
0007), without a whole-file RAM copy or the 256 KB PSRAM code-staging
copy. The 512 KB **PSRAM app area** at `0x11080000` holds temporary link
buffers (FAT cluster map, chunk sink, exidx scratch) and the cached apps'
globals (last 256 KB, `Cache Data`).
The design is `docs/psram_flash_apps_design.md`. **Step 1
is implemented**: `exec` runs apps from flash (an app that cannot be placed
in flash is refused with the reason; there is no RAM fallback), and
`free` shows the flash (kernel image, app store) and the app area. **Step 2 is implemented**: OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16` (`max_procs` defaults to `0`, meaning no optional cap; the board self-test spawns 12 concurrent apps on both roots),
each taking what it needs (globals, heap, stacks, process descriptor) from an **SRAM pool**
(up to 324 KB on ARM, 280 KB on RISC-V: one SRAM arena it shares with the
TLB frames, `docs/dynamic_design.md`) instead of a fixed slot; an app may
declare its needs with `UNIX_APP_NEEDS` (`docs/new_app.md`). Every test suite and test app,
what it does and how to run it, natively or as a guest: `docs/test_apps.md`. Also new on this branch: **libraries** (`.lib`
files found by symbol at `exec`, `docs/libraries.md`), the **µOS++ API**
for native ARM apps (`docs/new_app.md`), and the build settings in
**`os_config.json`** (Section 6.6). **Steps 3 to 5 are implemented**: a
flash writer that runs from SRAM and parks Core 1, a **flash code cache**
(the first `exec` of an app opens it as a FAT source, measures and streams
its relocated code and its libraries' code directly into the 12 MB app
store at `0x10400000`; later `exec`s run it in place, its globals in a
PSRAM block), and **data files** in flash
(`flash put`, `sys_flash_map`, `sys_flash_mmap`). **Every app
is an `.ELF`**: an ELF relocatable object, a normal
C or C++ program with `main (argc, argv)` and `printf` (libunix), placed and
linked at `exec` by SCL's `scl::reloc`. ARM and RISC-V apps run on both
roots: natively when the app is of the root's ISA, else as a guest on
Core 1. C++ apps of both ISAs (globals, `new`/`delete`, exceptions, RTTI)
run on both roots: the C++ runtime is in each root's kernel for native
apps, in `arm_sup` for ARM guests and in `rv_sup` for RISC-V guests
(`docs/cpp_apps_design.md`, `docs/elf_combinations.md`). Libraries are
shared per process slot from flash, and a self-contained library carrying
the `.unix_share` marker is a **globally shared SMMU-aliased fixed-VA
library**: one flash code copy for every slot, writable data at fixed VRAM
virtual addresses mapped copy-on-write per process (`shc`, `cppsh` and
`shx` in `libs/`; the marker is a non-empty `.unix_share` ELF section in a
library source file, see `docs/libraries.md`; `PIC.md` section 8.8). All of newlib is one
library per ISA (`libc-arm.lib`, `libc-riscv.lib`; `docs/libraries.md`).
It is a self-contained, portable copy of **RP2350-UnixMixt**, the OS of
`mmu/tlb_smmu/tests/rp2350-unix-mixt` in the old `mmu` tree (its working folder was removed on 23 December 2026; its history is in `~/Downloads/GIT/cortex-m33-mmu.git`). It runs on µOS++ IIIe SMP with
the software MMU library `libtlb_smmu`, and is built with CMake. One set of
sources gives two firmware images, called *roots*:

| Root   | CMake preset | Kernel cores  | Core 1 for apps of the other ISA  | Image |
|--------|--------------|---------------|-----------------------------------|-------|
| ARM    | `arm`        | 2x Cortex-M33 | Hazard3, for RISC-V apps (`rv_sup`) | `build/arm/rp2350-unix-lite.elf` |
| RISC-V | `riscv`      | 2x Hazard3    | Cortex-M33, for Arm apps (`arm_sup`) | `build/riscv/rp2350-unix-mixt-rv.elf` |

Each image always carries the guest supervisor for the other ISA. It can
also carry apps, which it writes to the SD card at every boot. By default
`shell.sh` builds none; `--all` puts in all of them (Section 7.7):
- the 20 built-in apps: 7 Arm and 7 RISC-V apps (`hello-arm.elf` …
  `quiet-riscv.elf`), the two 1000x1000 solvers, `mat-arm.elf` and
  `mat-riscv.elf`, the portable C++ two-thread solvers
  `smp_mat_cpp_arm.elf` / `smp_mat_cpp_rv.elf` (both built from the same
  `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp`), and the portable C++
  shared-memory loop example `shm_cpp_prod-arm.elf` (ARM producer) /
  `shm_cpp_cons-riscv.elf` (RISC-V consumer), which runs until `'x'` is sent
  or received on either side;
- the standalone examples CALC, OPER, TPC and TPC-SPLIT, the C++ apps
  CPPDEMO and CPPEH, UOSAPI, an app that uses the µOS++ API, FMAP,
  which reads a data file of the flash app store, BIG, a big app (code
  over 24 KB, file over 40 KB), and BIGCPP, a realistic C++ app with three
  shared C++ libraries and 2 MB of data in VMEM (`docs/big_code_and_data.md`). The `huge` fixture (`tests/rp2350-unix-mixt/huge/`) is a larger
  app (>300 KB loaded code, >500 KB file) for testing streamed relocation;
  it is built by its Makefile and can be added with `--app` (it is not in
  `--all`, so the default seeded set stays 110 files).
  (`tests/rp2350-unix-mixt/`, `docs/new_app.md`).

**Tested on the board:** both images were flashed and used with
`./shell.sh --root arm --mux` and `./shell.sh --root riscv --mux` (Waveshare
RP2350-PiZero, 16 December 2026). On 20 December 2026 the host stream test
(`measure`/`load_split_set_stream_no_init` compared byte-for-byte with the
RAM loader on ARM/RISC-V, exidx and huge fixtures), the host portability gate
(`43/43`) and the board suites passed. Code in flash only (PiZero, `--all` boot
self-test, 110 seeded files, 27 December 2026): ARM 456, RISC-V 457
(see `docs/big_code_and_data.md` for the `bigcpp` benchmarks). The first
boot after a fresh image is slower while the flash store fills; later
boots with the same build are fast.

The four steps, each described below:

```
 1. xpm install            compilers + OpenOCD      -> xpacks/.bin/
 2. scripts/clone-deps.sh  µOS++ IIIe SMP (git)     -> build/xpacks/@micro-os-plus/
    (+ changes)            cpu_online(), wake placement, PSRAM fixes: on the branches (patches/ = history)
 3. cmake --preset <root>  configure + build        -> build/<root>/*.elf
 4. ./shell.sh --root <root> [--mux]   build, flash with OpenOCD, open the terminal
```

`./shell.sh` does steps 1 to 3 by itself when something is missing. Nothing
in the project depends on a path of one machine: everything is relative to
this folder.

# 2. What you need on the PC

| Tool | Used for |
|---|---|
| `xpm` (Node.js package manager for xPacks), 0.23.2 or newer | installing the compilers and OpenOCD (Section 3) |
| `git` | cloning µOS++ (Section 4) |
| `cmake` ≥ 3.25, `ninja` | building (Section 6) |
| `python3` | `cmake/seed-apps.py`, and the host tools `mux.py`, `xfer.py`, `term.py` |
| a CMSIS-DAP probe (`0416:5951`, XV-Link) on the board's SWD and UART0 | flashing, and the serial terminal |

The compilers and OpenOCD are **not** taken from the system: xpm installs
them (Section 3).

**The SD card** needs two partitions: partition 1 FAT32 (the files and the
apps), partition 2 raw swap (1 GB). Prepare a blank card once, on Linux or
macOS, with the card in a USB reader:

```sh
lsblk                                        # find the card, e.g. /dev/sdX
sudo scripts/format-sdcard.sh /dev/sdX 1024  # ALL DATA ON IT IS ERASED
# macOS: diskutil list external, then the whole disk:
#   sudo scripts/format-sdcard.sh /dev/diskN 1024
```

The script refuses a device that is not removable or has a partition
mounted, and asks you to type `YES`. Then it writes the MBR (4 MiB
aligned), formats partition 1 as FAT32 (label `RP2350DATA`, 32 KB
clusters), and makes partition 2 the swap area (1024 MiB by default; 16 to
1024). The board finds both partitions from the MBR at boot. It needs
`wipefs`, `sfdisk`, `mkfs.vfat` and `partprobe`.

# 3. The tools, with xpm

## 3.1 What xpm does here

xPacks are binary tool packages: GCC, OpenOCD, QEMU, CMake and others. `xpm`
installs them by version, the way `npm` installs JavaScript packages:
- **`package.json`** lists the versions a project needs;
- **`xpm install`** makes them available inside the project.

`package.json` pins the three tools both roots need:

```json
"xpack": {
  "minimumXpmRequired": "0.23.2",
  "devDependencies": {
    "@xpack-dev-tools/arm-none-eabi-gcc": "15.2.1-1.1.1",
    "@xpack-dev-tools/riscv-none-elf-gcc": "15.2.0-1.1",
    "@xpack-dev-tools/openocd": "0.12.0-7.1",
    "@xpack-dev-tools/cmake": "3.31.9-1.1",
    "@xpack-dev-tools/ninja-build": "1.13.1-1.1"
  }
}
```

| Tool | Why |
|---|---|
| Arm GCC `15.2.1-1.1.1` | the ARM root, and the Arm apps and `arm_sup` of the RISC-V root |
| RISC-V GCC `15.2.0-1.1` | the RISC-V root, and the RISC-V apps and `rv_sup` of the ARM root |
| OpenOCD `0.12.0-7.1` | flashing; it has the RP2350 target (`target/rp2350.cfg`) |
| CMake `3.31.9`, Ninja `1.13.1` | configure and build, the same on every host (macOS has neither) |

Each root needs **both** compilers: it also builds the apps of the other ISA.

## 3.2 Installing

```sh
cd cortex-m33-pico2
xpm install
```

`xpm install` works in two places:
1. **The global store `~/.local/xPacks/`.** It downloads each tool version
   that is not there yet. A version already there, for example installed for
   another project, is reused and not downloaded again.
2. **The project.** It links each tool into `xpacks/@xpack-dev-tools/<tool>`,
   and every executable into **`xpacks/.bin/`**:

```
xpacks/.bin/arm-none-eabi-gcc   -> ../@xpack-dev-tools/arm-none-eabi-gcc/.content/bin/arm-none-eabi-gcc
xpacks/.bin/riscv-none-elf-gcc  -> ../@xpack-dev-tools/riscv-none-elf-gcc/.content/bin/riscv-none-elf-gcc
xpacks/.bin/openocd             -> ../@xpack-dev-tools/openocd/.content/bin/openocd
xpacks/.bin/cmake               -> ../@xpack-dev-tools/cmake/.content/bin/cmake
xpacks/.bin/ninja               -> ../@xpack-dev-tools/ninja-build/.content/bin/ninja
```

`xpacks/` is in `.gitignore`: each machine creates it with `xpm install`.

## 3.3 Who uses `xpacks/.bin`

- **`CMakePresets.json`** puts `${sourceDir}/xpacks/.bin` first in `PATH`, so
  the toolchain files find `arm-none-eabi-gcc` / `riscv-none-elf-gcc` there.
  CMake stores the full path of the compiler it found.
- **`CMakeLists.txt`** stops configuring if that compiler is not in
  `xpacks/.bin`, so a system compiler is never used by mistake.
- **`cmake/guest-apps.cmake`** finds the compilers for the apps
  (`ARM_GCC`, `RV_GCC` and the two `objcopy`) only in `xpacks/.bin`.
- **`shell.sh`** puts `xpacks/.bin` first in `PATH`, runs `xpm install` if
  one of the three tools is missing there, and flashes with
  `xpacks/.bin/openocd`. `OPENOCD=<file>` overrides it.

## 3.4 Changing a tool version

1. Edit the version in `package.json`.
2. Run `xpm install` again.
3. Start the builds from scratch, so CMake takes the new compiler:

```sh
cmake --fresh --preset arm
cmake --fresh --preset riscv
```

To rebuild the links from nothing, run `rm -rf xpacks && xpm install`. This
deletes only the links; the global store keeps the tools.

# 4. Cloning µOS++ IIIe SMP

## 4.1 The procedure: `scripts/clone-deps.sh`

```sh
scripts/clone-deps.sh            # default folder: build
```

It clones **only the packages the two roots use**, from
`https://github.com/dan-maio`. They go into `build/xpacks/@micro-os-plus/` (it also clones SCL,
`SCL-shared-new` branch `master` at `4605693`, into `build/xpacks/@dan-maio/`,
with its common-elf-reader submodule at `6dce250`; both hold what
`patches/SCL-shared-new/` and `patches/elf32_read_parse-new/` once added):

| Package (git repository) | Branch, pinned commit | Gives (CMake INTERFACE target) | Used by |
|---|---|---|---|
| `micro-os-plus-iii` | `smp-development-8.1`, `5ff90376` + `patches/micro-os-plus-iii/` (3: 0007–0009) | `micro-os-plus::iii`: the kernel; plus the board files in its `tests/platforms/` | both roots |
| `micro-os-plus-iii-cortexm` | `smp-development-8.1`, `0d0ff0e` + `patches/micro-os-plus-iii-cortexm/` (1: 0001) | `micro-os-plus::cortexm-rp2350`: the Cortex-M33 port, RP2350 variant | ARM root |
| `micro-os-plus-iii-devices-rp2xxx` | `smp`, `45fb301` (it has no 8.1 branch) | `micro-os-plus::soc-rp2350`: the RP2350 CMSIS device headers, `system_rp2350.c` | ARM root |
| `micro-os-plus-iii-riscv` | `smp-development-8.1`, `f8b79200` + `patches/micro-os-plus-iii-riscv/` (2) | `micro-os-plus::riscv`: the RISC-V port | RISC-V root |

History (cortex-m33-pico2, no longer used here): kernel `smp-2026-11-27`
`3824ea3c`, ports `smp` `c515893` / `b524aa7`, the patches upstream.

The `build/xpacks/@micro-os-plus/<package>` folder layout is the one that
`xpm run link-deps` creates in the µOS++ tests. Each package keeps its own
`CMakeLists.txt`, and the project uses it as it is (Section 6.2).

## 4.2 Details

- **Real clones:** these are full git clones of their branches, so
  `git log`, `git diff` and `git pull` work in them.
- **Re-running:** running the script again is safe. A package already cloned
  is left alone, and only the patches not yet on the local branch
  `tlb-smmu-local` are applied (Section 5). The CMake configure runs it, and
  a patch added to `patches/` makes the next build configure again: the
  patches are applied at each build. A patch changed in place (same
  subject) is not applied again: delete `build/xpacks`.
The commits are pinned in `clone-deps.sh` (the commits dan-maio's
`micro-os-plus-iii-suite`, branch `smp-development-8.1`, pins), so a fresh
clone builds what was tested;
`patches.md` says how to move to newer ones, and where the SMP µOS++
comes from (dan-maio's fork; upstream µOS++ is single-core).

- **Other branches or a mirror:** set them from the environment:

```sh
UOS_GIT_BASE=https://github.com/dan-maio \
UOS_KERNEL_BRANCH=smp-development-8.1 UOS_CORTEXM_BRANCH=smp-development-8.1 \
UOS_RISCV_BRANCH=smp-development-8.1 UOS_RP2XXX_BRANCH=smp  scripts/clone-deps.sh
```

- **Starting over:** `rm -rf build/xpacks`, then run the script again. The
  build folders `build/arm` and `build/riscv` can stay.

# 5. Patching the kernel

> **In this tree (µOS++ 8.1):** applied at each build, on the
> `smp-development-8.1` branches: kernel 0007–0009, RISC-V port 0001–0002,
> Cortex-M port 0001. Kernel 0001–0006 and Cortex-M port 0002 are in these
> branches since 31 December 2026: their files are in the `merged/` folders,
> as history (`patches.md`, first section). The steps of Section 5.2 are
> those used.
>
> **History (cortex-m33-pico2, no longer used here).** The patches below
> were applied by `clone-deps.sh` until 30 December 2026. Since then they
> are commits on the dan-maio `smp` branches
> (kernel `caa3e55e`…`3824ea3c`, RISC-V port `049c902`, `b524aa7`, Cortex-M
> port `c515893`, SCL `ff09f50`…`4605693`, common-elf-reader `6dce250`):
> `clone-deps.sh` pins those commits and applies nothing. `patches/` stays
> as history (`patches.md`, Section 0).

## 5.1 The patches

`main.cpp` needs two kernel changes that are not on the dan-maio branch, and
the platforms' PSRAM and Core 1 launch code get four fixes, a mutex built
before the scheduler starts takes no kernel lock, and hooks at a context
switch let the OS end a faulty app. They are kept as `git format-patch` files
in `patches/micro-os-plus-iii/` (8 patches) and, for the RISC-V port,
`patches/micro-os-plus-iii-riscv/` (2 patches):

| Patch | Files | What it does |
|---|---|---|
| `0001-rtos-SMP-CPU-hot-plug-scheduler-cpu_online.patch` | `include/cmsis-plus/rtos/os-sched.h`, `src/rtos/os-core.cpp`, `src/rtos/os-thread.cpp` | `scheduler::cpu_online (cpu, false/true)` takes a CPU out of thread scheduling and brings it back, without touching any thread's affinity. An offline CPU runs only its idle thread. `cpu_online (cpu)` reads the state. |
| `0002-rtos-SMP-wake-placement-a-woken-thread-goes-to-an-id.patch` | `src/rtos/os-thread.cpp` | In `thread::resume()`, a woken thread is offered first to another online CPU that is idle (an IPI to it). Without this, every woken thread lands on the CPU that runs the clock. |
| `0003-pico2-psram-no-on-a-volatile-loop-counter-C-20-Wvola.patch` | `tests/platforms/cortexm-pico2/glue/psram.cpp`, `tests/platforms/riscv-pico2/src/psram.cpp` | The PSRAM reset delays no longer use `++` on a volatile counter (deprecated in C++20, `-Wvolatile`); the delays are the same. |
| `0004-cortexm-pico2-psram-really-drain-the-direct-mode-RX-.patch` | `tests/platforms/cortexm-pico2/glue/psram.cpp` | ARM root: `(void) reg (QMI_DIRECT_RX)` did not read the register in C++, so the RX FIFO was never drained (after the reset commands and the ID read's header). A `drain_rx ()` helper reads it, as the RISC-V platform does. |
| `0005-cortexm-pico2-multicore-no-on-a-volatile-guard-count.patch` | `tests/platforms/cortexm-pico2/glue/multicore.cpp` | ARM root: the Core 1 launch's guard counter no longer uses `++` on a volatile (`-Wvolatile`); the same wait. |
| `0006-rtos-mutex-no-kernel-lock-before-the-scheduler.patch` | `src/rtos/os-core.cpp`, `src/rtos/os-mutex.cpp` | A mutex constructed before the scheduler runs (a static one, before `main`) no longer calls `resume_all ()`: its list is empty, and taking the SMP kernel lock there can deadlock on the RP2350's hardware spinlock while the other core is still in its boot ROM. |
| `0007-rtos-hooks-at-a-context-switch-to-end-a-faulty-threa.patch` | `include/cmsis-plus/rtos/os-thread.h`, `src/rtos/os-core.cpp` | Two weak hooks at a context switch, and `thread::acquired_mutexes ()`: an app whose stack is damaged, or that must end, is sent to a clean end by editing its saved context, instead of stopping the system. |
| `0008-riscv-pico2-core-1-starts-with-mscratch-0.patch` | the RISC-V platform for the RP2350 | Core 1 starts with `mscratch` = 0: the trap entry reads there whether the core was in U-mode. |
| `micro-os-plus-iii-riscv/0001-port-apps-in-U-mode-...patch` | the RISC-V port's trap entry and switch | With `RISCV_USER_MODE`: a trap from U-mode puts its frame on the thread's OS stack, `sp` is saved in the frame, and a hook runs at each switch. For `exec -u` (`docs/TLB-SMMU-MIXT.md`, 6.4). |
| `micro-os-plus-iii-riscv/0002-port-frames-kept-off-an-M-mode-...patch` | the RISC-V port's trap return and switch | The switch-in hook may move a thread's frame; a frame not just below the thread's `sp` keeps its traps off its stack (`mscratch`). For the stack guard of apps in M-mode. |

`main.cpp` calls `cpu_online (1, false)` before Core 1 switches ISA to run a
guest app, and `cpu_online (1, true)` when Core 1 comes back. Meanwhile
Core 0 runs every thread.

## 5.2 How they are applied (in this tree, at each build; in cortex-m33-pico2 until 30 December 2026)

After cloning, `clone-deps.sh` does this in the kernel clone:

```sh
git switch -c tlb-smmu-local               # a local branch on the pinned commit 5ceef2e8
git am patches/micro-os-plus-iii/*.patch   # one commit each, author and message kept
```

The clone of `micro-os-plus-iii-riscv` gets its patch the same way.

- **If a patch does not apply:** the script undoes the `git am`, deletes the
  branch and stops with an error.
- **Already patched:** if the branch `tlb-smmu-local` exists, only the
  patches whose subject is not on it yet are applied (so a new patch reaches
  an existing clone at the next run); with none missing, nothing is done.
- **To see them:**

```sh
git -C build/xpacks/@micro-os-plus/micro-os-plus-iii log --oneline -5
```

## 5.3 Where the patches came from

Patches 1 and 2 are the commits `94f3ae66` (`cpu_online()`) and `aa8d0247`
(wake placement) of the local µOS++ work tree, rebased onto
`smp-2026-11-27`; patches 3 and 4 were made in the clone's
`tlb-smmu-local` branch.
- **Patch 1** applied as it was.
- **Patch 2** had one moved context line. The code change is the same.

To refresh them after changing the kernel branch:
1. Apply them there, fixing any conflict by hand.
2. Run `git format-patch <branch>..tlb-smmu-local` again into
   `patches/micro-os-plus-iii/`.

# 6. Building with CMake

## 6.1 The commands

```sh
cmake --preset arm   && cmake --build --preset arm     # -> build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # -> build/riscv/rp2350-unix-mixt-rv.elf
```

`CMakePresets.json` defines, for each root:
- the generator, Ninja;
- the build folder, `build/arm` or `build/riscv`;
- the toolchain file: `cmake/toolchains/arm-none-eabi-gcc.cmake` or
  `riscv-none-elf-gcc.cmake`, copied from the µOS++ tests;
- `PATH`, with `xpacks/.bin` first;
- `INTERACTIVE_SHELL=ON`.

The ISA of a build is the toolchain's: `CMAKE_SYSTEM_PROCESSOR` is `arm` or
`riscv`.

### Host-Linux portability gate

Every C/C++ app and library source must also build and run on hosted Linux.
The host build uses `tests/rp2350-unix-mixt/host/unix_host.h` (shimming
libunix with POSIX/threads/SHM) and builds all apps, library fixtures and
library test apps as Linux binaries/shared objects:

```sh
make -C tests/rp2350-unix-mixt/host test
```

See `tests/rp2350-unix-mixt/host/README.md` and `docs/new_app.md` §2.1.

## 6.2 What the configure step does (`CMakeLists.txt`)

1. **Checks** that the compiler is the xPack in `xpacks/.bin` (Section 3.3).
2. **Reads the options** (Section 6.5).
3. **Adds the µOS++ clones** with `add_subdirectory()`. The ARM root adds
   `micro-os-plus-iii`, `-cortexm` and `-devices-rp2xxx`; the RISC-V root
   adds `micro-os-plus-iii` and `-riscv`; both add SCL
   (`@dan-maio/SCL-shared-new`, `scl::reloc`). If one is missing, configuring
   stops: "run scripts/clone-deps.sh first".
4. **Defines the board** `micro-os-plus::board` with
   `cmake/board-rp2350-arm.cmake` or `cmake/board-rp2350-riscv.cmake`.
5. **Adds the MMU library** `tlb-smmu::tlb-smmu` (`tlb_smmu/CMakeLists.txt`).
6. **Reads `os_config.json`** and writes `gen/os_config.h`
   (`cmake/os-config.cmake`, Section 6.6).
7. **Adds the apps** and the seed header (`cmake/guest-apps.cmake`).
8. **Defines the OS image** (`add_executable`): `main.cpp` and `fat32.cpp`,
   linked with `tlb-smmu::tlb-smmu`, `micro-os-plus::board` and `-lm`.

## 6.3 The libraries: µOS++-style INTERFACE targets

Everything is an **INTERFACE library**, as in µOS++. A target only lists its
sources, include folders, definitions and flags. Its sources are compiled
into the image that links it, with the image's flags (`-O2 -g3`, `gnu11` /
`gnu++20`, `-ffunction-sections`, ...), so there is no static library.

| Target | Defined in | Contents |
|---|---|---|
| `micro-os-plus::iii` | the kernel clone | the µOS++ IIIe SMP kernel, with the patches |
| `micro-os-plus::cortexm-rp2350` | `micro-os-plus-iii-cortexm` | Cortex-M33 port (`os-core-rp2350.cpp`, `semihosting-exit.cpp`) |
| `micro-os-plus::soc-rp2350` | `micro-os-plus-iii-devices-rp2xxx` | RP2350 device headers, `system_rp2350.c` |
| `micro-os-plus::riscv` | `micro-os-plus-iii-riscv` | RISC-V port (startup, trap, CLINT, ...) |
| `micro-os-plus::board` (ARM) | `cmake/board-rp2350-arm.cmake` | the kernel's `tests/platforms/cortexm-pico2` files (multicore, PSRAM, UART, clocks, LED, `boot.S`, vectors), the pins, the clock (`PICO2_SYS_CLK_KHZ`), `-mcpu=cortex-m33 -mfloat-abi=hard` |
| `micro-os-plus::board` (RISC-V) | `cmake/board-rp2350-riscv.cmake` | the kernel's `tests/platforms/riscv-pico2` files, `tests/rp2350-unix-mixt/root-rv/include` (`os-app-config.h`), the pins, the clock, `-march=rv32ima_..._zcmp` |
| `tlb-smmu::tlb-smmu` | `tlb_smmu/CMakeLists.txt` | `libtlb_smmu`: the core, the VMA and SHM code, plus `tlb_mpu.c` / `tlb_fault_m33.S` (Arm) or `tlb_pmp_rv.c` (RISC-V), the tiered swap, and the SD backend chosen by `SD_PIO_SDIO` |

**SRAM placement.** The linker scripts keep the MMU code in SRAM:
- `tests/rp2350-unix-lite/unix.ld` for the ARM root;
- `tests/rp2350-unix-mixt/root-rv/unix_rv.ld` for the RISC-V root.

They select its objects by path, `*/tlb_smmu/src/*`, in place of the old
archive name `libtlb_smmu.a`.

## 6.4 The apps and the seed header (`cmake/guest-apps.cmake`)

The apps are freestanding: no kernel, no libc. Every one is an `.ELF`,
a relocatable object with `main (argc, argv)` and libunix. With PSRAM,
`exec` runs it from the flash code cache if it is there (steps 4–5); on a
miss it opens the file as a FAT byte source and streams the relocated code
and its exports directly into a flash extent (SCL
`measure_split_set_no_init` / `load_split_set_stream_no_init`), keeping
only the small writable sections in RAM and the globals in PSRAM; its heap
and main stack are two SRAM pool blocks. There is no RAM fallback: an app
that cannot be placed in flash (no PSRAM, no store, a failed link) is
refused by `exec` with the reason. The seed
header accepts files up to the app store size (12 MB) rather than the
root's pool; the linker still checks the kernel image fits below the app
store. Half of them are for the other ISA, so they are built with custom
commands that call both compilers from `xpacks/.bin`: `app_elf()` builds
libunix for both ISAs, links each app with it (`gcc -r`, `apps/app_elf.ld`)
and strips it. `sup_bin()` builds the guest supervisor, the one raw binary
left (not an app, not a file on the card):

| Built | From | Flags |
|---|---|---|
| 7 Arm apps + `mat_arm` | `tests/rp2350-unix-lite/apps/*.c`, `tests/rp2350-unix-mixt/solver/mat_arm.c` | Cortex-M33, hard float, `-Os -fno-pic -mlong-calls`, `-r`, `apps/app_elf.ld` |
| 7 RISC-V apps + `mat_rv` | `tests/rp2350-unix-lite/apps_rv/*.c`, `tests/rp2350-unix-mixt/solver/mat_rv.c` (+ `-lgcc`, soft float) | `rv32imc_zicsr_zifencei_zba_zbb_zbs`, `-Os -mcmodel=medany -mno-relax`, `-r`, `apps/app_elf.ld` |
| `smp_mat_cpp_arm` / `smp_mat_cpp_rv` (C++) | one source, `tests/rp2350-unix-mixt/solver/smp_mat_cpp.cpp` | same CPU/ELF flags plus `-std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`; RISC-V links `libgcc-app-rv.a` (without its DWARF unwinder) |
| `shm_cpp_prod-arm` / `shm_cpp_cons-riscv` (C++) | `tests/rp2350-unix-mixt/shm_cpp/shm_cpp.h` + `prod.cpp` (ARM) / `cons.cpp` (RISC-V) | same C++ flags; portable C++ shared-memory producer/consumer loop with short consumer timeout, exit on `'x'` sent or received |
| `rv_sup` (ARM root only; with the C/C++ runtime of RISC-V guests) | `tests/rp2350-unix-lite/rv_sup/` | `rv_sup.ld`: 8 KB at `0x2007C000` (SRAM), its C++ runtime (libsupc++, the DWARF unwinder) at `0x103F0000` (flash, in the ARM root's image) |
| `arm_sup` (RISC-V root only; with the C++ runtime of ARM guests) | `tests/rp2350-unix-mixt/arm_sup/` | `arm_sup.ld`, at `0x2007A000` (20 KB) |

Only the apps chosen with `APPS` (default `all`) are built. The prebuilt
files of `EXTRA_APPS` are added to them (Section 7.7). `cmake/seed-apps.py`
then packs them into `build/arm/gen/seed_apps.h`
(`build/riscv/gen/seed_apps_rv.h` for the RISC-V root): one array per app,
plus a table `g_seed_apps[]` of names, data and sizes (`SEED_NAPPS` rows).
The guest supervisor gets its own array (`g_seed_rv_sup_bin[]` /
`g_seed_arm_sup_bin[]`; `rv_sup`'s flash part, `g_seed_rv_sup_xip_bin[]`,
is placed at `0x103F0000` by `unix.ld`). `main.cpp` includes the header, so the apps are
inside the firmware. At every boot, `main.cpp` writes every app in the table
to the FAT32 partition of the SD card.

### 6.4.1 Build categories and host apps

The project builds three different kinds of binaries, plus two kinds of
tests. They must not be confused: only the **built-in** apps are compiled by
CMake into the firmware, while the **standalone** apps and libraries are built
by their own Makefiles and are only added to the image/card by `shell.sh`
options. The **host** build is a separate Linux portability test, not an
RP2350 executable.

| Category | Source | Built by | Output location | Use |
|---|---|---|---|---|
| **Built-in apps** | `tests/rp2350-unix-lite/apps/`, `apps_rv/`, `tests/rp2350-unix-mixt/solver/`, `tests/rp2350-unix-mixt/shm_cpp/` | CMake `cmake/guest-apps.cmake` (`BUILTIN_APPS`) | `build/<root>/apps/<name>.ELF` (and `.elf.full` intermediate) | Embedded in the firmware image; selected by `APPS` / `--apps` / `--all` and seeded to FAT32 at every boot |
| **Standalone examples** | `calc/`, `oper/`, `tpc/`, `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `big/`, `bigcpp/` | Their local `Makefile` | Inside each source folder (`*.elf`, `*.lib`) | Added with `shell.sh --all` (`EXTRA_APPS`) or copied once with `--push` |
| **Library test fixtures/apps** | `tests/rp2350-unix-mixt/libs/` | `libs/Makefile` | Inside `libs/` (`*-arm.lib`, `*-riscv.lib`, `*.elf`) | Shared-library tests (`sa`, `sb`, `sh`, `cb`, `shx`, `myl`, `pc`, `cyc`, `eh`, `nl`, `t6g`, `alt`); added with `--all` or `--push` |
| **Host apps & libraries** | Same C/C++ app/library sources, plus `tests/rp2350-unix-mixt/host/` | `make -C tests/rp2350-unix-mixt/host` (host `gcc`/`g++`) | `build/host/bin/`, `build/host/lib/` | Linux portability gate only; never embedded in the firmware or put on the SD card |
| **Board tests** | `mux.py --test`, `test-shell.py` | Python scripts on the PC | Host side; talk to the board over UART0 | `shell.sh --root <root> --flash --test` |
| **Host tests** | `tests/rp2350-unix-mixt/host/run_host_tests.py` + host shim `unix_host.h` | `make -C tests/rp2350-unix-mixt/host test` | `build/host/run/` | Run the app/library logic on Linux without a board |

**Built-in apps** (`hello`, `vmem`, `smp`, `prod`, `cons`, `quiet`, `case`,
`mat_arm`, `mat_rv`, `smp_mat_cpp_arm`, `smp_mat_cpp_rv`, `shm_cpp_prod-arm`,
`shm_cpp_cons-riscv`) are compiled by
CMake into `build/<root>/apps/`, packed into `gen/seed_apps*.h`, and copied
onto the SD card at boot only when selected. They are part of the firmware
image.

**Standalone apps** and **library fixtures** are normal Makefile programs:
they keep their output in their source folders, and `shell.sh --all` builds
them with `make` and passes them to CMake as `EXTRA_APPS`. They are not
compiled by CMake's `BUILTIN_APPS` rules. `--push` copies a single file to
the card without reflashing.

**Host apps** are the same sources compiled as ordinary Linux executables
and shared libraries with `tests/rp2350-unix-mixt/host/unix_host.h` under
`#ifdef __linux__` instead of libunix. The shim maps the small libunix
surface onto POSIX (pthreads, `mmap`/`malloc`, POSIX shared memory, flat
files, `SIGINT`/`SIGTERM` stop requests, atomic adds) and `sys_getasid()`
returns 1; host `mmap` treats `MAP_FIXED` as a hint. The host build is a
**portability and logic gate**, not an RP2350 emulator: it does not emulate
the MMU/SD swap, guest supervisors, hardware registers, or flash app store.
Target `.ELF` files cannot be executed directly on Linux; the host gate
rebuilds the sources with the host compilers and runs them under
`build/host/bin/`. The target-only newlib shim (`libs/libc/sys.c`) is empty
on Linux, and host builds use the system libc.

## 6.5 Options

Give them with `-D` when configuring. `shell.sh` passes its own options this
way. Changing one reconfigures the same build folder, and Ninja recompiles
only what changed.

| Option | Default | Meaning |
|---|---|---|
| `SYS_KHZ` | `250000` | system clock, kHz |
| `SD_SPI_MHZ` | `42` | SD clock, MHz (`shell.sh --sd-mhz`) |
| `SD_PIO_SDIO` | `OFF` | `ON` = PIO0 4-bit SDIO instead of SPI1 (`--sdio`) |
| `INTERACTIVE_SHELL` | `ON` in the presets | `OFF` = the self-test image |
| `EXTRA_DEFS` | empty | extra definitions, a `;` list, e.g. `UNIX_SWAP_KIND=TLB_SWAP_SDCARD` |
| `APPS` | `all` (`shell.sh`: `none`) | built-in apps in the image and on the card: `all`, `none`, or names (`--all`, `--apps`, Section 7.7) |
| `EXTRA_APPS` | empty | your own prebuilt apps, absolute paths, a `;` list (`--app`, Section 7.7) |
| `UOS_XPACKS_DIR` | `build/xpacks` | where `@micro-os-plus/` is |

The OS's sizes are not `-D` options: they are in **`os_config.json`**
(Section 6.6).

Example, an SDIO image at 25 MHz:

```sh
cmake --preset arm -DSD_PIO_SDIO=ON -DSD_SPI_MHZ=25 && cmake --build --preset arm
```


## 6.6 The OS constants (`os_config.json`)

The sizes the OS is built with are in `os_config.json`, at the top of the
folder. At configure time `cmake/os-config.cmake` reads it, checks it, and
writes `build/<preset>/gen/os_config.h`: one `#define` per key, the key in
upper case (`max_procs` → `MAX_PROCS`). `main.cpp`, `rv_sup` and `arm_sup`
include that header; `xfer.py` reads the file for its size limit. Editing
the file re-runs the configure step at the next build; a value the code
cannot take (an app area outside PSRAM's free gap, a frame count that is
not a multiple of 4 KB, too many guest tasks for the mailbox, ...) stops
the configure step with a message. A value is a number, or a `"0x..."`
string; each key has a `doc` line.

| Key (`os_config.json`) | Value | Meaning |
|---|---|---|
| `frames_kb` | `128` | SRAM page frames of the TLB (4 KB each); with the pool, one SRAM arena |
| `frames_min_kb` | `64` | the TLB's floor in the arena: what it keeps however much the pool takes |
| `max_procs` | `0` | optional compatibility cap on live processes; `0` = OS decides from runtime resources (up to the explicit `MAX_PROC_SLOTS = 16` bound). Process descriptors (~0.9 KB each) are allocated from the SRAM pool on admission and freed on reap; library windows, guest tasks and TLB thread binds are separate runtime resources |
| `default_stack_kb` | `16` | main-thread stack of an app that declares none (`UNIX_APP_NEEDS`, `docs/new_app.md`) |
| `thread_stack_kb` | `4` | second-thread stack of an app that declares none; taken from the pool at `thread_create` |
| `default_heap_kb` | `8` | heap of an app that declares none (both ISAs) |
| `uos_threads_per_proc` | `2` | threads an app may create through the µOS++ API (ARM root), besides its main and second threads; their stacks come from its heap (`docs/psram_flash_apps_design.md`, "The µOS++ API for apps"). libtlb_smmu gets `MAX_PROC_SLOTS × (2 + this)` thread binds: 64, checked on bind |
| `sram_pool_kb_arm`, `sram_pool_kb_riscv` | `260`, `216` | the SRAM pool of each root: apps' heap and main-stack blocks (globals are in PSRAM `Cache Data`; on the ARM root a heap block that does not fit goes to the PSRAM heap area), second-thread stacks, and the `rx` / `tx` buffer. Smaller on RISC-V, which keeps the rest of RAM for its µOS++ heap |
| `guest_max_tasks` | `6` | mailbox task slots for guests on Core 1: allocated dynamically per guest process, independent of the process-slot index; 1 to 8 (the 1 KB mailbox) |
| `app_area_base`, `app_area_kb` | `"0x11080000"`, `512` | the PSRAM app area (inside PSRAM's free gap `0x11080000`–`0x110FFFFF`): its last 256 KB hold the globals of the apps cached in flash (`Cache Data`); the first 256 KB hold temporary streaming buffers (FAT cluster map, SCL sink/scratch, exidx scratch) |
| `app_area_align`, `app_area_blocks` | `32`, `96` | app-area block alignment, blocks in use at once |
| `lib_window_base`, `lib_window_kb`, `lib_area_kb` | `"0x11100000"`, `64`, `512` | the libraries' globals: a runtime bitmap of `lib_area_kb / lib_window_kb` windows (8 × 64 KB by default), allocated only when a process actually uses `.lib` files and freed at exit ([docs/libraries.md](docs/libraries.md)); the PSRAM heap area follows them |
| `psram_heap_kb` | `1024` | ARM root: the PSRAM where native/guest heaps grow when the SRAM pool is full, at `0x11180000`; the swap starts after it (5.5 MiB nominal, 1,400 usable 4 KB slots after the top 32 KiB bitmap). The RISC-V root keeps it as swap (6.5 MiB nominal, 1,656 usable slots) |
| `flash_base`, `flash_mb` | `"0x10000000"`, `16` | the flash |
| `app_store_base`, `app_store_mb` | `"0x10400000"`, `12` | the flash app store: the code cache and the data files (steps 3–5) |

The PSRAM swap tier is **5.5 MB on ARM / 6.5 MB on RISC-V** and the shared
SRAM arena **388 KB / 97 frames ARM** and **344 KB / 86 frames RISC-V**.
The first boot after a fresh image is slow while the flash store fills.
Section 6.6.1 says what each change costs and what checks it; exact
commands and expected output are in §7.5.1.

### 6.6.1 Changing a value: what is safe, what is not

**Who checks what.** Three checks run at build time; at run time `exec`
also performs OS-side admission (descriptor, SRAM pool, library window,
TLB space/binds, guest task) and returns a clear error
when a resource is short:

| When | What it refuses |
|---|---|
| configure (`cmake/os-config.cmake`) | a key missing or not a number; `frames_kb` not a multiple of 4 or above 2048 (`TLB_MAX_FRAMES` 512); `max_procs` outside 0..16; `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)` above 64 (libtlb_smmu's thread binds; 64 now); `default_stack_kb` or `thread_stack_kb` 0 or above 64; a pool not a multiple of 4, or smaller than `default_stack_kb + default_heap_kb + thread_stack_kb`; `guest_max_tasks` outside 1..8; `app_area_align` not a power of two, or below 8; `app_area_base` not aligned to it; an app area outside PSRAM's free gap `0x11080000`–`0x110FFFFF`, or under 320 KB (256 KB of it hold the cached apps' globals); `app_area_blocks` below 2; `lib_window_base` not `0x11100000`; `lib_window_kb` not a multiple of 4; `lib_area_kb` not a multiple of `lib_window_kb`, above 4096 or smaller than one window; `psram_heap_kb` not a multiple of 4; `lib_area_kb + psram_heap_kb` above 4096; an app store not 4 KB aligned or outside the flash |
| compile | the mailbox above 1 KB; fewer thread binds than `MAX_PROC_SLOTS × kMaxThreadsPerProc`; an app area under 320 KB; `guest_max_tasks` is decoupled from `max_procs` |
| link | ARM root: SRAM overflow (`region 'RAM' overflowed`). RISC-V root: less than 48 KB of µOS++ heap left. Both: the kernel image running into the app store |

**The SRAM budget.** The fixed costs are the SRAM arena (`frames_kb` + the
pool of the root: the TLB uses what the pool does not hold, at least
`frames_min_kb`) and the small `s_procs[16]` pointer table; descriptors
(~0.9 KB each), process blocks and library-window metadata are allocated at
run time, and descriptors come from the SRAM pool. The pool is shared at run
time: an app takes separate heap and main-stack blocks (its globals are in
PSRAM `Cache Data` or a library window/fixed VA). A second thread's stack is another block while that thread exists.
With the defaults an ARM app with PSRAM takes about 24 KB (8 KB heap + 16 KB
stack) plus its ~0.9 KB descriptor in the pool; without PSRAM `exec` refuses it.
`exec` refuses an app that does not fit, naming what it needs and the
largest free block. What is left with today's values (the `--all` build):

| Root | Spare SRAM | So |
|---|---|---|
| ARM | ~2.3 KB (2,328 B) spare above the boot stack (RAM ends at `0x2007C000`; current `.bss` ends `0x200716E8`, µOS++ heap `0x200716E8`–`0x200796E8` is 32 KB, boot stack `0x200796E8`–`0x2007B6E8` is 8 KB; `s_procs` is a 64 B pointer table and descriptors come from the pool) | small margin; the arena is 388 KB |
| RISC-V | the µOS++ heap is the rest of RAM between the boot stacks and `arm_sup`: 49,456 B (`0x2006DED0`–`0x2007A000`) with the 12 KB main-thread stack allocated from it; peak use over the `--all` self-test is 48,748 B, and the link refuses less than 48 KB | ~0.7 KB margin (peak to size) after the 12 KB main-thread stack |

The RISC-V heap is used at run time (µOS++, `new`). The ARM root runs
with 32 KB (its shell thread has a 16 KB stack from it); the RISC-V root
is tested with about 45 KB. Spend that margin with care.

**Key by key:**

| Key | Change freely? | What a change does |
|---|---|---|
| `frames_kb` | yes, within the SRAM budget | fewer frames: more VRAM pages swapped to PSRAM/SD (slower); more: less SRAM for the rest. The boot self-test, `mux.py --test` and `test-shell.py` follow the value (they check that all frames are free, `N/N`) |
| `max_procs` | yes, 0 to 16 | optional compatibility cap on concurrent processes; `0` (default) means the OS decides from runtime resources up to `MAX_PROC_SLOTS = 16`. Descriptors (~0.9 KB each) come from the SRAM pool on admission (freed on reap); each process also uses `2 + uos_threads_per_proc` thread binds from the 64-entry fixed port table (`TLB_MAX_THREAD_BINDS = 64`). More processes share the same pool and windows. The `--all` self-test spawns 12 concurrent `case` apps on both roots (`12 × 20.5 KB + descriptors` fits the 324/280 KB the pool can take down to the 64 KB TLB floor); above 8 apps run headless (8 mux channels), and guest apps are limited by `guest_max_tasks` (default 6, max 8) independently of `max_procs` |
| `default_stack_kb` | with care | the main-thread stack of every app that declares none, native or guest. The built-in apps are tested with 16 KB; a stack overflow is not caught at build time and can corrupt memory at run time |
| `thread_stack_kb` | with care | the second thread of a native app that declares none (`tpc-arm`, the two-thread tests); tested with 4 KB, same risk |
| `default_heap_kb` | with care | the starting heap of an app that declares none (both ISAs); it grows up to 7 extra native regions or 4 guest regions, and `new` / `malloc` fail only when the pool and PSRAM heap are full. The built-in apps are tested with 8 KB; `uosapi-arm.elf` declares none and checks growth |
| `uos_threads_per_proc` | yes, within the binds | configure checks `MAX_PROC_SLOTS × (2 + n) ≤ 64` (16 × 4 = 64 at the default 2). Each costs 24 B of SRAM per process and a thread bind; the threads' stacks come from the app's heap, 4 KB each unless the app asks for another size. Only 2 has been tested |
| `sram_pool_kb_arm`, `sram_pool_kb_riscv` | yes, within the SRAM budget | smaller: fewer apps at once. The seed limit no longer follows the pool (seeded files are up to the app store size; the linker still checks the kernel image fits below the store). ARM: bigger until the link overflows. RISC-V: every KB comes off the µOS++ heap |
| `guest_max_tasks` | yes, 1 to 8 | mailbox task slots for guests on Core 1, allocated dynamically independent of the process slot; each costs 116 B of mailbox and a few words in `rv_sup` / `arm_sup`. A guest `exec` without a free task fails cleanly |
| `app_area_base`, `app_area_kb` | yes, inside the gap, at least 320 KB | the last 256 KB are the cached apps' globals (`Cache Data`, fixed); the rest holds temporary blocks: a streaming link's buffers (from the SRAM pool when they do not fit), the symbol tables of the card's library files, `flash put`'s buffer and `sdbench`'s 64 KB block. App code is never here: it runs from flash. Below `0x11080000` are the L2 tables, from `0x11100000` the library windows: configure refuses both |
| `app_area_align` | yes, 8 or more | the alignment of every block, the cached apps' globals included: at least 8; 32 is safe. Bigger wastes up to that much per block |
| `app_area_blocks` | yes | temporary blocks in use at once (link buffers, library symbol tables, `sdbench`); keep at least `max_procs + 2`. When the table is full, a link buffer comes from the SRAM pool |
| `lib_window_base` | **no** | `0x11100000`, right above the app area's gap; configure refuses any other value |
| `lib_window_kb` | yes, a multiple of 4 | the globals (`.data`, `.bss`) of all the libraries one app uses, after a 528-byte header (`lib_hdr_t`: their `__unix_sys`, constructor/destructor arrays and unwind ranges). Too small: `exec` fails with "cache: 'APP': LIB: its globals (N B) do not fit in slot S's library window", then "exec: cannot run 'APP' from flash" |
| `lib_area_kb` | yes, a multiple of `lib_window_kb`, at most 4096 | number of dynamically allocated library windows = `lib_area_kb / lib_window_kb` (8 at default 512/64), used only by processes that actually link `.lib` files and freed at exit. Every KB comes off the PSRAM swap tier (`8 MB − 1 MB (L2 + app area) − lib_area_kb − psram_heap_root_kb`). The nominal swap string (`PSRAM_SWAP_MB_STR`) is generated by `cmake/os-config.cmake` from `TLB_PSRAM_SWAP_OFF` |
| `flash_base` | **no** | the hardware's XIP address |
| `flash_mb` | only to match the chip | 16 MB on this board. `free` and the flash writer (steps 3–5) use it; a value bigger than the chip would write past it. The build does not know the chip |
| `app_store_base`, `app_store_mb` | with care | must stay above the kernel image (the link checks it): the image ends at 2,555 KB (ARM, with the µOS++ export table) and 2,696 KB (RISC-V) with `--all` (66 apps and 44 libraries; `libc-riscv.lib` alone is 548 KB), and on the ARM root `rv_sup`'s flash part takes the 64 KB at `0x103F0000`, so the 4 MB base leaves room. The store is also the streaming target for code/exports and the source of library files; moving or shrinking it loses what is stored there: cached code is rebuilt at the next `exec`, data files are gone |

**What the file does not set.** These are fixed in the code and the
linker scripts, not in `os_config.json`: the PSRAM map (L2 tables
0–512 KB; the app area is 512 KB; the swap starts after the library windows
at 1.5 MB on RISC-V, or after the ARM 1 MB PSRAM heap at 2.5 MB on ARM), the SRAM reserved for the guest supervisors and
the mailbox (`0x2007A000` / `0x2007C000` up; `rv_sup`'s flash part at `0x103F0000`), the clock and SD options
(`-D`, Section 6.5), and the app ABI.

**After a change:** build both roots (`cmake --build --preset arm`,
`--preset riscv`), which runs the three checks, then the boot self-test
(`./shell.sh --root arm --all`: 456; `--root riscv`: 457, depending on flash-cache state) and `--test` on the board.

## 6.7 What a build leaves

| File | What |
|---|---|
| `build/<root>/*.elf` | the image to flash (`rp2350-unix-lite.elf` / `rp2350-unix-mixt-rv.elf`) |
| `build/<root>/*.map` | the linker map |
| `build/<root>/apps/*.ELF` | every built-in app |
| `build/<root>/apps/arm_sup.bin` / `rv_sup.bin` | the guest supervisor (a raw binary copied to Core 1's address; not an app) |
| `build/<root>/gen/seed_apps*.h` | the seed header |

`__FILE__` is relative to the project (`-fmacro-prefix-map`), so the flash
image is byte-identical whatever folder the project is in.

# 7. Flashing and running

## 7.1 `shell.sh`

```sh
./shell.sh --root arm --mux        # build + flash the ARM root, then the split-screen terminal
./shell.sh --root riscv --mux      # the same for the RISC-V root
./shell.sh --root arm              # plain terminal (full boot log)
./shell.sh --root riscv --pty      # Linux pseudo-terminals instead of split screen
./shell.sh --root arm --test       # build + flash (or reset), then the two board tests (Section 7.5)
./shell.sh --root arm --sdio       # SD over PIO0 4-bit SDIO (one USB power-cycle after SPI)
./shell.sh --root arm --spi        # SD over SPI1 (the default)
./shell.sh --root arm --flash      # flash even if the image did not change (else only an SWD reset)
./shell.sh --root arm --sd-mhz 25  # SD clock
./shell.sh --root arm --all        # with all apps on the SD card (default: none, Section 7.7)
./shell.sh --root arm --apps "hello-arm mat-arm" --app myapp-arm.elf   # some apps (Section 7.7)
./shell.sh --mux                   # attach to the running board, no build, no flash
./shell.sh --attach                # plain terminal on the running board
./shell.sh --test                  # the two board tests on the running board
./shell.sh --push FILE.elf         # copy a file to the SD card over UART0
./shell.sh --pull FILE [local]     # copy a file from the SD card to the PC
./shell.sh --cmd "ls"              # run one shell command, print the reply
./shell.sh --dev /dev/ttyACM1 ...  # serial port (default: /dev/serial/by-id/*XV-Link*, else another CMSIS-DAP probe)
```

## 7.2 What `./shell.sh --root <root>` does, in order

1. **Tools.** If `xpacks/.bin` lacks a compiler or OpenOCD, it runs
   `xpm install`. If OpenOCD is still missing, it stops.
2. **µOS++.** If `build/xpacks/@micro-os-plus/micro-os-plus-iii` is missing,
   it runs `scripts/clone-deps.sh` (clone + patches).
3. **Build:**
   `cmake --preset <root> -DSYS_KHZ=… -DSD_SPI_MHZ=… -DSD_PIO_SDIO=… -DINTERACTIVE_SHELL=ON -DAPPS=… -DEXTRA_APPS=…`,
   then `cmake --build --preset <root>`.
   **If the image is unchanged, the flash is skipped.** `shell.sh`
   keeps the root and a SHA-256 of the ELF it last flashed in
   `build/.flashed`. When the new build has the same root and the same
   hash, it prints `Image unchanged since the last flash ...: not flashing`,
   resets the board over SWD (the same rescue reset and `reset run`, without
   `program`), so it boots again and the boot self-test runs, and goes on
   to step 6. `--attach` builds nothing and does not reset: it joins the
   board as it runs. Every change that matters changes the ELF:
   sources, `--sdio` / `--sd-mhz`, `--all` / `--apps` / `--app`.
   `--flash` flashes anyway; use it when something else flashed the board
   since (`run.sh`, another tool, another copy of the project), because
   `build/.flashed` cannot know that. The file is written only after a
   verified flash.
4. **Rescue reset** with OpenOCD (`set RESCUE 1`). This brings the chip back
   to its boot ROM, whatever it was running, RISC-V included.
5. **Flash** with `xpacks/.bin/openocd`:
   - halt Core 0;
   - set `ARCHSEL = 0` (both cores Arm), and pulse the Core 1 reset;
   - `reset init`, then `program <ELF> verify`, then `reset run`.

   The boot ROM reads the image's `IMAGE_DEF` and starts it as Arm or as
   RISC-V. The result is judged by the `Verified OK` line, not by OpenOCD's
   exit code: after `reset run`, a RISC-V image takes the Arm debug port
   away, and OpenOCD then exits with 1 although the flash worked.
6. **Terminal.** It opens the serial port with `term.py`, `mux.py` (split
   screen) or `mux.py --pty`. These tools are in `tests/rp2350-unix-mixt/`.
   With `--test`, it runs the two board tests instead (Section 7.5).

## 7.3 After the flash

- **Boot self-test:** the board first runs its self-test, about 6 s, then
  prints `Interactive shell ready on UART0`. The number of checks depends on
  the apps in the image (Section 7.7):

  | Image | ARM root | RISC-V root |
  |---|---|---|
  | `--all` (66 apps + 44 libraries; `--test` implies it) | 471 pass / 0 fail / 1 skipped | 469 pass / 0 fail / 4 skipped (the skipped ones: the PSRAM heap/fallback, which the RISC-V root doesn't have, and the flash-cache hit on the first boot) |

  The same counts on µOS++ 8.1, this tree (PiZero, 30 December 2026).

  Each app or library file adds one install check. Each of the 20 library
  test apps (10 per ISA, `docs/libraries.md`; on both roots, the other
  ISA's as guests) has 3 checks per run; `sa`, `sb`, `cb`, `shx` and `nl`
  run twice (the second time from what the first linked into flash), skipped when the app or one of its `.lib` files
  (a guest's math: `m-ISA.lib`) is not in the image. The 2 CPPDEMO checks and the 2 CPPEH
  checks are skipped when the `.ELF` file is not in the image; so are the
  4 UOSAPI checks of the ARM root (the app; the OS heap unchanged and no
  thread left after it), which the RISC-V root does not have; on the
  RISC-V root they run as ARM guests on Core 1, with `arm_sup`'s C++
  runtime. The 2 OPER checks (`spawn oper-arm.elf oper-riscv.elf`,
  one native and one guest) need both files. The microSD swap check needs a VMEM app to have run
  (the "3-app spawn" or "4-app mix" group); without one it is skipped.
- **Prompt:** with `--mux`, `mux.py` waits for the idle prompt, then switches
  the line to framed mode. The prompt shows the root: `rp2350-arm:/#` or
  `rp2350-riscv:/#`.
- **Running the two solvers together**, each in its own window:

```
rp2350-arm:/# spawn mat-arm.elf mat-riscv.elf
rp2350-arm:/# wait
```

  One solver runs natively. The other runs as a guest on Core 1, which
  switches ISA for it.
- **`wait`** blocks until every running app has finished. It reaps each one
  with a `done [pid=… cpus=… asid=…] NAME (exit 0x…)` line. Ctrl-C asks
  every app to stop: the apps that check `should_stop()` end, and `wait`
  reaps them. Without `wait`, finished apps are reaped later by `ps`,
  `free`, or the next `exec` / `spawn`.
  - **Input is lost meanwhile:** while `wait` runs, it reads the UART
    directly to catch Ctrl-C, so keyboard input to an app window is lost.
- **Close other terminals first:** close any other program that has the
  serial port open before `--mux` or `--pty`. Two readers split the bytes
  between them.

## 7.4 A new app without reflashing

`docs/new_app.md` (and `.pdf`) goes through it step by step: the rules for
apps, building on its own with `make`, checking the binary, the three ways
onto the SD card, and running it. It uses three example apps in
`tests/rp2350-unix-mixt/`: OPER (`oper/`, the smallest, C++), TPC (`tpc/`,
two threads) and TPC-SPLIT (`tpc-split/`, two apps over shared memory).
A fourth one, CALC (`calc/`, ARM only, FPU sum over 8 MB of virtual memory),
has a Makefile of the same kind.
**Apps are `.ELF` files:** a relocatable ELF object (`gcc ... -r`),
loaded by SCL's `scl::reloc` in the OS. A C app is a normal program,
`int main (int argc, char** argv)` with `printf`, `mmap`, `getpid`, ...
from **libunix** (`tests/rp2350-unix-lite/libunix/`, `new_app.md` §4);
`exec myapp-arm.elf a b c` passes the arguments. A C++ app may also use global
objects with constructors and destructors, `new` / `delete`, virtual
functions, exceptions and RTTI: CPPDEMO (`cppdemo/`) and CPPEH (`cppeh/`),
in `new_app.md` §12. They are ARM apps and run on both roots (natively on
the ARM root, as guests on the RISC-V root). The design is in
`docs/cpp_apps_design.md`, the four ARM/RISC-V cases and the limits in
`docs/elf_combinations.md`. On the ARM root a native app may also use
µOS++ itself: threads, mutexes, semaphores, queues, timers, its C API.
UOSAPI (`uosapi/`) is the example; it is built with `ARM_UOS_APP_FLAGS`
from `elf-app.mk`. The threads it creates belong to its process, and
what it leaves is cleaned up when it ends (`docs/psram_flash_apps_design.md`,
"The µOS++ API for apps"). The same C source also builds as a RISC-V
`.ELF` (`oper-riscv.elf`, ...): `tests/rp2350-unix-mixt/elf-app.mk` holds
the flags of both ISAs.
In short:

1. Build the `.ELF` on its own: copy `tests/rp2350-unix-mixt/calc/` (source +
   `Makefile`) and run `make` there.
2. Copy it to the board with `./shell.sh --push myapp-arm.elf` (Section 7.6).
3. Run `exec myapp-arm.elf` (with arguments if you like) or `spawn myapp-arm.elf`
   in the shell.

To put the app into the firmware instead, so it is on the card after every
boot: `./shell.sh --root arm --app myapp-arm.elf` (Section 7.7). To make it a
built-in app compiled from source, add its source to `BUILTIN_APPS` in
`cmake/guest-apps.cmake`. `main.cpp` needs no change.

## 7.5 Board tests: `--test`

```sh
./shell.sh --root arm --test       # build + flash the ARM root, then test it
./shell.sh --root riscv --test     # the same for the RISC-V root
./shell.sh --test                  # test the board that is already running
```

`--test` runs two automated tests over the serial line, one after the other.
The result is printed as `[PASS]` / `[FAIL]` lines per check, then a summary.
`shell.sh` exits with 0 only if both pass.

| Order | Test | What it checks |
|---|---|---|
| 1 | `mux.py --test` | It waits for the idle prompt (after a flash or a reset, the boot self-test runs first), then switches to framed mode (`mux on`). It checks that `exec` of the two-thread app returns at once, that `ps` and `kill` work (`cpus=0+1`), and that three apps at once (`spawn hello-arm.elf vmem-arm.elf <smp>`) each open and close a window. It also checks the cross-ISA shared-memory ring of `prod-arm.elf` / `cons-arm.elf` on `ipc0`, and `shm rm`. It checks that the headless `quiet-arm.elf` opens no window and writes `/XXX.TXT`, then the keyboard input of a window (`case-arm.elf`), and that `free` shows all frames free (`N/N`: 97/97 on ARM, 86/86 on RISC-V) and 0 SD errors. At the end it switches back with `mux off`. |
| 2 | `test-shell.py` | Plain mode. It checks the shell commands: `help`, `uname`, `echo`, `ls`, then `write` / `cat` / `rm` on FAT32. Then the apps: `exec hello-arm.elf` and `wait` (exit `0x100` + ASID, `/HELLO.LOG`), `kill <smp>` (both cores), `spawn prod-arm.elf cons-arm.elf` with `shm` and `kill`, three apps with `kill all`. It also runs the portable C++ ARM-producer / RISC-V-consumer shared-memory loop example (`shm_cpp_prod-arm.elf` + `shm_cpp_cons-riscv.elf`, exits on `'x'` or `kill`) and its short-timeout reply, then `vtest` (16 MiB `new[]` / `delete[]` + 16 MiB `.vram_bss`), `ps`, `free`, an unknown command, and line editing (backspace, Left arrow, Up-arrow history). It also runs the 14 shared-library/multi-library test apps (`sa`, `sb`, `sh`, `cb`, `shx`, `myl`, `pc` for both ISAs) and spawns two different apps concurrently (`cb` + `shx`) on the same fixed-VA `shc` entry for both ISAs; `--mat` additionally runs `mat-arm.elf`, `mat-riscv.elf` and the native-root `smp_mat_cpp_*.elf` solver (slow). |

Both tests use the ARM apps `hello-arm vmem-arm prod-arm cons-arm quiet-arm case-arm`, and the
two-thread app `<smp>` native to the root: `smp-arm.elf` on the ARM root,
`smp-riscv.elf` on the RISC-V root (a guest on Core 1 gets no threads). The
scripts choose it from the prompt. With `--root`, `--test` therefore
implies `--all` (Section 7.7). Without
`--root`, those apps must already be on the card.

`mux.py --test` runs first because it waits for the end of the boot, and it
leaves the shell in plain mode, which is what `test-shell.py` expects. Like
`--mux`, the tests need the serial port for themselves: close any other
terminal first. Each script can also be run alone:

```sh
tests/rp2350-unix-mixt/mux.py --test /dev/ttyACM0
tests/rp2350-unix-mixt/test-shell.py /dev/ttyACM0
```

## 7.6 Files without reflashing

```sh
./shell.sh --push myapp-arm.elf [NAME]   # PC -> SD card (FAT32)
./shell.sh --pull NAME [local]       # SD card -> PC
./shell.sh --cmd "ls"                # one shell command, print the reply
```

`xfer.py` (in `tests/rp2350-unix-mixt/`) uses two shell commands of the
board:
- **push:** `rx NAME SIZE`. It sends the file in 64-byte chunks, each with a
  CRC32 and ACK/NAK retry. The board checks a CRC32 of the whole file before
  it writes it to FAT32.
- **pull:** `tx NAME`, the same way back.
- **cmd:** runs one shell command and prints the reply.

The OS keeps running meanwhile: a pushed app can be run with `exec` at once.

There are three ways to get a file onto the board:

| Way | Reflash? | Notes |
|---|---|---|
| `xfer.py push` (`./shell.sh --push FILE [NAME]`) | no | over the serial line; the card stays in the board; at most the largest free block of the board's SRAM pool per file (`rx` borrows it; `xfer.py` stops above 216 KB = 221,184 B, the smaller root's configured pool) |
| SD card in a PC card reader | no | partition 1 is ordinary FAT32: copy the files, put the card back, reset the board; no size limit |
| built into the firmware (`./shell.sh --root … --app FILE`, Section 7.7) | yes | the way `hello-arm.elf` … `mat-riscv.elf` get there |

Rules for files on the card:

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

## 7.7 Choosing the apps on the SD card: `--all`, `--apps`, `--app`

**By default, `shell.sh` puts no app on the SD card.** An app gets there
only when you ask for it: with `--push` (copied once over the serial line,
no reflash, Section 7.6), or with one of these options at flash time. They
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
  `tsnd-riscv.elf`, `trcv-riscv.elf`), and the C++ apps CPPDEMO and CPPEH
  (`cppdemo-arm.elf`, `cppeh-arm.elf`: native on the ARM root, guests with `arm_sup`'s C++ runtime on the RISC-V root), `uosapi-arm.elf` (the µOS++ API: ARM root only; on the RISC-V root it is installed but refused at `exec`), FMAP (`fmap-arm.elf`, `fmap-riscv.elf`: the flash data file calls), BIG (`big-arm.elf`, `big-riscv.elf`: a big app) and BIGCPP (`bigcpp-arm.elf`, `bigcpp-riscv.elf` with `bcsha`, `bclz`, `bcmath`: a C++ app with shared libraries): 38 apps in all, plus the 22 library test apps and 38 `.lib` fixtures. `shell.sh`
  runs `make` in `tests/rp2350-unix-mixt/calc/`, `oper/`, `tpc/`,
  `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `big/` and `bigcpp/` first, then adds their `.ELF` files as with `--app`. The optional `huge/` fixture (>300 KB code, >500 KB file) is built with `make -C tests/rp2350-unix-mixt/huge` and added with `--app`; it is not in `--all`. Combined with `--app`, a file of the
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

## 7.8 Limits of streamed loading

Streaming removes the 256 KB code-staging limit for cached apps, but not
every limit:

- **SCL patch 0007 limits:** `MAX_SECTIONS = 64`, `MAX_SET = 16` (app + at
  most 15 libraries); code must stream into one contiguous final range in
  ascending run-address order (the sorted `.ARM.exidx` is appended at its
  end; no scatter/back-patch); the caller supplies relocation `scratch`
  (≥32 B), `exidx` scratch (8 B per entry, 4-byte aligned) and RAM for
  writable data. The loader is freestanding (no heap), applies only
  supported non-PIC ARM/RISC-V relocations (no GOT/TLS), and does not
  register unwind tables, run constructors or commit/roll back store
  metadata. Sources are random-access `byte_source`s (FAT with one sector
  cache, or a flash-XIP memory view) and must stay valid for later
  symbol/section queries. Loads are serialized.
- **Flash only:** an app runs only from the flash app store. An app that
  cannot be placed there (no room even after dropping copies that are not
  running, no PSRAM for its globals) is refused by `exec` with the reason.
- **RAM still needed:** globals, heap, stacks, FAT cache, SCL sink/scratch
  and exidx workspace still consume SRAM/PSRAM. Current defaults: SRAM
  arena 388/344 KB (97/86 frames), pool max 324/280 KB (64 KB TLB floor),
  first 256 KB of the app area for temporary link workspace, fixed 256 KB `Cache
  Data`, up to 8 dynamically allocated 64 KB library windows
  (`lib_area_kb / lib_window_kb`; 8 by default), OS-decided process
  admission up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` default; guest
  mailbox max 8, 8 app terminals).
- **Store and seeding limits:** 12 MB app store shared by code, data files
  and scratch; 256 × 64 B slots per 16 KB directory copy including the
  superblock (255 usable entries; two copies), 4 KB extents; at
  most 48 cached app entries in PSRAM; one flash copy per running instance
  of an app; seeded `.lib` ≤ 1 MB; seeded app ≤ 12 MB (kernel must fit below
  the store); `xfer.py --push` ≤ 216 KB (221,184 B), and a free pool block
  may be smaller.
- **Flash/code costs:** cache misses erase/program flash and park Core 1
  per XIP-off sector (up to ~81 ms erase; typed UART can be lost); cached
  code runs XIP from flash (slower on XIP-cache miss than SRAM) and cannot
  run from VRAM.
- **Validation:** reduced `huge` fixtures passed host and ARM board tests; the
  RISC-V board was confirmed working with the final streaming fix (user report),
  with a slow boot self-test/full test run.

# 8. Folder layout

```
package.json                pinned xPack tools  ->  xpacks/.bin  (xpm install)
CMakeLists.txt              options, µOS++ packages, the OS image
CMakePresets.json           presets arm / riscv  ->  build/arm, build/riscv
cmake/toolchains/           arm-none-eabi-gcc.cmake, riscv-none-elf-gcc.cmake (from the µOS++ tests)
cmake/board-rp2350-*.cmake  micro-os-plus::board of each root
cmake/guest-apps.cmake      apps, solvers, rv_sup / arm_sup, seed header
cmake/seed-apps.py          writes seed_apps*.h
cmake/os-config.cmake       os_config.json -> gen/os_config.h (Section 6.6)
os_config.json              the OS constants: processes, SRAM pool, stacks, frames, app area, flash
scripts/clone-deps.sh       clone + patch procedure (µOS++ and SCL)
scripts/generate-psram.sh   the whole project for the PiZero from GitHub, every command logged (--flash arm|riscv: flash, then the shell)
scripts/format-sdcard.sh    prepares the SD card (FAT32 + 1 GB swap)
patches/                    kernel, ports: applied at each build, except merged/; SCL, elf32, merged/: history (patches/README.md):
patches/micro-os-plus-iii/  the µOS++ patches: 0007-0009 applied, merged/ (0001-0006) history
patches/micro-os-plus-iii-riscv/  the RISC-V port patches (apps in U-mode, stack guard)
patches/SCL-shared-new/     the SCL patches (reloc: load_no_init, module::used, RISC-V,
                            split code/data areas, module sets, ext_first,
                            streamed measure/load_split_set_stream_no_init)
patches/elf32_read_parse-new/  the common-elf-reader patch (THM_JUMP24)
tlb_smmu/                   libtlb_smmu (include/, src/, CMakeLists.txt)
tests/rp2350-unix-lite/     main.cpp (the OS, both roots), fat32, unix_abi.h, unix.ld,
                            libunix/, apps/ (app_elf.ld), apps_rv/, rv_sup/
tests/rp2350-unix-mixt/     elf-app.mk, arm_sup/, shared/, solver/, shm_cpp/, calc/, oper/, tpc/, tpc-split/, cppdemo/, cppeh/,
                            uosapi/, fmap/, big/, bigcpp/, huge/, libs/, host/,
                            root-rv/ (unix_rv.ld, include/),
                            mux.py, xfer.py, term.py, test-shell.py
shell.sh                    build + flash + terminal / board tests
README.md, README.pdf       this document
summary.md, summary.pdf     TLB/SMMU/shared-app/build/run summary
patches.md, patches.pdf     the former local patches to µOS++, SCL and common-elf-reader (upstream since 30 Dec 2026): why, when, how
PIC.md, scl-static.md, scl-tlb-smmu-synt.md, example.md, execution_steps.md  shared-code analysis (PIC, SCL::static vs SCL::reloc), the SCL/TLB/SMMU synthesis and worked examples
docs/                       ABSTRACT, ABSTRACT_explained, TLB-SMMU-MIXT, new_app,
                            cpp_apps_design, elf_combinations, psram_flash_apps_design,
                            libraries, dynamic_design, big_code_and_data, figures/
                            (+ PDFs, build-pdf.sh)
xpacks/                     (not in git) the linked tools
build/xpacks/               (not in git) the µOS++ and SCL clones
build/arm, build/riscv      (not in git) the two builds
```

## 8.1 `tests/rp2350-unix-lite/`: the OS, despite the name

The folder holds **the OS itself**, not an old test. It is the "lite" part
of the original tree (`mmu/tlb_smmu/tests/rp2350-unix-lite`), on which
RP2350-UnixMixt was built, copied with its original name. The build cannot
work without it:

| File / folder | Used by | What it is |
|---|---|---|
| `main.cpp` | `CMakeLists.txt` (both roots) | the OS: shell, process table and SRAM pool, system calls (`g_unix_api`), Core 1 switching, boot self-test |
| `fat32.cpp`, `fat32.h` | `CMakeLists.txt` | the FAT32 driver for SD partition 1 |
| `unix.ld` | `CMakeLists.txt` (ARM root) | the linker script of the ARM root (the RISC-V root uses `tests/rp2350-unix-mixt/root-rv/unix_rv.ld`) |
| `unix_abi.h` | the OS, libunix, the supervisors | the app ABI: the `unix_api_t` table and the argument block |
| `libunix/` | `cmake/guest-apps.cmake`, the example Makefiles (`elf-app.mk`) | the C library of the apps, for both ISAs: `crt0` (`main (argc, argv)`), `printf`, strings, the calls into the OS |
| `apps/*.c`, `apps/ipc_ring.h`, `apps/app_elf.ld` | `cmake/guest-apps.cmake`, the example Makefiles (`app_elf.ld`) | the 7 built-in ARM apps and the `.ELF` app linker script (both ISAs) |
| `apps_rv/*.c` | `cmake/guest-apps.cmake` | the 7 built-in RISC-V apps |
| `rv_sup/` | `cmake/guest-apps.cmake` (ARM root) | the RISC-V guest supervisor (`rv_sup.c`, `rv_entry.S`, `rv_sup.ld`); `rv_bridge.h` gives the mailbox |

The original tree also had `apps/calc.c`, an ARM FPU demo app that was
never part of the normal build (only an optional `make app-calc` target).
It is now an example of its own, `tests/rp2350-unix-mixt/calc/`, with a
`Makefile` like the others.

The example apps in `tests/rp2350-unix-mixt/` (`calc/`, `oper/`, `tpc/`,
`tpc-split/`, `cppdemo/`, `cppeh/`) use this folder as their `SDK`
(`make SDK=...`), through `elf-app.mk`: libunix, `unix_abi.h` and
`apps/app_elf.ld`. The ARM image
also keeps the name: `build/arm/rp2350-unix-lite.elf`.

# 9. Differences from the Makefile build in `mmu/tlb_smmu/tests/` (old `mmu` tree)

| | Makefile build | This build |
|---|---|---|
| Kernel and ports | local copies (Desktop), the cortexm and rp2xxx copies via xpacks symlinks | dan-maio's branches, cloned, and the local patches |
| Board files | Desktop kernel, and the old riscv `test/boards/pico2` | the dan-maio kernel's `tests/platforms/cortexm-pico2`, `riscv-pico2` (the Arm ones identical; on RISC-V, `clocks.cpp` and `uart.hpp` are newer) |
| RISC-V `__ARM_EABI__` workaround | `-D__ARM_EABI__` + `riscv-eabi-compat.h` | not needed: the kernel sets `OS_BARE_METAL` for RISC-V |
| `libtlb_smmu` | `libtlb_smmu.a` / `libtlb_smmu_rv.a`, `--whole-archive` | INTERFACE target, compiled into the image; placed in SRAM by object path |
| Tools | absolute paths in the Makefiles and `shell.sh` | xPacks of `package.json`, in `xpacks/.bin` |
| Build folders | one per clock / SD mode (`build-arm-interactive-250000-spi42`, ...) | one per root; the options reconfigure it |
| Apps | the original tree's own format | `.ELF` relocatable objects, loaded by `scl::reloc` (Section 6.4) |

# 10. When something goes wrong

| Message | Cause | Fix |
|---|---|---|
| `xpacks/.bin/... is missing: run 'xpm install' first.` | tools not installed | `xpm install` |
| `The compiler is ..., not the xPack in .../xpacks/.bin` | an old build folder, or no preset | `cmake --fresh --preset <root>` |
| `... micro-os-plus-iii is missing: run scripts/clone-deps.sh first.` | µOS++ not cloned | `scripts/clone-deps.sh` |
| `WARNING: ... is not built on the pinned commit` | a clone of other commits (e.g. cortex-m33-pico2's `smp` branches) | delete `build/xpacks` and build again |
| `ERROR: the patches in ... do not apply` | a patch in `patches/` changed or added that does not fit the pinned commit | fix the patch (`patches.md`, Section 2), or delete `build/xpacks` if one was changed in place |
| `ERROR: OpenOCD not found` | `xpm install` failed, or a wrong `OPENOCD` | `xpm install`; unset `OPENOCD` |
| `ERROR: flashing failed` + OpenOCD log | probe not connected, or the chip is locked up | check the cable; a rescue reset is part of the next attempt |
| `--mux`: `board did not respond` | another program has the serial port open | close it and try again |

The full handbook of the OS (shell, terminals, OpenOCD, writing apps) is
`docs/TLB-SMMU-MIXT.md`. The overview is `docs/ABSTRACT.md`.
