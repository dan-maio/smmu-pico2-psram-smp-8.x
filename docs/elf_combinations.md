---
title: "Four ISA/root combinations: native and guest execution on the PSRAM dyn board"
subtitle: "Scheduling, supervisor, library and memory rules for every ARM/RISC-V native/guest combination"
date: "22 December 2026"
---

# .ELF apps: the four ARM / RISC-V combinations

This page explains, in plain words, what is special about an `.ELF` app in
each of the four cases: an app of one ISA (ARM or RISC-V) on a root of
the same or the other ISA. It describes the current tree (branch
`code-in-flash`). For a step-by-step guide to writing an app, see
`new_app.md`. For the C++ design, see `cpp_apps_design.md`.

Code and libraries run only from flash (XIP); app and `.lib` files stay
on the SD card until `exec` links them into the flash app store; big data
goes to VMEM (`big_code_and_data.md`). OS-decided dynamic process
admission goes up to `MAX_PROC_SLOTS = 16`.

## 1. The words used here

- **Root.** The OS image the board boots: either the **ARM root** (both
  cores are Cortex-M33) or the **RISC-V root** (both cores are Hazard3).
  One source, `tests/rp2350-unix-lite/main.cpp`, builds both.
- **Native app.** An app of the root's ISA. µOS++ runs it as normal
  threads on either core.
- **Guest app.** An app of the other ISA. The RP2350 picks each core's
  ISA when the core starts. Core 0 always keeps the root's ISA. So a guest
  can only run on Core 1, after the OS switches Core 1 to the other ISA.
  A small **guest supervisor** then runs on Core 1:
  - `rv_sup` for RISC-V guests on the ARM root;
  - `arm_sup` for ARM guests on the RISC-V root.
- **Slot.** One of the `MAX_PROC_SLOTS = 16` upper-bound entries of the
  process pointer table: bookkeeping only. Admission is OS-decided from
  runtime resources (a descriptor block from the SRAM pool, SRAM blocks,
  TLB space/thread bind, library window and guest mailbox task);
  `max_procs` is an optional cap, default `0` (no cap). A process's
  memory comes from the SRAM pool (up to 324 KB on the ARM root, 280 KB on
  the RISC-V root, shared with the TLB frames in the SRAM arena,
  `dynamic_design.md` §5.1): on the cache path globals live in a PSRAM
  `Cache Data` block, while heap and main stack are separate pool blocks.
  Sizes come from its `UNIX_APP_NEEDS` record or the defaults (16 KB stack,
  8 KB heap).

## 2. The four combinations at a glance

| | ARM app | RISC-V app |
|---|---|---|
| **ARM root** | native | guest on Core 1, under `rv_sup` |
| **RISC-V root** | guest on Core 1, under `arm_sup` | native |

The file name says nothing to the OS. The OS reads the ELF header's
`e_machine` field:

- 40 (`EM_ARM`) means an ARM app;
- 243 (`EM_RISCV`) means a RISC-V app.

If it matches the root's ISA, the app is native; otherwise it is a guest
(`main.cpp`: `is_guest_app = (machine == 243) != ROOT_RV`).

By convention, the ARM build of an app is `name-arm.elf` and the RISC-V
build is `name-riscv.elf`. Both come from the same source. The older
library test apps list their libraries before the ISA
(`name-lib1-lib2-arm.elf`), but the name is only a label: `exec` finds an
app's libraries from its undefined symbols (`sa-arm.elf`, `libraries.md`).

## 3. What is the same in all four cases

### 3.1 The file

- An app is an **ELF relocatable object** (`ET_REL`): a partial link
  (`-r`), not an executable. Anything else is refused, with the message
  "is not an .ELF app".
- An ELF file for another machine is refused too, with "for neither ARM
  nor RISC-V".
- The linker script `apps/app_elf.ld` merges the many small sections of
  C/C++ into a few. The loader takes at most **64 sections**
  (`MAX_SECTIONS`).
- `app_entry` is the entry point. It comes from libunix's `crt0.c`, which
  calls `main (argc, argv)`. The OS refuses a file with no `app_entry`
  symbol.

### 3.2 Loading (always on Core 0)

The loader is SCL's `scl::reloc`, running on Core 0. Core 0 loads guests
too, before Core 1 runs them. The steps (`exec` in `main.cpp`):

With PSRAM and the flash store (cache path, patches 0005–0007):

1. Open the app file as a FAT `byte_source` and read `.unix_needs` (no
   whole-file RAM copy).
2. Look up the app's cache entry; on a miss run `lib_scan`, load missing
   units with `unit_get`, measure the app + per-app libraries with
   `reloc::measure_split_set_no_init()` and allocate the flash extent and
   `Cache Data` globals block.
3. `reloc::load_split_set_stream_no_init()` fills and relocates code in
   scratch-sized chunks into a 4 KB sector sink at the extent's flash run
   address, streams exports, and writes writable sections into the PSRAM
   data block; `.bss` is zeroed. No code buffer of the app's size is
   needed in PSRAM.
4. Commit the directory entry after the extent, then start on a hit or
   miss.

There is no other path: if the app cannot be placed in flash (no PSRAM,
no store, no room after dropping copies that are not running), `exec`
refuses it with the reason. A second instance of a running app gets its
own flash copy.

### 3.3 Relocations: they depend on the app's ISA, not on the root

| | ARM app | RISC-V app |
|---|---|---|
| Relocation sections | `SHT_REL` (addend stored in the code) | `SHT_RELA` (explicit addend) |
| Notes | Thumb branches handled as Thumb; a branch out of range is an error, so apps are built with `-mlong-calls` | each `PCREL_LO12_I/_S` is matched with the `PCREL_HI20` at the address it names; `R_RISCV_RELAX` and `R_RISCV_ALIGN` are ignored (no relaxation: apps are built with `-mno-relax`) |
| Unwind table | the loader merges all `.ARM.exidx` sections into one sorted table at the end of the placed image and registers it (for an ARM guest, Core 0 also passes that table to Core 1) | none (`.eh_frame` is dropped by `app_elf.ld`) |

The RISC-V applier is `include/reloc/riscv-reloc.hpp` (SCL patch 0003).
Besides the PC-relative pairs, it handles the absolute `HI20/LO12`
relocations, `BRANCH`, `JAL`, `CALL`, the compressed branches and jumps,
and the `ADD/SUB/SET` arithmetic relocations.

### 3.4 Calling the OS

- The OS passes a `unix_api_t` table to `app_entry (sys, arg)`. `crt0`
  stores it in `__unix_sys`. libunix's calls (`printf`, `mmap`,
  `sys_thread_create`, ...) all go through it.
- `arg` points to the command line (`unix_args_t`) in the slot, for
  `main (argc, argv)`.
- **Native app:** the table is the root's own. A call is a plain function
  call.
- **Guest app:** the table belongs to the supervisor on Core 1. Most calls
  become a request in the **mailbox at `0x2007F000`**, served by Core 0.
  The mailbox handles one request at a time.

### 3.5 Virtual memory (the `0x60000000`–`0x6FFFFFFF` window)

In all four cases the hardware blocks this window, every access traps, and
the trap handler emulates the instruction. The data is the same memory,
ASID and swap whichever core does it.

| | How the access is trapped | Who serves it |
|---|---|---|
| Native ARM (ARM root) | MPU region, on whichever core runs the app | `libtlb_smmu` (Arm) on that core |
| Native RISC-V (RISC-V root) | PMP region | `libtlb_smmu` (RISC-V) on that core |
| RISC-V guest (ARM root) | locked PMP window set by `rv_sup`; it emulates RV32I/C/A loads, stores, LR/SC and AMOs | sent through the mailbox to Core 0 |
| ARM guest (RISC-V root) | two MPU regions set by `arm_sup`; it emulates Thumb-16, Thumb-32, VFP and LDREX/STREX accesses | sent through the mailbox to Core 0 |

For guests, every trapped access is a round trip between the cores, so it
is slower. `sys_vread` / `sys_vwrite` (one call per block) help most there.

### 3.6 Size limits

- With PSRAM and the flash cache: app file and linked code are streamed
  from FAT to the flash extent; they are limited by the 12 MB app store and
  the FAT/ELF file size, not by the 256 KB PSRAM code part. The globals
  (data, bss), heap and main stack take pool/PSRAM blocks as before.
- Seeded apps: up to the app store size (the kernel image must still fit
  below the store). Pushed files: at most 216 KB (221,184 B; `xfer.py`;
  `rx` / `tx` borrow the pool's largest free block).
- The main stack is 16 KB unless the app declares another size.

## 4. Each combination in detail

### 4.1 ARM app on the ARM root (native)

- **Runs on:** either core, as µOS++ threads.
- **Threads:** `thread_create` gives one extra thread, so at most 2 per
  app. They can run on both cores at once.
- **Floating point:** the hardware FPU (`-mfloat-abi=hard`,
  `fpv5-sp-d16`).
- **Imports:** a full C++ runtime in the OS (the RISC-V root gives its
  native RISC-V apps the same, 4.2). An app may import, by name, from the
  OS export table (`g_app_exports` in `main.cpp`):
  - `new`/`delete` and `malloc`/`free`, on the slot heap;
  - `atexit`, `__aeabi_atexit` and `__cxa_atexit`;
  - `__cxa_guard_*`;
  - the memory helpers;
  - exceptions and RTTI: the OS links libsupc++ and the ARM EHABI unwinder
    once;
  - and the exports of its libraries (`libraries.md`).

  An import that neither the OS nor a library gives is refused at load.
- **Constructors and destructors:** run in the app's own thread, before
  and after `app_entry`. Destructors run in reverse order: the atexit list
  first, then `.fini_array`.
- **Exceptions:** state per app thread. An uncaught exception ends the
  app, not the OS.
- **Examples:** `cppdemo-arm.elf` (globals, `new`/`delete`, virtual calls) and
  `cppeh-arm.elf` (exceptions, RTTI).

### 4.2 RISC-V app on the RISC-V root (native)

- **Runs on:** either core, as µOS++ threads, like 4.1. It also gets 2
  threads (for example `smp-riscv.elf`).
- **Floating point:** Hazard3 has no FPU. Floats are done in software by
  libgcc, linked into each app. That is about 7 KB per app when `printf`
  with `%f` is used, so RISC-V apps are bigger: 20–30 KB against 5–9 KB
  for ARM.
- **Imports:** the same runtime as 4.1, from the RISC-V root's OS
  (`ELF_NATIVE_RT` is on both roots): `new`/`delete` and
  `malloc`/`free`/`calloc`/`realloc` on the slot heap, `atexit` and
  `__cxa_atexit`, `__cxa_guard_*`, the memory helpers, 5 math functions
  (`sinf`, `cosf`, `logf`, `sqrtf`, `log`), exceptions and RTTI (the full
  libsupc++ and libgcc's DWARF unwinder, linked into the kernel once,
  about 32 KB of flash), `__register_frame_info` /
  `__deregister_frame_info`; and the exports of its libraries.
- **Exceptions:** RISC-V unwinds with DWARF frame tables (`.eh_frame`),
  not ARM's sorted `.ARM.exidx`.
  - A module (app or library) built with exceptions links the toolchain's
    `crtbegin.o` first and `crtend.o` last (`libunix/build-rv/crtbegin-rv.o`,
    `crtend-rv.o`) and keeps `.eh_frame` (`apps/app_elf_eh.ld`).
    crtbegin's constructor registers the module's tables, its destructor
    drops them.
  - The OS keeps the list of each process's tables in the process's heap
    (no fixed 18 cap; was up to 18) and drops what is left when the process
    ends (killed, a fault, an uncaught exception), before its memory is
    reused.
  - The kernel registers its own tables at boot; the two cores' lookups
    are serialised (`_Unwind_Find_FDE`, wrapped at link time).
  - An uncaught exception ends the app, not the OS.
- **Constructors and destructors:** as in 4.1, in the app's own thread.
- **Heap:** the slot heap (8 KB by default), which grows from the SRAM
  pool (this root has no PSRAM heap area).
- **Examples:** `cyc-fmif-c1-c2-cpp3-riscv.elf`, `eh-cppeh-ehx-riscv.elf`,
  `sh-cppsh-riscv.elf`, `sa-riscv.elf` (`libraries.md`).

### 4.3 RISC-V app on the ARM root (guest, Core 1, `rv_sup`)

- **Runs on:** Core 1 only, switched to Hazard3.
  - The switch happens when the first guest starts; Core 1 returns to
    µOS++ when the last guest ends.
  - While guests run, the native apps run on Core 0 only.
- **Scheduling:** `rv_sup`'s cooperative round-robin, up to `guest_max_tasks` guests (6). A
  guest gives up Core 1 only when it calls `yield`, `sleep` or a blocking
  read. Long loops must sleep or yield.
- **Threads:** none: `thread_create` returns -1.
- **Floating point:** software (libgcc), as in 4.2.
- **Imports:** `rv_sup`'s table (85 names, `shared/rv_sup_exports.h`): the
  same runtime as 4.2 (heap, `new`/`delete`, `atexit`, guards, exceptions,
  RTTI, the frame-table functions), `__unix_exit` and `__errno` (one per
  task); and its libraries' exports (`*-riscv.lib`). Math comes from
  `m-riscv.lib`.
- **Where the runtime is:** `rv_sup` has two parts.
  - 8 KB of SRAM at `0x2007C000`: the supervisor and the C core (heap,
    exit, errno, atexit; `rv_rt.c`).
  - libsupc++, libgcc's DWARF unwinder and their own frame tables, 33.1 KB,
    in flash at `0x103F0000` (`rv_sup_xip.bin`, part of the ARM root's
    image). Core 1 is parked in SRAM while flash is written, as for the
    cached guest apps that already run from flash.
- **Constructors/destructors:** run by `rv_sup` on Core 1
  (`rv_task_run`): the libraries' constructors, the app's, `app_entry`,
  then the atexit list and the destructors in reverse.
- **Exceptions:** per-task state; exception objects on the slot heap.
  Each module registers its frame tables from its crtbegin constructor;
  `rv_sup` keeps each task's list and drops what is left when the task
  ends. The lookup is linear: libgcc would sort the tables with `malloc`
  on the first throw, which `rv_sup` refuses (a heap of one task would
  hold a table shared by all). An uncaught exception or
  `std::terminate` ends only that task (`[RISC-V guest] fatal: ...`).
- **Heap:** the slot heap: the first region in its pool block (8 KB by default; after a first run, what it used + 50%), then up to 4 more regions that `rv_sup` / `arm_sup` ask Core 0 for (`RV_RPC_HEAP_GROW`): from the SRAM pool, else the PSRAM heap area (ARM root); freed when the process ends.
- **OS calls:** `rv_sup`'s table, through the mailbox. Core 0 writes it
  into the app's `__unix_sys` at load (the table's address is the word at
  `0x2007C1FC`), so constructors can already print.

### 4.4 ARM app on the RISC-V root (guest, Core 1, `arm_sup`)

- **Runs on:** Core 1 only, switched to Cortex-M33. Same switching rules
  as 4.3.
- **Scheduling:** `arm_sup`'s cooperative round-robin, up to `guest_max_tasks` guests (6).
- **Threads:** none: `thread_create` returns -1. This is why `smp-arm.elf`
  (two threads) stops at once with exit -2 on this root, and why the board
  tests use `smp-riscv.elf` there.
- **Floating point:** the hardware FPU. `arm_sup` enables it and saves the
  FP registers when it switches tasks.
- **OS calls:** `arm_sup`'s `g_arm_api` table, through the mailbox.
- **C++ runtime: in `arm_sup` (tested in QEMU and on the board: the
  RISC-V root's self-test runs `cppdemo-arm.elf` and `cppeh-arm.elf` as
  guests).** ARM guests now get the same C++ runtime as native ARM apps,
  but it runs on Core 1, inside `arm_sup` (`arm_sup/arm_rt.c`). A call is
  a plain function call on the same core, not a round trip to Core 0.
  - **Allocation:** `new` / `delete` and `malloc` / `free` on the slot
    heap (8 KB by default, after its globals in its pool block), which
    grows by up to 4 regions `arm_sup` asks Core 0 for
    (`RV_RPC_HEAP_GROW`, from the SRAM pool).
  - **Global objects:** `atexit` / `__aeabi_atexit` / `__cxa_atexit`, and
    `__cxa_guard_*` for function-local statics. The guards need no lock,
    because Core 1 runs one guest at a time.
  - **Constructors and destructors:** `arm_task_run` runs `.init_array`,
    then `app_entry`, then the atexit list and `.fini_array`.
  - **Exceptions and RTTI:** the full libsupc++ and libgcc's ARM EHABI
    unwinder are linked into `arm_sup`. The unwinder has to run on Core 1,
    because it walks the ARM app's own registers and stack.
    - Each task has its own exception state (`__cxa_get_globals`).
    - Exception objects go on the slot heap.
    - An uncaught exception, or `std::terminate`, ends only that task, as
      if it returned -1. It prints `[ARM guest] fatal: ...`.
    - `__gnu_Unwind_Find_exidx` in `arm_sup` returns the app's sorted
      `.ARM.exidx` table. Core 0 takes that table from SCL's registry at
      load and passes it in the task slot.
- **How the app links to it:**
  - The names are one list in `shared/arm_sup_exports.h`.
  - `arm_exports.c` builds the table of addresses, and word 7 of
    `arm_sup`'s vector table points to it.
  - Core 0 links the guest's undefined symbols against that table, which
    it reads from the `arm_sup` image before Core 1 starts.
  - Word 8 is `&g_arm_api`. Core 0 writes it into the app's `__unix_sys`
    at load, so constructors can already print.
- **Mailbox:** the heap bounds, the `.init_array` / `.fini_array` and the
  unwind table go through new fields of the mailbox task slot
  (`rv_task_slot_t`, now 116 bytes with the libraries' fields, checked at compile time in both
  `rv_bridge.h` and `guest_bridge.h`).
- **Memory cost:** `arm_sup` moved to `0x2007A000` and is now 20 KB
  (20,232 bytes used, built with `--gc-sections`).
  - The RISC-V root's RAM in `unix_rv.ld` went from 496 KB to 488 KB.
  - Its µOS++ heap is 49,456 B now (from `0x2006DED0` to `0x2007A000`, with
    the 12 KB main-thread stack). The boot and the self-test use at most
    48,748 B of it (9.17).
- **QEMU results:**
  - `cppdemo-arm.elf` reports 0 failed checks, and its heap is fully freed at
    the end.
  - `cppeh-arm.elf` reports 0 failed checks: throw/catch, a 6-frame unwind
    running destructors, rethrow, `dynamic_cast` and `typeid`.
  - An uncaught throw ends the task with -1.

## 5. Side-by-side summary

| | ARM on ARM root | RISC-V on RISC-V root | RISC-V on ARM root | ARM on RISC-V root |
|---|---|---|---|---|
| Kind | native | native | guest (`rv_sup`) | guest (`arm_sup`) |
| Cores | 0 and 1 | 0 and 1 | 1 only | 1 only |
| Threads per app | 2 | 2 | 1 | 1 |
| Scheduling | µOS++, preemptive | µOS++, preemptive | cooperative | cooperative |
| Relocations | `SHT_REL` | `SHT_RELA` | `SHT_RELA` | `SHT_REL` |
| Floats | hardware FPU | libgcc (software) | libgcc (software) | hardware FPU |
| Imports | full C++ runtime (with exceptions), in the OS; its libraries | full C++ runtime (with exceptions), in the OS; 5 math functions; its libraries | full C++ runtime (with exceptions), in `rv_sup` on Core 1; its libraries | full C++ runtime (with exceptions), in `arm_sup` on Core 1; its libraries |
| Unwind tables | `.ARM.exidx`, sorted, in SCL's registry | DWARF `.eh_frame`, registered by each module | DWARF `.eh_frame`, registered by each module (linear lookup) | `.ARM.exidx`, passed in the task slot |
| Constructors / destructors | yes | yes | yes, run by `rv_sup` | yes, run by `arm_sup` |
| Slot heap (`new`, `malloc`) | yes, grows (SRAM pool, then PSRAM) | yes, grows (SRAM pool) | yes, grows (SRAM pool, then ARM PSRAM, up to 4 regions via RPC) | yes, grows (SRAM pool, up to 4 regions via RPC) |
| OS calls | direct | direct | mailbox `0x2007F000` | mailbox `0x2007F000` |
| VRAM traps | MPU, local | PMP, local | PMP on Core 1, served by Core 0 | MPU on Core 1, served by Core 0 |

All four combinations run code the same way: from the streamed Flash
cache. The main differences remain the runtime (OS vs supervisor), fault
transport (local hook vs mailbox RPC) and scheduling/thread availability.

## 6. Building an app for each ISA

- Every app Makefile in `tests/rp2350-unix-mixt/` includes `elf-app.mk`.
  It sets the compilers (in `xpacks/.bin`) and the flags.
- **Both ISAs:** `-Os -ffreestanding -nostdlib -fno-pic`, a partial link
  (`-r -Wl,--force-group-allocation -T apps/app_elf.ld`), then `objcopy`
  to strip what the loader doesn't use.
- **ARM:** `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
  -mlong-calls`. It links with `libunix/build-arm/`:
  - `crt0-arm.o`;
  - `libunix-arm.a`;
  - `libgcc-app-arm.a` (libgcc without its unwinder: the unwinder lives in
    the OS).
- **RISC-V:** `-march=rv32imc_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
  -mcmodel=medany -mno-relax -msmall-data-limit=0`, no unwind tables
  unless built with exceptions. It links with `libunix/build-rv/`:
  `crt0-rv.o`, `libunix-rv.a`, and `-lgcc` (it carries the soft-float
  code); the libraries link `libgcc-app-rv.a` instead (libgcc without its
  unwinder, which lives in the OS and in `rv_sup`).
- **C++:**
  - Without exceptions (both ISAs): `CXX_FLAGS`: no exceptions, no RTTI,
    no guarded statics, no `__cxa_atexit`.
  - With exceptions and RTTI: `EH_FLAGS`. On RISC-V also `crtbegin-rv.o`
    first, `crtend-rv.o` last and `-T apps/app_elf_eh.ld`, which keeps
    `.eh_frame` (`RV_EH_FLAGS` in `libs/Makefile`, `libraries.md`).
  - ARM apps that use the OS runtime (`cppdemo/`, `cppeh/`) use their own
    flags.
- The OS's built-in apps are built the same way by CMake
  (`cmake/guest-apps.cmake`: `app_elf`, and `libunix-arm` / `libunix-rv`
  in the build folder).

## 7. Putting apps on the card

- **`./shell.sh --app` / `--all`** put apps on the card at build time.
  `--all` takes the `*.elf` and `*.lib` files of the example folders.
- **`./shell.sh --push FILE`** sends one file over the serial line. The
  limit is 216 KB (221,184 B) per file (`xfer.py`: the smaller root's
  configured pool; a library built in with `--app` / `--all` may be up to
  1 MB; its linked code streams into flash, not the app area's 256 KB code
  part: `libc-riscv.lib` is a 548 KB (560,692 B) file, 176 KB linked).
  - The board has no fixed transfer buffer: `rx` / `tx` borrow the largest
    free block of the SRAM pool, shrunk to the file.
  - So the transfer fails when running apps leave no block big enough.
  - The earlier fixed 40 KB buffer took the RISC-V root's heap down to
    16.5 KB. That was too little for µOS++'s start-up stacks, and the root
    printed nothing.

## 8. What the self-test covers on each root

- **ARM root: 471 pass / 0 fail** with `--all`. They include
  `cppdemo-arm.elf` and `cppeh-arm.elf`
  (native), `oper-arm.elf` + `oper-riscv.elf` (one native, one guest),
  `uosapi-arm.elf`, the µOS++ API (4 checks: the app, its exit, the OS
  heap unchanged, no thread left), the 10 ARM library test apps natively
  and the 10 RISC-V ones as guests with `rv_sup`'s C++ runtime (3 checks
  per run; `sa`, `sb`, `cb`, `shx`, `nl` run twice, `libraries.md`), one copy of
  `shp` per slot for each ISA, one global fixed-VA `shc` entry per ISA,
  `rv_sup`'s flash part at the address
  it was linked for, and a C++ app that ends the hard way (an uncaught exception; out of memory in `new`, after `new (std::nothrow)` returned null), for each ISA: then another app in its slot and the app normally again (6 checks per ISA, plus 1 for the guest: its heap grew from Core 0 and all came back; plus 1 on the RISC-V root: no ended process keeps unwind tables). Memory placement (`dynamic_design.md` §10): 3 checks on the SRAM pool (small blocks at its top, a big block below them), 4 on the SRAM arena the pool shares with the TLB frames (§5.1), 2 frame checks (after the SHM test and at the end, both roots) and 2 on the PSRAM fallback (ARM root).
- **RISC-V root: 469 pass / 0 fail** with `--all`, the
  skips being the PSRAM heap/fallback (3), which this root doesn't have,
  and the flash-cache hit on the first boot. `cppdemo-arm.elf`, `cppeh-arm.elf` and the 10 ARM
  library test apps run as guests on Core 1 with `arm_sup`'s runtime; the
  10 RISC-V ones natively, with the kernel's (exceptions included).
  `uosapi-arm.elf` is only installed (1 check): the RISC-V root has no
  µOS++ API for apps.
- Both roots, the flash app store (steps 3–5):
  - the flash writer on the store's scratch sector; the chip's JEDEC id
    (read at boot, a known size that holds the store, the same id twice);
    `flash check` (the store consistent: entries, headers, extents, data
    CRCs);
  - a big app: `big-arm.elf` and `big-riscv.elf` (code over 24 KB, file
    over 40 KB; 1,000 functions and a 16 KB table checked) native and as a
    guest, then a hit; the optional `huge` fixture (8,000 functions,
    >300 KB loaded code, >500 KB file) exercises the streamed path with
    `--app`/host test;
  - a hit for `calc-arm.elf`, cached by an earlier boot of the same image
    (skipped on the first boot after a flash); then, its entry dropped,
    a miss that caches it again and a hit that runs it from flash. It
    stays cached for the next boot;
  - a changed app file (`chg-arm.elf`, a copy of `calc-arm.elf`, then 4
    bytes longer): a miss each time, one entry left, then a hit;
  - a changed library (`prov-ISA.lib` 4 bytes longer, the root's own
    `pc-prov-cons`): a miss, a hit, and a miss again once restored; then
    `lib ls`, and `lib rm prov-ISA.lib` drops the cached app;
  - big code, big data and three libraries: `bigcpp-arm.elf` and
    `bigcpp-riscv.elf` (native and guest), cold and cached, 2 checks each;
  - data files: `FMAP.DAT` stored, `fmap-arm.elf` and `fmap-riscv.elf`
    (one native, one guest) read it with `sys_flash_map`,
    `sys_flash_mmap` and `sys_flash_mmap_rw` (copy-on-write, kept through
    swap; 16 checks each, in the app), `flash rm`, then
    `sys_flash_map` finds nothing; and `README.TXT` put and dropped.
- ARM root: the growing heap, from the SRAM pool and into PSRAM, and back
  (3 checks).
- Both roots: step 2's concurrent apps (12 at once in the `--all` run:
  6 native, 6 guests) and the SRAM pool empty after (5 checks).
- Each app or library file in the image adds one install check.

## 9. Limitations: why they exist, and how they could be removed

Each limitation below has three parts: what it is, why it exists (the cause
in the code or the hardware), and how it could be removed or relaxed, with
the cost.

### 9.1 Concurrent processes (dynamic admission)

- **What:** admission is OS-decided at run time up to the explicit
  trap-safe upper bound `MAX_PROC_SLOTS = 16`; `max_procs` is an optional
  compatibility cap (default `0` = no cap). The `--all` self-test spawns 12
  concurrent `case` apps on both roots (6 native + 6 guests). A process
  costs a ~0.9 KB descriptor allocated from the SRAM pool, its heap/stack
  pool blocks, a TLB space and thread bind(s), and (if it uses `.lib` files)
  one dynamically allocated 64 KB library window from
  `lib_area_kb / lib_window_kb` (8 by default); guest tasks are allocated
  dynamically (`guest_max_tasks` 1..8, independent of `max_procs`).
  `exec` returns a clear error if any resource is short and releases all
  partial allocations.
- **Why the bound exists:** interrupt/trap-safe arrays need a compile-time
  maximum (`MAX_PROC_SLOTS`, `TLB_MAX_THREAD_BINDS = 64`,
  `DL_EXIDX_MAX = 64`, `TLB_MAX_SPACES = 16`); within it occupancy is
  allocator-driven. The mailbox still holds at most 8 guest tasks, and
  only 8 mux terminal channels exist (apps beyond 8 run headless). With
  PSRAM the SRAM pool (up to 324 KB ARM / 280 KB RISC-V in the 388 / 344 KB
  arena) is the practical limit: 12 case apps use 12 × 20.5 KB + descriptors.
- **How to relax:** raise `MAX_PROC_SLOTS` (up to the thread-bind/mailbox
  bounds) or enlarge the pool; `--all` self-tests adapt to what fits.


### 9.2 The SRAM pool

Code streams to flash; temporary stream buffers use the PSRAM app area;
heap and stack use the pool.

- **What:**
  - the sum of all running apps' blocks must fit in the pool (up to
    324 KB on the ARM root, 280 KB on the RISC-V root).
- **Why:** the pool shares the SRAM arena with the TLB frames.
- **How to relax:**
  - `sram_pool_kb_arm` / `sram_pool_kb_riscv` in `os_config.json`: the ARM
    root has about 2.4 KB of SRAM spare above the heap limit (the rest went
    to the arena); on the
    RISC-V root every KB comes off its µOS++ heap.
  - Reading the file in pieces from the FAT `byte_source` and streaming
    relocation (`measure_split_set_no_init` /
    `load_split_set_stream_no_init`, SCL patch 0007) lifts the file and code
    limits (code streams into flash XIP; virtual memory cannot hold code).

### 9.3 16 KB stack (4 KB for the second thread)

- **What:** by default the main thread has 16 KB, the second thread 4 KB.
- **Why:** the defaults of `os_config.json` (`default_stack_kb`,
  `thread_stack_kb`); an app may declare other sizes with `UNIX_APP_NEEDS`
  (up to 64 KB each). Nothing detects an overflow.
- **How to relax:** declare a bigger stack in the app (it costs pool
  space while the app runs). Big data belongs in virtual memory (`mmap`,
  `sys_vmalloc`) instead.

### 9.4 Two threads per native app

- **What:** `thread_create` gives one extra thread, no more (two `sys`
  threads; `kMaxThreadsPerProc` is 2 on the RISC-V root, 2 +
  `uos_threads_per_proc` on the ARM root).
- **Why:** the second thread's stack is one pool block, and the
  per-thread state of the `sys` threads (`th[0..1]`, `eh_globals`) is sized
  for 2. (On the ARM root an app may create `uos_threads_per_proc` more
  threads through the µOS++ API, with stacks from its heap.)
- **How to relax:** more pool blocks per process, or stacks taken from
  the app's heap, as the µOS++ API does. µOS++ itself has no such limit.

### 9.5 Guests: cooperative, no threads, Core 1 only

- **What:**
  - a guest gets no extra thread (`thread_create` returns -1);
  - a guest keeps Core 1 until it calls `yield`, `sleep` or a blocking
    read;
  - all guests share Core 1.
- **Why:**
  - Core 0 must keep the root's ISA, so the other ISA only exists on
    Core 1.
  - The supervisors (`rv_sup`, `arm_sup`) are small on purpose: a simple
    round-robin that switches only when the app calls in, with no timer
    interrupt and no thread support.
- **How to relax:**
  - A timer interrupt in the supervisor would give preemption, at the
    cost of saving full contexts on each tick.
  - Threads for guests would need a second stack per guest and a
    `thread_create` in the supervisor.
  - Both are moderate work in the supervisor alone.

### 9.6 Core 1 leaves the native scheduler while a guest runs

- **What:** when the first guest starts, Core 1 switches ISA and stops
  running native threads. Native apps then share Core 0 only, until the
  last guest ends.
- **Why:**
  - The ISA of a core is fixed until that core restarts (`ARCHSEL`).
  - µOS++ on this root is compiled for one ISA, so it can't schedule
    threads on a core of the other ISA.
- **How to relax:** a scheduler that spans both ISAs would need two kernel
  builds sharing one scheduler state. That is a large project. A cheaper
  middle way: switch Core 1 back between guest bursts, but each switch
  restarts Core 1.

### 9.7 One guest ISA at a time

- **What:** Core 1 runs either guests or native threads, never a mix. On a
  given root the guest ISA is always the other one.
- **Why:** the same as 9.6: one ISA per core at a time.
- **How to relax:** not possible on this chip with two cores.

### 9.8 Virtual memory access from guests is slow

- **What:** each load or store of a guest in `0x60000000`–`0x6FFFFFFF`
  traps. The supervisor decodes the instruction and sends the access to
  Core 0 through the mailbox.
- **Why:**
  - The guest's core can't run the soft-MMU library: that library is in
    Core 0's ISA and holds Core 0's page tables.
  - So every access becomes a round trip between the cores (one RPC per
    value).
- **Partial instruction coverage:**
  - `arm_sup` decodes the common Thumb-16 and Thumb-32 loads and stores,
    LDRD/STRD, LDM/STM, VLDR/VSTR/VLDM/VSTM and the exclusive and
    acquire/release forms.
  - `rv_sup` decodes RV32I, RV32C and RV32A.
  - An access it can't decode (for example a PC-relative load into the
    window) ends the task with exit -99.
- **How to relax:**
  - Use `sys_vread` / `sys_vwrite` for blocks (one call per block). This
    is available now.
  - A small TLB on Core 1 that maps a resident page straight into an SRAM
    frame would avoid most round trips, but both cores would then have to
    keep the page tables in step.
  - New instructions can be added to the decoders one by one.

### 9.9 One mailbox for all guest calls

- **What:** the mailbox at `0x2007F000` holds one request at a time. Core 0
  serves it in bursts of up to 16 requests, then lets its own threads run.
- **Why:** simple and safe. Only one guest runs at a time on Core 1, so
  one request slot was enough.
- **How to relax:** a ring of requests, or an inter-core FIFO interrupt
  instead of polling. The gain is small while guests are cooperative.

### 9.10 RISC-V: soft float, and `printf("%f")` size

- **What:** RISC-V apps do floating point in software. A RISC-V app that
  uses `printf` with `%f` carries about 7 KB of libgcc code, so RISC-V
  apps are 20–30 KB against 5–9 KB for ARM.
- **Why:** Hazard3 has no FPU, and each app links its own libgcc (apps
  share code only through libraries).
- **How to relax:**
  - A `printf` without `%f` (a libunix option) would save most of the
    7 KB.
  - Exporting the soft-float routines from the OS, as both roots export
    their C++ runtime, or from a shared library, would remove them from
    every app.

### 9.11 RISC-V guests: a linear frame lookup

- **What:**
  - (its heap now grows: `RV_RPC_HEAP_GROW`, Core 0 gives regions as for
    native apps)
  - a throw in a RISC-V guest searches the frame tables of all modules
    in turn, not a sorted table.
- **Why:**
  - libgcc sorts the tables with `malloc` on the first lookup; in `rv_sup`
    that memory would come from the heap of the task that throws first,
    and stay in use by the others. So `rv_sup` makes that `malloc` fail,
    and libgcc falls back to its linear search.
- **How to relax:**
  - Lookup: a small static area in `rv_sup` for the sorted tables, or
    each module's table sorted at link time by Core 0 (as SCL does for
    ARM's `.ARM.exidx`). It only matters for code that throws often.

### 9.12 Imports are limited to the export list

- **What:** an app can import only the names in the OS's export table (or
  `arm_sup_exports.h` / `rv_sup_exports.h` for guests) and those of its
  libraries (`libraries.md`). Anything else is refused at load.
- **Why:** there is no libstdc++ behind the apps on purpose (newlib's
  libc is there as a library: `libc-arm.lib`, `libc-riscv.lib`).
  Each name exported is code kept in the OS, and each must behave per app
  (heap per slot, exception state per thread).
- **What it means:** header-only C++ works (templates, `<algorithm>`-style
  code). `std::string`, `std::vector` with its out-of-line parts, iostreams
  and the like need library code that isn't exported.
- **How to relax:** export more names, one by one, as apps need them. The
  cost is code size in the OS (or in the supervisors, whose areas would
  grow); or put the code in a library.

### 9.13 `atexit` entries: dynamic list (no fixed cap)

- **What:** an app's `atexit` / global destructor registrations form a
  linked list whose nodes come from the process's heap; the old fixed
  16-entry table is gone. The self-test registers 40 handlers on a free slot
  with a 4 KB heap, runs them in reverse order, and checks the list is empty
  afterwards.
- **Why:** heap nodes make an unused app pay nothing and let the list die
  with the process.
- **Limits:** registration fails only if the process heap cannot allocate
  another node.

### 9.14 Shared libraries: per-slot copies vs fixed-VA global flavor

- **What:** an ordinary shared library (`FK_LIBUNIT`) has up to one copy
  per process slot in the flash app store (dynamic slots up to `MAX_PROC_SLOTS = 16`: up to 16 copies), each
  linked for its slot's PSRAM window; a library that imports from its app
  is linked again with each app that uses it. A self-contained library
  whose members carry the `.unix_share` ELF marker and import only other
  marked/OS libraries becomes one global `FK_LIBSHARE` entry per ISA:
  one flash code copy and data template, with writable data mapped
  privately at a fixed VRAM VA in `0x6F000000`–`0x6FEFFFFF` (see
  `docs/libraries.md` and `PIC.md` §8.8). Library files are listed
  dynamically per ISA (no fixed 24-file cap); at most 15 libraries are
  linked per app.
- **Why:** a per-slot library's globals sit at a fixed address in its
  slot's PSRAM window, and its code is linked to those addresses: two slots
  can't share one copy of the code without a register base for the globals
  (no GOT, `-fno-pic`). The fixed-VA flavor avoids that by fixing the data
  addresses too, so non-PIC code is identical in every process; each
  process maps those VAs to private CoW pages, paying an SMMU trap on every
  writable-data access. Code still runs XIP from flash; VRAM is data-only.
- **How to relax further:** position-independent libraries (`-fPIC` with a
  per-process data base) would also allow one copy in flash for all slots
  without the SMMU data trap, at the cost of a slower access to every
  global and a new ABI/register contract (`PIC.md`).

### 9.15 First-fit slot heap, and no memory protection between apps

- **What:**
  - the slot heap is a simple first-fit list (no size classes);
  - in SRAM, nothing stops an app from writing into another slot or into
    the OS;
  - apps run with the kernel's privilege, except a native app started
    with `exec -u` (user mode, `TLB-SMMU-MIXT.md` 6.4), which can reach only
    its own memory.
- **Why:**
  - For the other apps the MPU (ARM) and PMP (RISC-V) are used only for the
    virtual-memory trap window.
  - Running apps unprivileged would make every OS call a trap.
- **What is isolated:** each app's virtual memory (`0x6xxxxxxx`) is
  private to it (its own ASID), and shared memory is explicit.
- **How to relax:**
  - User mode does this for native apps, with MPU regions (ARM) or PMP
    entries (RISC-V) per app, one trap per OS call and new regions at each
    switch. The guests do not have it yet.
  - A better allocator is easy, but the heap is small.

### 9.16 `rx` / `tx` need a free pool block

- **What:** a file transfer over the serial line fails if the running apps
  leave no pool block as big as the file.
- **Why:** to save SRAM, the transfer borrows the SRAM pool's largest free
  block instead of having its own buffer.
- **How to relax:** a separate buffer costs its size in SRAM; a streamed
  transfer (write to the card chunk by chunk) needs only a few hundred
  bytes, but the whole-file CRC check would have to be done after
  writing.

### 9.17 The RISC-V root's heap budget

- **What:** the RISC-V root's µOS++ heap is what's left between its
  `.bss` + stacks and `arm_sup`. It is 49,456 B with the 12 KB
  main-thread stack, and its peak use over the whole `--all` self-test is
  48,748 B (printed as `OS heap: peak ...` before the totals).
- **Why:**
  - Every static buffer, and the `arm_sup` area, comes out of it.
  - µOS++ allocates thread stacks from it, 2 KB at least each on RISC-V
    (the port's minimum; a smaller static stack is replaced by one from
    the heap).
  - Below the peak the boot stops with `bad_alloc` (it did at 40,592 B);
    at 16.5 KB the root printed nothing at all.
- **How to relax:** `unix_rv.ld` refuses a link with less than 48 KB
  left, so a new static buffer fails at build time. Big temporaries
  borrow memory that is free while they are used: a pool block
  (`pool_tmp`, as `sdbench` does), or, for the PSRAM test at boot, the
  TLB frames before the TLB starts (8 KB).

### 9.18 A bounded number of unwind tables

- **What:** ARM: SCL's registry holds at most `DL_EXIDX_MAX` loaded
  images' unwind tables: `4 × MAX_PROC_SLOTS = 64` (an app's code block,
  its libraries' block and each shared library unit). RISC-V: each process's frame-table list is allocated from
  its heap, with no fixed cap (it was 18, `LIB_HDR_MAX` + 2), natively and
  in `rv_sup`; a failed allocation leaves the table unregistered, with a
  message.
- **Why:** ARM's SCL registry is a fixed array in `unwind-find-exidx.c`; a
  full registry drops a table without an error. RISC-V's list used to be a
  fixed 18-entry array per process.
- **How to relax:** ARM's `DL_EXIDX_MAX` already follows `MAX_PROC_SLOTS`
  (64; each entry costs 20 bytes). RISC-V's list
  grows from the process's heap as modules register.

### 9.19 SD card names, and serial speed

- **What:**
  - files on the card have long names (up to 63 characters, any case);
  - `--push` runs at 115,200 baud, sending 64-byte chunks as hex, each
    acknowledged, which is well under the line's 11.5 KB/s raw.
- **Why:**
  - The FAT32 code keeps a name in 64 bytes (`FAT32_NAME_MAX`).
  - The serial line is the probe's UART.
- **How to relax:**
  - A bigger `FAT32_NAME_MAX` in `fat32`.
  - Binary or base64 chunks would nearly double the speed, and a faster
    baud rate helps if the probe allows it.
  - A card reader is the fast path today.

### 9.20 Streamed SCL relocation and app-store limits

- **What:** SCL patch 0007 streams code from a random-access
  `loader::byte_source` into one contiguous final run-address range, in
  ascending chunk order, with the sorted `.ARM.exidx` appended at the end.
  Fixed caps remain: `MAX_SECTIONS = 64` per module, `MAX_SET = 16` modules
  (app + at most 15 libraries), freestanding/no heap in SCL. The caller
  provides `scratch` (≥32 B), `exidx` scratch (8 B per entry, 4-byte
  aligned), and the RAM area for writable sections. The loader does not
  register unwind tables, run constructors, or commit/roll back flash store
  metadata; the source must remain valid for later symbol/section queries.
  Non-PIC `ET_REL` and supported ARM/RISC-V relocations only (no GOT/TLS).
  The OS keeps 12 MB total app store (two 16 KB directory copies; each
  copy has 256 × 64 B slots with slot 0 a superblock, so 255 usable entries;
  4 KB extents), max 48 PSRAM cached-app entries, fixed 256 KB
  `Cache Data`, dynamically allocated 64 KB library windows; seeded `.lib` ≤1 MB, seeded
  app ≤12 MB, pushed file ≤216 KB.
- **Why:** SCL is freestanding and uses fixed arrays for sections/modules;
  a single ascending sink maps directly to the 4 KB flash sector writer
  without rewriting flash; sorting exidx in RAM needs caller scratch;
  scratch/data/FAT cache and globals/heap/stacks remain separate memory
  users; the store/directory/cache caps are fixed code/board limits.
- **How to relax:** increasing `MAX_SECTIONS`/`MAX_SET` needs SCL table
  and ABI changes; scattering code or back-patching needs a random-write
  store/loader design; exidx could use a smaller/streamed format; store
  capacity needs a bigger store/directory layout; cache entries/Cache Data
  need a dynamic manager; push size is bounded by the SRAM `rx` block. The reduced `huge`
  fixture passed host and ARM board tests; the normal RISC-V image was
  confirmed working with the final streaming fix (user report), with a slow
  boot self-test/test run.

## 10. Open questions

1. **Global destructors in native RISC-V C++ apps (answered).** The
   RISC-V root now has the full runtime (heap, `atexit`, exceptions,
   RTTI), as the ARM root; `rv_sup` too for RISC-V guests.
2. **Constructors in RISC-V guests on the ARM root (answered).** `rv_sup`
   runs them now (`rv_task_run`: the libraries' constructors, the app's,
   `app_entry`, then the destructors), since the libraries.
3. **Step 2 memory (answered).** `arm_sup` grew to 18,256 bytes used in a
   20 KB area at `0x2007A000`. The RISC-V root's RAM went from 496 KB to
   488 KB, and its µOS++ heap is 49,456 B now (from `0x2006DED0` to `0x2007A000`):
   enough to boot, but static buffers must stay small (9.17).
