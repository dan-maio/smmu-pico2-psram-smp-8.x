---
title: "Writing a new app for RP2350-UnixMixt"
subtitle: "Step by step: oper-arm (add/prod templates, C++), tpc-arm (producer/consumer between two threads), TPC-SPLIT (sender/receiver between two apps), calc-arm, and C++ with new and exceptions; each a normal C/C++ program with main (argc, argv), built on its own as an .ELF file for ARM and RISC-V and put on the SD card"
date: "22 December 2026"
---

# 1. What we build

An app is a program the shell loads from the SD card and runs with `exec`
or `spawn`. It is not part of the OS: you build it on its own, put the file
on the SD card's FAT32 partition, and run it. No reflash is needed.

An app is written as a **normal C or C++ program**:

```c
#include "unix.h"

int
main (int argc, char** argv)
{
  printf ("hello from %s, %d argument(s)\n", argv[0], argc - 1);
  return 0;
}
```

and built into an **`.ELF` file**: the compiler's relocatable object
(`gcc -r`). The OS loads it with SCL's `scl::reloc` loader: it links the
code into the flash app store, places the data in RAM, and starts
`main`. The same source builds for both ISAs of the RP2350:

| File | ISA | Floats | Runs |
|---|---|---|---|
| `name-arm.elf` | ARM Cortex-M33 | on the FPU | natively on the ARM root, as a guest on Core 1 of the RISC-V root |
| `name-riscv.elf` | Hazard3 RISC-V | in libgcc (no FPU) | natively on the RISC-V root, as a guest on Core 1 of the ARM root |

The shell tells them apart by the file, not by the name: the ELF header
says ARM or RISC-V, and an app of the root's ISA runs natively, the other
one as a guest.

This guide builds the examples of `tests/rp2350-unix-mixt/`, from the
simplest to the most involved:

| Example | Apps | What it shows | Section |
|---|---|---|---|
| **OPER** (C++) | `oper-arm.elf`, `oper-riscv.elf` | the smallest app: `add()` and `prod()` templates for `int` and `float`; ARM hard float vs RISC-V soft float | 3 |
| **TPC** (C) | `tpc-arm.elf`, `tpc-riscv.elf` | two threads of one process: producer/consumer through a mailbox | 5, 8 |
| **TPC-SPLIT** (C) | `tsnd-arm.elf`, `trcv-arm.elf`, `tsnd-riscv.elf`, `trcv-riscv.elf` | two processes, any ISA pair: ping-pong through two mailboxes in shared memory | 10 |
| **CALC** (C) | `calc-arm.elf` | ARM build only (runs on both roots): a float sum on the FPU over 8 MB of virtual memory | 11 |
| **CPPDEMO**, **CPPEH** (C++) | `cppdemo-arm.elf`, `cppeh-arm.elf` | ARM build only (runs on both roots): global objects, `new` / `delete`, virtual functions; exceptions and RTTI | 12 |

```
tests/rp2350-unix-mixt/
  elf-app.mk   the flags every app Makefile here includes
  oper/        oper.cpp, Makefile        (oper-arm.elf, oper-riscv.elf)
  tpc/         tpc.c, Makefile           (tpc-arm.elf, tpc-riscv.elf)
  tpc-split/   tpc_split.c, Makefile     (tsnd-arm.elf, trcv-arm.elf, tsnd-riscv.elf, trcv-riscv.elf)
  calc/        calc.c, Makefile          (calc-arm.elf)
  cppdemo/     cppdemo.cpp, Makefile     (cppdemo-arm.elf)
  cppeh/       cppeh.cpp, Makefile       (cppeh-arm.elf)
  solver/      mat_arm.c, mat_rv.c, mat_common.h, smp_mat_cpp.cpp
               (mat-arm.elf, mat-riscv.elf, smp_mat_cpp_arm.elf, smp_mat_cpp_rv.elf:
                built-in, by CMake; the C++ solver builds both ISAs from one source)
  shm_cpp/     shm_cpp.h, prod.cpp, cons.cpp
               (shm_cpp_prod-arm.elf, shm_cpp_cons-riscv.elf: C++ SHM producer/consumer
                loop; exits on 'x' sent or received)
tests/rp2350-unix-lite/libunix/          the C library of the apps (Section 4)
```

The 20 built-in apps (`tests/rp2350-unix-lite/apps/`, `apps_rv/`,
`tests/rp2350-unix-mixt/solver/` and `shm_cpp/`, built by CMake) are `.ELF`
apps the same way: every app is an `.ELF`.

All commands below run from the project folder `cortex-m33-pico2/`,
unless a step says otherwise.

Code and libraries run only from flash: app and `.lib` files stay on the
SD card until `exec` links them into the flash app store (Section 7.1,
`big_code_and_data.md`). See `dynamic_design.md` §5.3. OS-decided dynamic process admission is
implemented up to `MAX_PROC_SLOTS = 16`; `max_procs` is an optional cap,
default `0` (no cap).

# 2. The rules every app follows

| Rule | Why |
|---|---|
| `int main (int argc, char** argv)`, with `#include "unix.h"` (libunix) | libunix's start code (`crt0`) is what the loader calls; it calls `main` |
| A relocatable object: `gcc -r` with `app_elf.ld` (the flags of `elf-app.mk`) | the OS places it at an address it knows only at run time, and links it there |
| Plain code: `-fno-pic`; on ARM `-mlong-calls`; on RISC-V `-mcmodel=medany -mno-relax -msmall-data-limit=0` | the loader writes the real addresses into the code; RISC-V code must reach everything PC-relative, and the loader does not relax |
| No C library (`-ffreestanding -nostdlib`): libunix gives `printf`, the string functions and the calls into the OS | there is no newlib on the board for apps |
| Global and static variables are fine | `.data` and `.bss` live in the PSRAM `Cache Data` block for cached apps, a library window or fixed-VA VRAM for shared library data; see the memory row below |
| C or C++, on both ISAs: global objects, `new` / `delete`, exceptions and RTTI when the app is built for them | the C++ runtime (`new`, `__cxa_*`, the unwinder) is not in the app: it is in each root's OS for native apps, in `arm_sup` / `rv_sup` for guests (Section 12) |
| With PSRAM and the flash cache: the app file is opened as a FAT stream source and its code is streamed directly into a flash extent (`measure_split_set_no_init` / `load_split_set_stream_no_init`), so file and linked code are not limited by the 256 KB PSRAM code part; globals live in a PSRAM `Cache Data` block (or library window/fixed VA for shared units), and heap + main stack are dynamic SRAM pool blocks (pool up to 324 KB ARM, 280 KB RISC-V; ARM heap may grow into the 1 MB PSRAM heap area). Code runs only from flash: without the app store (no PSRAM) `exec` refuses apps. Seeded files: up to the 12 MB app store; pushed files: 216 KB (221,184 B, `xfer.py` buffers in the pool) | `exec` opens the FAT source, measures/link-streams to flash on a cache miss, and places writable sections in RAM (Section 7) |
| Stack 16 KB, heap 8 KB, second-thread stack 4 KB, unless the app declares other sizes with `UNIX_APP_NEEDS` (Section 13) | `exec` sizes the app's heap/stack pool blocks from the declaration |
| A file name `name-arm.elf` / `name-riscv.elf` (at most 63 characters; with libraries `name-lib1-lib2-arm.elf`), e.g. `tpc-riscv.elf` | the convention for every app (`libraries.md`); the board's FAT32 code reads long names in the root folder |
| Check `sys_should_stop()` in long loops | that is how `kill` and Ctrl-C stop an app |
| Runs with full privilege, unless started with `exec -u` or declared with `UNIX_APP_NEEDS (.flags = UNIX_NEEDS_USER)` (native apps) | in user mode only its own memory can be used; `malloc`/`new` and a second thread work; on the ARM root also C++ exceptions and the µOS++ API, except timers (`TLB-SMMU-MIXT.md`, 6.4) |
| **Portable to host Linux:** guard `unix.h` / `unix_abi.h` with `#ifdef __linux__` and include `tests/rp2350-unix-mixt/host/unix_host.h` on Linux; guard `UNIX_APP_NEEDS`; keep target-only behavior in small `#ifdef __linux__` blocks | every app and library must also build and run on the Linux host (`make -C tests/rp2350-unix-mixt/host test`; Section 2.1) |

**Threads exist only for apps of the root's ISA.** A guest app runs on
Core 1 under the guest supervisor (`rv_sup` or `arm_sup`), where
`sys_thread_create()` returns `-1`. A portable app must check for this, as
TPC does.

## 2.1 Host-Linux portability (every app and library)

All app and library sources in this project must also **build and run on a
hosted Linux machine**. This catches logic errors before board tests and
keeps the code independent of RP2350-only headers. The pattern is:

```c
#ifdef __linux__
#include "../host/unix_host.h"
#else
#include "unix.h"
#endif

#ifndef __linux__
UNIX_APP_NEEDS (.stack = 8192, .heap = 512, .thread_stack = 8192);
#endif
```

Shared headers must use the same guard for UnixLite-only includes (for
example `solver/mat_common.h`):

```c
#ifndef __linux__
#include "../../rp2350-unix-lite/unix_abi.h"
#else
#include <stdint.h>
#endif
```

Keep target-specific behavior in clearly marked blocks or helpers, e.g.
`fmap.c` skips flash address-window checks on Linux via
`#ifdef __linux__`; `uosapi.cpp` keeps the native ARM µOS++ API code under
`#ifndef __linux__` and runs equivalent `std::thread`/`std::mutex` checks on
Linux; `libs/libc/sys.c` keeps the newlib syscall shim under
`#ifndef __linux__` (the host uses its system libc). `host/unix_host.h`
provides the libunix surface on Linux (`sys_thread_create/join`, POSIX
shared memory, atomic add, `sys_vread/vwrite`, flat files, `SIGTERM` stop,
host `mmap` handling `MAP_FIXED` as a hint).

Build and run the complete host gate with:

```sh
make -C tests/rp2350-unix-mixt/host          # build all apps + .so fixtures + test apps
make -C tests/rp2350-unix-mixt/host test     # run all host tests
```

See `tests/rp2350-unix-mixt/host/README.md` for the shim details. Do not
replace the board `make`/CMake builds: the host build is an additional
portability gate.

## 2.2 Build categories and host apps

The project has several distinct build categories; only the first is
compiled into the firmware by CMake:

| Category | Source | Built by | Output location | When on the SD card |
|---|---|---|---|---|
| **Built-in apps** | `tests/rp2350-unix-lite/apps/`, `apps_rv/`, `solver/`, `shm_cpp/` | CMake `cmake/guest-apps.cmake` (`BUILTIN_APPS`) | `build/<root>/apps/<name>.ELF` (+ `.elf.full`) | With `APPS` / `--apps` / `--all`; embedded in firmware and seeded at every boot |
| **Standalone examples** | `calc/`, `oper/`, `tpc/`, `tpc-split/`, `cppdemo/`, `cppeh/`, `uosapi/`, `fmap/`, `big/`, `bigcpp/` | Each folder's `Makefile` | Inside the source folder (`*.elf`, `*.lib`) | Only via `--all` (`EXTRA_APPS`) or `--push` |
| **Library fixtures/test apps** | `libs/` | `libs/Makefile` | Inside `libs/` (`*-arm.lib`, `*-riscv.lib`, `*.elf`) | Only via `--all` or `--push` |
| **Host apps & libraries** | The same app/library sources + `host/` | `make -C tests/rp2350-unix-mixt/host` | `build/host/bin/`, `build/host/lib/` | Never; Linux-only portability gate |
| **Board tests** | `mux.py --test`, `test-shell.py` | Python on the PC | Talk to the board over UART0 | N/A |
| **Host tests** | `host/run_host_tests.py` + `host/unix_host.h` | `make -C tests/rp2350-unix-mixt/host test` | `build/host/run/` | N/A |

**Host apps** are recompiled from the same C/C++ sources as ordinary Linux
executables/shared libraries using the `host/unix_host.h` shim under
`#ifdef __linux__`, not target `.ELF` files. The shim provides POSIX
threads, `mmap`/`malloc`, POSIX shared memory, flat files, signal-driven
`sys_should_stop`, atomics, and the `sys_*` helpers; it is a portability gate,
not an RP2350/MMU emulator. Target `.ELF` binaries cannot run directly on
Linux — only the host binaries in `build/host/` do.

The portable C++ shared-memory example lives in `shm_cpp/`:
`prod.cpp` (ARM producer) and `cons.cpp` (RISC-V consumer) share
`shm_cpp.h`; they exchange requests in a loop and the consumer replies
`ok, received` or, after its short receive timeout, `!ok, not received`.
The loop exits when `'x'` is sent or received on either side (or on
`kill`). Both are CMake built-ins (`shm_cpp_prod-arm.elf`,
`shm_cpp_cons-riscv.elf`) and host-gate tests.

# 3. First example: OPER, add() and prod() templates (C++)

OPER is the smallest app: two function templates, used for `int` and for
`float`, and four lines of output. Its point is the float code: on ARM a
float addition is one FPU instruction, on RISC-V (Hazard3 has no FPU) it is
a call into libgcc.

## 3.1 The source, `tests/rp2350-unix-mixt/oper/oper.cpp`

```cpp
#include "unix.h"

#ifdef __riscv
#define TAG "[OPER-RV] "
#else
#define TAG "[OPER] "
#endif

template <typename T> T add  (T a, T b) { return a + b; }
template <typename T> T prod (T a, T b) { return a * b; }

int
main ()
{
  // volatile: computed on the board, not by the compiler at build time.
  volatile int   i1 = 3, i2 = 4;
  volatile float f1 = 1.5f, f2 = 2.25f;

  int   is = add (i1, i2);   // add<int>
  int   ip = prod (i1, i2);  // prod<int>
  float fs = add (f1, f2);   // add<float>:  ARM vadd.f32, RISC-V __addsf3
  float fp = prod (f1, f2);  // prod<float>: ARM vmul.f32, RISC-V __mulsf3

  printf (TAG "add<int>(3, 4)          = %d\n", is);
  printf (TAG "prod<int>(3, 4)         = %d\n", ip);
  printf (TAG "add<float>(1.5, 2.25)   = %.3f\n", fs);
  printf (TAG "prod<float>(1.5, 2.25)  = %.3f\n", fp);

  return (is == 7 && ip == 12 && fs == 3.75f && fp == 3.375f) ? 0 : -1;
}
```

- **One source, two ISAs:** `__riscv` (set by the RISC-V compiler) selects
  the output tag. Nothing else differs.
- **The templates:** the compiler makes `add<int>`, `prod<int>`,
  `add<float>` and `prod<float>` from the argument types.
- **`volatile`:** without it, the compiler computes `3 + 4` and
  `1.5 * 2.25` at build time, and no addition would run on the board.
- **Exit code:** 0 when all four results are right. `3.75` and `3.375` are
  exact in binary floating point, so `==` is a fair check.

## 3.2 Build it on its own

```sh
cd tests/rp2350-unix-mixt/oper
make
```

The `Makefile` includes `../elf-app.mk`, which holds the flags, and makes
the two files:

```make
include ../elf-app.mk

oper-arm.elf: oper.cpp libunix
	$(ARM_CXX) $(ARM_FLAGS) $(CXX_FLAGS) $< $(ARM_LIBS) -o $@.full
	$(ARM_OBJCOPY) $(ARM_STRIP) $@.full $@

oper-riscv.elf: oper.cpp libunix
	$(RV_CXX) $(RV_FLAGS) $(CXX_FLAGS) $< $(RV_LIBS) -o $@.full
	$(RV_OBJCOPY) $(RV_STRIP) $@.full $@
```

What the flags of `elf-app.mk` do:

| Flags | Why |
|---|---|
| `-r -Wl,--force-group-allocation -T app_elf.ld` | a partial link: the output stays relocatable, and the OS does the final link at `exec`. `app_elf.ld` merges the many small sections of C/C++ into a few (the loader takes at most 64) |
| `-Os -ffreestanding -nostdlib -fno-pic` | small, no C library, plain code (the loader writes the addresses) |
| ARM: `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16 -mlong-calls` | the Cortex-M33 and its single-precision FPU; calls through a 32-bit address |
| RISC-V: `-march=rv32imc_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32` | Hazard3; no `f` in `-march`, so a float operation is a call into libgcc |
| RISC-V: `-mcmodel=medany -mno-relax -msmall-data-limit=0 -fno-asynchronous-unwind-tables -fno-unwind-tables` | every address PC-relative (`auipc`); no linker relaxation (the loader does not relax, so nothing may move); no `gp`-relative small data (apps do not own `gp`); no `.eh_frame` |
| C++: `-std=gnu++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit` | C++ without the parts that need a runtime |
| `ARM_LIBS`, `RV_LIBS` | libunix (`crt0` + `libunix-<isa>.a`) and libgcc; the Makefile runs `make` in `libunix/` first |
| `objcopy --strip-unneeded -R .comment -R .ARM.attributes` (`.riscv.attributes`) | removes what the loader does not use: the symbols no relocation names, and two notes |

## 3.3 Check it: hard float vs soft float

In `tests/rp2350-unix-mixt/oper`:

```sh
B=../../../xpacks/.bin
ls -l oper-arm.elf oper-riscv.elf
$B/arm-none-eabi-readelf -h oper-arm.elf | grep -E "Type|Machine"   # REL, ARM
$B/riscv-none-elf-readelf -h oper-riscv.elf | grep -E "Type|Machine" # REL, RISC-V
$B/arm-none-eabi-nm -u oper-arm.elf ; $B/riscv-none-elf-nm -u oper-riscv.elf   # nothing
$B/arm-none-eabi-objdump -d oper-arm.elf | grep -E "vadd.f32|vmul.f32"
$B/riscv-none-elf-objdump -d oper-riscv.elf | grep -E "<__(addsf3|mulsf3)>:"
```

| | `oper-arm.elf` | `oper-riscv.elf` |
|---|---|---|
| file | 4,808 B | 20,976 B |
| placed in the slot (code, data, `.bss`) | 3,068 B | 7,940 B |
| imports (`nm -u`) | none | none |
| `add<float>` | `vadd.f32`: one FPU instruction | a call to `__addsf3` (libgcc) |

The RISC-V app is bigger for two reasons: libgcc's soft-float routines are
inside it, and libgcc was built with linker relaxation, so its code carries
a relocation for every branch (about 500 relocations and their symbols in
the file). The loader applies them all; the file is read only while
loading.

## 3.4 Put it on the SD card and run it

```sh
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-arm.elf
./shell.sh --push tests/rp2350-unix-mixt/oper/oper-riscv.elf
```

(or a card reader, `--app`, or `--all` at flash time; Section 6). Then in
the board shell:

```
spawn oper-arm.elf oper-riscv.elf
wait
```

What to expect (from QEMU: `oper-arm.elf` under QEMU's Cortex-M33 board,
`oper-riscv.elf` under QEMU's RISC-V `virt` board, each through the loader
code of `main.cpp`; on the board the boot self-test runs both, `--all`):

```
[OPER] add<int>(3, 4)          = 7
[OPER] prod<int>(3, 4)         = 12
[OPER] add<float>(1.5, 2.25)   = 3.750
[OPER] prod<float>(1.5, 2.25)  = 3.375
```

and the same with `[OPER-RV]`, then `exit 0x0` for both. On either root,
one of the two runs natively and the other as a guest on Core 1. The boot
self-test does exactly this when both files are in the image (2 checks).

# 4. How an app uses the OS: libunix and the table `sys`

OPER calls `printf`, but no `printf` comes from the OS, and the app is not
linked with the OS either. It comes from **libunix**, and libunix reaches
the OS through **one table of function pointers** that the OS hands to the
app when it starts.

## 4.1 libunix (`tests/rp2350-unix-lite/libunix/`)

| File | What |
|---|---|
| `unix.h` | the declarations, `PROT_*`, `MAP_*`, `SHM_*` |
| `crt0.c` | `app_entry (sys, arg)`, the symbol the loader looks for: it keeps `sys` in `__unix_sys` and calls `main (argc, argv)` with the argument block `arg` points to |
| `stdio.c` | `printf`, `vprintf`, `snprintf`, `vsnprintf`, `puts`, `putchar` |
| `string.c` | `memcpy`, `memmove`, `memset`, `memcmp`, `strlen`, `strcmp`, `strncmp`, `strcpy`, `strcat`, `strncpy`, `strchr`, `atoi`, `strtol`, `abs` |
| `sys.c` | the calls into the OS, under POSIX names where there is one: `getchar`, `getpid`, `usleep`, `sleep`, `sched_yield`, `sched_getcpu`, `mmap` / `munmap` / `mprotect` (`MAP_ANONYMOUS` only); the others as `sys_*`: `sys_thread_create`, `sys_thread_join`, `sys_should_stop`, `sys_shm_open`, `sys_shm_close`, `sys_shm_unlink`, `sys_atomic_add`, `sys_write_file`, `sys_read_file`, `sys_vmalloc`, `sys_vfree`, `sys_vread`, `sys_vwrite`, `sys_getasid`, `sys_cycles`, `sys_getc_nonblock`, `sys_flash_map`, `sys_flash_mmap`, `sys_flash_mmap_rw` (Section 7.2) |

- **`printf`** knows `%d %i %u %x %X %o %c %s %p %f %%`, the flags `-` and
  `0`, width and precision (also `*`); `l`, `h` and `z` are accepted, `ll`
  is not. `%f` is computed in `float`, so it needs no double-precision
  routines (about 4 KB); for the same reason a half rounds up (`%.0f` of
  2.5 gives 3, glibc gives 2). The text goes out in pieces of up to 64
  bytes through `sys->puts`.
- **libunix imports nothing from the OS:** every call goes through the
  table. So the same `.ELF` runs natively and as a guest, and any OS build
  runs it.
- It is built by `make` in its folder (into `build-arm/` and `build-rv/`)
  for the standalone Makefiles, and by `cmake/guest-apps.cmake` for the
  built-in apps.

## 4.2 The table: `unix_abi.h`

`tests/rp2350-unix-lite/unix_abi.h` declares the table `unix_api_t`:

```c
typedef struct unix_api
{
  void     (*puts) (const char* s);
  void     (*put_hex) (const char* prefix, uint32_t val);
  void     (*put_dec) (const char* prefix, uint32_t val);
  void*    (*mmap) (void* addr, size_t len, uint32_t prot, uint32_t flags);
  ...
  int      (*thread_create) (upic_thread_fn fn, uint32_t arg);
  ...
} unix_api_t;
```

Each field holds the *address* of an OS function. The OS calls the app as
`app_entry (sys, arg)` with `sys` pointing to a filled table; libunix keeps
it, and `printf` ends in `sys->puts (text)`: a load of the field, then an
indirect call (`blx` on ARM, `jalr` on RISC-V). That is why an app needs no
linking with the OS.

The order of the fields is part of the ABI: the app reads the n-th field,
whatever is stored there. A new OS function must therefore be added at the
**end** of `unix_api_t`, and of all three tables (`main.cpp`, `rv_sup.c`,
`arm_sup.c`).

## 4.3 Who fills the table: the native OS or the guest supervisor

| The app runs | `sys` points to |
|---|---|
| natively (`oper-arm.elf` on the ARM root, `oper-riscv.elf` on the RISC-V root) | `g_unix_api` in `main.cpp` |
| as a guest on Core 1 (`oper-riscv.elf` on the ARM root) | the table of `rv_sup` (`tests/rp2350-unix-lite/rv_sup/rv_sup.c`) |
| as a guest on Core 1 (`oper-arm.elf` on the RISC-V root) | the table of `arm_sup` (`tests/rp2350-unix-mixt/arm_sup/arm_sup.c`) |

The native `puts` sends the text to the app's own terminal channel, which
is its window in `--mux`. A guest app runs on Core 1, outside µOS++; its
supervisor's functions mostly forward the call to the OS on Core 0
through the mailbox between the cores (`rv_rpc` / the ARM equivalent), and
the OS prints it the same way. The app cannot tell the difference. A few
functions do differ: `thread_create` returns `-1` for a guest (no threads
there, Section 8.6), and `sleep_ms` / `yield` switch between the guest's
slots on Core 1.

## 4.4 The OS functions

| Group | `unix_api_t` fields | libunix |
|---|---|---|
| output | `puts`, `put_hex`, `put_dec` | `printf`, `puts`, `putchar` |
| keyboard input from its window | `getc`, `getc_nonblock` | `getchar`, `sys_getc_nonblock` |
| virtual memory | `mmap`, `munmap`, `mprotect`, `vmalloc`, `vfree`, `vread`, `vwrite` | `mmap`, `munmap`, `mprotect`, `sys_vmalloc`, ... |
| files on the SD card (FAT32, long names) | `read_file`, `write_file` | `sys_read_file`, `sys_write_file` |
| files and pipes as descriptors | `call` (`U_CALL_*`) | `open`, `close`, `read`, `write`, `lseek`, `pipe`, `unlink`, `isatty`, `madvise`, `sys_fsize`; `errno` |
| threads and time | `thread_create`, `thread_join`, `sleep_ms`, `yield`, `cycles` | `sys_thread_create`, `sys_thread_join`, `usleep`, `sleep`, `sched_yield`, `sys_cycles` |
| shared memory between apps | `shm_open`, `shm_close`, `shm_unlink`, `atomic_add` | `sys_shm_*`, `sys_atomic_add` |
| who / where am I | `getpid`, `getcpu`, `getasid` | `getpid`, `sched_getcpu`, `sys_getasid` |
| stopping | `should_stop` (`kill`, Ctrl-C) | `sys_should_stop` |

# 5. Second example: TPC, two threads

TPC (`tests/rp2350-unix-mixt/tpc/tpc.c`) is a producer/consumer in one
process: the worker thread writes 10 messages into a mailbox, the main
thread reads and checks them.

## 5.1 The mailbox: memory shared by the threads

```c
typedef struct
{
  volatile uint32_t full;   /* 0 = empty, 1 = a message waits */
  volatile uint32_t seq;    /* sequence number of the message */
  volatile uint32_t stop;   /* consumer -> producer: give up */
  volatile char     msg[TPC_MSG_LEN + 1u];
} mbox_t;

mbox_t* mb = (mbox_t*)mmap ((void*)0x60000000u, 4096, PROT_READ | PROT_WRITE,
                            MAP_ANONYMOUS | MAP_FIXED, -1, 0);
```

The page at `0x60000000` is virtual memory of this process (the soft MMU,
`libtlb_smmu`). Both threads of the process see it; another process at the
same address sees its own page.

## 5.2 The handshake

- The producer waits until `full` is 0, writes `"PING-0001-FROM-CPU0!"`
  (20 characters, made with `snprintf`), the sequence number, then
  publishes it with `sys_atomic_add (&mb->full, 1)`.
- The consumer waits until `full` is 1, copies the message, empties the
  mailbox with `sys_atomic_add (&mb->full, -1)`, checks the length and the
  number, and prints one line.
- `full` is changed only with `sys_atomic_add`, which is atomic across both
  cores (and both ISAs). Each wait gives up after 2 s.

## 5.3 Two threads, or one when there are none

```c
int tid = sys_thread_create (producer_thread, mb);
if (tid >= 0)
  {
    /* Two threads: this one consumes while the worker produces. */
    for (s = 1; s <= TPC_COUNT; ++s)
      good += consume (mb, s, 1);
    sys_thread_join (tid);
  }
else
  {
    /* No threads (guest ISA on Core 1): take turns in this thread. */
    for (s = 1; s <= TPC_COUNT; ++s)
      if (produce (mb, s, 0) == 0 && consume (mb, s, 0) == 1)
        good++;
  }
```

`producer_thread` is an ordinary function, `int producer_thread (void*
arg)`. As a guest, `sys_thread_create` returns `-1` and TPC alternates in
one thread, so the same file still runs and checks the mailbox.

## 5.4 Output and exit code

TPC returns `0x20 + messages received` (`0x2a` when all 10 are right), and
a negative number on an error.

# 6. Build, check, put on the SD card, run

## 6.1 Build and check

```sh
cd tests/rp2350-unix-mixt/tpc && make        # tpc-arm.elf, tpc-riscv.elf
```

| Check | Expected (this build) |
|---|---|
| `readelf -h` | `REL (Relocatable file)`; `ARM` / `RISC-V` |
| `nm -u` | nothing (libunix imports nothing) |
| `nm ... \| grep app_entry` | `T app_entry` (from libunix's `crt0`) |
| size | `tpc-arm.elf` 6,972 B (3,336 placed), `tpc-riscv.elf` 24,136 B (8,912 placed) |

`make clean` removes the outputs. If the folder is somewhere else, give the
paths: `make SDK=/path/tests/rp2350-unix-lite XPACKS_BIN=/path/xpacks/.bin`.

## 6.2 Put it on the SD card

There are three ways. Only the last one needs a reflash.

**Over the serial line: `--push`** (no reflash, no card removal). The
board runs and nothing else has the serial port open (quit `--mux` /
`--pty` first). Then:

```sh
./shell.sh --push tests/rp2350-unix-mixt/tpc/tpc-arm.elf
./shell.sh --push tests/rp2350-unix-mixt/tpc/tpc-riscv.elf
```

`xfer.py` sends the file with the shell's `rx` command, in 64-byte chunks
checked with CRC32. The board checks a CRC32 of the whole file, then
writes it to FAT32 under the same name. `xfer.py` sends at most 216 KB (221,184 B)
per file (the smaller root's SRAM pool): the board receives into the
largest free block of its pool, so `rx` fails (`RX_ERR`) when running apps
leave no block big enough.

**With a card reader** (no reflash): power off, take the micro-SD card
out, copy the files into the root folder of partition 1 (an ordinary FAT32
file system) with their names. Leave partition 2 alone: it
is the swap area. Put the card back and power on.

**Built into the firmware: `--app`** (reflash):

```sh
./shell.sh --root arm --app tests/rp2350-unix-mixt/tpc/tpc-arm.elf \
                      --app tests/rp2350-unix-mixt/tpc/tpc-riscv.elf
```

`shell.sh` passes the files to CMake (`EXTRA_APPS`). They go into the
image, and `main.cpp` writes them to the SD card at every boot. Or use
`--all`, which puts all apps there: the 20 built-in ones plus the standalone
examples and library test apps of `tests/rp2350-unix-mixt/` (it runs their
`make` itself):

```sh
./shell.sh --root arm --all        # Installed apps (104: 60 .elf + 44 .lib)
```

To make an app a built-in one compiled with the OS instead, add it to
`BUILTIN_APPS` in `cmake/guest-apps.cmake` (as `mat-arm`, `mat-riscv`, the
C++ `smp_mat_cpp_arm`/`smp_mat_cpp_rv` solver pair, and the C++ shared-memory
`shm_cpp_prod-arm`/`shm_cpp_cons-riscv` pair).
`main.cpp` needs no change.

## 6.3 Run it

In the board shell (`./shell.sh --attach`, or a window of `--mux`):

```
rp2350-arm:/# exec tpc-arm.elf
rp2350-arm:/# wait
```

`exec NAME a b c` starts the app in the background with `argv` = `NAME a b
c` (at most 8 words in 128 bytes; more is cut, with a warning); the prompt
comes back at once. `spawn A B ...` starts several at once, each with only
its name. `wait` waits until they end and prints their exit lines. In
`--mux` mode, each app's output goes to its own window. `exec -l LIB
NAME ...` links the app with the library file `LIB` where two files define
the same name (`docs/libraries.md`, "Choosing a library at exec").

What to expect (from the source; TPC-RV's single-thread path also from the
RISC-V QEMU harness):

**On the ARM root, `exec tpc-arm.elf`** (native, two threads):

```
[TPC] pid=5 cpu=0: producer thread -> mailbox -> consumer
[TPC] cons cpu=1 got #1 'PING-0001-FROM-CPU0!' len=20 OK
[TPC] cons cpu=0 got #2 'PING-0002-FROM-CPU1!' len=20 OK
...
[TPC] received 10/10 OK
  done   [pid=5 cpus=... asid=...] tpc-arm.elf    (exit 0x2a)
```

The two threads are not pinned, so the CPU numbers change from run to run.

**On the ARM root, `exec tpc-riscv.elf`** (guest on Core 1, one thread):

```
[TPC-RV] pid=6 cpu=1: producer thread -> mailbox -> consumer
[TPC-RV] no threads here (guest): one thread alternates
[TPC-RV] cons cpu=1 got #1 'PING-0001-FROM-CPU1!' len=20 OK
...
[TPC-RV] received 10/10 OK
```

**On the RISC-V root** it is the other way round: `tpc-riscv.elf` has two
threads, and `tpc-arm.elf` runs as the guest with one thread.

# 7. What `exec` does with an `.ELF` file

1. **Read:** on the normal cache path with PSRAM, the file is opened as a
   FAT `byte_source` (no whole-file copy): its header, `.unix_needs`,
   symbols and sections are read through the source, and a cache miss
   streams relocated code directly into flash. Without the flash app store
   (no flash or no PSRAM) `exec` refuses the app. It starts with `\x7fELF`; anything else is refused (`is not an
   .ELF app`).
2. **Which ISA:** `e_machine` 40 is ARM, 243 is RISC-V. Of the root's ISA
   it runs natively, else as a guest on Core 1.
3. **Make room / measure:** for the flash cache path, `exec` streams the
   file, reads the app's needs and calls `measure_split_set_no_init()` on
   the app and per-app libraries to get exact code/data/exidx sizes; it
   allocates the flash extent and data block (dropping copies that are not
   running, oldest first, when the store needs room); heap and main stack
   are SRAM pool blocks. If the app still cannot be placed, `exec` says
   why: `exec: cannot run 'X' from flash: <reason>`.
4. **Load:** `reloc::load_split_set_stream_no_init()` (SCL patch 0007)
   fills and relocates one scratch chunk at a time and feeds a 4 KB
   sector sink at the final flash run address; writable sections go to the
   RAM data block and `.bss` is zeroed. Exports and `.ARM.exidx` entries
   are collected/streamed too. It resolves the imports
   and applies the relocations: ARM `SHT_REL` (`ABS32`, `THM_CALL`,
   `THM_JUMP24`, `MOVW`/`MOVT`, ...) or RISC-V `SHT_RELA` (`32`,
   `CALL_PLT`, `PCREL_HI20` / `PCREL_LO12_I` / `_S`, `BRANCH`, `JAL`,
   `RVC_BRANCH`, `RVC_JUMP`, `ADD32` / `SUB32`, ...). Either root loads
   either kind: it is data work.
5. **Imports:** what runs the app first, then the exports of its
   libraries (`libraries.md`). An app may import the C++ runtime (`new`,
   `delete`, `__cxa_*`, ...; Section 12): natively from the OS
   (`g_app_exports[]`), as a guest from its supervisor on Core 1 (the
   names in `tests/rp2350-unix-mixt/shared/arm_sup_exports.h` and
   `rv_sup_exports.h`). A native app may also import 5 math functions of
   the OS (`sinf`, `cosf`, `logf`, `sqrtf`, `log`); a guest takes them from
   `m-ISA.lib`. libunix itself imports nothing.
6. **Record:** the address of `app_entry`, the `.init_array` /
   `.fini_array`, the heap and
   its sorted unwind table (ARM). libunix's `__unix_sys` is set to the OS
   table (to the supervisor's for a guest) before the constructors run, so a C++
   constructor may already call `printf`.
7. **Run:** natively, in the process's µOS++ thread: the constructors,
   then `app_entry` (crt0: `main (argc, argv)`), then the destructors. As
   a guest, Core 1 switches ISA and the supervisor runs the app with its
   own table: `arm_sup` and `rv_sup` run the guest's constructors and
   destructors too (its libraries' first).

The file itself is not kept: what counts for memory is the flash copy
(code), the globals block, heap and stack, not the file size.

## 7.1 The flash code cache (with PSRAM)

The first `exec` of an app (or of a changed one) also links it, and its
libraries, for an address in the **flash app store** and writes it there;
the shell prints `caching NAME in flash (N KB code, M KB globals)`. The
next `exec` of the same file finds the entry and runs the app's code in
place from flash: no linking; its globals are copied into a PSRAM block
kept for it. `flash` lists the cached apps; `flash rm NAME` drops one.

- A cached copy is used only while the file, each library it was linked
  with, and the OS (the build id) are unchanged; otherwise the next `exec`
  caches it again, and the new copy replaces the old one.
- A second `exec` of an app that is running gets its own copy in flash
  (each copy is linked for its own globals block).
- Writing flash freezes the board for a moment (Core 1 waits in SRAM).

- **Streamed loader limits:** SCL patch 0007 keeps `MAX_SECTIONS = 64` and
  `MAX_SET = 16` (app + at most 15 libraries), streams code into one
  contiguous ascending run-address range with `.ARM.exidx` appended at the
  end, and needs caller `scratch` (≥32 B), `exidx` scratch (8 B per entry)
  and RAM for writable data. Sources are random-access `byte_source`s and
  must stay valid for later symbol/section queries; the loader does not
  register unwind tables, run constructors or commit/roll back the store
  transaction. The app store is 12 MB total with max 48 cached app entries
  and fixed 256 KB `Cache Data`; pushed files are ≤216 KB, seeded `.lib`
  ≤1 MB; the RISC-V board was confirmed working with the final streaming fix
  (user report), with a slow boot self-test/test run.
## 7.2 Data files in flash

`flash put FILE [NAME]` copies a FAT32 file into the app store (4 KB
aligned). An app reads it with:

```c
const void* sys_flash_map (const char* name, uint32_t* size);  /* its XIP address: read in place, no copy */
void*       sys_flash_mmap (const char* name, uint32_t* size); /* a private read-only view in the app's VRAM */
void*       sys_flash_mmap_rw (const char* name, uint32_t* size); /* a private writable copy (copy-on-write) */
```

Both return `NULL` if there is no such data file. Both work in guests too.
The `sys_flash_mmap` view is read-only. `sys_flash_mmap_rw` gives a
writable one: a written page becomes the app's own copy (it goes to swap
when evicted, like any VRAM page), and the file in flash never changes.
Free either with `munmap (view, size)`. Example:
`tests/rp2350-unix-mixt/fmap/fmap.c` (`fmap-arm.elf`, `fmap-riscv.elf`),
which the boot self-test runs on a 10,000-byte `FMAP.DAT`.

## 7.3 Big code and big data

Code (app and libraries) runs only from flash; it is never paged and has
no overlays. A big program is just a big app: it, with its libraries, must
fit the 12 MB store. Big data goes to virtual memory (`sys_vmalloc`,
`mmap`) and is best read and written in blocks (`sys_vread`,
`sys_vwrite`). `tests/rp2350-unix-mixt/bigcpp/` is a full example (a C++
app with three shared libraries and 2 MB of data in VMEM);
`big_code_and_data.md` explains the model and gives its benchmarks.

# 8. How the OS runs TPC's threads, and why `main.cpp` knows nothing about it

`main.cpp` is the OS; TPC is a separate program. A search for "tpc" in
`main.cpp`, `cmake/`, `CMakeLists.txt` and `shell.sh` finds nothing. The
shell finds the app only by the name you type. Still, TPC gets real µOS++
threads. It works like Linux: the kernel does not know your program, but
your program asks the kernel for a thread, and the kernel's general code
makes one.

## 8.1 Step 1: `exec tpc-arm.elf`: the OS starts the process (`proc_spawn()`)

After loading (Section 7), it creates one µOS++ thread for the process:

```cpp
p->th[0] = new thread (p->name, proc_trampoline, p, attr);  // stack p->stack_lo
tlb_uos_bind_thread (p->th[0], &p->space);
```

- `new thread(...)` is an ordinary µOS++ thread. Its stack is the top of
  the process's pool block (`p->stack_lo`, `p->stack_sz` bytes).
- `tlb_uos_bind_thread` attaches the thread to the process's private
  virtual memory (`p->space`). From then on, when this thread touches an
  address like `0x60000000`, the soft MMU knows whose memory that is.

## 8.2 Step 2: the thread jumps into TPC (`proc_trampoline`)

```cpp
elf_run_init (p);                                  // constructors (none in TPC)
int rc = entry (&g_unix_api, p->arg);              // crt0's app_entry -> main
elf_run_fini (p);                                  // destructors
p->exit_code = rc;
```

`p->arg` is the address of the argument block in the slot
(`unix_args_t`): `argc`, `argv[]` and their strings. Now TPC's `main` runs
in thread `th[0]`: the **consumer**.

## 8.3 Step 3: TPC asks for a second thread

`sys_thread_create (producer_thread, mb)` in libunix keeps the function and
its argument in a small table and asks the OS, through `sys`, for a thread
that runs libunix's trampoline with the table index. That lands in
`sys_thread_create()` in `main.cpp`, general code for any app:

```cpp
p->worker_fn  = fn;      // libunix's trampoline (inside TPC)
p->worker_arg = arg;     // its table index
p->th[1] = new thread ("upic-w", worker_trampoline, p, attr);  // stack p->tstack
tlb_uos_bind_thread (p->th[1], &p->space);   // the SAME memory as th[0]
return 1;                                    // tid = 1
```

The second thread is bound to the **same** `p->space` as `th[0]`, so the
mailbox page at `0x60000000` is visible to both. That is how they talk.

## 8.4 Step 4: the second thread runs the producer (`worker_trampoline`)

```cpp
int rc = p->worker_fn (&g_unix_api, p->worker_arg);  // libunix -> producer_thread (mb)
p->worker_rc   = rc;
p->worker_done = true;
```

Now two µOS++ threads run TPC code at the same time: `th[0]` the consumer,
`th[1]` the producer. Neither is pinned to a core, so the µOS++ SMP
scheduler may run them on different cores. The kernel's wake placement
(once `patches/micro-os-plus-iii/merged/0002-...`) sends a thread that wakes up to an
idle core.

## 8.5 Step 5: TPC waits for the producer (`sys_thread_join()`)

```cpp
while (!p->worker_done) sysclock.sleep_for (1);  // until th[1] has finished
rc = p->worker_rc;                               // what producer_thread returned
tlb_uos_unbind_thread (p->th[1]);
delete p->th[1];
return rc;
```

Then TPC prints `received 10/10 OK` and returns `0x2a`.

Limits: **2 sys threads per process** (main + one `thread_create`; on the ARM root `kMaxThreadsPerProc = 2 + uos_threads_per_proc` adds the µOS++ API threads): while the
worker is active, a second `thread_create` returns `-1`; so does one when
the SRAM pool has no block for its stack (`p->tstack`, taken at
`thread_create`, freed at `thread_join`). **Concurrent processes** are
admitted by the OS at run time up to `MAX_PROC_SLOTS = 16` (the pool, with
a ~0.9 KB descriptor per process, is the practical limit; `max_procs` is
an optional cap default 0).

## 8.6 As a guest: no µOS++ threads

`tpc-riscv.elf` on the ARM root, or `tpc-arm.elf` on the RISC-V root, is a guest:

1. `exec` sees the other ISA and places the app with the same loader.
2. The OS takes Core 1 out of the µOS++ scheduler (`cpu_online(1, false)`)
   and switches it to the other ISA.
3. The app runs there under the guest supervisor (`rv_sup` / `arm_sup`),
   which has its own small cooperative scheduler of process slots, and
   gets the supervisor's own `sys` table.
4. In that table, `thread_create` returns `-1`, so TPC takes its
   one-thread path (Section 5.3).
5. When the last guest app ends, Core 1 goes back to the root's ISA and is
   online in µOS++ again (`cpu_online(1, true)`).

# 9. Built independently, but not standalone

TPC is **built** independently of the OS (its own folder, its own
`Makefile`, loaded at run time), but it cannot **run** without the OS. It
is like a Linux program: compiled apart from the kernel, but it runs only on
Linux.

To run on the bare RP2350 without the OS, TPC would miss everything it now
gets from the OS and from the loader:

| TPC uses | Who provides it today | What a standalone (bare-metal) TPC would need itself |
|---|---|---|
| being started | the shell: `exec` reads the file, the loader places and links it | an RP2350 boot image: an `IMAGE_DEF` block, a vector table / reset code, linked to flash at a fixed address, flashed with OpenOCD |
| stack, `.data` / `.bss` | the loader places them in the process slot; the OS gives each thread a stack | startup code that sets the stack pointer, copies `.data`, clears `.bss` |
| clocks | the OS set up the clocks and the PLL at boot | clock / PLL setup |
| `printf` | libunix, then the OS's UART driver, routed to the app's window | its own UART driver |
| `mmap` at `0x60000000` | the soft MMU: virtual, backed by SRAM frames and SD swap | no virtual memory: a plain array in SRAM |
| `sys_thread_create` / `join` | the µOS++ SMP scheduler | a scheduler, or start the second core directly |
| `usleep` | the µOS++ system clock | a timer |
| `sys_atomic_add` | the OS (atomic, through the soft MMU) | hardware atomics or an SIO spinlock |
| `sys_should_stop` (kill, Ctrl-C) | the shell | nothing, or a button |
| choosing the ISA | the OS: native thread, or a Core 1 switch for the guest | separate images |

That is what the OS saves you. An app contains only its own logic;
everything hardware-specific stays in `main.cpp`, µOS++ and `libtlb_smmu`,
written once for all apps. No reflash, several apps at once, private memory
for each app, and both ISAs from the same shell.

# 10. Third example: TPC-SPLIT, two processes

TPC-SPLIT (`tests/rp2350-unix-mixt/tpc-split/tpc_split.c`) splits TPC's
two sides into two apps, so two processes talk, of any ISA pair:

| App | Role | ISA |
|---|---|---|
| `tsnd-arm.elf` | sender (`-DTPCS_SENDER`) | ARM |
| `trcv-arm.elf` | receiver | ARM |
| `tsnd-riscv.elf` | sender (`-DTPCS_SENDER`) | RISC-V |
| `trcv-riscv.elf` | receiver | RISC-V |

## 10.1 The shared region and the two mailboxes

```c
typedef struct
{
  volatile uint32_t joined;             /* apps that opened the region */
  volatile uint32_t left;               /* apps that finished */
  mbox_t            mbox[2];            /* [0]: PING ->   [1]: <- PONG */
} shared_t;

shared_t* sh = (shared_t*)sys_shm_open ("tpcs", 4096, SHM_CREAT);
```

- **`sys_shm_open` with `SHM_CREAT`**: the first app creates the 4 KB
  region "tpcs" (zero-filled), and the second one opens the same region.
  Both get the same address in the SHM window, whatever their ISA. With
  TPC's `mmap`, by contrast, each process gets its own private page.
- A guest app reaches the region through its supervisor, which passes
  `shm_open` on to the OS. It is the same region.

## 10.2 The ping-pong

Messages are 20 characters: kind, round, ISA (`ARM`, or `HZ3` for
Hazard3), CPU, e.g. `PING-0001-FROM-ARM-0` and `PONG-0001-FROM-HZ3-1`.

```c
/* sender, round r */                     /* receiver, round r */
send    (mbox[0], "PING", r)              receive (mbox[0], "PING", r)  /* check */
receive (mbox[1], "PONG", r)  /* check */ send    (mbox[1], "PONG", r)
```

- `send` waits until the mailbox is empty, writes the message and the
  round, then publishes them with `sys_atomic_add (&full, +1)`.
- `receive` waits until it is full, copies the message out, empties it,
  then checks the length (20), the kind and the round. It prints one line
  per message.
- 10 rounds. The first wait allows 15 s, so you can start the second app
  later by hand; after that, 2 s.

## 10.3 Cleaning up

```c
last = sys_atomic_add (&sh->left, 1) + 1 >= sys_atomic_add (&sh->joined, 0);
sys_shm_close ("tpcs");
if (last)
  sys_shm_unlink ("tpcs");   /* the last app out removes the region */
```

If an app was killed, the region and its counters stay: remove them with
`shm rm tpcs` before the next run.

## 10.4 Build, put on the card, run any pair

```sh
cd tests/rp2350-unix-mixt/tpc-split && make    # the four .ELF files
```

Then push them (or `--app`, or `--all`) and:

```
spawn tsnd-arm.elf trcv-arm.elf          # ARM + ARM
spawn tsnd-riscv.elf trcv-riscv.elf    # RISC-V + RISC-V
spawn tsnd-arm.elf trcv-riscv.elf       # ARM sender, RISC-V receiver
spawn tsnd-riscv.elf trcv-arm.elf       # RISC-V sender, ARM receiver
wait
```

| Root | ARM app | RISC-V app |
|---|---|---|
| ARM | native (µOS++ thread, either core) | guest on Core 1 (Hazard3) |
| RISC-V | guest on Core 1 (Cortex-M33) | native |

Two guest apps at once share Core 1 under the supervisor's cooperative
scheduler; `usleep` in the waits hands it over. What to expect (from the
source; not yet on the board), for `spawn tsnd-arm.elf trcv-riscv.elf` on the ARM
root:

```
[TSND] pid=7 cpu=0 shm 'tpcs' created, waiting for the other app
[TRCV-RV] pid=8 cpu=1 shm 'tpcs' opened
[TRCV-RV] cpu=1 got #1 'PING-0001-FROM-ARM-0' OK
[TSND] cpu=0 got #1 'PONG-0001-FROM-HZ3-1' OK
...
[TSND] 10/10 rounds OK
[TRCV-RV] 10/10 rounds OK
  done   [pid=7 ...] tsnd-arm.elf   (exit 0x3a)
  done   [pid=8 ...] trcv-riscv.elf (exit 0x4a)
```

`tsnd-arm` returns `0x30` + good rounds, `trcv-arm` `0x40` + good rounds; negative
on an error.

| Symptom | Cause / fix |
|---|---|
| `0/10 rounds FAIL` after 15 s | the other app was not started: `spawn` both, or start the second one within 15 s |
| `#1 ... BAD`, or they hang | a region left by a killed run: `shm rm tpcs`, then start again |
| `shm_open failed` | the SHM window is full: `shm` lists the regions; `shm rm` the unused ones |
| two senders or two receivers | each waits for a partner that never answers |

# 11. CALC: an ARM-only app

`tests/rp2350-unix-mixt/calc/calc.c` maps 8 MB of virtual memory at
`0x60000000`, sums floats on the FPU over 16 pages, writes `/CALC.LOG` with
`sys_write_file` and returns `0x300 + asid` when the sum is right. It is
the FPU sample, so its Makefile builds only `calc-arm.elf` (6,080 B).

```
rp2350-arm:/# exec calc-arm.elf
rp2350-arm:/# wait
CALC PID=5 CPU=0 ASID=1 SUM=340 OK
  done   [pid=5 cpus=... asid=1] calc-arm.elf   (exit 0x301)
```

(from the source; the boot self-test runs `calc-arm.elf` on both roots, `--all`).

# 12. C++ with a runtime: CPPDEMO and CPPEH (both roots)

An app may use C++ that needs a runtime. The runtime is not in the app:
the app imports it by name. For a native app it is in the OS (on both
roots); for a guest on Core 1 it is in the guest supervisor, `arm_sup`
for ARM apps and `rv_sup` for RISC-V apps (Section 12.3). CPPDEMO and
CPPEH are ARM apps; the RISC-V library test apps (`libs/`: `cpp3`,
`cppsh`, `cppeh`, `ehx`, `shp`) use the same runtime from RISC-V.

| | C++ built without a runtime | C++ with the runtime (both ISAs, either root) |
|---|---|---|
| templates, classes, virtual functions | yes | yes |
| global variables (`.data`, `.bss`) | yes | yes |
| global objects with constructors / destructors | no | yes, run by the process's own thread |
| `new` / `delete`, `malloc` / `free` | no | yes, on the process heap (starts at 8 KB in its pool block; grows up to 7 extra native regions and up to 4 extra guest regions via `RV_RPC_HEAP_GROW`) |
| function-local statics (guarded) | no | yes |
| exceptions, RTTI | no | yes |

## 12.1 CPPDEMO

`tests/rp2350-unix-mixt/cppdemo/cppdemo.cpp` uses each of these: a global
`tracer` object (constructor sets 42, destructor prints); `g_table`
(`.data`) and `g_zero` (`.bss`); three shapes behind an abstract class,
made with `new`; `new int[100]`; 100 rounds of 4 KB `new[]` / `delete[]`
through a heap of about 21 KB; a function-local static. It checks itself
and returns the number of failed checks. Its Makefile uses
`-std=gnu++20 -fno-exceptions -fno-rtti` (guarded statics and
`__aeabi_atexit` stay, given by the OS):

```sh
B=../../../xpacks/.bin
$B/arm-none-eabi-nm -u cppdemo-arm.elf       # what it imports from the OS
#   U __aeabi_atexit  U __cxa_guard_acquire  U __cxa_guard_release  U __dso_handle
#   U _ZdaPv  U _ZdlPvj  U _Znaj  U _Znwj
```

Every name `nm -u` prints must be one the OS exports (`g_app_exports[]` in
`main.cpp`): `new` / `delete` in their forms, `malloc` / `free` / `calloc`
/ `realloc`, `__aeabi_atexit` / `__cxa_atexit` / `atexit`, `__dso_handle`,
the `__cxa_guard_*` functions, `__cxa_pure_virtual`, `memcpy` / `memset` /
`memmove` / `memcmp` / `strlen` / `strcmp`, the `__aeabi_mem*` helpers and
the exception group of 12.2.

```text
rp2350-arm:/# exec cppdemo-arm.elf
cppdemo: C++ .ELF app
global constructor: value = 42
.data: g_table[2] = 30
.bss: g_zero[3] = 7
square area = 16
rect area = 15
tri area = 12
virtual: total area = 43
new[]: sum 0..99 = 4950
heap reuse: 4 KB new[]/delete[] rounds = 100
function-local static: second id = 43
cppdemo: failed checks = 0
cppdemo: global destructor ran
cppdemo: global destructor ran
```

(from QEMU's Cortex-M33 board; the boot self-test runs it on both roots
when it is in the image, 2 checks).

## 12.2 CPPEH: exceptions and RTTI

`tests/rp2350-unix-mixt/cppeh/` builds `cppeh-arm.elf` (7,608 B) with
`-fexceptions -frtti`. It checks `throw` / `catch` of an `int` and of a
class, a throw through 6 frames with the local destructors run, `throw;`
and `catch (...)`, an exception from a constructor under `new` (the memory
is freed), a class derived from `std::exception`, `dynamic_cast` and
`typeid`. The app carries only its unwind tables (`.ARM.exidx`,
`.ARM.extab`); the loader sorts the table and registers it. The rest is in
the OS on the ARM root, and in `arm_sup` on the RISC-V root:

- the unwinder (libgcc) and the C++ runtime: the **full** `libsupc++`, as
  the newlib nano one is built without unwind tables;
- three parts of it are replaced (`main.cpp`, `arm_sup/arm_rt.c`): the
  exception state is per app thread (per task in `arm_sup`); exception
  objects go on the process heap; an uncaught exception ends only the app
  thread (`fatal: uncaught C++ exception`; in `arm_sup`, `[ARM guest]
  fatal: ...`), not the OS.
- Apps link `libgcc-app-arm.a` (libunix): libgcc without its unwinder, so
  the app does not carry a second copy (CPPEH would be 17 KB).

## 12.3 C++ apps on both roots

The ARM C++ runtime exists twice: in the ARM root's kernel
for native apps, and in `arm_sup` for ARM apps run as guests on Core 1 of
the RISC-V root (`arm_sup/arm_rt.c`: the heap, `new`/`delete`,
constructors and destructors, `atexit`, exceptions and RTTI, with the same
names; `docs/cpp_apps_design.md` Sections 7 and 9). So an ARM C++ app such as
CPPDEMO or CPPEH runs on either root without being rebuilt.

The RISC-V one exists twice too: a RISC-V app has the same C++ runtime
behind it, natively on the RISC-V root (the kernel's) or as a guest on the
ARM root (`rv_sup`'s; its libsupc++ and unwinder run from flash at
`0x103F0000`): heap,
`new`/`delete`, `atexit`, guards, exceptions and RTTI. RISC-V unwinds with
DWARF frame tables: an app or library built with exceptions links the
toolchain's crtbegin/crtend and keeps `.eh_frame` (`docs/libraries.md`,
"RISC-V C++ and exceptions").

## 12.4 The µOS++ API: UOSAPI (ARM root, native only)

A native app on the ARM root may use µOS++ itself: `#include
<cmsis-plus/rtos/os.h>` (C++) or `<cmsis-plus/rtos/os-c-api.h>` (C).
Build it with `ARM_UOS_APP_FLAGS` (from `elf-app.mk`) in place of
`ARM_FLAGS`. Those flags hold the kernel's µOS++ include paths and
defines; the headers need the hosted C++ headers, so `-ffreestanding` is
dropped. `exec` links the µOS++ names against the kernel's generated
table. Example: `tests/rp2350-unix-mixt/uosapi/`.

```make
uosapi-arm.elf: uosapi.cpp libunix
	$(ARM_CXX) $(ARM_UOS_APP_FLAGS) -std=gnu++20 -fno-exceptions -fno-rtti \
	    -fno-threadsafe-statics $< $(ARM_LIBS) -o $@.full
```

What to know:

- **Threads.** The threads you create (`thread`, `thread_inclusive`,
  `os_thread_new`, ...) belong to your process: `getpid`, `mmap` /
  VRAM and exceptions work in them. You may have at most 2 at once
  (`uos_threads_per_proc` in `os_config.json`). If you give no stack,
  its 4 KB (or the size you ask for) comes from your heap, which grows as
  needed (it starts at 8 KB; Section 13).
- **Memory.** `new` of µOS++ objects, `os_*_new` and queue storage come
  from your heap too.
- **At the end** the OS kills the threads you left (`[APP] thread 'x'
  still running at exit: killed`) and stops your running timers. Still,
  join your threads: a thread killed at the end stops wherever it is.
- **Rules µOS++ enforces with an assert, which halts the OS:**
  - end (or destroy) a thread's children before the thread;
  - a thread must not destroy its own object.
- **Timer callbacks** run in the clock interrupt: only post / raise
  calls there, no `printf` or `sys_*`.
- **The RISC-V root** (and guests) have no µOS++ API: `exec` reports
  the µOS++ names as unresolved imports.
- **Tied to the kernel build.** Rebuild the app when µOS++ or its
  configuration changes.

The design: `docs/psram_flash_apps_design.md`, "The µOS++ API for apps".

# 13. Your own app: the short version

1. Make a folder next to the others, e.g. `tests/rp2350-unix-mixt/myapp/`.
2. Copy a template into it: `oper/` (C++, both ISAs), `tpc/` (C, threads,
   both ISAs), `calc/` (C, ARM only) or `cppdemo/` (C++ with `new`, an
   ARM app: native on the ARM root, a guest on the RISC-V root). Rename the source and the names in the Makefile (`oper-arm.elf` ->
   `myapp-arm.elf`, `oper-riscv.elf` -> `myapp-riscv.elf`).
3. Write `main (argc, argv)` with `#include "unix.h"`.
4. `make`, then check it: `readelf -h` (REL), `nm -u` (nothing, unless it
   uses the ARM C++ runtime).
5. `./shell.sh --push myapp-arm.elf`, then `exec myapp-arm.elf a b c` in the shell.

**If it needs other stack sizes, or a bigger starting heap**, than the
defaults (16 KB main stack, 8 KB heap, 4 KB second-thread stack), say so
once, at file scope:

```c
#include "unix.h"
UNIX_APP_NEEDS (.heap = 32768); /* the stacks keep their defaults */
```

One per app; any of the fields, e.g. `UNIX_APP_NEEDS (.stack = 8192,
.thread_stack = 2048);` for smaller stacks.

- It writes a 28-byte version-2 record `unix_needs_t` (`unix_abi.h`: magic,
  version, `stack`, `heap`, `thread_stack`, `flags` (0, or `UNIX_NEEDS_USER`), a reserved field;
  v1 is accepted) in the section
  `.unix_needs`; `exec` reads it from the file. A field left out (0) takes
  the default of `os_config.json`.
- `exec` rounds each size up to 32 bytes; a stack is capped at 64 KB and the heap at the pool size.
- Everything comes out of the SRAM pool while the app runs, so ask only
  for what the app uses; `free` shows the pool (`Proc Pool`). Big buffers
  belong in virtual memory (`mmap`, `sys_vmalloc`).
- **The heap grows by itself** (native apps on both roots; guests via
  `RV_RPC_HEAP_GROW`): when `malloc` or `new` finds no room, the OS adds a
  block from the SRAM pool, else on the ARM root from the 1 MB PSRAM heap
  area (`PSRAM Heap` in `free`), up to 7 more blocks, and takes each back
  once it is entirely free. Native RISC-V heaps grow from the SRAM pool
  only; guest heaps grow up to 4 extra regions via Core 0. So `.heap` is
  only the starting size: worth raising only to keep a known amount in the
  app's own block. After a first run (a killed one too, with a bigger margin), the OS gives
  the next runs what the app used + 50% instead of what it declares
  (`memstat`, `dynamic_design.md` §10).
- Example: `uosapi-arm.elf` declares nothing, and its µOS++ threads'
  stacks (4 KB each, from its heap) make the heap grow past 8 KB.

# 14. Troubleshooting and errors

| Message / symptom | Cause / fix |
|---|---|
| `exec: cannot run 'X' from flash: cannot read it from the SD card (FAT32)` | not on the card, or a different name: `ls` |
| `exec: cannot run 'X' from flash: <reason>` | the app could not be placed in the flash app store: `no room in the app store` (even after dropping copies that are not running: end other apps or `flash rm`), `no SRAM pool block` (heap/stack: end other apps, declare smaller needs with `UNIX_APP_NEEDS`, move big data to `mmap` / `sys_vmalloc`), `library scan failed`, `measure failed`, ... |
| `exec: 'X': no flash app store (needs flash and PSRAM)` | the board has no PSRAM or the store is not ready: apps run only from flash |
| `exec: 'X' is not an .ELF app` | not an ELF relocatable object (it must start with `\x7fELF`): rebuild it with `elf-app.mk` |
| `[scl] unresolved import: foo` + `an import the OS does not export` | the app uses something the OS does not give (`nm -u`): a libc / libstdc++ function. The ARM root and `arm_sup` (ARM guests on the RISC-V root) export the same C++ runtime; native RISC-V apps and RISC-V guests: any import |
| `not a relocatable object (build it with -r)` | linked as an executable: build with `-r` |
| `[scl] riscv: unsupported relocation type NN` | a RISC-V object built without the flags of `elf-app.mk` (e.g. without `-mno-relax`, or with `-mcmodel=medlow` and TLS) |
| `is an ELF file for neither ARM nor RISC-V` | built for another target |
| `fatal: too many µOS++ threads (os_config.json: uos_threads_per_proc)` | the app has 2 µOS++ threads already: join and destroy one first |
| `fatal: out of memory for a thread stack (the heap cannot grow: …)` | a thread with no stack of its own, and its heap could not grow (the SRAM pool and the PSRAM heap area are full, or its 7 extra blocks are used): give it a smaller (or static) stack, or end other apps |
| `fatal: out of memory in operator new (the heap cannot grow: …)` | the heap could not grow (as above): the thread ends with -1. Use `sys_vmalloc` / `mmap` for big data |
| `fatal: uncaught C++ exception (std::terminate)` | a `throw` that no `catch` takes: the thread ends with -1; the OS and the other apps go on |
| `[TPC] received 0/10 FAIL`, exit negative | a side gave up after 2 s |
| `tpc-arm.elf` replaced after a reboot | it was built into the firmware (`--app`); the image writes its copy to the SD card at every boot |
| `--push` says the port is busy | another program has the serial port: quit `--mux`, `screen`, ... |
