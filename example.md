---
title: "How SRAM, PSRAM, Flash and microSD Work with VRAM in code-in-flash"
subtitle: "Synced with the code-in-flash codebase: variable-size process pool, PSRAM app area, shared libraries, flash code cache, data files, code in flash and the software MMU"
date: "21 December 2026"
---

# 1. The one-paragraph answer

The **SMMU** in `libtlb_smmu` is a *software* memory management unit, not an
Arm hardware SMMU. The RP2350 has neither a hardware MMU nor a hardware SMMU.
`libtlb_smmu` turns the 256 MB range `0x60000000`–`0x6FFFFFFF` into a **trap
window** using the MPU (Cortex-M33) or PMP entries (Hazard3 RISC-V).
Every load/store inside it faults; the handler decodes the instruction,
translates the virtual address, ensures the 4 KB page is in a **real SRAM
frame**, performs the access there, advances `PC`, and returns.

**VRAM is only a view.** The CPU never reads or writes VRAM data directly in
PSRAM or on the SD card; live virtual pages exist only in **SRAM frames**: the
part of the SRAM arena the process pool leaves (388 KB, 97 frames, when
idle on ARM; at least 64 KB). Since the original `micro-os-tlb-smmu-elf` tree, the opt
branch ("elf-opt") expanded the rest of the hierarchy:

* **Both roots run OS code XIP from flash** (only `libtlb_smmu`'s hot code,
  `.psram_ram` bring-up and the SRAM flash writer are copied to SRAM).
* **PSRAM (8 MB)** holds: 512 KB of L2 page tables, a 512 KB **app area**
  (first 256 KB temporary stream workspace, last 256 KB
  `Cache Data` for cached apps' globals), 512 KB
  **library data windows** (an 8-window pool of dynamically allocated 64 KB windows, one per library-using process), on the ARM root a 1 MB
  **PSRAM heap area** for growing native app heaps, and the **fast swap tier**
  (nominal 5.5 MiB on ARM / 6.5 MiB on RISC-V; 1,400 / 1,656 usable 4 KB
  slots after the top 32 KiB bitmap).
* **Flash (16 MB)** holds the kernel image and XIP runtime, plus a **12 MB app
  store** at `0x10400000`: a flash **code cache** (apps and shared libraries
  run in place), library-file copies and **data files**. Self-contained
  `.unix_share` libraries are one global fixed-VA `FK_LIBSHARE` unit per ISA
  with private CoW data pages in `0x6F000000`–`0x6FEFFFFF`.
* **microSD** has FAT32 Partition 1 (apps, `.lib` files, user files) and raw
  swap Partition 2 (cold VRAM pages after the PSRAM swap slots fill).
* **SRAM (520 KB)** holds the process pointer table plus pool-allocated
  process descriptors (dynamic admission up to `MAX_PROC_SLOTS = 16`,
  `max_procs` optional cap default 0),
  one **SRAM arena** shared by the variable-size process pool (up to
  324 KB ARM / 280 KB RISC-V) and the VRAM frames (the rest, at least 64 KB), MMU state, the guest supervisor/mailbox and
  kernel data/stacks/heap.

# 1.1 Why isn't the bigger PSRAM used as primary memory?

PSRAM is larger (8 MB vs 520 KB internal SRAM) but it is an **external QSPI
chip**, not zero-wait-state on-chip memory, and it already carries five roles:

1. **Every VRAM access is trapped and emulated.** No hardware MMU means the
   CPU does not perform the virtual access itself; the handler resolves the
   page into an **SRAM frame** and emulates the operation. If live frames lived
   in PSRAM, every emulated access would cross QMI to external PSRAM instead of
   hitting zero-wait SRAM (~2.1 µs soft-TLB hit today).
2. **SRAM is the hot cache** for the active working set: the frames (97 idle on ARM) shared by
   all processes; PSRAM/SD are backing stores. Keeping hot pages in SRAM and
   DMA-swapping cold ones (~71/89 µs) is much faster than serving every access
   from PSRAM.
3. **PSRAM has finite space already assigned:** 512 KB L2 page tables, 512 KB
   app area, 512 KB library-window pool (8 × 64 KB runtime), 1 MB ARM heap area, and
   only 5.5/6.5 MiB nominal (1,400/1,656 usable 4 KB slots after the top
   bitmap) left for swap. Adding live frames would eat swap and share the 16 KB XIP
   cache with code and page tables.
4. **Cache/DMA coherence is simpler:** cached PSRAM (`0x11000000`) holds
   CPU-only data/page tables; the uncached alias (`0x15000000`) is used by
   DMA for swap and bench copies. Mutable VRAM frames in cached PSRAM would
   need cache maintenance around every DMA page move.
5. **Capacity is relative:** VRAM promises 255 MB private per process; neither
   SRAM nor PSRAM can be "primary" physical memory for that. SRAM is simply the
   fastest tier in front of PSRAM and the SD card.

Note: **code** runs from flash (XIP) without traps (the CPU
fetches instructions directly), but **VRAM data pages** are still emulated via
SRAM frames. Code can never run from VRAM.

# 1.2 What does "VRAM access is trapped and emulated" mean?

**Plain English:** the CPU is not allowed to touch the virtual-memory range
directly. When a program tries to read or write there, hardware stops the
instruction *before it happens* and jumps to OS code. That code works out what
the instruction was doing, brings the right real page into SRAM, performs the
read or write itself, and returns as if the instruction had worked normally.

* **Trapped:** MPU/PMP marks `0x60000000`–`0x6FFFFFFF` no-access. A load/store
  faults (MemManage / load-store access fault) before reaching the bus.
* **Emulated:** the handler decodes the faulting instruction (load/store, size,
  register, address; FPU `vldr`/`vstr`; atomics `ldrex`/`strex`, LR/SC/AMO),
  translates the page, copies a page from PSRAM/SD/flash if needed, performs
  the equivalent operation in C on the SRAM frame, advances `PC` past the
  instruction so it is not re-executed, and returns. For an unaligned access
  crossing a page boundary, one handler call splits it into two page accesses.
  Bulk copies use explicit helpers (`tlb_read`/`tlb_write`, guest `VREAD`/
  `VWRITE`) rather than trapping per element.

# 1.3 Does VRAM depend on where the app is loaded or how big it is?

No — VRAM is virtual, so it works regardless of app position or size, as long
as the app uses addresses inside the window and stays within limits:

* The trap window is always `0x60000000`–`0x6FEFFFFF` (255 MB private) plus
  `0x6FF00000`–`0x6FFFFFFF` (1 MB global SHM), and the app's
  code is always in the flash cache (XIP).
* Each process has its own ASID, L1 directory (a 2 KB table of the PSRAM table
  pool, pointed to by its process-table entry) and pool blocks; two apps using the same VA get different SRAM frames.
* App size is no longer tied to a fixed slot: code and constants are
  linked into the flash cache, globals go to a PSRAM `Cache Data` block, and the
  heap and main stack come from variable-size SRAM pool blocks. An app declares its needs with
  `UNIX_APP_NEEDS` (defaults: 16 KB stack, 8 KB heap, 4 KB second-thread
  stack), and native ARM heaps can grow (up to 7 regions, pool then 1 MB PSRAM).
* Guest apps (other ISA on Core 1) use the same window; faults/syscalls are
  proxied to Core 0 over the mailbox.

Limits and caveats: addresses must be in-window; 65,536 pages (256 MB total);
SRAM frames share the arena with the process pool (at least 16 frames / 64 KB,
up to 97/86 frames when the pool is empty); swap capacity PSRAM (nominal
5.5/6.5 MiB; 1,400/1,656 usable 4 KB slots after the top bitmap) then SD cold swap; up to 85 VMAs per address space;
global ASID-0 mappings
(`.vram_bss`, `tlb_vmalloc_global`, `new[] >= 8 KB`) are visible to all
processes; the top 1 MB is named SHM and the 15 MB below it is reserved for
fixed-VA `.unix_share` library data; VRAM is active only after
`tlb_uos_smp_init()` installs the MPU/PMP window.

# 1.4 What is a "slot"? (process table entries, pool blocks and swap slots)

The word *slot* names three related but distinct things in this tree
(`code-in-flash`).

**Process-table entry (descriptor):** bookkeeping only, about 1 KB of SRAM
each (896 B ARM / 848 B RISC-V in the current build). OS-decided dynamic
process admission admits up to `MAX_PROC_SLOTS = 16` live processes;
`max_procs` is an optional compatibility cap (default 0 = no cap). The fixed
`s_procs[16]` array is only a 64 B pointer table; each descriptor is
allocated from the SRAM pool on admission and freed on reap. Guest tasks use
separately allocated `guest_max_tasks` IDs (default 6, 1..8, at most 8
fit the mailbox) independent of process slots. The descriptor holds
`tlb_space_t` (ASID and two pointers: its L1 directory and its VMA table are
2 KB tables of the PSRAM table pool, taken at its first mapping), thread
pointers, pid/name/args, heap region list, tty state, C++/RISC-V exception
state.

**Pool block**: a variable-size block taken from the SRAM pool
(the SRAM arena `s_sram`, up to 324 KB ARM / 280 KB RISC-V, 32-byte aligned; the TLB lends the frames under each block) at `exec`:

```text
process pool blocks:
+----------------------------------+   +-------------------+
| heap (starts at 8 KB; grows)     |   | main stack 16 KB  |
+----------------------------------+   +-------------------+
  app code/constants live in flash (XIP); globals in a PSRAM Cache Data block
  thread_create / second thread: separate 4 KB stack block from the pool
```

`UNIX_APP_NEEDS (.stack, .heap, .thread_stack)` overrides the defaults.
Native app heaps grow
when full: first from the SRAM pool, then (ARM root only) from the 1 MB PSRAM
heap area at `0x11180000`; a region completely freed goes back.

![](diagrams/pool.svg){width=100%}

**Swap slot**: a numbered 4 KB page location in backing storage, allocated
only when a dirty VRAM page is evicted from an SRAM frame. The 32 KB swap
bitmap covers 262,144 slots total:

* **PSRAM fast slots:** `0..fast_n-1`, where
  `fast_n = 1,400` on ARM (5.5 MiB nominal region) or `1,656` on RISC-V
  (6.5 MiB nominal region); addresses
  `0x15280000` / `0x15180000`
  uncached.
* **SD cold slots:** `fast_n..262,143` in raw Partition 2 (up to 1 GB total
  with the PSRAM tier).

The PTE records the slot in `backing`; it stays reserved while the page is
mapped so a later eviction of the same page reuses it, and is freed on
`munmap`/`vfree`/exit/`MADV_DONTNEED`. PSRAM slots are always allocated first
(`__builtin_ctz`); SD slots use a circular rover only when PSRAM swap is full.

# 1.5 How SRAM, PSRAM, Flash and the SD card work together for parallel apps

![](diagrams/overview.svg){width=100%}

| Medium | Contribution |
|---|---|
| **Flash (16 MB QSPI, XIP)** | Non-volatile firmware and code storage. Kernel image at `0x10000000` (the 104-file `--all` image ends at `0x10269fe0` ARM / `0x1027d5c8` RISC-V). Flash writes are rare (cache misses, `flash put`, directory commits). |
| **SRAM (520 KB)** | The active execution/memory space: process pointer table plus pool-allocated descriptors (dynamic admission up to `MAX_PROC_SLOTS = 16`), one **SRAM arena** (388 KB ARM / 344 KB RISC-V): the variable **process pool** for heaps/stacks/descriptors and the **VRAM frames** (what the pool leaves, at least 64 KB), soft-TLBs/L1s/swap bitmap, kernel data, shell/guest-proxy stacks, guest supervisor (SRAM part) and 1 KB mailbox at `0x2007F000`. |
| **PSRAM (8 MB)** | CPU-accessible cached backing: L2 page tables, app area (temp link workspace + cached global blocks), a runtime pool of 8 × 64 KB library data windows (allocated per library-using process), ARM app heap overflow area, and fast DMA swap. Cached app code streams to flash. Shared by all apps; page tables/swap entries are owned per ASID/PTE. |
| **SD card** | **Partition 1 (FAT32):** `.elf` apps, `.lib` libraries, data files for `flash put`, user files, `rx`/`tx` uploads. **Partition 2 (raw swap):** cold VRAM pages once PSRAM swap is full. One 4 KB page = 8 sectors. |

## Scheduling model: native vs guest apps

Both roots compile the same `main.cpp`; `__riscv` selects the RISC-V root.

* **Native apps (root's ISA):** OS-decided dynamic admission up to
  `MAX_PROC_SLOTS = 16` processes (`max_procs` optional cap default 0). One
  µOS++ thread per process (main stack from the pool block) is created; a
  second thread via `sys_thread_create` takes a separate 4 KB pool block when
  called. Native ARM apps may also use the µOS++ API for up to
  `uos_threads_per_proc` (2) extra threads (stacks from the app heap); native
  RISC-V apps have the C/C++ runtime/newlib but no µOS++ API. Threads are
  unpinned (`AFF = 0+1`) and the SMP scheduler spreads them across both cores.
* **Guest apps (other ISA):** the first guest triggers `core1_enter_guest()`:
  `cpu_online(1, false)` removes Core 1 from µOS++ scheduling (Core 0 runs all
  native threads), the supervisor is copied into SRAM
  (`rv_sup.bin` 6,144 B at `0x2007C000` on ARM root, with its C++/DWARF runtime
  `rv_sup_xip` 38,320 B at `0x103F0000` in flash; or `arm_sup.bin` 20,232 B at
  `0x2007A000` on RISC-V root), `ARCHSEL` is set (`0x2` ARM→RV32; `0x1`
  RV32→ARM), Core 1 is reset/launched via bootrom FIFO.
* **Guest execution:** the supervisor has a cooperative round-robin scheduler
  for up to `guest_max_tasks` (default 6, 1..8) tasks. Mailbox task IDs are
  allocated dynamically and decoupled from process slot indices.
  Guest syscalls/VRAM traps go through the SRAM mailbox to Core 0's
  `guest_proxy_func`. Guests have no µOS++ threads (`thread_create` returns
  `-1`), but multiple guests time-share Core 1.
* **True mixed-ISA concurrency:** while Core 1 runs a guest, Core 0 continues
  running the shell and all native µOS++ threads and services RPCs, so a native
  app and a guest app run simultaneously. They share the global 1 MB SHM
  window (`0x6FF00000`, ASID 0), atomic ops, FAT32 files and the VRAM backing
  tiers. When the last guest exits, `core1_leave_guest()` halts the supervisor,
  relaunches Core 1 native, sets `cpu_online(1, true)` and IPIs it — no reboot.
* **Flash writes during parallel runs:** a flash transaction borrows a 4 KB
  staging sector from the SRAM pool, takes the flash/loader locks, parks Core 1
  **per XIP-off call** (native: `cpu_online(1,false)` then SRAM spin; guest:
  `sup_halt_req` pause in the supervisor loop, timeout 500 ms aborts the write),
  disables Core 0 interrupts, and restores QMI/PSRAM state on return. A park
  timeout abandons the write and `exec` refuses the app (there is no RAM loader).

![](diagrams/multiapp.svg){width=100%}

### A concrete parallel example

On the ARM root:

```text
rp2350-arm:/# spawn prod-arm.elf cons-riscv.elf
```

1. Shell finds two free process-table entries. `exec` opens each `.elf`
   file as a FAT `byte_source` (cache path; no whole-file RAM copy), parses
   `.unix_needs`, and scans for libraries (`.lib` files of each ISA,
   resolved by undefined symbols).
2. `prod-arm.elf` is native: its code is linked for flash (cache miss) or
   reused from the flash cache (hit); its globals go to a PSRAM `Cache Data`
   block, its heap and its stack get blocks from the SRAM pool (up to 324 KB). `cons-riscv.elf` is a guest: `core1_enter_guest()`
   copies `rv_sup` into SRAM, sets `ARCHSEL=0x2`, and Core 1 resets into
   Hazard3; the guest's pool block and guest task slot are prepared.
3. Core 0 runs `prod-arm.elf`'s µOS++ thread(s), the shell and the RPC proxy;
   Core 1 runs `cons-riscv.elf` under `rv_sup`. They exchange data via named
   SHM at `0x6FF00000`; VRAM faults on Core 1 are decoded by `rv_sup`, sent as
   RPC, and resolved by Core 0's proxy (soft-TLB/L2/frames). Both apps' VRAM
   pages share the same SRAM arena frames (up to 97 ARM / 86 RISC-V when the
   pool is empty, 16-frame floor), PSRAM swap and SD cold swap.
4. If a cache miss needs flash writing, `flash_txn_begin` takes a staging block
   from the SRAM pool and parks Core 1 via `sup_halt_req`; after the write the
   supervisor resumes exactly where it paused. `ps` lists both slots; when the
   last guest exits, Core 1 rejoins µOS++ SMP and `prod-arm.elf` continues.

## 1.5.1 Cross-ISA execution in detail: ARM root runs RISC-V, RISC-V root runs ARM

The boot ROM's `IMAGE_DEF` picks the root ISA once (both cores start as
Cortex-M33 on the ARM root, or both as Hazard3 on the RISC-V root).
After boot, the OS changes **only Core 1's ISA at run time** through the
`ARCHSEL` register (`0x40120158`; status read from `0x4012015C`). Core 0
always stays on the root ISA and owns the OS.

![](diagrams/crossisa.svg){width=100%}

| | **ARM root** (`rp2350-arm:/#`) | **RISC-V root** (`rp2350-riscv:/#`) |
|---|---|---|
| Native ISA (Core 0 + both) | 2× Cortex-M33 | 2× Hazard3 RV32 |
| Guest ISA on Core 1 | Hazard3 RV32 | Cortex-M33 (ARMv8-M, FPU) |
| `ARCHSEL` native / guest | `0x0` / `0x2` (Core 0 stays ARM) | `0x3` / `0x1` (Core 0 stays RISC-V) |
| Guest supervisor | `rv_sup.bin` 6,144 B in SRAM at `0x2007C000` (entry `0x2007C200`, trap vector at base) + `rv_sup_xip` 38,320 B in flash at `0x103F0000` (libsupc++/DWARF unwinder, XIP) | `arm_sup.bin` 20,232 B in SRAM at `0x2007A000` (20 KB slot; includes libsupc++, ARM unwinder, C++ runtime) |
| Supervisor stack / mailbox | stack top `0x20080000` (3 KB) / 1 KB mailbox `0x2007F000` (`"RV32"` alive magic) | stack top `0x20080000` (3 KB) / 1 KB mailbox `0x2007F000` (`"ARM3"` alive magic) |
| Guest binary names | `*-riscv.elf` (`e_machine` 243) | `*-arm.elf` (`e_machine` 40) |
| Guest code location | flash cache extent (XIP) | same |
| Guest libraries | RISC-V `.lib` files: same per-slot shared-unit/app-extent mechanism, plus global `.unix_share` fixed-VA units when marked | ARM `.lib` files, same mechanisms |
| C++/newlib in guest | `rv_sup` runtime (C++/DWARF exceptions, newlib via RPC) | `arm_sup` runtime (C++/ARM exidx, newlib via RPC) |

### Step-by-step: `exec` of a guest app

1. **Decide native vs guest.** `exec` reads the `.elf` from FAT32, checks
   `e_machine` (40 ARM, 243 RISC-V) against the root: same = native µOS++
   process; different = guest. Guest libraries are found/linked for the
   guest ISA (while the guest is not in flash yet, `exec` may first copy/
   link its library files/units into the app store using Core 0).
2. **First guest arms Core 1.** `proc_launch()` sets the task fields and calls
   `core1_enter_guest()` if Core 1 is not already in guest mode. It calls
   `os::rtos::scheduler::cpu_online(1, false)`; because no thread is pinned
   (`AFF=0+1`), Core 1's current thread returns to the shared ready list and
   **Core 0 now runs every native thread**. Core 0 waits until Core 1 is its
   idle thread (IPI kicks), then on the ARM root disables the Core 0 SIO FIFO
   IRQ while the bootrom launch uses the FIFO.
3. **Install supervisor + mailbox.** Core 0 copies the supervisor binary from
   the Flash seed array to `GUEST_SUP_BASE` (`rv_sup` at `0x2007C000`, or
   `arm_sup` at `0x2007A000`), zeroes the `rv_bridge_t` mailbox at
   `0x2007F000` (1 KB: tasks array + single RPC request/ack), executes a
   memory barrier, and writes `ARCHSEL_GUEST` to `0x40120158`.
4. **Reset and boot Core 1 in the other ISA.** `launch_core1_raw()` pulses
   `PSM_FRCE_OFF.PROC1` (bit 24, `0x40018004`), then performs the bootrom
   launch handshake over the SIO FIFO:
   `{0, 0, 1, vector/mtvec, SP=0x20080000, entry}`. On the ARM root it pushes
   FIFO commands and waits for their echoes; on the RISC-V root it calls
   `h3_unblock()` to wake Core 1 in the bootrom. For ARM guests the reset
   entry is read from `arm_sup`'s vector table word 1 (`Reset|1`), with SP
   from word 0; for RISC-V guests the entry is `RV_SUP_ENTRY` (`0x2007C200`)
   and `mtvec` is `0x2007C000`. Core 0 waits up to 50 ms for
   `mailbox->sup_alive` to equal `"RV32"`/`"ARM3"`; the shell prints
   `[hetero] Core 1 switched: <native CPU> -> <guest CPU> (ARCHSEL=...)`.
5. **Prepare the guest process.** The process already has its process-table
   entry, `tlb_space_t` (ASID, L1 directory, VMA list) and its block from the
   **SRAM pool** (main stack and heap). `proc_launch` allocates a free mailbox task ID
   (`tasks[id]`, 116 B each; `guest_max_tasks` default 6, at most 8 fit the
   1 KB mailbox) and fills `code_addr` (its flash extent),
   `entry_off`, `arg`, `stack_top`, `heap_lo`/`heap_hi`, `init_base`/count,
   `fini_base`/count, ARM `.ARM.exidx` table range, and library header/code/
   exidx pointers. It sets `cmd = 1` (IDLE -> START) and returns to the
   shell immediately.
6. **Supervisor schedules guest tasks.** `rv_sup`/`arm_sup` runs in SRAM on
   Core 1 from its own reset entry: it installs its MPU/PMP trap window
   (RV32/RV32C/RV32A or Thumb-16/32 + VFP + LDREX/STREX), initializes its
   runtime, sets `sup_alive`, and enters a loop. It picks up `cmd == 1`
   tasks, creates their context/stack (from the task slot), and runs a
   **cooperative round-robin scheduler** across up to `guest_max_tasks`
   (default 6, independent of process slots) guest tasks. `yield`/`usleep` use RP2350 TIMER0 `TIMELR`
   (`0x400B0028`); a sleeping task is skipped until its wake time or
   `stop_req`. Several guest apps can share Core 1. A guest has no µOS++
   threads (`sys_thread_create` returns `-1`) and its heap grows: when
   `malloc` finds no room, the supervisor asks Core 0 for another region
   (`RV_RPC_HEAP_GROW`, up to 4; the SRAM pool, then the PSRAM heap area
   on the ARM root), freed when the process ends.
7. **Run constructors and libraries.** The supervisor writes its own
   `unix_api_t` pointer into the app's `__unix_sys`/slot library header or
   the fixed `0x6F000000` page (for `.unix_share` units) so libunix and
   libraries call the supervisor's API table. It runs shared/per-app library
   constructors first, then app constructors; destructors run
   in reverse on exit. ARM guest exceptions use the sorted `.ARM.exidx`
   ranges for the app and its libraries (passed in the task slot/`lib_hdr_t`)
   with `arm_sup`'s unwinder; RISC-V guest exceptions use DWARF `.eh_frame`
   registered by each module's crtbegin constructor and dropped when the task
   ends. C++ runtime and newlib (`libc-arm.lib`/`libc-riscv.lib`) work through
   the supervisor's syscall table.
8. **Syscalls and VRAM traps become RPCs.** The guest libunix's syscall table
   points at the supervisor. For OS calls the supervisor fills
   `rpc_slot/op/a0..a3`, executes a fence, increments `rpc_req_seq`, and spins
   until `rpc_ack_seq` matches. Core 0's `guest_proxy_func` thread services up
   to 16 RPCs per burst then yields to native apps. Ops include `puts`/hex/dec,
   `mmap/munmap/mprotect/vmalloc/vfree`, `getpid/getasid`, file read/write,
   SHM open/close/unlink, non-blocking `getc`, flash `map`/`mmap`, and VRAM
   operations `VMEM_READ/WRITE/AMO/LR/SC` + bulk `VREAD/VWRITE`.
   For a VRAM access, the supervisor's small emulator decodes the guest
   instruction and sends the address/size/value over RPC; Core 0's proxy
   resolves it through `libtlb_smmu` for the guest process's `p->space`
   (ASID, L1/L2, SRAM frame, PSRAM/SD swap) and returns the result. Core 0 is
   the single owner of page tables, frames, soft-TLBs and swap; Core 1 never
   modifies them directly. Guests therefore share the same SRAM arena frames
   (up to 97/86 ARM/RISC-V,
   16-frame floor), PSRAM swap and SD cold swap as native apps.
9. **Flash writes while a guest runs.** A cache miss/`flash put` uses
   `flash_txn_begin` (takes flash + SCL locks and a 4 KB staging sector from
   the SRAM pool). For each XIP-off call (at most one 4 KB sector), Core 0's
   `flash_park_core1()` sets `sup_halt_req = 1`; the supervisor sees it in
   its scheduler loop, sets `sup_halted = 1` and busy-spins on a fence inside
   its **SRAM** loop (interrupts are off, so not WFI). Core 0 does the flash
   erase/program via the ROM with XIP off, then clears `sup_halt_req` and the
   supervisor resumes where it paused (`sup_halted = 0`). RPC waits are *not*
   aborted by `sup_halt_req`: the proxy always answers an in-flight request.
   A 500 ms park timeout abandons the write and `exec` refuses the app
   (there is no RAM loader). Core 1 is parked only around each
   XIP-off call, not the whole transaction; guest code in flash is not
   executed while XIP is off.
10. **Return to native SMP.** The Core 0 proxy harvests `tasks[i].state ==
    DONE` into `p->done`; `wait`/`kill`/reaper frees the process's space,
    frames, swap slots, pool blocks, library window (if allocated) and process
    descriptor. When the last guest
    is gone (`g_guest_active_count == 0`), `core1_leave_guest()` sets
    `sup_halt_req = 1`, waits for `sup_halted`, clears
    `g_core1_is_guest`, calls `relaunch_core1_native()`
    (`tlb_uos_smp_relaunch_core1_arm` or `..._rv`), sets
    `cpu_online(1, true)` and sends an IPI. Both cores are again native
    µOS++ SMP CPUs; the shell prints
    `[hetero] Core 1 restored: <guest CPU> -> <native CPU> SMP (...)`. No
    reboot happens and native processes keep running.

### Examples on the board

On the ARM root (native ARM, guest RISC-V):

```text
rp2350-arm:/# exec hello-riscv.elf
[hetero] Core 1 switched: ARM Cortex-M33 -> Hazard3 RV32 (ARCHSEL=0x2)
...
[hetero] Core 1 restored: Hazard3 RV32 -> ARM Cortex-M33 SMP (ARCHSEL=0x0, guest_traps=...)

rp2350-arm:/# spawn prod-arm.elf cons-riscv.elf     # native ARM + guest RISC-V at once
rp2350-arm:/# arch                                  # shows ARCHSEL_STATUS and switch counts
```

On the RISC-V root (native RISC-V, guest ARM):

```text
rp2350-riscv:/# exec hello-arm.elf
[hetero] Core 1 switched: Hazard3 RV32 -> ARM Cortex-M33 (ARCHSEL=0x1)
...
[hetero] Core 1 restored: ARM Cortex-M33 -> Hazard3 RV32 SMP (ARCHSEL=0x3, guest_traps=...)

rp2350-riscv:/# spawn prod-riscv.elf cons-arm.elf   # native RISC-V + guest ARM at once
```

In both directions the guest is a normal `.ELF` started with `exec`/`spawn`;
while it runs, Core 0 keeps the shell and all native µOS++ threads on the
root ISA, Core 1 runs the guest supervisor and its cooperative guest tasks,
and both sides can communicate through the same 1 MB global SHM window, files
on FAT32, and shared VRAM backing tiers.

# 1.6 How the full 520 KB of SRAM is used (code-in-flash)

The RP2350 has 520 KB (`0x20000000`–`0x20081FFF`); lower 512 KB are used by
the firmware layout, top 8 KB (`0x20080000`–`0x20081FFF`) untouched. The
opt branch replaced fixed 24+16+4 KB app slots with process-table entries plus
one variable SRAM pool, grew the ARM µOS++ heap to 32 KB, and enlarged `rv_sup`
to 8 KB in SRAM plus its XIP runtime in flash.

![](diagrams/sram-arm.svg){width=100%}

![](diagrams/sram-rv.svg){width=100%}

### ARM-root SRAM consumers (current `--all` build)

| Region | Size | Purpose |
|---|---:|---|
| `.data` + hot code + pad (`0x20000000`) | 28,672 B (5.4%) | `.data`/globals, `.psram_ram`, hot `libtlb_smmu` code, SRAM flash writer (`.text.ramfunc`), alignment to `0x20007000`. Total `.data` = 27,248 B. |
| `s_sram` (`0x20007000`) | 397,312 B (74.6%) | **the SRAM arena**, 97 × 4 KB: the VRAM frames and the variable process pool (descriptors, heaps, main stacks, second-thread stacks, `rx`/`tx` temporary); the pool may take all but 64 KB. |
| other `.bss` (1) (`0x20068000`) | 9,072 B (1.7%) | guest-proxy stack 4 KB, spin stack 2 KB, scan/area tables. |
| `s_procs[16]` (`0x2006A370`) | 64 B (<0.1%) | Pointer table only; each live process's ~896 B descriptor is allocated from the SRAM pool on admission and freed on reap (VRAM tables are in PSRAM). |
| other `.bss` (2) (`0x2006A3B0`) | 29,496 B (5.5%) | `tlb_g` (~8 KB: soft-TLBs, frame metadata, the kernel space), Core 1/shell stacks, SHM table, cache/store state, pool/window block tables. |
| tail | kernel/lib bss | the swap bitmap (1 bit per 4 KB swap slot, 32 KB for 1 GB) is no longer here: it is at the top of PSRAM, sized from the swap found at boot. |
| `.heap` (`0x200716E8`) | 32,768 B (6.3%) | µOS++ small heap; the shell thread's 16 KB stack comes from it (peak use ~30.3 KB). Before the free store starts, the PSRAM test at boot borrows 8 KB of it. |
| `.stack` (`0x200796E8`) | 8,192 B (1.6%) | Boot stack; ends at `0x2007B6E8`. |
| spare + top reserve | 26,904 B (5.1%) | 2,328 B spare to `0x2007C000`; 8 KB `rv_sup` slot at `0x2007C000` (uses 6,144 B); 1 KB mailbox at `0x2007F000`; 3 KB guest stack; 4 KB gap; 8 KB top untouched. |

### RISC-V-root SRAM consumers (current `--all` build)

* `.psram_ram` + `.data`/hot MMU (with the kernel's trap entry) 32,260 B + pad → 32 KB to
  `0x20008000`.
* `.bss` 401,104 B (391.7 KB) from `0x20008000` to `0x20069ED0`, containing
  the `s_procs[16]` pointer table (64 B at `0x2000CBE4`; descriptors come from
  the pool), the SRAM arena `s_sram` 344 KB (at `0x2000D000`; frames + pool,
  86 frames) and `tlb_g` ~8 KB,
  stacks/cache state (the PSRAM test at boot borrows the first 8 KB of the
  arena, before the TLB starts).
* `irq_stack` 8 KB + `boot_stack` 8 KB = 16 KB (`0x20069ED0`–`0x2006DED0`).
* µOS++ heap: 49,456 B (~48.3 KB) from `0x2006DED0` to `0x2007A000`, with the
  12 KB RISC-V main-thread stack allocated from it (the linker asserts at
  least 48 KB remain; its peak use over the `--all` self-test is 48,748 B).
* Top reservation 32 KB (`0x2007A000`–`0x20082000`): `arm_sup.bin` 20 KB
  slot (uses 20,232 B), mailbox 1 KB, guest stack 3 KB, top 8 KB untouched.

Key points: **no SRAM for L2 page tables** (512 KB pool in PSRAM);
**`.vram_bss` 16 MB at `0x60000000` costs 0 B SRAM until touched**; process
pool is shared dynamically and process descriptors come from it, so many
small apps fit while a big app can take most of the 324/280 KB alone; the
388 KB ARM arena + 32 KB heap leave 2,328 B spare above the stack, which is
why the old 66 KB gap from the non-opt layout is gone. Dynamic admission also
bounds live apps by pool descriptors, 8 library windows (default), guest
tasks and TLB thread binds (64).

# 2. The address space and its geometry

Each address in the 256 MB window splits into an 8-bit L1 index, 8-bit L2
index and 12-bit page offset:

```text
32-bit VA: [31:28] 0x6 | [27:20] L1 | [19:12] L2 | [11:0] offset
VPN = (va - 0x60000000) >> 12   (16 bits, 0..65535)
L1  = VPN >> 8   (1 MB per L1 entry, L1 directory 1.5 KB in a 2 KB PSRAM pool table)
L2  = VPN & 0xFF (4 KB per PTE, L2 table 2 KB in PSRAM pool)
```

![](diagrams/address-space.svg){width=70%}

* **L1 directory:** 256 entries + their counts, 1.5 KB per address space,
  in one 2 KB table of the PSRAM table pool, taken at the space's first page
  (`s_procs[i].space.l1t`); its VMA table (up to 85 VMAs) is another,
  taken at its first mapping. A space that never maps VRAM has neither.
* **L2 page table:** 256 PTEs × 8 B = 2 KB, allocated lazily from a 256-table
  pool (512 KB) in cached PSRAM at `0x11000000`.
* **PTE (8 bytes):** flags `VALID`, `PRESENT`, `READ`, `WRITE`, `DIRTY`,
  `ACCESSED`, `SWAPPED`, `COW`; `frame` (arena frame index when present; up to
  97/86 (metadata cap 512);
  `backing` (swap slot 0..262143 when swapped, or backend offset);
  `src_kind` (`ANON`, `DIRECT`, `BACKEND`).
* **VMA list:** up to 85 ranges per address space (one 2 KB PSRAM table). `mmap` / `.vram_bss` only
  registers VMAs; L2 tables, PTEs and SRAM frames are materialised on first
  touch.
* **Hardware trap window:** two overlapping Armv8-M MPU regions (Arm root) or
  a NAPOT PMP entry (RISC-V root) mark the window no-access.
  Apps run privileged unless started with `exec -u`; the trap is about address trap/emulation, not hardware
  page translation.

# 3. Physical memory maps in code-in-flash

## 3.1 PSRAM (8 MB): tables, app area, libraries, heap and swap

![](diagrams/psram.svg){width=100%}

| PSRAM offset | Size | Cached alias (`0x11000000`+) | Uncached alias / DMA (`0x15000000`+) | Use |
|---|---:|---|---|---|
| 0–512 KB | 512 KB | `0x11000000` | — | L2 page-table pool (256 × 2 KB); CPU-only cached reads/writes |
| 512 KB–1 MB | 512 KB | `0x11080000` | — | **App area:** first 256 KB = streaming temp buffers (FAT cluster map, SCL sink/scratch, exidx); last 256 KB = `Cache Data` (fixed globals blocks of cached apps); cached code streams to flash |
| 1 MB–1.5 MB | 512 KB | `0x11100000` | — | **Library data windows:** runtime bitmap of `lib_area_kb / lib_window_kb` = 8 windows of 64 KB by default (header + per-slot unit globals), allocated only for library-using processes and freed at exit. Global `.unix_share` units keep their data in fixed VRAM VAs instead |
| 1.5–2.5 MB | 1 MB | `0x11180000` | — | **ARM root only:** PSRAM heap area where native app heaps grow when pool is full. **RISC-V root:** kept as swap |
| 2.5–8 MB (ARM) | 5.5 MiB nominal | — | `0x15280000` | ARM fast swap tier: 1,400 × 4 KB usable slots after top bitmap |
| 1.5–8 MB (RISC-V) | 6.5 MiB nominal | — | `0x15180000` | RISC-V fast swap tier: 1,656 × 4 KB usable slots after top bitmap |

The swap base `TLB_PSRAM_SWAP_OFF` and nominal swap text `PSRAM_SWAP_MB_STR`
are computed at CMake configure time from `os_config.json` (`lib_window_base`,
`lib_area_kb`, root `psram_heap_kb`).
All PSRAM code/global accesses use the cached alias; DMA swap uses the
uncached alias, avoiding cache-coherence maintenance on code/data.

## 3.2 Flash (16 MB): kernel image and the 12 MB app store

![](diagrams/flash.svg){width=100%}

| Flash range | Use |
|---|---|
| `0x10000000`–image end | Kernel image (XIP): OS code/rodata, generated µOS++ export table, seed arrays of built-in apps/libraries. The 108-file `--all` images end at `0x10269fe0` (ARM, ~2.41 MB) and `0x1027d5c8` (RISC-V). |
| `0x103F0000`–`0x10400000` | `rv_sup_xip` 64 KB slot (ARM root): RISC-V guest C++ runtime (libsupc++/DWARF unwinder), 38,320 B used; runs XIP on Core 1, never in the supervisor park loop. |
| `0x10400000`–`0x10404000` | App-store directory copy 0 (16 KB = 256 × 64 B slots; slot 0 is the superblock, 255 usable entries). |
| `0x10404000`–`0x10408000` | App-store directory copy 1 (alternate copy; newer valid generation wins). |
| `0x10408000`–`0x10FFF000` | Extents (~11.97 MB, 4 KB aligned, first fit) for apps, library units, library-file copies, data files. |
| `0x10FFF000`–`0x11000000` | Last sector: flash writer scratch/test sector (4 KB). |

App-store entry kinds (`flash_dir_ent`, 64 B, CRC32):

* `FK_APP`: an app linked with its per-app libraries; code/constants/unwind
  tables in the extent (run XIP), initial globals image copied to its `Cache
  Data` PSRAM block at `exec`.
* `FK_LIBUNIT`: an ordinary shared library (or cycle of libraries) linked
  for one process slot: code + export table in flash, initial globals image
  in the extent, runtime globals at a fixed range of the process's
  dynamically allocated 64 KB PSRAM library window.
* `FK_LIBSHARE`: a self-contained `.unix_share` library linked once globally
  per ISA: code + sorted unwind + export table in flash, a page-aligned
  zero-padded initial data template, and a fixed `share_va` allocated from
  `0x6F001000` upward inside `0x6F000000`–`0x6FEFFFFF` (page
  `0x6F000000` holds the per-process `__unix_sys` word).
* `FK_LIBFILE`: a copy of a `.lib` file from the card (XIP reads for linking).
* `FK_DATA`: a data file copied by `flash put`; read via `sys_flash_map` /
  `sys_flash_mmap` / `sys_flash_mmap_rw`.

Cache keys include file size + CRC32 + ISA + build id (FNV-1a of OS export
tables, guest supervisor binary and the store object-header format tag),
plus library files/units for apps. A changed file/kernel/library produces a
cache miss; stale entries whose object header cannot be read with the
current layout are dropped at boot before cached apps are counted; old entries of the same
name not running are replaced, and oldest unused entries are evicted when the
store is full. Directory changes write the whole alternate 16 KB copy, with
the superblock last and per-sector CRCs (format 2); a power cut leaves the old
copy valid. `flash`/`lib` shell commands list/manage entries; `flash check`,
`flash test`, `flash pctest`, `flash evtest` are diagnostic/test commands.

The flash writer (`tlb_smmu/src/ports/flash_rp2350.cpp`, linked into SRAM as
`.text.ramfunc`) performs one XIP-off transaction per 4 KB sector: cleans the
16 KB XIP cache, saves QSPI pads and QMI M0/M1 settings (flash + PSRAM),
calls boot-ROM `connect_internal_flash` / `flash_exit_xip` / erase or program /
`flash_flush_cache`, re-enters XIP via a copied boot-RAM stub (or
`flash_enter_cmd_xip`), restores QMI/pads. `mu_flash_cmd` reads the JEDEC id
(`0x9F`) at boot (`Flash: JEDEC xx xx xx, 16 MB`, shown by `uname`). Core 1 is
parked per XIP-off call (not per transaction); interrupts run between sectors;
the shell's 4 KB staging buffer comes from the SRAM pool because PSRAM/flash
are inaccessible while XIP is off.

## 3.3 microSD card: FAT32 files and cold swap

* **Partition 1 — FAT32:** apps (`name-arm.elf`, `name-riscv.elf`), libraries
  (`name-isa.lib`), data files for `flash put`, user files; `exec`/`spawn`
  read from here, `--push`/`rx` upload here (limit: largest free pool block;
  `xfer.py` caps at 216 KB = 221,184 B, the smaller root's configured pool). Boot writes built-in
  seed apps/libraries/libraries to FAT32 every boot.
* **Partition 2 — raw swap (MBR type `0x82`, up to 1 GB):** found at boot from
  the MBR, first/last 64 KB zeroed by `tlb_sd_clean_swap()`. One 4 KB page =
  8 consecutive sectors, one multi-block transaction. Cold slots begin at
  `fast_n` (1400 ARM / 1656 RISC-V). SPI1 default ~41.66 MHz (~3.4 MB/s read,
  ~2.0–2.5 MB/s write); opt-in PIO0 4-bit SDIO ~4.9/2.7 MB/s.

## 3.4 Three-tier VRAM backing

![](diagrams/tiers.svg){width=100%}

1. **Tier 1 — SRAM frames:** the SRAM arena less the pool's blocks (97 × 4 KB
   when idle on ARM, at least 16), shared by every process;
   Clock-LRU with second-chance `ACCESSED` bit; dirty victims write back.
2. **Tier 2 — PSRAM swap:** `fast_n` slots at root-dependent base/size
   (: ARM 5.5 MiB nominal/1400 usable; RISC-V
   6.5 MiB nominal/1656 usable); DMA CH0 copies ~71 µs write / ~89 µs
   read; zero SD wear for working sets fitting PSRAM swap.
3. **Tier 3 — SD Partition 2:** slots `fast_n..262143`, circular rover, ~2 ms
   write / ~1.16 ms read; used only when PSRAM swap is full.

`swap_alloc_l()` always scans PSRAM bits first; `swap_free_l()` releases both
tiers on unmap/exit/discard. `UNIX_SWAP_KIND` (`main.cpp`, into `cfg.swap_kind`) is `TLB_SWAP_TIERED` by
default; `TLB_SWAP_PSRAM` or `TLB_SWAP_SDCARD` can be defined instead.

# 4. Translation machinery in SRAM

* **Soft-TLB:** per core 16 sets × 2 ways = 32 entries in shared SRAM.
  Tag = `(ASID << 16) | VPN`; set = `(VPN ^ (VPN >> 4) ^ ASID) & 15`. Global
  ASID 0 pages are found by scanning all sets on shootdown. Thread binds
  (`tlb_uos_bind_thread`) are sized to
  `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)` = 64, checked on bind.
* **ASID tagging:** each process has a unique 16-bit ASID; ASID 0 is global
  (kernel VRAM sections + 1 MB SHM). Thread context switches do not flush the
  TLB.
* **Zero-IPI shootdown:** page-table mutations/evictions hold SIO spinlock 31
  and clear stale entries directly in both cores' SRAM TLB arrays.
* **Clock-LRU:** up to two sweeps over the arena's frame metadata entries (up to
  97 ARM / 86 RISC-V in the current default); dirty
  anonymous/private pages write back to the tiered swap backend; clean
  `DIRECT` pages (`.vram_data` or flash data-file views) are simply dropped
  (no swap write). Shared backend mappings write back to their backend.
* **CoW:** `DIRECT` mappings start copy-on-write; first write drops `COW`,
  turns the page anonymous and later evictions go to swap.
* **Guest traps:** `rv_sup`/`arm_sup` decode the guest ISA fault and forward
  the operation over the mailbox; Core 0 performs the same TLB/PTE/frame/swap
  path for the guest's space (or bulk `VREAD`/`VWRITE` for buffer copies).

# 5. Simple examples

```c
#include <tlb_smmu/posix.h>

/* 4 KB, linker VRAM section at 0x60000000, NOLOAD: 0 B Flash/SRAM at build. */
TLB_VRAM_BSS static uint32_t buf[1024];

int main (void)
{
    buf[42] = 0x1234;                   /* ordinary C store into VRAM */
    return buf[42] == 0x1234u ? 0 : 1;
}
```

At boot `.vram_bss` is only a global demand-zero VMA; `buf[42]` traps, allocates
the L2 table/PTE and one SRAM frame, zeroes it, inserts the translation, and
emulates the store. The next access hits the soft-TLB (~2.1 µs) with no page
walk or swap traffic.

Other ways to use memory in this tree:

```c
/* Per-process anonymous VRAM + guard page. */
void *p = tlb_vmalloc (1u << 20);       /* or sys_vmalloc in libunix */
tlb_vfree (p);

/* POSIX-style mapping. */
void *q = tlb_mmap (NULL, 2u << 20, TLB_PROT_RW,
                    TLB_MAP_ANON | TLB_MAP_GUARD, NULL, 0);
tlb_madvise (q, 2u << 20, TLB_MADV_DONTNEED);

/* Small heap stays SRAM; large new[]/malloc >= 8 KB goes to global VRAM. */
float *a = new float[1u << 20];         /* 4 MB in VRAM */
delete[] a;

/* Let the app ask for smaller/larger pool stack/heap: */
UNIX_APP_NEEDS (.stack = 8192, .heap = 32768);

/* Read-only XIP view, read-only VRAM view, or CoW VRAM view of flash data: */
const void *xip = sys_flash_map ("DATA.DAT", &sz);
void *ro = sys_flash_mmap ("DATA.DAT", &sz);      /* traps, clean pages */
void *rw = sys_flash_mmap_rw ("DATA.DAT", &sz);   /* traps, CoW on write */
```

# 6. End-to-end workflows

## 6.1 One trapped VRAM store

![](diagrams/fault-flow.svg){width=72%}

## 6.2 Boot sequence in this tree

1. Early init: clocks/UART/LED/DWT, PSRAM bring-up (`psram::init()` +
   `psram_tune_qmi()`, divider search 125/83/62 MHz with 64 KB DMA stress),
   free-store setup.
2. `tlb_uos_smp_init()`: init SD card/Partition 2 (MBR scan, clean swap),
   build tiered backend with PSRAM swap base/size from `os_config.json`
   (`TLB_PSRAM_SWAP_OFF`), init MMU with SRAM frames + PSRAM L2 pool, install
   MPU/PMP on Core 0/Core 1, auto-map `.vram_bss`/`.vram_data`, install hybrid
   heap threshold 8 KB -> VRAM.
3. Boot order: RISC-V root initializes PSRAM/SD/MMU before launching Core 1
   (XIP sharing); ARM root launches Core 1 first, then PSRAM/SD/MMU.
4. `flash_identify()` reads JEDEC id via `mu_flash_cmd`, computes size; installs
   the flash writer; `flash_store_init()` reads the two directory copies (picks
   newer valid one, verifies superblock/sector CRCs), reserves globals blocks
   for cached apps in `Cache Data`; seeds built-in apps/libs to FAT32.
5. Run self-test (interactive build), print `free`/storage stats, start shell.

## 6.3 `exec` / loader flow with libraries and the flash cache

![](diagrams/libs.svg){width=100%}

1. **Read file:** open the `.elf` as a FAT `byte_source` (no whole-file RAM
   copy on the cache path); reject non-ELF; check `e_machine` (40 ARM / 243
   RISC-V) to choose native vs guest; read `.unix_needs` (`UNIX_APP_NEEDS`
   fields stack/heap/thread_stack; 0 = default; stacks capped 64 KB).
2. **Library scan:** find `.lib` files of the app's ISA on the card (root
   library files listed dynamically; no fixed 24-entry cap), compute closure
   by undefined symbols (<=15 libs; cycles form one unit), from the
   libraries' symbol tables on the card; only the chosen ones are copied to
   flash.
   Libraries importing from the app are linked with the app; ordinary
   self-contained libraries become **per-slot shared units** (`FK_LIBUNIT`);
   self-contained libraries marked `.unix_share` whose dependencies are also
   marked become one global **fixed-VA shared unit** (`FK_LIBSHARE`) per ISA.
3. **Cache lookup** for this slot (or global slot 0 when all its shared units
   are `FK_LIBSHARE`): compare file size/CRC/ISA/build id, library files
   (CRC), and shared units. **Hit:** copy each per-slot unit's initial globals
   into the process's allocated PSRAM library window and zero the rest; global fixed-VA
   units copy nothing (their template stays in flash and is mapped CoW at
   launch); copy app initial globals into its PSRAM `Cache Data` block (or
   global entry header block); allocate pool blocks for heap and main stack;
   start at flash entry (no relocation).
4. **Miss:** measure the app group and shared units with SCL
   `measure_split_set_no_init()`, then stream code and exports directly into
   the flash extents with `load_split_set_stream_no_init()` (patch 0007):
   per-slot units' code -> flash, globals -> process library window; fixed-VA
   units' code -> flash, data -> fixed `share_va` template; app + per-app libraries
   -> flash, globals -> `Cache Data` block. Write header, initial globals and
   template via `mu_flash_run`, commit directory copy last. The shell prints
   `caching NAME in flash` / `linking ... in flash`.
5. **Cannot be placed in flash** (no room even after dropping copies that
   are not running, no SRAM for heap/stack, no PSRAM): `exec` refuses the
   app with the reason. There is no RAM loader. A second instance of a
   running app gets its own flash copy.
6. **Start:** create `tlb_space_t` (ASID, L1 directory) in process-table entry;
   create one µOS++ thread (native) with main stack from pool block, or start
   guest task (Core 1) with `code_addr`, stack top, heap ranges, init/fini/
   exidx, library header/code pointers. For `FK_LIBSHARE` units,
   `share_map_process` runs after `tlb_space_init`: maps each unit's fixed
   data range with `TLB_MAP_FIXED|PRIVATE|DIRECT|LIB` from the flash template,
   maps the `0x6F000000` page `ANON`, and patches `__unix_sys` with
   `tlb_write` (OS table native, supervisor table guest); ARM exidx
   registration is refcounted. Native `thread_create` takes a second 4 KB
   pool block when called; native ARM heaps grow into PSRAM heap area when
   pool is full.

## 6.4 Flash write sequence

`exec` cache miss / `flash put` / directory commit all use the same path:
`flash_write_bytes` stages each 4 KB sector in a pool block, `flash_run`
parks Core 1 per XIP-off call, `mu_flash_run` erases/programs with interrupts
off and ROM functions, restores QMI/PSRAM, flushes XIP cache at transaction
end. Directory writes use the alternate 16 KB copy, sectors 1–3 first and
superblock page 0 last; CRCs per sector detect torn writes. Tests
`flash pctest`/`flash evtest` inject power cuts at every flash operation and
fill the store to verify consistency and eviction order.

# 7. Libraries (`.lib` files), shared and per-app

![](diagrams/sharedlib.svg){width=100%}

A library is a relocatable ELF (`gcc -r`) built like an app without crt0:
exports are its own source globals; libunix/libgcc definitions are localized
to local symbols; imports are resolved at `exec` in this order:
`__unix_sys` -> OS / guest supervisor table -> shared libraries (their flash
export tables) -> the group being linked (app last).

* **Finding/linking:** FAT32 `name-arm.lib` / `name-riscv.lib`, closure by
  symbols; root library files are listed dynamically (no fixed 24-file
  cap), up to 15 libs used. Cyclic imports are one unit, measured and
  streamed into flash with `measure_split_set_no_init` /
  `load_split_set_stream_no_init` (patch 0007; `ext_first`, patch 0006,
  keeps lookup order).
* **Shared units vs per-app libraries:** libraries that do not import from
  the app are shared. Ordinary shared libraries are per-slot units
  (`FK_LIBUNIT`, one per live process slot): code/export table in flash,
  globals in that process's dynamically allocated 64 KB PSRAM library window
  (header `lib_hdr_t` holds `__unix_sys`, ctor/dtor arrays, unwind ranges). A self-contained library marked with a non-empty
  `.unix_share` ELF section (and only importing OS or other marked units)
  becomes one global fixed-VA unit (`FK_LIBSHARE`) per ISA: one flash code
  copy and data template, with writable data mapped privately per process at
  `share_va` in `0x6F000000`–`0x6FEFFFFF` (CoW pages, swapped by VRAM when
  evicted; every writable-data access traps). Libraries importing from the
  app are linked into the app's own extent (`FK_APP`) with globals in the
  app's `Cache Data` block. One slot runs one app at a time, but its unit
  copies are reused by every app in that slot; each process gets fresh library
  globals copied from the extent's initial image (or mapped from the global
  unit's flash template).
* **Store entries:** library files copied to store as `FK_LIBFILE` (XIP
  linking); units linked lazily per slot (`FK_LIBUNIT`) or globally
  (`FK_LIBSHARE`); cache keys include library file size/CRC and unit
  generation; `lib ls` / `lib rm` inspect/drop them. Libraries are built with
  `libunix` + libgcc (without unwinder) and stripped; C++ exceptions use
  `.ARM.exidx` on ARM or DWARF `.eh_frame` + crtbegin/crtend on RISC-V
  (registered per process, cleaned on exit).
* **newlib libraries:** `libc-arm.lib` (215,408 B = 210 KB file, ~122 KB code
  + 5 KB globals) and `libc-riscv.lib` (560,692 B = 548 KB file, ~176 KB
  code/consts + 5 KB globals) wrap newlib-nano's libc through `sys.c` calls
  onto libunix/OS (`printf`, files, `strtod`, `qsort`, etc.); math for guests
  comes from `m-arm.lib`/`m-riscv.lib` (not from OS libm, to avoid errno
  coupling).
* **Without app store:** there is no fallback: `exec` refuses the app
  (`no flash app store (needs flash and PSRAM)`).

## 7.1 How shared libraries are integrated into the whole picture

Ordinary per-slot shared libraries reuse the Flash app store, PSRAM
app-area/library-window direct memory and SRAM process pool, and never use
VRAM frames or swap. Global `.unix_share` libraries add a fixed-VA data
window in VRAM (`0x6F000000`–`0x6FEFFFFF`, mapped privately CoW per process,
so touched pages do use SRAM frames/swap); their code still runs XIP from
flash and never runs from VRAM. Figure 13 places every piece in the memory
map:

![](diagrams/libsintegration.svg){width=100%}

Where each piece of a library lives, and how it hooks into an executing app:

| Piece | Where it lives | Who uses it / how it connects |
|---|---|---|
| Library source file `name-arm.lib` / `name-riscv.lib` | microSD FAT32 **Partition 1** | Read once at `exec`; copied to Flash as `FK_LIBFILE` (XIP) for linking. Never executed from SD. |
| Raw library file copy `FK_LIBFILE` | Flash app store extent (`0x10400000`+) | Read by SCL during linking; keyed by name+size+CRC32. |
| Shared library unit `FK_LIBUNIT` — **code + export table + initial globals image** | Flash app store extent (XIP) | Linked **once per live process slot index** (`slot k`, 0..15); code is called directly from app code through the export table; initial globals copied at each `exec`. |
| Shared unit runtime **globals** | Per process: dynamically allocated PSRAM **library window** `0x11100000 + win_id*64 KB` (runtime bitmap of 8 windows by default), after `lib_hdr_t` (direct PSRAM). Global fixed-VA: VRAM `0x6F001000+` inside `0x6F000000`–`0x6FEFFFFF` (`TLB_LIB_FIXED_BASE/SIZE`, `TLB_MAP_LIB`) | Per-process globals are direct cached PSRAM. Fixed-VA globals are private CoW pages mapped from the flash data template (one trap per writable access, evictions swap like VRAM); fresh per process; fixed `__unix_sys` word at `0x6F000000`. |
| Global fixed-VA library unit `FK_LIBSHARE` — **code + export table + page-aligned data template** | Flash app store extent (XIP), `reserved[0] = 0` (no slot) | One entry per ISA/root build for all slots; `share_va` allocated page-aligned from `0x6F001000` avoiding live entries; export table holds fixed code/data addresses; pinned while any process maps it. |
| Per-app library (imports an app symbol or depends on one that does) | Linked with the app in **`FK_APP`** extent: code/rodata in Flash; globals in the app's **`Cache Data`** PSRAM block | Private to that app; never shared with another app; re-linked when the app changes. |
| App code + app globals | App `FK_APP` code in Flash (XIP); app globals in its `Cache Data` block | App's pool block supplies heap + main stack; library code/globals do **not** consume the SRAM pool block. |
| Library `__unix_sys` / API table | `lib_hdr_t.sys` in the process PSRAM window | Native: set to `&g_unix_api` by OS. Guest: `rv_sup`/`arm_sup` writes its own table before constructors. |
| Library state/cleanup | PSRAM library window + Flash store metadata | Globals reset/keyed per exec; window returned at exit; `lib rm`/eviction cascades to dependent apps; one app runs per slot at a time. |

How it fits into the existing exec/VRAM/process model:

1. **Exec picks libraries from symbols**, not from a config: closure of app
   undefined symbols -> shared units (no dependency on app) vs per-app libs.
2. **Linking uses the existing split-arena loader:** code arena = Flash store
   extent address (XIP), data arena = process library window (per-slot units),
   fixed VRAM VA `share_va` (global fixed-VA units), or `Cache Data` block
   (app + per-app libs), so calls and function pointers are plain
   absolute/PC-relative addresses; no GOT/PLT/PIC.
3. **At run time the process's allocated 64 KB window** holds ordinary shared
   units for its slot; all apps sharing that slot reuse the slot's
   `FK_LIBUNIT` code in Flash and each gets a fresh copy of its initial
   globals in the window and its own app globals in `Cache Data`. A global
   `FK_LIBSHARE` unit is
   mapped at the same fixed VAs in every process's own `tlb_space_t` (private
   CoW pages from the shared flash template) and can be used by apps whose
   cache entry is global (`slot = 0`). The app's SRAM pool blocks still hold
   only app heap/stack.
4. **VRAM:** explicit app allocations (`mmap`, `sys_vmalloc`, `.vram_bss`)
   plus the fixed-VA data pages of `.unix_share` libraries; code is never
   mapped into VRAM (code cannot execute from VRAM). Ordinary per-slot
   library globals are direct cached PSRAM; global fixed-VA library globals
   are trapped/emulated VRAM pages and may be swapped on eviction.
5. **Guests use the same layout on Core 1:** the guest supervisor reads
   `lib_hdr_t` in the process library window, sets `__unix_sys` (or uses the fixed
   `0x6F000000` word patched by Core 0 for fixed-VA units), runs library
   constructors/destructors, and resolves exceptions via the task slot's
   `.ARM.exidx`/DWARF tables; fixed-VA library constructor arrays and globals
   are read through guest VRAM trap RPCs, while ordinary per-slot library
   calls trap only when they touch an app VRAM pointer.

# 8. Flash data files and VRAM views

`flash put FILE [NAME]` copies a FAT32 file unchanged into a `FK_DATA` extent
in the app store (4 KB aligned, explicit rare flash write). Shell commands:
`flash ls`, `flash rm NAME`, `flash clear`, `flash put`, plus diagnostics
`flash test|check|pctest|evtest`.

An app reads the data file by name through three ABI calls appended to `sys`:

* `sys_flash_map(name, &size)`: direct XIP pointer into cached flash — fastest,
  no copy, nothing mapped into VRAM.
* `sys_flash_mmap(name, &size)`: maps the file read-only into the process's
  VRAM (`TLB_MAP_PRIVATE | TLB_MAP_DIRECT`, `TLB_SRC_DIRECT`): pages are copied
  from flash into SRAM frames on first touch and dropped cleanly on eviction
  (no PSRAM/SD swap write).
* `sys_flash_mmap_rw(name, &size)`: writable private copy-on-write view; a
  written page becomes anonymous and then swaps like any other dirty page.

# 9. Native runtime, µOS++ API and native heap growth

* **Native apps on both roots** get the OS's C/C++ runtime (`malloc`/`free`,
  `new`/`delete`, guards, `atexit`, C++ exceptions/RTTI, `__unix_exit`) and
  the five math functions (`sinf`, `cosf`, `logf`, `sqrtf`, `log`). ARM guests
  get `arm_sup`'s runtime; RISC-V guests get `rv_sup`'s runtime (SRAM + XIP
  runtime in flash). RISC-V native/guest use DWARF unwinding with per-module
  frame registration; ARM uses sorted `.ARM.exidx`.
* **µOS++ API (ARM root native apps only):** `cmake/gen-uos-exports.py` emits
  a sorted export table (661 symbols, +72 KB flash) so apps build with
  `ARM_UOS_APP_FLAGS` can use `os::rtos` classes/C API (`uosapi-arm.elf` is
  the example). The OS replaces the default memory resource with
  `s_app_uos_res`: allocations from an app's thread come from the app heap;
  thread constructors are wrapped to register threads in the process, bind
  them to its TLB space and allocate stacks from the app heap if none given.
  At app exit the OS kills leftover app threads (`[APP] thread 'x' ...`) and
  unlinks the app's running timers. Limits: `uos_threads_per_proc = 2` extra
  threads; RISC-V root/guests have no µOS++ API.
* **App heap growth:** native apps start with `.heap` (default 8 KB) in their
  pool block; when `malloc`/`new` finds no room, the OS adds regions (8, 16,
  32 KB..., doubling, up to 7 regions) from the SRAM pool first, then from the
  1 MB PSRAM heap area (ARM root only, `0x11180000`). Entirely free grown
  regions return immediately; all return on process exit. The RISC-V root has no PSRAM heap area. Guest heaps
  grow too (`RV_RPC_HEAP_GROW`: up to 4 regions from Core 0, the same
  areas), all returned at process exit.
* **Per-process cleanup:** `kill`/exit destroys the TLB space (frees frames,
  swap slots, flushes ASID), releases pool blocks (and grown heap regions),
  frees the library window (returns its bit to the bitmap), unregisters unwind tables,
  and frees the descriptor/slot.

# 10. Cleanup and reclamation

* `munmap`, `vfree`, `delete[]`, process exit release present SRAM frames and
  swap bits (PSRAM/SD), shoot down soft-TLB entries in both cores and remove
  VMAs. `free` returns to initial values (`97/97 frames` on ARM, `86/86` on RISC-V; pool blocks free).
* `madvise(TLB_MADV_DONTNEED)` drops frames and swap slots; next access is
  zero-filled/reloaded. `WILLNEED` pre-faults pages.
* Library windows are rewritten fresh from the extent's initial globals on
  each hit; cached app globals blocks belong to their directory entry and stay
  reserved while cached, freed when entry is dropped/evicted.
* Flash cache entries persist across reboots and reflashes (OpenOCD erases
  only sectors of the kernel image; app store above `0x10400000` survives).

# 11. Practical limits, configuration (`os_config.json`) and shell commands

OS constants live in `os_config.json` at the project root; CMake checks them
and generates `build/<root>/gen/os_config.h`:

| Key | Default | Meaning |
|---|---:|---|
| `frames_kb` | 128 | TLB frames (multiple of 4; max 2048); with the pool, one SRAM arena. |
| `frames_min_kb` | 64 | the TLB's floor in the arena (multiple of 4, 32 to `frames_kb`). |
| `max_procs` | 0 | optional cap on live processes (`0` = OS decides from runtime resources, bounded by `MAX_PROC_SLOTS = 16`; descriptors ~0.9 KB each allocated from the SRAM pool and freed on reap). Above 8 concurrent apps run headless (8 mux channels). |
| `default_stack_kb` / `thread_stack_kb` / `default_heap_kb` | 16 / 4 / 8 | defaults for apps without `UNIX_APP_NEEDS`. |
| `uos_threads_per_proc` | 2 | extra µOS++ threads per native ARM app; `TLB_MAX_THREAD_BINDS = MAX_PROC_SLOTS × (2+n) = 64`, checked on bind. |
| `sram_pool_kb_arm` / `sram_pool_kb_riscv` | 260 / 216 | variable process pool sizes. |
| `guest_max_tasks` | 6 | mailbox task slots for Core 1 guests (1..8, at most 8 fit 1 KB; tasks allocated dynamically, decoupled from process slots). |
| `app_area_base` / `app_area_kb` | `0x11080000` / 512 | PSRAM app area: 256 KB temp link workspace + 256 KB Cache Data; min 320 KB. Cached code streams to flash. |
| `lib_window_base` / `lib_window_kb` / `lib_area_kb` | `0x11100000` / 64 / 512 | PSRAM library-window pool: runtime bitmap of `lib_area_kb / lib_window_kb` = 8 windows of 64 KB by default, allocated only for `.lib`-using processes and freed at exit. |
| `psram_heap_kb` | 1024 | ARM PSRAM heap area (RISC-V keeps it as swap). |
| `flash_base` / `flash_mb` | `0x10000000` / 16 | flash geometry. |
| `app_store_base` / `app_store_mb` | `0x10400000` / 12 | flash app store (directory + extents + scratch). |

Other build options (`-D`): `SYS_KHZ`, `SD_SPI_MHZ`, `SD_PIO_SDIO`,
`INTERACTIVE_SHELL`, `APPS` (`all`/`none`/names), `EXTRA_APPS`, `EXTRA_DEFS`,
`UOS_XPACKS_DIR`. `APP_IMAGE_KB` / `FRAMES_KB` CMake options from the
non-opt tree are replaced by `os_config.json`.

Shell commands include `exec`, `spawn` (up to available process slots; above 8
apps run headless), `wait`, `kill`, `ps`, `free`, `shm`, `vtest`,
`sdbench`, `rx`/`tx`, `ls`/`cat`/
`write`/`rm`, `flash [ls|put|rm|clear|test|check|...]`, `lib [ls|rm]`,
`bench APP [runs]`, `uname` (includes flash JEDEC id), `arch`, `mux`,
`help` (one command per line), `exit`. `free` now reports: TLB Frames, Proc Pool, VRAM Win, Flash
(kernel image + free to app store), App Store, PSRAM Heap (ARM), App Area,
Cache Data, Tiered Swap (PSRAM rd/wr + SD rd/wr/errors), Soft-TLB stats.

Limits: one instance per flash copy (a second instance of a running app
gets its own flash copy); first `exec` of a new/changed app writes flash and
can freeze the board up to tens of ms per sector (typed UART input can be
lost); code in flash is slower than SRAM outside the 16 KB XIP cache;
code cannot run from VRAM; up to 85 VMAs per space; 1 MB global SHM at
`0x6FF00000`; swap capacity PSRAM tier + SD partition; ARM root only has
2,328 B SRAM spare at default config; RISC-V keeps ~48 KB µOS++ heap with
the 12 KB main-thread stack. Dynamic admission is bounded by real resources:
16 `MAX_PROC_SLOTS`, pool descriptors, 8 library windows by default, guest
tasks (default 6, max 8) and 64 TLB thread binds.

# 12. Where to read the code

| Topic | File |
|---|---|
| Core MMU, soft-TLB, 2-level walk, Clock-LRU, swap allocator | `tlb_smmu/src/tlb_core.c` |
| Fault decode/emulation (Arm/RISC-V) | `tlb_smmu/src/tlb_emulate.c`, `tlb_emulate_rv.c`, `tlb_fault_m33.S`, `tlb_pmp_rv.c` |
| VMA API (`mmap`, `munmap`, `mprotect`, `madvise`, `vmalloc`) | `tlb_smmu/src/tlb_vma.c`, `include/tlb_smmu/posix.h` |
| Shared memory | `tlb_smmu/src/tlb_shm.c` |
| PSRAM/DMA backend, tiered backend, SD SPI1 / PIO SDIO | `tlb_smmu/src/backends/backend_memory.c`, `backend_tiered.c`, `backend_sdcard.cpp`, `backend_sdio_pio.cpp` |
| SRAM flash writer (ROM/QMI/XIP) | `tlb_smmu/src/ports/flash_rp2350.cpp`, `include/tlb_smmu/flash_rp2350.h` |
| Port, PSRAM bring-up, init, Core 1 parking, hybrid heap | `tlb_smmu/src/ports/rp2350_uos_smp.cpp`, `rp2350_uos_smp_rv.cpp` |
| Process table/pool, app area, library scan/link, flash cache/store, data files | `tests/rp2350-unix-lite/main.cpp` |
| Linker scripts (SRAM/VRAM/flash reservations) | `tests/rp2350-unix-lite/unix.ld`, `tests/rp2350-unix-mixt/root-rv/unix_rv.ld` |
| Guest supervisors | `tests/rp2350-unix-lite/rv_sup/` (SRAM + `rv_sup_xip`), `tests/rp2350-unix-mixt/arm_sup/` |
| OS constants | `os_config.json`, `cmake/os-config.cmake` |
| Libraries/newlib/µOS++ API design docs | `docs/libraries.md`, `docs/psram_flash_apps_design.md`, `docs/new_app.md`, `docs/cpp_apps_design.md` |
