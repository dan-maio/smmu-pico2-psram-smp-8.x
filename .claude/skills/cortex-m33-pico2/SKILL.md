---
name: cortex-m33-pico2
description: Facts, layout, build/test commands and working rules for the cortex-m33-pico2 project (RP2350 software MMU libtlb_smmu + the RP2350-UnixMixt µOS++ OS, ARM and RISC-V roots, Waveshare RP2350-PiZero with 8 MB PSRAM). Load before building, testing, changing code or docs, or doing git work in this repository.
---

# cortex-m33-pico2

One repository, one project tree at the root. Each development stage is a
**branch**, not a folder: there is no copied code.

## Branches (each built on the previous one)

| Branch | What it adds |
|---|---|
| `mux`, `hetero`, `hetero-mixt` | first OS: libtlb_smmu, RP2350-UnixLite, split-screen mux, ARM+RISC-V roots |
| `micro-os-tlb-smmu` | the µOS++ IIIe SMP based OS |
| `micro-os-tlb-smmu-elf` | `.ELF` apps loaded by the OS (side branch: its last doc commits stay there) |
| `micro-os-tlb-smmu-elf-opt` | PSRAM app area, flash code cache, app store, shared libraries |
| `micro-os-tlb-smmu-elf-opt-dyn` | dynamic memory: one SRAM arena for pool + TLB frames, learned sizes, frame checks |
| `micro-os-tlb-smmu-elf-opt-dyn-share` | fixed-VA libraries shared by every app slot |
| `micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc` | SCL streamed relocation (link from the card straight to flash) |
| `micro-os-tlb-smmu-code-reloc-dyn` | code paging (code-VMEM arena, overlays): removed again in `code-in-flash` |
| `code-in-flash` | code and libraries only in flash, linked from the SD card at `exec`; big data in VMEM; `bigcpp` test |
| `exec-lib-select` | `exec -l LIB ... APP`: the library chosen at exec (fixture `libs/alt`); merged into `code-in-flash` |
| `main` | the stages up to `code-in-flash` |
| `nemotron` | the latest work, ahead of `main`: a fault ends only the app, `kill -9`, files and pipes, swap I/O without the lock, user mode (`exec -u`) on both roots |

Tags mark board-verified points (`first_dyn_version`, `near_full_dyn`, ...).

This tree is the µOS++ 8.1 port: branch `smp-8.1`, made from `nemotron`; new
work goes on it. Remotes: `origin` = `/home/dan/Downloads/GIT/cortex-m33-pico2-smp-8.x.git`
(local, bare, branch `smp-8.1`); `github` = `dan-maio/smmu-pico2-psram-smp-8.x`,
**public**, its `main` = this `smp-8.1`. Ask before every commit and push.
"Push" means both, in the same step: `git push origin smp-8.1` and
`git push github smp-8.1:main` (another branch keeps its name on both), after
checking that the diff holds no password or key. Never leave GitHub behind.

## Layout

- `tlb_smmu/` — the software MMU library (Soft-TLB, VMAs, swap tiers,
  MPU/PMP trap + instruction emulation, ports).
- `tests/rp2350-unix-lite/main.cpp` — the OS kernel/shell/loader/self-test
  (very large; search, don't read whole). Parts of it, included once:
  `app_end.hpp` (faults, `kill -9`), `app_files.hpp` (files, pipes),
  `user_mode.hpp` (user mode), `selftest_sys.hpp` (their checks).
- `tests/rp2350-unix-mixt/` — apps, libraries (`libs/`), guest supervisors
  (`arm_sup/`, `rv_sup` is in unix-lite), board test scripts (`mux.py`,
  `test-shell.py`), host tests (`host/`).
- `os_config.json` → `gen/os_config.h` (memory map and limits; checked in
  `cmake/os-config.cmake`).
- `patches/` — history, nothing is applied: the pinned commits of the µOS++ 8.1
  branches hold all of them since 1 January 2027 (the `merged/` folders: kernel
  0001–0009, RISC-V port 0001–0002, Cortex-M port 0001–0002). SCL 7 and common-elf-reader 1 are history too (on
  SCL's `master`). `patches.md` explains each patch. A new local change can be tried as
  `patches/<package>/<name>.patch`: `scripts/clone-deps.sh` applies it.
- `docs/`, top-level `*.md` — design notes and handbooks, each with a PDF.

## µOS++ 8.1: pins and rules

- `scripts/clone-deps.sh` pins the commits (kernel `3bb1a342`, Cortex-M port
  `734dcbe3`, RISC-V port `b3df38b3`, with `hrclock` fixed on
  core 1), those of the suite. On 2027-01-01
  the six images of both projects were byte for byte the same without patches as
  with them, and the board runs passed: PiZero Arm 471 / 0 (1 skip), RISC-V
  469 / 0 (4 skips).
- **This branch, `agy-tlb-smmu-symdb-8.x`,** made from `agy-tlb-smmu-shared-8.x`, has the smaller runtime `agy-shlib/`
  (load the `agy-shlib` skill for it) next to the OS of `smp-8.1`. It holds the
  change that ends the patches, so its builds apply none; delete an older
  `build/xpacks` once. Do not switch the branch or merge it without asking.
- **The SD card's lock cannot be taken twice by one core.** After a fault in a transfer
  the next transfer starts the card again with the lock held, so `tlb_sd_init()` reads
  only with `sd_read_raw()`, never with `tlb_sd_read_sectors()` (fixed 2027-01-02). The
  check "files work after it" in `selftest_sys.hpp` asks for such a restart.
- **A patch that µOS++ takes in** moves to `patches/<package>/merged/`, in the
  same commit as the pin that holds it: applied twice, or not at all, the build
  is wrong. Do not delete it. To check: the pinned commit's `include/`, `src/` and
  board files with the patches left must be the same as before. After a move of a
  pin, rename or delete `build/xpacks`: an old clone is kept, with only a warning.
- **A core number, or data chosen by it, read with interrupts on is a race:** the
  thread can move to the other core between the two reads. Get the current
  thread with `cur_thread ()` (`main.cpp`; it masks the interrupts), not with
  `scheduler::current_thread ()`, which takes the kernel's lock.
- Such a race may never show on a board. It was found with a local QEMU model of
  the RP2350 (`~/Desktop/rp2350-race-fixes-and-qemu-model/`, not in this
  repository); with the fix the ARM root of `mmu-pico2` gives 219 / 0 there.

## User mode (`docs/TLB-SMMU-MIXT.md`, 6.4)

`exec -u app`, or `UNIX_APP_NEEDS (.flags = UNIX_NEEDS_USER)`: a native app
without privilege. ARM: `CONTROL.nPRIV`, MPU regions 2-7, `svc`. RISC-V:
U-mode, `ecall`; PMP entry 0 = the window, 1 = the flash, 2-6 = pieces of
the app's blocks loaded on demand, 7 = refuse the rest; the RP2350's bit
order is R, W, X from bit 2 down (E6). `malloc`/`new`, `atexit` and static
guards go through the gate (`user_gated`, `UG ()` in `main.cpp`); a second
thread has its own `user_t` (`user_thread_prepare`). ARM: the µOS++ API
through a fault gate (µOS++ code in `__uos_gated_*`, not executable for the
app; `tlb_port_user_call`, `uos_gate_entry`); `scheduler::lock` from user
mode keeps a flag only (never the spinlock with IRQs masked); timers
refused. ARM: C++ exceptions run in the app's thread; `__cxa_get_globals`
(state in `user_t::eh`), `__cxa_allocate/free_exception` and
`__gnu_Unwind_Find_exidx` (`--wrap`) are gated (`EH_GATED`). RISC-V the
same: PMP is NAPOT only, entry 1 shuts the gated block (padded to 128 KB),
mcause 1 → `tlb_port_user_call`, M-mode CSRs of inline µOS++ code →
`tlb_port_user_csr`, OS data reads → `tlb_port_user_access` 3 (4: trap
nesting reads 0); `_Unwind_Find_FDE` gated. Guests too (`arm_sup`, `rv_sup`): threads, libraries, a growing heap, C++ exceptions, checked pointers.

Hardware facts proven on the board (2026-12-28; datasheet says otherwise):
- Hazard3 `pmpaddr` reads back with bits 1:0 = 0: compare with `| 3u`.
- An AMO on PSRAM never completes (no exclusive access there; the core
  retries forever and cannot be halted): user PSRAM pieces are read-only in
  the PMP and their AMOs are emulated in the trap (`rv_psram_amo`).
- An AMO of a RISC-V guest in user mode on Core 1 of the ARM root may never
  complete on SRAM either (WeAct, `guard amo c`). So RISC-V apps and
  libraries are built `rv32imc` (no A): an atomic is a call of
  `__atomic_*_4`, which `rv_sup` (`rv_rt.c`, through the gate) or the RISC-V
  root's `g_app_exports` does. Never add the A extension back to app flags;
  `rv_sup` has no A either, so `__atomic_*` builtins in it call themselves.
- Decisions, not open items: the RISC-V stack gap is kept (a 4 KB empty
  guard per user stack is not worth it, `TLB-SMMU-MIXT.md` 6.4); the
  `_Unwind_DeleteException` M-mode gate is permanent (without it the guest
  hangs).

- Whatever the OS does for such an app (system call, emulated access) must
  check the app's pointers first: it runs with the OS's rights.
- The kernel's trap entry and dispatcher of the RISC-V root run from SRAM
  (`root-rv/unix_rv.ld`). In flash they compete with the app for the 16 KB
  XIP cache: apps were up to 3 times slower. After a change to the trap
  path, compare the `bigcpp` cycles (`docs/big_code_and_data.md`).

## Build

```sh
export PATH="$PWD/xpacks/.bin:$PATH"
# once: dependencies (µOS++ IIIe SMP, SCL) into build/xpacks
[ -f build/xpacks/@micro-os-plus/micro-os-plus-iii/CMakeLists.txt ] || scripts/clone-deps.sh
cmake --preset arm   && cmake --build --preset arm     # build/arm/rp2350-unix-lite.elf
cmake --preset riscv && cmake --build --preset riscv   # build/riscv/rp2350-unix-mixt-rv.elf
```

Always build **both roots** after a change to shared code. Watch for
`region RAM overflowed`: SRAM is tight (ARM ~2.4 KB spare; the RISC-V OS heap has
~0.7 KB above its peak, and the link refuses less than 48 KB); prefer moving
data to PSRAM or into existing buffers over new static arrays.

All apps, as `shell.sh --all` builds them (without flashing):

```sh
for d in calc oper guard files tpc tpc-split cppdemo cppeh uosapi fmap big libs bigcpp; do
  make -s -C tests/rp2350-unix-mixt/$d; done
```

## Host tests (no board)

```sh
make -C tests/rp2350-unix-mixt/host test     # apps/libraries on Linux
```

## Board tests: the user runs them

- Never open `/dev/ttyACM0` or any serial port; the terminal is the user's.
- Never flash or run `shell.sh`, `mux.py`, `test-shell.py`, `xfer.py`,
  `term.py` against the board. Ask the user to run, e.g.
  `./shell.sh --root arm --all` and `./shell.sh --root riscv --all`
  (and `--test`), and to paste the output. `shell.sh` picks the XV-Link when
  two probes are connected; `--dev` chooses another port.
- Expected on the PiZero with `--all`: self-test ARM 471 (1 skip), RISC-V 469 (4 skips), 0 failed
  (28 December 2026; the same on µOS++ 8.1 with the race fix, 31 December, and without patches, 1 January 2027); `mux.py` 19/19; `test-shell.py` 46/46 (25 December). The RISC-V
  boot self-test takes 5 to 6 minutes.
- Take the user's reported results as given; don't ask for numbers again.
- The OS must work without a probe attached: no design may depend on SWD.

## Tests to write

Smart tests: deterministic, faults injected in software, every case swept
(the boot self-test in `main.cpp` uses `check(cond, "text")`). No manual
hardware procedures. When checks are added, update the counts in the docs
(`README.md`, `docs/ABSTRACT*.md`, `docs/TLB-SMMU-MIXT.md`,
`docs/elf_combinations.md`, `docs/cpp_apps_design.md`).

## Docs

After changing a `.md`, rebuild PDFs with `sh docs/build-pdf.sh`, then keep
only the PDFs whose source changed (the script rewrites every PDF):

```sh
git status --short | awk '$2 ~ /\.pdf$/ {print $2}' | grep -vx <changed.pdf ...> | xargs git checkout --
git checkout -- docs/figures
```

Docs describe what is implemented; design notes mark implemented parts
with *Implemented ...*.

## Working rules

- Analyse before changing; don't guess. If something is unclear, ask.
- Explain plainly and briefly.
- Commits end with `Co-Authored-By: Claude Opus 5.6 <noreply@anthropic.com>`.
- Stop only processes you started. Temporary files go in the session
  scratchpad, not in the tree.
- `build/`, `xpacks/`, app outputs and `__pycache__` are not tracked.
- Board runs: follow "Before every run" in `~/.claude/skills/board-test/SKILL.md`
  (ask which boards are on, one `brd.sh` per board, build every preset
  before flashing, hands off the probe while a run goes, stop after 2
  failed runs). Never blame the card or the board without proof.
- Ask before commit and push; a push goes to `origin` and to `github`, both.
