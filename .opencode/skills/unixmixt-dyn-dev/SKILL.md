---
name: "UnixMixt Dyn Development (PSRAM, Flash Store, Dynamic Memory)"
description: "Work safely in RP2350-UnixMixt dyn (cortex-m33-pico2, branch code-in-flash): two ARM/RISC-V roots, PSRAM app area/library windows/heap/swap, 16 MB flash and 12 MB app store/code cache/data files, dynamic SRAM arena and process memory learning, SCL reloc loader, guest supervisors, os_config.json, CMake presets, host portability gate, docs/figures/address bookkeeping and board tests. Use for any OS/kernel/loader/memory/flash/PSRAM/supervisor/build/script/doc change in this repository."
---

# UnixMixt Dyn Development

Use this skill for every change in
`/home/dan/Downloads/cortex-m33/cortex-m33-pico2`
(branch `code-in-flash`: code and libraries only in flash, linked from
the SD card at `exec`; big data in VMEM; `docs/big_code_and_data.md`). For new apps/libraries also load
`unixmixt-portable-app`; for docs/counts/PDFs/tests load
`unixmixt-docs-and-tests`.

## 1. Read before editing

Read the current docs and code, noting that a few design docs retain old
planning paragraphs:

| Need | Read |
|---|---|
| Current overview, build, options, shell, tests, images/counts | `README.md` |
| Apps, host portability, needs, flash cache, data files, C++/EH, UOSAPI | `docs/new_app.md` |
| Libraries, symbols, units/store, newlib, PSRAM windows, fixtures | `docs/libraries.md` |
| `scl::reloc`, C++ runtime, native/guest cases | `docs/cpp_apps_design.md`, `docs/elf_combinations.md` |
| PSRAM app area, flash writer, code cache, data files, store, libraries, µOS++ API | `docs/psram_flash_apps_design.md` (read *as implemented* notes in §9; intro is historical) |
| Dynamic memory/counts analysis and what is actually implemented | `docs/dynamic_design.md` (only `*Implemented...*` paragraphs apply; most of §5 is still design) |
| Shared-code/PIC feasibility and two-version strategy | `PIC.md` |
| SCL::static vs SCL::reloc for the exec path | `scl-static.md` |
| Code in flash, data in VMEM; `bigcpp` benchmarks | `docs/big_code_and_data.md` |
| Full OS shell, SMMU, guest switch, OpenOCD, app-writing handbook | `docs/TLB-SMMU-MIXT.md` |
| High-level overview/memory/performance/counts | `docs/ABSTRACT.md`, `docs/ABSTRACT_explained.md`, `example.md`, `execution_steps.md` |
| Host Linux gate | `tests/rp2350-unix-mixt/host/README.md`, `host/unix_host.h` |

Detailed verified references in this skill:

- `references/configuration-and-build-reference.md` — tools, patches,
  presets, every `os_config.json` key/value/validation, CMake options,
  generated outputs, `shell.sh` options, current seed counts and image
  addresses.
- `references/runtime-memory-storage-reference.md` — SRAM/PSRAM/flash/
  VRAM maps, dynamic arena/frames/pool, `memstat`/learned sizes, app area,
  library windows, PSRAM heap/swap, app store/code cache/data files,
  libraries, guest supervisors/mailbox/RPC and shell commands.

**Current code/config is authoritative.** Design docs keep historical
sections; use their *as implemented* / *Implemented* notes for current
behavior.
Verify current values with `os_config.json`, `cmake/guest-apps.cmake`,
maps and `main.cpp` before updating docs.

## 2. Hard facts

### Roots, presets, tools

| Preset | Root | Build dir | Image |
|---|---|---|---|
| `arm` | 2× Cortex-M33; Core 1 guest Hazard3 (`rv_sup`) | `build/arm` | `rp2350-unix-lite.elf` |
| `riscv` | 2× Hazard3; Core 1 guest Cortex-M33 (`arm_sup`) | `build/riscv` | `rp2350-unix-mixt-rv.elf` |

- No WeAct/pico2 profiles in this tree: `os_config.json` is the only
  profile, `CMakePresets.json` has `arm` and `riscv`.
- Pinned xPacks: ARM GCC 15.2.1-1.1.1, RISC-V GCC 15.2.0-1.1, OpenOCD
  0.12.0-7.1. CMake rejects a compiler outside `xpacks/.bin`.
- `scripts/clone-deps.sh` (run by the CMake configure: at each build)
  clones/patches the µOS++ 8.1 packages (`smp-development-8.1`,
  `tlb-smmu-local`: kernel 3, RISC-V port 2, Cortex-M port 1;
  `patches/*/merged/`: history, in µOS++ now);
  SCL-shared-new (`master`) and its `common-elf-reader` submodule hold
  their former patches (`patches/SCL-shared-new/`,
  `patches/elf32_read_parse-new/`: history, not applied).
- Board: Waveshare RP2350-PiZero, 250 MHz default, 520 KB SRAM, 8 MB
  PSRAM, 16 MB flash, SD FAT32 + raw swap partition. CMSIS-DAP XV-Link
  `0416:5951` for SWD flashing and UART0.

### Memory and storage (current defaults)

- **No hardware MMU.** `libtlb_smmu` traps the 256 MB virtual window
  `0x60000000`–`0x6FFFFFFF` via MPU/PMP and emulates accesses (~2 µs
  hit); code never runs from VRAM. SRAM/PSRAM are physically addressed
  and cannot be compacted or remapped.
- **SRAM 520 KB:** linker RAM ends `0x2007C000` ARM / `0x2007A000`
  RISC-V. Top reserve: `rv_sup` 8 KB at `0x2007C000` (ARM root) or
  `arm_sup` 20 KB at `0x2007A000` (RISC-V root), mailbox 1 KB at
  `0x2007F000`, supervisor stack top `0x20080000`. ARM µOS++ heap 32 KB
  + boot stack 8 KB in linker script; RISC-V heap is rest of RAM (~50 KB
  at current config, link requires ≥48 KB, self-test peak ~48.7 KB).
- **SRAM arena:** `frames_kb 128 + sram_pool_kb_root` = **388 KB ARM /
  344 KB RISC-V** (97/86 4 KB frames when pool empty). TLB frames can be
  lent to the process pool down to floor `frames_min_kb` 64 KB (16
  frames); max pool **324 KB ARM / 280 KB RISC-V**. Globals are in PSRAM
  `Cache Data` (or library window/fixed VA), with heap and main stack as
  separate pool blocks (the cached path is the only one; without PSRAM
  exec refuses the app). Blocks <8 KB allocate from top of pool, big blocks first-fit
  from bottom. ARM root heap blocks (first or grown) may fall
  back to the 1 MB PSRAM heap area; stacks stay in SRAM.
- **PSRAM 8 MB:** cached `0x11000000`, uncached `0x15000000`.
  - `0–512 KB`: L2 page tables (512 KB, 256 L2 tables).
  - `0x11080000` +512 KB (`app_area_kb`): last 256 KB `Cache Data`
    (globals of cached apps); first 256 KB temporary workspace, no RAM
    code (`app_area_blocks 96`). Cached code streams into
    flash (SCL patch 0007), not bounded by this 256 KB.
  - `0x11100000` +512 KB (`lib_area_kb`): runtime bitmap of
    `lib_area_kb / lib_window_kb` windows (8 × 64 KB default), allocated
    only for library-using processes and freed at exit; header 528 B then
    globals of slot units.
  - `0x11180000` +1 MB (`psram_heap_kb`): ARM root native/guest heap
    growth fallback; RISC-V keeps it as swap.
  - Swap tier to 8 MB: ARM uncached `0x15280000` (5.5 MiB nominal),
    RISC-V `0x15180000` (6.5 MiB nominal); boot-sized swap bitmap kept at top of PSRAM leaves
    1,400 / 1,656 usable 4 KB slots for a 1 GB card.
- **Flash 16 MB** at `0x10000000`, XIP via 16 KB cache shared with PSRAM:
  kernel image XIP; ARM root also embeds `rv_sup` C++ runtime XIP at
  `0x103F0000` (64 KB slot, current size 0x8448); 12 MB app store
  `0x10400000`–`0x10FFFFFF` for code cache and data files.
- **Flash writes:** `flash_rp2350.cpp` runs from SRAM (`.text.ramfunc`),
  cleans XIP cache, saves/restores QMI/PSRAM settings, parks Core 1 per
  XIP-off sector, erases/programs via ROM; never read flash/PSRAM while
  XIP is off; sector erase can freeze board up to ~81 ms (measured) and
  drop typed UART bytes.
- **App store:** two 16 KB directory copies + CRC superblocks, each
  256 × 64 B slots including slot-0 superblock (255 usable entries);
  extents 4 KB; kinds `FK_APP`, `FK_DATA`, `FK_LIBUNIT`,
  `FK_LIBFILE`, `FK_LIBSHARE`; keys include file CRC/size/ISA/dependency units/build-id
  hash. Cached app runs XIP; a copy in use is skipped and another
  instance gets its own flash copy. Cache hit copies initial `.data` and
  zeros `.bss`; miss opens the app as a FAT `byte_source`, measures and
  streams code/exports directly into the extent (patch 0007; only writable
  data + temp workspace in RAM); data files
  (`flash put`, `sys_flash_map`, `sys_flash_mmap`, `sys_flash_mmap_rw`).
- **Libraries:** `.lib` sources in `tests/rp2350-unix-mixt/libs/` built
  by its **Makefile** (not CMake `app_lib` — that rule is not in this
  tree); raw file cached as `FK_LIBFILE`, shared linked unit per slot
  `FK_LIBUNIT` (code XIP in store, globals in slot's PSRAM window,
  initial globals image in extent), per-app libraries linked with app,
  cycles one unit, constructors/finalizers ordered, `lib ls`/`lib rm`.
  Newlib is `libc-arm.lib` / `libc-riscv.lib`; guest math `m-isa.lib`.
  A self-contained library marked with a `.unix_share` ELF section is a
  global `FK_LIBSHARE` entry: one flash code copy and data template, fixed
  data VA in `0x6F000000`–`0x6FEFFFFF` (`TLB_LIB_FIXED_BASE/SIZE`,
  `TLB_MAP_LIB`), mapped copy-on-write per process after
  `tlb_space_init`; `shc` and `cppsh` are the marked test libraries,
  `shx`/`sh-cppsh` their test apps; code
  never runs from VRAM and every writable-data access traps. Current
  loader is non-PIC `scl::reloc`; see `PIC.md` (section 8.8 for the
  implemented SMMU-aliased technique) for PIC possibilities and ARM/RISC-V
  two-version strategy.
- **Dynamic features implemented so far** (check annotations in
  `docs/dynamic_design.md` §10.5 and `main.cpp`):
  - `atexit` list on process heap, RISC-V unwind-table list on heap,
    library-file list/pins dynamic (no fixed small table);
  - TLB L1/VMA tables on demand in PSRAM; swap bitmap sized from card in
    PSRAM;
  - SRAM frames + process pool share one arena implementing frame
    lending/eviction/floor and poison/frame checks;
  - OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16`:
    `max_procs` optional cap default 0, descriptors (~0.9 KB) from the SRAM
    pool on admission/freed on reap, runtime library windows, guest mailbox
    task IDs decoupled from slots, `TLB_MAX_THREAD_BINDS = 64` checked on
    bind, `DL_EXIDX_MAX = 64`, partial-allocation cleanup;
  - process globals+heap and stack separate blocks, size-based placement
    (small from top <8 KB, big from bottom), PSRAM heap area fallback for
    ARM heap blocks;
  - `memstat` measures stack/heap high-water marks; next runs get learned
    RAM-only sizes (`UNIX_APP_NEEDS` remains minimum; +50 % stack margin,
    ≥1 KB; killed/stopped runs do not learn; a run that used its whole stack
    learns twice that stack);
  - guest heap grows via `RV_RPC_HEAP_GROW` up to 4 extra regions per
    task.
  - Not implemented: full unified SRAM manager with OS heap, unified
    PSRAM manager/elastic swap, dynamic PTY/ASID counts, persistent learned
    sizes, arbitrary-layout SCL page-aware loader, PSRAM/SD code stores.
    Do not assume design sections are code.

### Loader, guest, C++ runtime

- Apps/libraries are `ET_REL` loaded by patched SCL `scl::reloc`
  (`load_split_no_init`, `load_split_set_no_init(ext_first)`, and the
  source-backed `measure_split_set_no_init` /
  `load_split_set_stream_no_init` for the flash cache path); kernel is
  fixed XIP. The loader relocates both ARM and RISC-V objects as data
  work. `MAX_SECTIONS=64`. `scl::static`/`xip-static` are not drop-in
  substitutes.
- Guest supervisors are raw binaries at fixed SRAM addresses; mailbox
  task slot is 116 B, max 8 tasks (1 KB mailbox). Guest task IDs are
  allocated dynamically and decoupled from process slots (`guest_max_tasks`
  1..8, independent of `max_procs`). Keep `rv_bridge.h` and
  `guest_bridge.h` in sync (static asserts guard size).
- Guest apps are cooperative single-task; `sys_thread_create()` returns
  -1; guest syscalls/VRAM traps are synchronous RPCs to Core 0
  `guest-proxy`; guest heap can grow via RPC; progress prints and
  `sys_should_stop()` matter.
- C++ runtime lives in OS/supervisors, not apps/libraries: full libsupc++
  + ARM EHABI unwinder (ARM root and `arm_sup`), full libsupc++ + libgcc
  DWARF unwinder (RISC-V root and `rv_sup` XIP at `0x103F0000`); per
  thread/task exception state and heap; no duplicate unwinder in app/lib.
  RISC-V EH modules use `app_elf_eh.ld` + `crtbegin-rv.o`/`crtend-rv.o`.
- Shell `shprintf` uses fixed 256-byte buffer: print help entries one per
  call, never one big multi-line string.

## 3. Change-specific rules

### Kernel/TLB/loader/flash changes

- Preserve both roots (`ROOT_RV`, `__riscv`, CMake processor guards);
  build both presets.
- Keep lock ordering and never hold TLB/loader/flash locks while sleeping,
  yielding, or across XIP-off; `flash_park_core1()` waits guest supervisor
  park; don't add flash/PSRAM access during XIP-off.
- Do not hard-code sizes in `main.cpp`: use `os_config.json`/generated
  defines (`PSRAM_SWAP_MB_STR` is generated too); update
  `os-config.cmake` validation if adding keys; keep
  `TLB_MAX_THREAD_BINDS = max_procs × (2 + uos_threads_per_proc) ≤64`,
  `DL_EXIDX_MAX ≥ max(16,4×max_procs)`, mailbox task cap ≤11, and
  `lib_area_kb + psram_heap_kb ≤4096`.
- Preserve process/guest/loader invariants (`lib_hdr_t`, `rv_task_slot_t`,
  `unix_api_t` append-only syscall table, build-id keying of app store).
- Flash writes only via existing store/flash APIs; power-cut safety
  writes entry last; cache clean/invalidate before executing changed
  code.
- Code runs only from flash: no RAM code path; `exec` refuses an app it
  cannot place in flash, with the reason.

### Apps/seed/library changes

- Source changes alter embedded seed arrays and can move image ends.
  Rebuild both presets; update every current address/count doc figure
  (see `unixmixt-docs-and-tests`).
- Current `--all` baseline: 20 built-in apps, 64 `.elf` + 44 `.lib` = 104
  seeded files, 22 library test apps, 44 libraries. Built-in list comes
  from `BUILTIN_APPS` in `cmake/guest-apps.cmake`; `--all` also builds
  standalone examples and `libs/`. Verify counts if adding/removing any.
- `EXTRA_APPS`/seeded file max from `seed-apps.py --max` is now the app
  store size (12 MB; the kernel image must still fit below it), because
  cached code streams from FAT to flash. `xfer.py` push limit still reads
  `os_config` min of ARM/RISC-V pools (216 KB) and runtime pool free block
  can be smaller; large apps are seeded with `--app`. FAT names ≤63 chars,
  letters/digits/`-`/`_`, one dot, no duplicates/`README.TXT`. `.lib`
  seeded max 1 MB. Optional `huge` fixture (8,000 functions / 32,768-word
  table; >300 KB loaded code, >500 KB file; not in `--all`) is built in
  `tests/rp2350-unix-mixt/huge/` and added with `--app`, or checked by the
  host stream test. The reduced fixture passed ARM board tests; the normal
  RISC-V board was confirmed working with the final streaming fix (user
  report), with a slow boot self-test/test run.
- Read `docs/new_app.md` and `docs/libraries.md` before touching app
  ABI/examples; run host gate for every app/library edit.

### Shell/help/tools

- Test `help` output through final commands (includes `lib`, `flash`,
  `memstat`, `bench`, etc.) and prompt/markers used by `mux.py --test`
  and `test-shell.py`.
- Host Python edits: `python3 -m py_compile <file>`.
- `shell.sh --test` without `--root` attaches to running board; with
  `--root` builds/flashes and implies `--all`; `--mux`/`--pty`/`--test`
  without root don't build/flash. Respect `--dev`/`DEV`, serial port
  exclusive.

### Docs/figures/commit

- After build, get `__flash_image_end` from maps/ELF (or `readelf`), seed
  counts from `gen/seed_apps*.h`/README, `rv_sup_xip` size/address, then
  update all affected docs/figures/PDFs and grep old values.
- Do not run `git diff --check` across binary PDFs; restrict to text.
- Commit and push on branch `code-in-flash` (remote `origin`) when the
  task changes repo; preserve unrelated work and never delete stale backup
  dirs (e.g. `(copy 1)`).

## 4. Build and test commands

```sh
# both roots (required after firmware/app/library/config changes)
cmake --preset arm   && cmake --build --preset arm -j4
cmake --preset riscv && cmake --build --preset riscv -j4

# host-Linux portability gate (apps, libraries, fixtures, solvers, shm_cpp)
make -C tests/rp2350-unix-mixt/host test

# build+flash+run everything on board (user runs hardware unless authorized)
./shell.sh --root arm --all
./shell.sh --root riscv --all
./shell.sh --root arm --test
./shell.sh --root riscv --test
./shell.sh --root arm --mux
./shell.sh --root riscv --mux
./shell.sh --test              # attach to running board, no build/flash
./shell.sh --push file.elf     # serial copy to SD, no reflash
./shell.sh --cmd "free"        # one shell command over serial
```

Board serial: XV-Link/CMSIS-DAP; one program on port; `--mux` has split
screen panes with independent scrollback, focus pane before sending keys
(e.g. `x` to `shm_cpp` pair); `--pty` uses Linux PTYs; close other serial
readers.

## 5. Fast troubleshooting

| Symptom | Likely cause / fix |
|---|---|
| CMake: compiler not under `xpacks/.bin` | old build folder/missing xpm; `xpm install`, `cmake --fresh --preset arm|riscv` |
| `micro-os-plus-iii is missing` | run `scripts/clone-deps.sh` (or configure again); patches applied on branch `tlb-smmu-local` |
| `the patches in ... do not apply` | a patch in `patches/` does not fit the pinned commit; fix it, or delete `build/xpacks` after changing one in place |
| kernel link: image runs into app store / RAM overflow / RISC-V heap <48 KB | reduce `os_config` pools/stacks/frames/apps; check `unix.ld`/`unix_rv.ld` asserts |
| `cache: no SRAM pool block` | pool full/fragmented; `free`, `ps`, smaller needs, big data to VRAM/PSRAM heap; kill apps |
| flash cache miss hangs/lost keys | flash erase up to ~81 ms; don't type during fill; park guest/Core1 failure; check flash log |
| `exec: cannot run 'X' from flash: <reason>` | no room in the 12 MB store (copies of running apps can't be dropped), no SRAM for heap/stack, or a link error; free room with `flash rm`/`lib rm` or stop apps |
| `lib rm` refused | unit/app in use by running process; kill first |
| guest `Core 1 did not leave scheduler` | native Core1 thread held interrupts during long SD swap/syscall; check timeouts/locks |
| app stack overflow/corruption | raise `.stack`/`.thread_stack`; learned sizing helps after clean runs but never traps overflow automatically |
| `help` truncated | `shprintf` 256-byte buffer; split lines |
| RISC-V guest solver looks stalled | single-task cooperative guest + soft float + Core0 RPC; check progress lines/`ps`; expected slower |
| Host test fails only on Linux | guard `unix.h`/`unix_abi.h`/`UNIX_APP_NEEDS`; include `host/unix_host.h` under `__linux__`; check POSIX semantics |
| image address/count mismatch docs | rebuild both roots, read actual map addresses and seed counts, sweep docs/figures/PDFs |
