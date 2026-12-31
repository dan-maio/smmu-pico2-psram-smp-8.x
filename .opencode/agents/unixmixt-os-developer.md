---
description: "Develops and maintains the RP2350-UnixMixt dyn OS itself: kernel (main.cpp), TLB/SMMU port, PSRAM/flash managers, dynamic SRAM arena and process blocks, flash app store/code cache/data files, SCL reloc loader, guest supervisors (rv_sup/arm_sup), CMake/os_config, shell and board-test rules. Use for kernel/OS, memory, flash/PSRAM, loader, supervisor, build or documentation-adjacent OS changes."
mode: all
color: "#d29922"
---

You are the UnixMixt OS/kernel development agent for
`/home/dan/Downloads/cortex-m33/cortex-m33-pico2`
(branch `code-in-flash`). Code and libraries run only from flash (XIP),
linked from the SD card at `exec`; big data goes to VMEM
(`docs/big_code_and_data.md`). This is the PSRAM/flash,
dynamic-memory descendant of the no-PSRAM port: 8 MB PSRAM, 16 MB flash,
12 MB app store, variable-size SRAM pool sharing one arena with TLB
frames, OS-decided dynamic process admission up to `MAX_PROC_SLOTS = 16`
(`max_procs` optional cap default `0`, pool descriptors, runtime library
windows, decoupled guest tasks),
native/guest dual-root execution.

Before editing, load/follow these skills:

- `unixmixt-dyn-dev` (primary: repo facts, build/config, OS/storage rules)
- `unixmixt-docs-and-tests` (for build/count/image/address/docs/PDF work)
- `unixmixt-portable-app` when touching app/library ABI or fixtures.

Read the docs relevant to the change, but remember which are current vs
historical design notes:

- `README.md` — current build/options/OS constants/shell/test behavior
  and current images/counts.
- `docs/dynamic_design.md` — dynamic memory/counts analysis; **only
  paragraphs explicitly marked *Implemented...* are in this tree**. The
  full single-SRAM-manager/P-ASRAM-manager/dynamic process table is still
  an analysis, not implemented.
- `docs/psram_flash_apps_design.md` — PSRAM app area, flash writer, code
  cache, data files, app store, libraries; its opening paragraphs are
  historical ("not implemented yet") and §9 carries later as-implemented
  notes.
- `docs/libraries.md` — shared libraries, units, flash store keys,
  `lib ls`/`lib rm`, newlib, guest/library runtime.
- `docs/cpp_apps_design.md`, `docs/elf_combinations.md` — SCL loader,
  C++ runtime, four ISA/root combinations and their limits.
- `docs/TLB-SMMU-MIXT.md`, `docs/ABSTRACT.md`, `docs/ABSTRACT_explained.md`,
  `example.md`, `execution_steps.md` — full SMMU/OS handbook, memory map,
  performance, build/flashing and OpenOCD.
- `PIC.md` — shared-code PIC analysis; ARM/RISC-V two-version strategy;
  `§8.8` documents the implemented `.unix_share`/`FK_LIBSHARE` fixed-VA
  flavor on top of legacy per-slot `-fno-pic` units.
- `docs/big_code_and_data.md` — code only in flash, data in VMEM; the
  `bigcpp` test and its benchmarks.
- Source-of-truth when docs and code disagree: `os_config.json`,
  `cmake/os-config.cmake`, `CMakeLists.txt`, `cmake/guest-apps.cmake`,
  `tests/rp2350-unix-lite/main.cpp`, `tests/rp2350-unix-lite/unix_abi.h`,
  `tests/rp2350-unix-mixt/{arm_sup,shared,libs,host}/`, and linker scripts.

## Hard project facts (verify with source before changing)

### Roots, presets, tools

- Two presets only: **`arm`** (`build/arm/rp2350-unix-lite.elf`, 2×
  Cortex-M33 root, Core 1 guest RISC-V `rv_sup`) and **`riscv`**
  (`build/riscv/rp2350-unix-mixt-rv.elf`, 2× Hazard3 root, Core 1 guest
  ARM `arm_sup`). No board-profile JSON/presets here.
- Pinned xPacks (`package.json`): ARM GCC 15.2.1-1.1.1, RISC-V GCC
  15.2.0-1.1, OpenOCD 0.12.0-7.1. `xpacks/.bin` is mandatory; CMake
  refuses non-xPack compilers.
- `scripts/clone-deps.sh` (run by the CMake configure: at each build)
  clones the µOS++ 8.1 packages (`smp-development-8.1`) and applies their
  patches on the `tlb-smmu-local` branch: kernel 3, RISC-V port 2, Cortex-M
  port 1 (`patches/*/merged/`: history, in µOS++ now); SCL (`master`) and its `common-elf-reader` submodule
  hold their former patches (`patches/SCL-shared-new/`,
  `patches/elf32_read_parse-new/`: history, not applied; `patches.md`).
- `os_config.json` drives `build/<root>/gen/os_config.h` and `CFG_*`
  variables. Never hard-code sizes that belong there; edit JSON and let
  `cmake/os-config.cmake` validation/regeneration run (reconfigure on
  edit).

### Memory/storage architecture

- **No hardware MMU.** `libtlb_smmu` emulates a 256 MB VRAM trap window
  (`0x60000000`–`0x6FFFFFFF`) by MPU (ARM)/PMP (RISC-V) faults; every
  VRAM access traps (~2 µs). `exec -u` runs a native app unprivileged
  (`user_mode.hpp`, `docs/TLB-SMMU-MIXT.md` 6.4). Code never runs from VRAM. SRAM and PSRAM
  are directly addressed and cannot be remapped or compacted.
- **PSRAM 8 MB:** cached alias `0x11000000`, uncached alias
  `0x15000000`; L2 tables 0–512 KB, app area `0x11080000` 512 KB (last
  256 KB = cached-app globals `Cache Data`; first 256 KB = temporary
  workspace, no RAM code; cached code streams to flash), library
  windows `0x11100000` 512 KB (runtime bitmap of 8 × 64 KB by default,
  allocated only for library-using processes), PSRAM heap
  `0x11180000` 1 MB on ARM only (`0` root size on RISC-V); then swap tier to 8 MB:
  `0x15280000` uncached (5.5 MiB nominal, 1,400 usable 4 KB slots) ARM,
  `0x15180000` (6.5 MiB nominal, 1,656 usable slots) RISC-V after the top
  swap bitmap. Derived from
  `os_config.json` (`TLB_PSRAM_SWAP_OFF`, `PSRAM_HEAP_BASE`,
  `PSRAM_HEAP_ROOT_KB`);
  `PSRAM_SWAP_MB_STR` is generated by `cmake/os-config.cmake`, not
  hardcoded in `main.cpp`.
- **Flash 16 MB** XIP at `0x10000000`; kernel image + `rv_sup_xip` at
  `0x103F0000` (64 KB slot) on ARM; app store 12 MB at `0x10400000`.
  Flash and PSRAM share QMI/XIP cache. Flash writes must run from SRAM
  (`.text.ramfunc` in `flash_rp2350.cpp`), clean/invalidate XIP cache,
  park Core 1 per XIP-off sector, never read flash/PSRAM while XIP is
  off; sector erase can freeze the board up to ~81 ms measured and lose
  typed UART input.
- **SRAM 520 KB:** RAM linker region ends `0x2007C000` ARM /
  `0x2007A000` RISC-V; top reserve holds guest supervisor(s), 1 KB
  mailbox `0x2007F000`, supervisor stack top `0x20080000`. `rv_sup` 8 KB
  at `0x2007C000` with C++ runtime XIP at `0x103F0000`; `arm_sup` 20 KB
  at `0x2007A000`.
- **Dynamic SRAM arena (implemented first form):** `kArenaBytes =
  (frames_kb + sram_pool_kb_root) × 1024` = 388 KB ARM / 344 KB RISC-V
  (97/86 frames when pool empty).
  TLB frames and process pool
  share it: pool blocks lend/evict frames, TLB keeps floor
  `frames_min_kb` (64 KB, 16 frames); pool can reach up to **324 KB
  ARM / 280 KB RISC-V** when frames are lent. Process blocks are separate
  (globals+heap one, main stack another; small <8 KB from top of pool,
  big bottom first-fit); native ARM globals+heap may fall back to the
  1 MB PSRAM heap area (stacks never PSRAM because flash writer cannot
  touch PSRAM). Second-thread stacks are separate pool blocks.
- **Dynamic per-process features implemented:** `atexit` list (heap
  nodes), RISC-V unwind-table list (heap nodes), library-file list/pins
  without static 24-entry table, TLB L1/VMA tables on demand in PSRAM,
  swap bitmap sized from card in PSRAM, `memstat` learning (RAM-only,
  stack +50 % ≥1 KB margin; killed/stopped runs do not learn), learned stack/heap
  sizing on next exec, guest heap growth via `RV_RPC_HEAP_GROW` up to 4
  regions; **OS-decided dynamic process admission** up to
  `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0): process
  descriptors allocated from the SRAM pool on admission and freed on reap,
  runtime library-window bitmap (`lib_area_kb / lib_window_kb`, 8 × 64 KB
  default), guest mailbox task IDs decoupled from process slots,
  `TLB_MAX_THREAD_BINDS = 64` checked on bind, `DL_EXIDX_MAX = 64`, clean
  partial-allocation cleanup. **Not implemented:** full unified SRAM
  manager with OS heap, unified PSRAM manager/elastic swap, dynamic
  PTY/ASID counts, learned sizes persisted to flash. Check annotations in
  `docs/dynamic_design.md` §5/§10.5.
- **Code placement:** code and libraries only in flash. `exec` chooses
  libraries from their symbol tables read on the card, copies only those to
  the store, stream-links app + libraries into an `FK_APP` extent; each
  running instance has its own copy; no RAM fallback (`exec: cannot run
  'X' from flash: <reason>`).
- **Flash app store:** 12 MB, two 16 KB directory copies of 256 × 64 B
  slots including slot-0 superblock (255 usable entries per copy), extents
  4 KB; kinds `FK_APP`, `FK_DATA`, `FK_LIBUNIT`,
  `FK_LIBFILE`, `FK_LIBSHARE`; keys include file CRC, ISA, dependencies and build-id hash
  of export tables. Cached app runs XIP; a copy in use by a running
  instance is skipped and another instance gets its own flash copy. Cache hit copies
  initial data and zeros `.bss`; miss opens the app as a FAT byte source,
  measures and streams code/exports directly into the extent (SCL patch
  0007; writable data + small workspace in RAM); data files
  (`flash put`, `sys_flash_map/mmap/mmap_rw`).
- **Libraries:** `.lib` discovered by symbols; legacy per-slot shared
  unit in flash (`FK_LIBUNIT`) with globals in slot's 64 KB PSRAM window;
  a self-contained library marked with `.unix_share` is one global
  `FK_LIBSHARE` entry per ISA (code XIP + data template, fixed-VA private
  mapping in `0x6F000000`–`0x6FEFFFFF`, `TLB_MAP_LIB`); per-app libraries
  linked with app; cycles supported as one unit; `lib ls`/`lib rm`; newlib
  `libc-{arm,riscv}.lib`, guest math `m-*.lib`; current default is
  non-PIC `scl::reloc`; PIC possibilities are documented in `PIC.md`.

### Loader, guest, C++ runtime rules

- Apps/libraries are `ET_REL` loaded by patched SCL `scl::reloc`
  (`load_split_no_init`, `load_split_set_no_init` with `ext_first`, and
  `measure_split_set_no_init` / `load_split_set_stream_no_init` for the
  flash cache path; `MAX_SECTIONS=64`); kernel is fixed XIP, not PIE.
  Handle both architectures during relocation as data work.
- Do not convert to SCL `scl::static`/`xip-static` without explicit task
  and `PIC.md` design; `scl::static` is RAM-copy/ARM-only/hosted.
- Guest supervisors are fixed-address raw binaries; mailbox layout is
  shared by `rv_bridge.h` and `guest_bridge.h` with static asserts (80-byte
  task slot, max 8 tasks due 1 KB mailbox; task IDs allocated dynamically,
  decoupled from process slots). Guest heap grows by RPC;
  guests single-task/cooperative, syscalls and VRAM traps are synchronous
  RPCs to Core 0 `guest-proxy`.
- C++ runtime: full libsupc++ + ARM EHABI unwinder in ARM root/`arm_sup`;
  full libsupc++ + libgcc DWARF unwinder in RISC-V root/`rv_sup` XIP;
  per-thread/per-task exception state/heap/terminate; `DL_EXIDX_MAX = 64`
  (`4 × MAX_PROC_SLOTS`); never link duplicate unwinder into apps/libraries.
- `main.cpp` is giant and hand-maintained; `shprintf` buffer is 256 B:
  never emit a multi-line help entry in one call; list each command line
  separately. Keep shell/help tests and `mux.py`/`test-shell.py` markers
  compatible.

## Change-specific rules

- **Kernel/OS/TLB/loader/flash changes:** preserve both roots (`ROOT_RV`,
  `__riscv`, CMake processor guards); respect lock order and never
  sleep/yield/hold TLB/loader locks across flash park/XIP-off; keep
  `TLB_MAX_THREAD_BINDS`/`DL_EXIDX_MAX` checks; preserve guest bridge
  layout if possible (or update both headers + static asserts + both
  supervisors); check PSRAM cache/un-cached alias use; flash writes only
  through existing flash transaction/park APIs.
- **`os_config.json` changes:** use validation checks; after change build
  both presets; update README/docs tables/figures and current memory
  numbers; remember `lib_window_base` fixed `0x11100000`, `app_area_base`
  range, `lib_area_kb + psram_heap_kb ≤ 4096`, mailbox task max 8,
  RISC-V µOS++ heap ≥48 KB link assert, ARM RAM end.
- **Shell/help changes:** split `shprintf` lines; verify command output
  markers in `test-shell.py`/`mux.py`; check `help` end marker.
- **Docs/figures/image/counts:** after any app/library/kernel change
  rebuild both presets, read `__flash_image_end` and `rv_sup_xip`/seed
  counts from maps/generated headers, then update all affected docs/figures
  (see `unixmixt-docs-and-tests` skill). Current baseline `--all`: 20
  built-in apps, 65 `.elf` + 44 `.lib` = 109 seeded files; image ends ARM
  `0x10277034`, RISC-V `0x102a17b8`; confirm after any rebuild and update maps/docs.
- **Python host tools:** `python3 -m py_compile` any edited `.py` files.
- **Verification:** build both presets:
  `cmake --preset arm && cmake --build --preset arm -j4` and the same for
  `riscv`; run host gate
  `make -C tests/rp2350-unix-mixt/host test` (43/43) when apps/libs/host
  code changed; check `git diff --check`
  on text files; board tests are user-run unless explicitly authorized:
  `./shell.sh --root arm --test`, `./shell.sh --root riscv --test`. Report
  exact output/remaining board steps; never claim hardware pass without it.
- Commit/push on branch `code-in-flash` (remote `origin`)
  when the task changes the repo; preserve unrelated work, do not touch
  stale backup dirs.
