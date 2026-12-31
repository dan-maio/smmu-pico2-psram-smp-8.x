# Configuration and build reference — dyn/PSRAM tree

Verified against `cortex-m33-pico2` (branch `code-in-flash`) on
22 December 2026. Re-check with the current tree
before editing; update this file when build/config changes.

## 1. Tools, clones and patches

- Pinned in `package.json` and linked into `xpacks/.bin/` by `xpm install`:
  - `@xpack-dev-tools/arm-none-eabi-gcc` `15.2.1-1.1.1`
  - `@xpack-dev-tools/riscv-none-elf-gcc` `15.2.0-1.1`
  - `@xpack-dev-tools/openocd` `0.12.0-7.1`
  - `@xpack-dev-tools/cmake` `3.31.9-1.1`, `@xpack-dev-tools/ninja-build` `1.13.1-1.1`
- `CMakeLists.txt` requires `CMAKE_C_COMPILER` under the project's
  `xpacks/.bin/`; `shell.sh` runs `xpm install` if the folder is missing
  or incomplete.
- Host requirements: CMake ≥3.25 for presets (`cmake_minimum_required`
  3.20), Ninja, Python 3, Git, xpm.
- `scripts/clone-deps.sh` (run by the CMake configure, so at each build) clones under `build/xpacks/` at pinned commits and applies the patches below (µOS++ 8.1; history of cortex-m33-pico2's `smp` setup: `patches.md`):
  - `@micro-os-plus/micro-os-plus-iii` branch `smp-development-8.1` + 3
    patches in `patches/micro-os-plus-iii/` (applied on local branch
    `tlb-smmu-local`);
  - `micro-os-plus-iii-cortexm`, `micro-os-plus-iii-riscv` branches
    `smp-development-8.1`, with 1 and 2 patches in
    `patches/micro-os-plus-iii-cortexm/` and `-riscv/`;
    `micro-os-plus-iii-devices-rp2xxx` branch `smp` (no 8.1 branch);
  - `@dan-maio/SCL-shared-new` branch `master` + `common-elf-reader`
    submodule, at a commit that holds the 7 patches in
    `patches/SCL-shared-new/` and the 1 in `patches/elf32_read_parse-new/`
    (history, not applied).
  - Overrides: `UOS_GIT_BASE`, `UOS_KERNEL_BRANCH`,
    `UOS_CORTEXM_BRANCH`, `UOS_RISCV_BRANCH`, `UOS_RP2XXX_BRANCH`,
    `SCL_GIT_BASE`, `SCL_BRANCH`.

## 2. Presets, roots, final images

No WeAct/pico2 board profiles here: one `os_config.json`, two root
presets.

| Preset | Root | Toolchain | Build dir | Final ELF |
|---|---|---|---|---|
| `arm` | 2× Cortex-M33 SMP; Core 1 guest Hazard3 (`rv_sup`) | `cmake/toolchains/arm-none-eabi-gcc.cmake` | `build/arm` | `rp2350-unix-lite.elf` |
| `riscv` | 2× Hazard3 SMP; Core 1 guest Cortex-M33 (`arm_sup`) | `cmake/toolchains/riscv-none-elf-gcc.cmake` | `build/riscv` | `rp2350-unix-mixt-rv.elf` |

Board: Waveshare RP2350-PiZero (RP2350B, 520 KB SRAM, 16 MB QSPI flash,
8 MB QSPI PSRAM, microSD). Presets: Ninja, `xpacks/.bin` first in PATH,
`INTERACTIVE_SHELL=ON`; `shell.sh` also forces `-DINTERACTIVE_SHELL=ON`.

## 3. `os_config.json` — current keys, values, derived values

`cmake/os-config.cmake` converts every section/key to uppercase defines in
`build/<root>/gen/os_config.h` and decimal `CFG_<KEY>` CMake variables;
editing the JSON triggers reconfigure. Missing/non-numeric values fail.

| Section / key | Value | Meaning |
|---|---:|---|
| `sram.frames_kb` | `128` | nominal 4 KB page frames of TLB in shared SRAM arena |
| `sram.frames_min_kb` | `64` | TLB floor in arena (16 frames), kept when pool borrows |
| `sram.max_procs` | `0` | optional compatibility cap on concurrent processes; `0` = OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (descriptors from the SRAM pool) |
| `sram.default_stack_kb` | `16` | default main-thread stack |
| `sram.thread_stack_kb` | `4` | default second-thread stack, allocated at create |
| `sram.uos_threads_per_proc` | `2` | extra µOS++ API threads allowed (ARM root); stacks from heap |
| `sram.default_heap_kb` | `8` | default initial heap |
| `sram.sram_pool_kb_arm` | `260` | ARM root nominal pool contribution to SRAM arena |
| `sram.sram_pool_kb_riscv` | `216` | RISC-V root nominal pool contribution (rest of RAM stays µOS++ heap) |
| `guest.guest_max_tasks` | `6` | mailbox guest tasks 1..8 (1 KB mailbox), allocated dynamically independent of process slots |
| `psram.app_area_base` | `"0x11080000"` | PSRAM app area base (cached alias) |
| `psram.app_area_kb` | `512` | app area size; last 256 KB cached apps' globals (`Cache Data`), first 256 KB temporary workspace, no RAM code (code streams to flash) |
| `psram.app_area_align` | `32` | block alignment (power of 2, ≥8) |
| `psram.app_area_blocks` | `96` | app-area block table entries |
| `psram.lib_window_base` | `"0x11100000"` | fixed library-window base (must equal `0x11100000`) |
| `psram.lib_window_kb` | `64` | one dynamically allocated process library window; header 528 B + globals |
| `psram.lib_area_kb` | `512` | library-window pool size: multiple of `lib_window_kb`, ≤4096; 512/64 = 8 runtime-allocated windows, used only by library-using processes and freed at exit |
| `psram.psram_heap_kb` | `1024` | ARM root PSRAM heap area (`PSRAM_HEAP_ROOT_KB`; 0 on RISC-V); taken from swap |
| `flash.flash_base` | `"0x10000000"` | XIP flash base |
| `flash.flash_mb` | `16` | flash size (hardware match) |
| `flash.app_store_base` | `"0x10400000"` | flash app store base, 4 KB aligned, above kernel |
| `flash.app_store_mb` | `12` | app store size (code cache + data files) |

### Derived and checked values (`cmake/os-config.cmake`)

- `CFG_SRAM_POOL_KB` = ARM/RISC-V pool key; `SRAM_POOL_KB` emitted.
- `MAX_PROC_SLOTS = 16` emitted as the explicit trap-safe process-slot bound.
- `CFG_TLB_MAX_THREAD_BINDS = MAX_PROC_SLOTS × (2 + uos_threads_per_proc)`
  (currently 16×4 = 64, must ≤64); emitted as `TLB_MAX_THREAD_BINDS` and
  checked on bind.
- `CFG_DL_EXIDX_MAX = 4 × MAX_PROC_SLOTS` (currently 64); passed by
  `CMakeLists.txt` as `DL_EXIDX_MAX` compile definition.
- `PSRAM_HEAP_BASE = LIB_WINDOW_BASE + LIB_AREA_KB*1024` =
  `0x11180000` currently; `PSRAM_HEAP_ROOT_KB` = 1024 ARM / 0 RISC-V;
  `TLB_PSRAM_SWAP_OFF = (LIB_WINDOW_BASE-0x11000000) + (LIB_AREA_KB +
  PSRAM_HEAP_ROOT_KB)*1024` = 2.5 MB ARM (`0x15280000` uncached) / 1.5 MB
  RISC-V (`0x15180000` uncached); passed as compile definition.
  `PSRAM_SWAP_MB_STR` is generated by `cmake/os-config.cmake` from 8 MB
  minus that offset, not hardcoded in `main.cpp`.
- Validation checks include: `max_procs` 0..16 (0 = dynamic);
  `guest_max_tasks` 1..8 (independent of `max_procs`); `frames_kb`
  multiple 4, 4..2048 (`TLB_MAX_FRAMES 512`);
  `frames_min_kb` multiple 4, 32..frames_kb; stacks 1..64 KB; thread-bind
  product ≤64; each pool multiple of 4 KB and ≥
  `default_stack_kb+default_heap_kb+thread_stack_kb`; app area inside
  `0x11080000..0x110FFFFF`, ≥320 KB, aligned; `app_area_align` power of 2
  ≥8; `app_area_blocks ≥2`; `lib_window_base == 0x11100000`;
  `lib_window_kb` multiple 4 ≥4; `lib_area_kb` multiple of `lib_window_kb`,
  ≤4096 and ≥ one window; `psram_heap_kb` multiple 4;
  combined `lib_area_kb + psram_heap_kb ≤4096`;
  app store 4 KB aligned inside flash.
- Linker asserts:
  - ARM `unix.ld`: `__flash_image_end ≤ __os_app_store_base`,
    `__flash_image_end ≤ 0x103F0000`, `.rv_sup_xip + size ≤
    __os_app_store_base`; RAM data/bss do not overlap.
  - RISC-V `unix_rv.ld`: `__flash_image_end ≤ __os_app_store_base`;
    `_Heap_Begin + 48K ≤ _Heap_Limit` (µOS++ heap must keep ≥48 KB).
- Current `--all` memory/image baseline (always rebuild and re-read maps):
  - ARM root: RAM ends `0x2007C000`; `.bss` ends `0x200716E8`; µOS++
    heap `.heap` `0x200716E8` +`0x8000` (32 KB) to `0x200796E8`, boot stack
    `0x200796E8` +`0x2000` to `0x2007B6E8`; `rv_sup` 8 KB at `0x2007C000`;
    mailbox `0x2007F000`; stack top `0x20080000`; 104-file `--all` image
    `__flash_image_end = 0x10277034`; `.rv_sup_xip` at `0x103F0000`.
  - RISC-V root: RAM ends `0x2007A000`; `arm_sup` 20 KB at
    `0x2007A000`; 12 KB OS main-thread stack from the heap; µOS++ heap
    from `0x2006DED0` to limit `0x2007A000` (49,456 B);
    `__flash_image_end = 0x102a17b8`.
  - Seeded files `--all`: `SEED_NAPPS = 104` = 64 `.elf` (20 built-in +
    18 standalone examples + 22 library test apps) + 44 `.lib` (22 per
    ISA). Boot self-test `--all`: ARM 471 pass / 0 fail; RISC-V 469 pass / 0 fail. Always record
    actual board output. Host gate `tests/rp2350-unix-mixt/host` 43/43.
    Optional `huge` fixture is built separately and added with `--app`,
    not in `--all`.

## 4. CMake options (`CMakeLists.txt`)

| Option | Default | Notes |
|---|---|---|
| `SYS_KHZ` | `250000` | system clock kHz |
| `SD_SPI_MHZ` | `42` | SD SPI clock MHz (41.66 MHz actual); `shell.sh --sd-mhz` |
| `SD_PIO_SDIO` | `OFF` | `ON` = PIO0 4-bit SDIO (`shell.sh --sdio`; needs power cycle after SPI) |
| `INTERACTIVE_SHELL` | `OFF` in CMake, `ON` in presets | self-test vs interactive shell (presets set ON; shell.sh passes ON) |
| `EXTRA_DEFS` | empty | extra compile definitions (`;` list, no `-D`) |
| `APPS` | `all` in CMake, `shell.sh` default `none` | built-in app names (`all`, `none`, space/comma list; case/`.elf` insensitive) |
| `EXTRA_APPS` | empty | prebuilt absolute app/library paths (`;` list; shell `--app` repeatable) |
| `UOS_XPACKS_DIR` | `${PROJECT_SOURCE_DIR}/build/xpacks` | folder with `@micro-os-plus/` and `@dan-maio/SCL-shared-new` |

No `BOARD_PROFILE`, `PICO2_NO_PSRAM`, `FRAMES_KB`/`APP_IMAGE_KB` options
(old ones dropped).

Kernel compile definitions: `HW_BUILD`, `OS_NCPU=2`,
`OS_USE_SMP_SCHEDULER=1`, `INTERACTIVE_SHELL`,
`TLB_PSRAM_SWAP_OFF`, `TLB_MAX_THREAD_BINDS`, `DL_EXIDX_MAX`,
`OS_INTEGER_RTOS_MAIN_STACK_SIZE_BYTES` (16 KB ARM root / 12 KB RISC-V),
`EXTRA_DEFS`. Generated `gen/os_config.h` also emits `PSRAM_SWAP_MB_STR`.

Kernel flags (`main.cpp`, `fat32.cpp`): `-O2 -g3 -ffunction-sections
-fdata-sections -Wall -Wextra -Wno-unused-parameter
-fmacro-prefix-map=${PROJECT_SOURCE_DIR}=`; C `-std=gnu11`; C++
`-std=gnu++20 -fno-exceptions -fno-rtti -fno-use-cxa-atexit`. Link:
`-nostartfiles -Wl,--gc-sections -Wl,-Map,... -T<root ld> --specs=nano.specs
-Wl,--no-warn-rwx-segments`, `--defsym=__os_app_store_base=CFG_APP_STORE_BASE`.
Links kernel objects, `tlb-smmu::tlb-smmu`, `micro-os-plus::board`, `m`,
`scl::reloc`, full `libsupc++.a` (RISC-V with `--wrap=_Unwind_Find_FDE`);
ARM defines `__ARM_ARCH_8M_MAIN__`, `SEMIHOST`, `PICO2_*` pins;
RISC-V board defines `PICO2_PSRAM_COPY`, `TRACE`, etc.

ELF/toolchain flags:
- ARM apps: `-mcpu=cortex-m33 -mthumb -mfloat-abi=hard -mfpu=fpv5-sp-d16
  -mlong-calls -Os -ffreestanding -nostdlib -fno-pic -Wall -Wextra -r
  -Wl,--force-group-allocation -T<LITE>/apps/app_elf.ld`.
- RISC-V apps: `-march=rv32imc_zicsr_zifencei_zba_zbb_zbs -mabi=ilp32
  -mcmodel=medany -mno-relax -msmall-data-limit=0
  -fno-asynchronous-unwind-tables -fno-unwind-tables -Os -ffreestanding
  -nostdlib -fno-pic ... -r ... -T apps/app_elf.ld`; C++ EH variant uses
  `app_elf_eh.ld` and crtbegin/crtend.
- RISC-V kernel/board arch:
  `rv32ima_zicsr_zifencei_zba_zbb_zbs_zbkb_zca_zcb_zcmp`, `ilp32`,
  `medany`; link `rv32imc_zicsr_zifencei ilp32`.
- ARM root `rv_sup`: `ARM_SUP_CFLAGS` `-Os -ffreestanding -nostdlib
  -ffunction-sections -fdata-sections`; links `-lsupc++ -lc_nano -lgcc`,
  `rv_sup.ld`, XIP `.xip` part.
- RISC-V root `arm_sup`: `arm_sup.ld`, links `-lsupc++ -lc_nano -lgcc`;
  fixed at `0x2007A000` (20 KB).

## 5. Source/build ownership (current tree)

| Path | Owns |
|---|---|
| `CMakeLists.txt` | compiler guard, options, µOS++/SCL subdirs, OS objects, `gen/uos_exports.S` (from `cmake/gen-uos-exports.py`), final link |
| `CMakePresets.json` | `base` + `arm`/`riscv` |
| `cmake/toolchains/*.cmake` | cross compiler discovery |
| `cmake/os-config.cmake` | `os_config.json` → `CFG_*` + `gen/os_config.h`, derived/validation |
| `cmake/board-rp2350-{arm,riscv}.cmake` | board platform files/pins/CPU flags (ARM cortexm-pico2, R-V riscv-pico2) |
| `cmake/guest-apps.cmake` | both compiler lookup, libunix/libgcc-app build, `sup_bin`, `app_elf`, `BUILTIN_APPS`, `EXTRA_APPS`, seed header |
| `cmake/seed-apps.py` | embeds supervisor/XIP + seeded files, validates names/sizes/duplicates; `SEED_NAPPS` |
| `cmake/gen-uos-exports.py` | generates sorted µOS++ export table (`g_uos_exports[]`) for ARM native apps |
| `tlb_smmu/CMakeLists.txt` | `tlb-smmu::tlb-smmu` INTERFACE: core/vma/shm/backends/flash/ports + ARM/RV specific files |
| `tests/rp2350-unix-lite/main.cpp` | OS: boot/seeds, shell/PTY/mux, dynamic process admission (MAX_PROC_SLOTS=16, pool descriptors, runtime library windows, decoupled guest tasks), process/arena/pool, loader/flash store, guest switch/proxy, syscalls, self-test |
| `tlb_smmu/src/tlb_emulate_rv.c` | RISC-V trap emulation (loads/stores to VMEM, guest traps) |
| `tests/rp2350-unix-lite/fat32.cpp/.h` | FAT32 partition 1 driver (LFN ≤63 chars) |
| `tests/rp2350-unix-lite/unix.ld`, `root-rv/unix_rv.ld` | memory maps/asserts |
| `tests/rp2350-unix-lite/unix_abi.h`, `libunix/` | app ABI + libunix; built by both CMake and standalone Makefile |
| `tests/rp2350-unix-lite/apps{,_rv}/` | 7+7 built-in C apps |
| `tests/rp2350-unix-mixt/{calc,oper,tpc,tpc-split,cppdemo,cppeh,uosapi,fmap,big,bigcpp}/` | standalone examples with Makefiles |
| `tests/rp2350-unix-mixt/solver/` | `mat_arm.c`, `mat_rv.c`, `smp_mat_cpp.cpp`, `mat_common.h` |
| `tests/rp2350-unix-mixt/shm_cpp/` | portable C++ ARM producer / RISC-V consumer loop (`prod.cpp`, `cons.cpp`, header, README) |
| `tests/rp2350-unix-mixt/libs/` | library fixtures + test apps; `libs/Makefile` (not CMake `app_lib`) |
| `tests/rp2350-unix-mixt/host/` | host-Linux portability gate: Makefile, README, `unix_host.h`, `run_host_tests.py` |
| `tests/rp2350-unix-mixt/{mux,term,xfer,test-shell}.py` | host serial/TUI/testing tools |
| `tests/rp2350-unix-mixt/elf-app.mk` | shared standalone app/library Makefile flags |
| `tests/rp2350-unix-mixt/{arm_sup,shared}/`, `tests/rp2350-unix-lite/rv_sup/` | guest supervisors, bridge headers, exports |
| `shell.sh` | build/flash/reset/test/push/pull/attach orchestration |
| `scripts/clone-deps.sh`, `scripts/format-sdcard.sh` | dependency clone/patch, SD MBR/FAT32+swap format |
| `patches/` | local µOS++ (6), SCL (7, 0001–0007), common-elf-reader (1) patches |
| `docs/build-pdf.sh` | figures + all docs/PDFs via pandoc+typst (`PIC` in root loop) |

## 6. Generated files and outputs (`build/<root>/`)

| Path | Produced by | Contents |
|---|---|---|
| `gen/os_config.h` | `cmake/os-config.cmake` | profile + derived defines (incl. generated `PSRAM_SWAP_MB_STR`) |
| `gen/seed_apps.h` (ARM) / `gen/seed_apps_rv.h` (RV) | `cmake/seed-apps.py` via `guest-apps.cmake` | supervisor bytes, seeded file arrays, `g_seed_apps[]`, `SEED_NAPPS` (114 with `--all`) |
| `gen/uos_exports.S` | `cmake/gen-uos-exports.py` | sorted µOS++ export table + count |
| `apps/*.ELF`, `apps/*.elf.full` | `app_elf()` | stripped relocatable built-in apps |
| `apps/libunix-{arm,rv}/`, `apps/libunix-*.a`, `apps/libgcc-app-*.a` | guest-apps custom commands | libunix objects/archive and libgcc without unwinder |
| `apps/rv_sup.bin`, `apps/rv_sup_xip.bin` (ARM root); `apps/arm_sup.bin` (RV root) | `sup_bin()` | supervisor raw binaries |
| `apps/rv_sup_fde/unwind-dw2-fde.o` (ARM root) | custom command | libgcc FDE object with malloc/free renamed |
| `rp2350-unix-lite.elf` / `rp2350-unix-mixt-rv.elf` | final link | flash image |
| `rp2350-unix-lite.map` / `rp2350-unix-mixt-rv.map` | linker `-Map` | memory map / `__flash_image_end` |
| `build/host/{bin,lib,obj,run}` | host Makefile | Linux host gate binaries/libs/run scratch |
| `build/.flashed` | `shell.sh` | `<root> <sha256>` of last flashed image |

`seed-apps.py` limits: app file max `CFG_APP_STORE_MB*1024*1024` (current
12 MB; checked at build), `.lib` max 1 MB; FAT name
`[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)?`, ≤63 chars, no duplicate/`README.TXT`.
`xfer.py` push limit reads `os_config.json` min pool (`216 KB` currently)
but the board's actual `rx` buffer is largest free SRAM block and can be
less.

## 7. `shell.sh` options

- Build/flash: `--root arm|riscv` (default arm), `--sd-mhz N`,
  `--sdio`/`--spi`, `--all`, `--apps "LIST"`, `--app FILE` (repeatable,
  relative from caller dir; absolute for CMake), `--flash`,
  `--dev /dev/ttyACMx`. No `--board` option.
- Modes: `--attach`/`-a` (plain terminal), `--mux` (split TUI),
  `--pty` (Linux PTYs), `--test` (mux.py --test + test-shell.py),
  `--push FILE [REMOTE]`, `--pull REMOTE [LOCAL]`, `--cmd "CMD"`.
  `--mux`/`--pty`/`--test` without `--root` attach to the running board
  (no build/flash). `--test` with `--root` implies `--all`.
- Environment: `DEV` (auto-detect XV-Link/CMSIS-DAP then
  `/dev/serial/by-id`/`/dev/ttyACM*`, default `/dev/ttyACM0`), `SYS_KHZ`
  (`250000`), `SD_SPI_MHZ` (`42`), `SD_PIO_SDIO` (`0`), `OPENOCD`
  (`xpacks/.bin/openocd`).
- `--all` calls `make -s -C` for `calc oper tpc tpc-split cppdemo cppeh
  uosapi fmap big libs bigcpp guard files` and adds all `*.elf`/`*.lib` produced as
  `EXTRA_APPS`.
- Flash logic: configure `-DSYS_KHZ -DSD_SPI_MHZ -DSD_PIO_SDIO
  -DINTERACTIVE_SHELL=ON -DAPPS -DEXTRA_APPS`, build preset; skip flash
  only when `build/.flashed` matches root+SHA-256 of final ELF (else reset
  over SWD with rescue); program with `--verify`; success determined by
  `Verified OK` because RISC-V/VTOR changes debug port after reset. OpenOCD
  uses CMSIS-DAP `0416:5951`, 2 MHz SWD, `FLASHSIZE 0x1000000`,
  `target/rp2350.cfg`, rescue reset forcing `ARCHSEL=0` at
  `0x40120158` and PSM PROC1 reset at `0x40018004`.
- Host tools: `mux.py` (split TUI, independent pane scrollback, PTY mode,
  `--test` hardware windows/SHM/keyboard/kill), `term.py`, `xfer.py`
  (CRC32 push/pull, cmd; baud bounce), `test-shell.py` (plain shell tests,
  shared-library apps, `shm_cpp`, `--mat` long solvers).

## 8. App/library counts and current sets (`--all`)

- Built-in apps = 20 (`BUILTIN_APPS` in `cmake/guest-apps.cmake`):
  - 7 ARM + 7 RISC-V base: `hello`, `vmem`, `smp`, `prod`, `cons`,
    `quiet`, `case` (files `*-arm.elf` / `*-riscv.elf`; build names differ
    for smp/prod/cons/case on RV);
  - solvers: `mat-arm.elf`, `mat-riscv.elf`,
    `smp_mat_cpp_arm.elf`, `smp_mat_cpp_rv.elf`;
  - shared-memory loop: `shm_cpp_prod-arm.elf`, `shm_cpp_cons-riscv.elf`.
- Standalone examples (18 apps across ISAs): `calc-arm`;
  `oper-arm/riscv`; `tpc-arm/riscv`; `tsnd-arm/riscv`,
  `trcv-arm/riscv`; `cppdemo-arm`; `cppeh-arm`; `uosapi-arm`;
  `fmap-arm/riscv`; `big-arm/riscv`; `bigcpp-arm/riscv`.
- Library fixtures/test apps (`libs/Makefile`):
  - 19 libraries per ISA (38 total): C `fmif`, `myl1`, `myl2`, `prov`,
    `cons`, `shc`, `cbk`, `c1`, `c2`, `alt1`, `alt2`; C++
    `cpp3`, `cppsh`, `shp`, `shq`; EH `cppeh`, `ehx`; math `m`; newlib
    `libc`. Plus `bigcpp/lib`: `bcsha`, `bclz`, `bcmath` per ISA.
  - Test apps: 11 per ISA (22 total): `myl-fmif-myl1-myl2`, `pc-prov-cons`,
    `cyc-fmif-c1-c2-cpp3`, `eh-cppeh-ehx`, `sh-cppsh`, `sa`, `sb`, `cb`,
    `shx`, `nl`, `alt`.
- Total `--all`: **65 `.elf` + 44 `.lib` = 109 seeded files**
  (`SEED_NAPPS 108u` in generated headers), matching README.
- `--all` standalone/library files are built by Makefiles only; CMake
  embeds them via `EXTRA_APPS` as data arrays, not CMake source targets.
- `README.md` sections 6.4/7.7/8 are the primary current counts/tree
  references; update them and docs/figures if counts or images change.

## 9. Known doc/script drift to watch

- `docs/psram_flash_apps_design.md` and `docs/dynamic_design.md` keep
  historical design text; look for the *as implemented* / *Implemented*
  annotations for current behavior. Dynamic process admission is
  implemented (`MAX_PROC_SLOTS = 16`, `max_procs = 0` optional cap).
- Treat the build list and generated seed arrays as authoritative.
- Always trust current `os_config.json`, CMake files, maps, `main.cpp`,
  `unix_abi.h` and actual board/host test output for exact numbers.
