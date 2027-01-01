---
title: "A really dynamic version: no fixed partitions, no fixed counts (analysis)"
subtitle: "Dynamic SRAM arena, process memory learning, library windows and guest tasks"
date: "22 December 2026"
---

# 1. Goal

`micro-os-tlb-smmu-elf-opt` removed the fixed 44 KB slots: a process takes
one block of an SRAM pool sized from what it needs. But the memory is still
**cut into fixed parts at build time** (TLB frames, process pool, OS heap,
PSRAM areas), and most **counts were fixed** in the starting tree (6
processes, 16 address spaces, 8 terminals, 16 libraries per app, 85 VMAs,
...). A part that is full fails even when another part is empty. This branch
implements the dynamic process-admission part (pool-allocated descriptors,
runtime library-window pool, decoupled guest tasks, optional `max_procs`
cap default 0, bounded by `MAX_PROC_SLOTS = 16`); the other dynamic items
are marked implemented or still analysis below.

A really dynamic version would have:

1. **No fixed partition of a memory.** SRAM and PSRAM are each one resource;
   the frames, the processes, the OS's own data and the caches take from it
   at run time, and give back.
2. **No fixed count of objects.** Processes, threads, libraries, VMAs,
   terminals, guest tasks: as many as memory allows.
3. **Sizes learned, not declared.** The OS measures what an app used
   (stack, heap) and gives it that next time; `UNIX_APP_NEEDS` becomes a
   hint.

**The goal (yours, 18 December 2026): use memory well for processes of
very different sizes, so a big process can run beside small ones, as many
as fit.** Section 10 analyses exactly that, with today's numbers; the rest
of the document is the wider picture it draws from.

This document is an analysis: what is fixed in the starting point
(measured in this tree's code and images), what can become dynamic, what
cannot, what it costs, and in which order to do it. Several items have
since been implemented in this `-share` copy and are marked *Implemented*
inline and in §10.5; unmarked proposals remain analysis. Section 9 lists
the decisions that were open at the time.

# 2. Facts this rests on

| Fact | Consequence | Where |
|---|---|---|
| A VRAM access (`0x60000000`) traps and is emulated: about 2 µs, against a few ns for SRAM | code, stacks and hot data can never live in VRAM: the dynamic memory of a process stays **physically addressed** (SRAM, or PSRAM through the XIP cache) | `tlb_emulate.c`, `psram_flash_apps_design.md` §2 |
| There is no address translation for SRAM and PSRAM | a block in use **cannot be moved**: no compaction; fragmentation can only be avoided, not repaired | the RP2350 |
| PSRAM is directly addressable through the 16 KB XIP cache (`0x11000000`), shared with flash code | PSRAM is the big physical memory (8 MB) for data; slower than SRAM when the cache misses | `ABSTRACT.md` §3 |
| A TLB frame is a cache of a VRAM page: it can be evicted (written to swap if dirty) | the frames are the one SRAM user that can **give memory back** on demand, at the cost of an eviction | `tlb_core.c` `frame_alloc_l` (clock) |
| Frames are taken inside the fault handler (`frame_alloc_l`, page-in) | the frame pool must never wait for memory there: reclaiming frames for other uses runs in a thread, ahead of time | `tlb_core.c` |
| The µOS++ free store is one region (`first_fit_top`, `_Heap_Begin`–`_Heap_Limit`) | a growing OS heap needs a memory resource that takes more regions (µOS++ allows replacing the default resource) | `startup.cpp`, `rp2350_uos_smp.cpp` |
| The boot order: the port's constructor sets up the free store; `main` sets up the frames and the pool | a single SRAM manager must exist before the free store, i.e. in that first constructor | `rp2350_uos_smp.cpp` |

## 2.1 SRAM today (ARM root, `--all` image)

| Part | Size | Fixed by |
|---|---:|---|
| `.data` + hot code (+ alignment to `0x20007000`) | 28,672 B (`.data` 27,248 B) | the image |
| `s_sram` (SRAM arena: TLB frames + process pool) | 388 KB (`0x20007000`–`0x20068000`) | `frames_kb` + `sram_pool_kb_arm` (128 + 260 KB) |
| other `.bss` before `s_procs` (guest-proxy stack 4 KB, spin stack 2 KB, loader/scan tables) | 9,072 B | source |
| `s_procs[16]` (process pointer table) | 64 B (descriptors ~0.9 KB each are allocated from the SRAM pool on admission and freed on reap) | `MAX_PROC_SLOTS` |
| other `.bss` after `s_procs` (`tlb_g` 7,932 B, core1/shell stacks, SHM, cache/store state) | 29,496 B | source, `TLB_MAX_FRAMES`, `TLB_MAX_SPACES` |
| µOS++ heap | 32 KB (peak use ~30.3 KB) | `unix.ld` |
| boot stack | 8 KB | `unix.ld` |
| spare | ~2.3 KB (2,328 B) | |
| top: `rv_sup` 8 KB slot (uses 6,144 B), 4 KB gap, mailbox 1 KB, guest stack 3 KB | 16 KB | `unix.ld`, `guest_bridge.h` |

The swap bitmap (32 KB for a 1 GB swap, 1 bit per 4 KB) is no longer in SRAM:
the port reserves it at the top of PSRAM at boot (§5.6). The RISC-V root is
the same with a 216 KB pool (its `s_sram` arena is 344 KB), the µOS++ heap as
the rest (49,456 B with the 12 KB main-thread stack, peak 48,748 B over the
`--all` self-test), and `arm_sup` (20,232 B in a 20 KB slot) at the top.

**So, of about 500 KB, the big allocations are**: the shared SRAM arena
388 / 344 KB (`frames_kb` 128 + pool 260 / 216 KB; the TLB keeps a 64 KB
floor and borrows every 4 KB not covered by pool blocks), the OS heap
32 KB / ~50 KB, stacks and fixed structures. This is not two fixed
partitions: at boot, while no app runs, the pool is empty and up to 97 / 86
frames are available to the TLB; with a full pool the TLB keeps its 64 KB
floor.

## 2.2 PSRAM today (8 MB)

`0x11000000`: 512 KB L2 page tables; 512 KB app area (first 256 KB
temporary stream buffers, last 256 KB cached globals,
`app_area_blocks` 96); library windows 8 × 64 KB in 512 KB (`lib_area_kb`,
allocated at run time only by processes that use `.lib` files and freed at
exit); PSRAM heap 1 MB (ARM root); then the swap tier
(nominal 5.5 / 6.5 MiB; 1,400 / 1,656 usable 4 KB slots after the top
32 KiB bitmap). Cached app code streams into flash (SCL patch
0007), so the first 256 KB is not a code-size cap. Every border is a
constant in `os_config.json`.

# 3. Everything that is fixed today

Kinds: **P** a partition of a memory; **C** a count of objects; **A** a
per-process count; **S** a size given to a process; **X** fixed by
hardware or protocol.

| What | Value | Kind | Where | Dynamic? |
|---|---|---|---|---|
| SRAM arena (`frames_kb` + pool) / OS heap | 388 KB = 128 + 260 KB (ARM), 344 KB = 128 + 216 KB (RISC-V); OS heap 32 KB ARM / ~50 KB RISC-V | P | `os_config.json`, `unix.ld` | yes (§5.1) |
| PSRAM: L2 / app area (temp + Cache Data) / lib windows / heap / swap | 512 K / 512 K (256 K + 256 K) / 8×64 K / 1 M / rest | P | `os_config.json` | yes (§5.2) |
| processes | dynamic, up to `MAX_PROC_SLOTS = 16` (`max_procs = 0` optional cap) | C | `s_procs[16]` pointer table + pool descriptors | implemented (§5.3) |
| guest tasks (mailbox) | 6, at most 8 (1 KB mailbox) | C, X | `guest_bridge.h` | yes, with a mailbox in pool memory (§5.7) |
| address spaces | 16 (`TLB_MAX_SPACES`) | C | `tlb_smmu.h` | yes: software ASIDs (§5.3) |
| app terminals (PTYs) | 8 (`kMaxAppTtys`) | C | `main.cpp`, `mux.py` | yes: the channel is a byte (§5.3) |
| threads per process | 2 + 2 µOS++ (`kMaxThreadsPerProc`) | A | `proc_slot_t` | yes (§5.4) |
| thread binds in the TLB | 64 (`TLB_MAX_THREAD_BINDS` = `MAX_PROC_SLOTS × (2 + uos_threads_per_proc)`) | C | ports | bounded by `MAX_PROC_SLOTS`, checked on bind |
| libraries per app / files looked at | 16 / dynamic (`kMaxLibs`, `LIB_HDR_MAX`) | A | `main.cpp` | yes (§5.4) |
| unwind tables per process (RISC-V) | dynamic list from the process heap (was 18) | A | `proc_slot_t::eh` | yes (§5.4, implemented) |
| heap regions a heap may grow by | 7 (`kHeapGrowRegions`) | A | `xheap[]` | yes (§5.4) |
| `atexit` entries | dynamic list from the process heap (was a fixed 16-entry array) | A | `app_atexit_push` | yes (§5.4, implemented) |
| VMAs per space | 85 (`TLB_MAX_VMAS` = entries in one 2 KB PSRAM table) | A | `tlb_space_t` | implemented on demand (§5.5) |
| L1 table per space | 256 entries, 1.5 KB payload in a 2 KB PSRAM table, on demand | A | `tlb_space_t` | implemented (§5.5) |
| frames (arena) | 97 ARM / 86 RISC-V × 4 KB idle; 64 KB floor; max 512 metadata entries (`TLB_MAX_FRAMES`) | C | `TLB_MAX_FRAMES`, arena | dynamic borrow/lend (§5.1, §10.5) |
| swap bitmap | 32 KB for 1 GB (in PSRAM, sized at boot) | P | `g_swap_bitmap` | sized at boot (§5.6, implemented) |
| SHM regions | 16 × 1 MB | C | `posix.h` | yes (§5.5) |
| pool / app-area / PSRAM-heap block tables | `kPoolBlocks`, 96, `kPsramHeapBlocks` | C | `blk_t` arrays | yes (§5.1) |
| code-cache entries in PSRAM | 48 (`kMaxCachedApps`) | C | `s_cdata_v` | yes (§5.2) |
| flash app store directory | 256 × 64 B slots incl. superblock (255 usable entries, 16 KB) | C | `kFlashDirBytes` | could grow by chaining; low priority |
| main stack | 16 KB default, `UNIX_APP_NEEDS`, cap 64 KB | S | loader | learned (§5.8) |
| heap | 8 KB default; native grows up to 7 regions; guest grows up to 4 regions via RPC | S | loader, `rv_rt.c`, `arm_rt.c` | learned + growing guests (§5.7, §5.8) |
| input ring | 64 B per process | S | `rx_buf` | could be a pool block; low priority |
| `rv_sup` / `arm_sup` SRAM | 8 KB at `0x2007C000` / 20 KB at `0x2007A000` | X | linked there | no: the guest core runs it at that address |
| mailbox, guest stack | `0x2007F000`, `0x20080000` | X | `guest_bridge.h` | the base stays; its contents can point to pool memory |
| VRAM window | 256 MB per space | X | the design of the soft MMU | no |
| SRAM, PSRAM, flash, 2 cores | 520 KB, 8 MB, 16 MB | X | hardware | no |

# 4. What cannot be dynamic, and why

- **Moving a block in use.** No translation for SRAM/PSRAM (§2): a block
  given to a process stays where it is until freed. Everything below
  therefore *avoids* fragmentation (§5.9); nothing repairs it.
- **Process memory in VRAM.** 2 µs per access. VRAM stays what it is today:
  big data an app asks for (`mmap`, `malloc` ≥ 8 KB).
- **A stack that grows in place.** It is contiguous and below other memory;
  without an MMU it cannot be extended. It can be **sized right** (§5.8)
  and **checked** (ARM `PSPLIM`, RISC-V a PMP guard), not grown.
- **The guest supervisors' addresses.** Core 1 runs `rv_sup` / `arm_sup`
  linked at a fixed address; only what they manage can move.
- **Memory for the fault path, found in the fault path.** A page-in takes a
  frame inside the fault handler; it cannot wait for another user to give
  memory back (an eviction may write to the SD card: milliseconds).

# 5. The design

## 5.1 One SRAM manager

One allocator owns all SRAM between the image and the top reserve
(`0x20007000`–`0x2007C000`, 468 KB on ARM), set up in the port's first constructor, before the µOS++
free store:

- **Users**, each taking blocks from it: the OS heap (µOS++ default
  resource: a multi-region resource that asks for another region when
  full), the process blocks (today's pool), the TLB frames, the process
  table entries, the fixed stacks, the block tables.
- **Frames as the elastic user.** The TLB has a *floor* (e.g. 8 frames, so
  the VRAM machinery always works) and borrows everything else that is
  free, page by page. When another user needs memory, a **reclaimer
  thread** evicts frames (clean ones first: no I/O) and hands back whole
  runs. The fault path only ever takes frames the TLB already owns (§4).
- **Frames need not be contiguous.** `tlb_core` already addresses frames by
  index (`tlb_frame_ptr`: `base + (i << 12)`); the frame table becomes a
  list of 4 KB-aligned addresses instead (`TLB_MAX_FRAMES` becomes the table's capacity,
  grown with the manager).
- **Cost.** The reclaimer, a changed frame table, and a lock order (SRAM
  manager > TLB lock). The gain: an empty system lends ~300 KB to the VRAM
  cache; a full one gives it to the apps.

## 5.2 One PSRAM manager

The same for PSRAM (8 MB): L2 tables, app code, cached globals, library
windows, heaps that grow, and the swap tier.

- **Swap as the elastic user.** The PSRAM swap tier is a cache of the SD
  swap: its slots can be migrated to the card (one 4 KB write each) to give
  PSRAM back, as the frames do for SRAM. Its floor is what the PSRAM tier
  must keep to stay useful.
- **Library windows per process, not per slot.** Today slot *i* owns
  window *i* (64 KB) whether its app uses libraries or not; a window
  becomes a block sized from the libraries' `.data` + `.bss`.
- **L2 tables on demand** from the same manager (today 512 KB kept).
- **The code-cache globals** (48 entries) become blocks, freed when an
  entry is dropped.

## 5.3 No fixed number of processes

- `s_procs[kMaxProcs]` becomes entries allocated from the SRAM manager
  (896 B each on ARM / 848 B on RISC-V today; it was 3,240 B before §5.5 moved the VRAM tables to PSRAM), found by pid in a small
  table that grows.
- The other caps follow:
  - **address spaces** (`TLB_MAX_SPACES` 16): the ASID is a software tag
    (`uint16_t`); a space is a structure in the entry, so the cap becomes
    the tag's range, with a TLB flush when tags wrap;
  - **PTYs** (8): the `mux` channel is one byte; `kMaxAppTtys` and `mux.py`
    take more (e.g. 32) with a bitmap instead of a 32-bit mask;
  - **guest tasks**: §5.7.
- **Admission.** `exec` refuses only when memory is short, naming what is
  missing (as it does for the pool today).

*Status (20 December 2026):* **implemented** (slice 5). Process
descriptors (about 0.9 KB ARM / 0.85 KB RISC-V, including the dynamic slot
state) are allocated from the SRAM pool when an app is admitted and freed
when it is reaped; `s_procs[16]` is only the trap-safe pointer index.
`MAX_PROC_SLOTS = 16` is the explicit interrupt-safe upper bound; the
optional `max_procs` config key defaults to `0` (OS decides). Library data
windows are a runtime bitmap over `lib_area_kb / lib_window_kb` (8 × 64 KB
by default), taken only when a process actually links `.lib` files and
released at exit; `p->lib_win` no longer equals the slot index. Guest
mailbox task IDs are allocated independently from per-process slot IDs
(`guest_max_tasks` no longer has to be ≥ `max_procs`). `exec` checks all
runtime resources (descriptor, SRAM pool blocks, TLB space/thread bind,
library window, guest task) and releases partial allocations on failure;
`--all` self-tests now spawn 12 concurrent `case` apps on both roots. The
remaining dynamic items
(unified elastic SRAM/PSRAM managers, PTY/ASID counts, persisted learned
sizes, stack guards) remain analysis as marked elsewhere in this document.

## 5.4 No fixed per-process arrays

Threads, thread binds, libraries, unwind tables, heap regions, `atexit`
entries: each array in `proc_slot_t` becomes a small list taken from the
**process's own memory** (its block, or its heap), so it dies with the
process and costs nothing to an app that does not use it. The loader's
`kMaxLibs` stays one module-set size; the library file list is dynamic
(workspace/app area) for the time of the link.

*Implemented where no other side shares the size:*

- *`atexit` entries (previously a fixed 16-entry table): a list whose nodes
  come from the process's heap, run last registered first
  (`app_atexit_push`, `elf_run_fini`). Self-test
  (2 checks): 40 handlers on a free slot with a 4 KB heap, all registered
  and run in reverse order, the list empty after.*
- *`memstat` app table (was a fixed 72 entries on the OS heap): now grows
  on demand from the OS heap (`memstat_ensure_l`), with no fixed app cap;
  this is in this `-share` copy.* *Since 30 December 2026 it grows in
  chunks of 8 entries (`memstat_add_l`), never copied: the doubled table
  (a new block next to the old one, for the copy) found no free piece big
  enough in the 32 KB OS heap on µOS++ 8.1 (12 bytes more per thread), and
  the heap's out-of-memory hook ended the system. That hook is now cleared
  at start: `new (std::nothrow)` returns null, the plain `new` still ends
  with `bad_alloc`. (`memstat_ensure_l` and its doubling: no longer used.)*
- *RISC-V unwind tables (was 18): a list from the process's heap; a module
  deregistering its table frees its node; the rest go at the process's end
  (the existing check: no ended process keeps one).*
- *The library files `exec` looks at (was 24, a 1,728 B static table): counted
  first, then listed dynamically in the workspace/app area below the module
  sets, with the table of store entries the exec pins (no fixed 24-file
  cap; the pins table goes back to a small one on every way out of the
  link).*

*Left bounded, because another side uses the same size: threads per
process and their binds (the guests' mailbox and the TLB port's table, now
sized from `MAX_PROC_SLOTS` = 64 and checked on bind), libraries in one app's group
(`LIB_HDR_MAX` = `scl::reloc`'s `MAX_SET`, the guests' library header),
heap regions (the guest runtimes' `RT_HEAP_RGNS`), the command line
(`unix_args_t`, the app ABI). A process-table entry is 896 B now on ARM
(848 B on RISC-V): the `-share` copy's `.unix_share` reference array
(`shares[LIB_HDR_MAX]`) took it from 964/916 to 900/852 B.*

## 5.5 The TLB space on demand

- The **L1 table** (1.5 KB payload in a 2 KB PSRAM table) is allocated on
  the first VRAM fault of the process: an app that never touches VRAM pays
  nothing.
- **VMAs** (previously a fixed 32 × 24 B array per space) are now one 2 KB PSRAM table holding up to 85 entries (implemented in §5.5).
- **SHM regions** (16) become a list.

*Implemented (L1 and VMAs): `tlb_space_t` keeps two pointers. Its L1
table (256 L2 pointers + their counts, 1.5 KB, `tlb_l1_t`) is one 2 KB
table of the PSRAM table pool, taken at the space's first page-table entry
(under the TLB lock, like an L2 table: no allocator call in the fault
path). Its VMA table is another, taken at its first mapping: up to 85
VMAs instead of 32 (`TLB_MAX_VMAS` = what fits in one table), scanned only
up to the highest one in use (`vma_hw`). `tlb_space_destroy` gives all of
them back (and any L2 table left without a counted entry). A space costs
16 B of SRAM, not 2.3 KB: a process-table entry is 896 B on ARM / 848 B on
RISC-V (it was 3,088 B on ARM / 3,040 B on RISC-V before the reductions;
the `.unix_share` reference array is included), and the kernel's own space
in `tlb_g` shrank too. A page walk now reads its L1 entry from PSRAM (cached,
like the L2 tables). Self-test (3 checks): a new space holds no table; its
first mapping takes the VMA table, its first page the L1 table and an L2
table; destroyed, the 3 tables go back and its frame is free. The SHM
regions are global (`tlb_shm.c`), not per space: left as they are.*

## 5.6 The swap bitmap sized from the card

`g_swap_bitmap` was 32 KB of SRAM for a 1 GB partition, whatever the card.
It is now a block sized from the partition found at boot, in PSRAM (it is
touched once per swap-out, not per access).

*Implemented: the port reserves the bitmap at the top of PSRAM at init,
sized from the swap it found (the PSRAM tier + the card's partition, at
most `TLB_MAX_SWAP_SLOTS`: 32 KB for 1 GB, rounded up to 4 KB), and the
PSRAM swap tier ends below it (32 KB less of it). Without PSRAM there is
no swap, as there are no L2 tables. The PSRAM test at boot writes there
before the TLB starts, `tlb_init` zeroes the bitmap after.*

**Where the SRAM went (§5.5 + §5.6).** 32 KB (the bitmap) + about 15 KB
(6 entries and the kernel's space) on each root: 48 KB went to the arena
(`sram_pool_kb_arm` 212 → 260, `sram_pool_kb_riscv` 164 → 212). The arena
at that step was 388 KB on the ARM root (97 frames) and 340 KB on the
RISC-V root (85); the pool could hold up to 324 / 276 KB then; after §5.4
it is 324 / 280 KB (arena 388 / 344 KB, 97 / 86 frames).

**After §5.4** (about 2.9 KB more per root): on RISC-V 4 KB more went to
the arena (`sram_pool_kb_riscv` 216: 344 KB, 86 frames, pool up to
280 KB), its µOS++ heap standing at 49,456 B with the 12 KB main-thread
stack (peak use 48,748 B over the `--all` self-test); on ARM
about 2.4 KB stay free above the heap limit (the 16 KB shell stack is
allocated from the 32 KB OS heap; RISC-V uses a 12 KB main-thread stack).

## 5.7 Guests

- **Growing guest heaps.** *Implemented:* a guest starts with the default
  heap (8 KB) and `rv_sup` / `arm_sup` ask Core 0, through the mailbox
  (`RV_RPC_HEAP_GROW`), for another region when `malloc` finds no room;
  Core 0 takes it from the SRAM pool, then the PSRAM heap area on the ARM
  root, as for native apps (`xheap`), up to 4 guest heap regions.
- **A mailbox without a task cap.** The 1 KB mailbox keeps its address and
  holds a pointer to the task array, a pool block that grows with the
  processes (11 today at most).

## 5.8 Sizes the OS learns

- At exit, the OS records the app's **stack high-water mark** (stacks are
  filled with a pattern at `exec`; µOS++ already does it for its threads:
  `thread::stack::available ()`)
  and its **heap peak**, in the app's flash code-cache entry (rewritten
  only if the value changes by more than a step, to spare the flash).
- The next `exec` gives that, plus a margin, instead of the 16 KB / 8 KB
  defaults; `UNIX_APP_NEEDS` remains a minimum the app can insist on.
- A stack overflow (`PSPLIM` fault on ARM, PMP on RISC-V) ends the app with
  a message and raises the recorded size: the next run has more.
- This is "the OS finds out by itself" for memory, as it already does for
  PSRAM timing and flash.

## 5.9 Fragmentation, avoided

No compaction is possible (§4), so:

- **Long-lived from the top, short-lived from the bottom.** Process table
  entries, frames, L2 tables (long) from one end; app blocks and
  temporaries (short) from the other.
- **Size classes** for the many small blocks (entries, list blocks):
  no holes between them.
- **Overflow to PSRAM**, as heaps do today.
- `free` shows the largest free block of each manager (it does for the pool).

# 6. What it costs

| Area | Cost |
|---|---|
| Speed | an allocation under one lock instead of a fixed address; negligible next to `exec`; frames: one indirection per page-in |
| Predictability | a fixed partition fails early and the same way each time; a dynamic one can fail later (an eviction storm, a fragmented pool). Floors (§5.1, §5.2) and admission (§5.3) keep it bounded |
| SMP | lock order: SRAM manager → PSRAM manager → TLB; the reclaimer runs on either core; nothing allocates in an ISR |
| Boot | the SRAM manager comes first (port constructor); µOS++ gets a multi-region resource |
| Guests | the mailbox format changes (both supervisors, both bridges) |
| Tests | every manager needs fault injection: refuse the n-th allocation, sweep n (the `smart-tests` rule) |

# 7. In which order

Each step keeps both roots passing the `--all` self-test, adds its sweep
tests, and can be stopped after.

1. **Measure first.** Per-app stack high-water mark and heap peak, printed
   at exit (no behaviour change). Gives the numbers for 5.8 and the floors.
2. **Per-process arrays as lists** (§5.4) and **TLB space on demand**
   (§5.5): saves ~2 KB per process, removes 7 caps; local changes.
3. **Dynamic process table** (§5.3) with more PTYs and ASIDs.
4. **One SRAM manager** (§5.1): pool + OS heap first, then the frames as
   the elastic user with the reclaimer. The biggest step.
5. **One PSRAM manager** (§5.2) and the swap bitmap from the card (§5.6).
6. **Guests**: growing heaps, the mailbox task array (§5.7).
7. **Learned sizes** (§5.8).

# 8. How it is tested

- **Fault injection in every manager:** a debug switch makes the *n*-th
  allocation fail; the self-test sweeps *n* over an `exec` (and a library
  link, a thread create, a page-in) and checks each case ends cleanly with
  nothing leaked (the managers' free totals as before).
- **Elastic users:** fill the pool with apps while a VMEM app pages; check
  frames are lent and given back, and that the floor holds.
- **Counts:** start processes until memory refuses (not a constant), on
  both roots, natively and as guests.
- **Learned sizes:** an app with a known stack depth; the second run gets
  the measured size; a forced overflow ends the app and raises it.

# 9. Decisions that are yours

1. **Scope.** All of §5, or a subset (e.g. steps 1–3 only, which keep the
   SRAM partition but remove the counts)?
2. **Frames as the elastic user** (§5.1): accept that a page-in may be
   slower when apps hold most of SRAM (fewer frames, more swap), in
   exchange for no fixed 128 KB?
3. **Floors**: minimum frames (e.g. 8 = 32 KB) and minimum PSRAM swap tier?
4. **Learned sizes** written to flash (§5.8): allowed (a small flash write
   when an app's measured size changes), or kept in RAM only (lost at
   reboot)?
5. **Guest mailbox format change** (§5.7): acceptable to change both
   supervisors and bridges?
6. **Stack overflow checks** (`PSPLIM` / PMP guard): wanted as part of
   this, or later?

# 10. Big and small processes together

## 10.1 What a process takes today (measured)

At `exec`, a process took (at the time of this analysis) **one contiguous
block** of the SRAM pool: globals (`.data` + `.bss`) + its first heap +
its main stack (now separate blocks, §10.5 step 3). Its code is elsewhere
(now only the flash app store). A native app's heap then grows by
separate regions (up to 7, from the pool, then from the PSRAM heap on the
ARM root: `heap_grow_take`); a guest's now grows too (§10.5 step 4).
A second thread's stack is a separate pool block, taken at
`thread_create`.

The apps of `--all`, read from their files:

| | Value |
|---|---|
| globals | 4 to 60 B (all of them) |
| `UNIX_APP_NEEDS` declared | none |
| so each takes | 16 KB stack + 8 KB heap + its globals = **about 24 KB** |
| code (not in the pool) | 1.4 to 47 KB |

So the pool is filled by **defaults, not by need**: a small app reserves
24 KB, of which it most likely uses a few KB (nobody measures it yet).
The 260 KB ARM pool holds 10 of them (the 216 KB RISC-V pool 9);
in the starting tree `max_procs` stopped at 6; now admission is runtime
resource-driven up to `MAX_PROC_SLOTS = 16`.

## 10.2 Where a big app fails beside small ones

First fit, one block per process. Six small apps start (24 KB each, at
0, 24, ... 120 KB); the 1st, 3rd and 5th end:

```
pool 260 KB:  [free 24][app2][free 24][app4][free 24][app6][free 116]
```

188 KB are free, but the largest free block is 116 KB. A big app whose
first block is 136 KB (e.g. 112 KB of `.bss` arrays + 8 KB first heap +
16 KB stack) is refused, although the memory is there: **fragmentation**,
which cannot be repaired (no compaction, Section 4). A big *heap* is already fine (it grows by
regions); what fails is anything that must be one block.

## 10.3 What makes the mix work

Five changes, each small, in order of effect:

1. **Right-size the small ones.** Measure each app's stack high-water mark
   and heap peak at exit (stack filled with a pattern at `exec`), keep it
   (in RAM, or in its flash code-cache entry), and give the next run that
   plus a margin (§5.8). A small app goes from 24 KB to a few KB: several
   times more of them fit, and the space they leave is what a big app needs.
2. **Start heaps small, grow them.** The first heap region only a little
   above the measured peak (or 1 KB the first time), then regions as needed,
   as native heaps already do; the same for guests (a mailbox call,
   §5.7). The 7-region cap becomes a list (§5.4).
3. **No single block per process.** Stack, globals and first heap become
   separate blocks, each placed where it fits. Only the biggest of them
   must be contiguous, not their sum. In 10.2 the big app's 16 KB stack
   then fits a 24 KB hole, but its 120 KB globals + first heap still needs
   one 120 KB block, and the largest hole is 116 KB: that is what 4 and 5 are
   for.
4. **Place by size, so big holes stay big.** Small blocks (stacks, small
   heaps, below e.g. 8 KB) are taken from the top of the pool, packed
   best-fit; big ones from the bottom, first-fit. Small apps then crowd at
   one end, and their holes do not cut the big free space in the middle.
   (Size classes of 2 / 4 / 8 KB for stacks make the small end tidy.)
5. **Big pieces may go to PSRAM.** A block bigger than the largest SRAM
   hole, or bigger than a threshold (e.g. 32 KB of `.bss`), goes to PSRAM
   (cached, directly addressable; slower on a cache miss), as heap regions
   already do. And with one SRAM manager (§5.1) the TLB frames give back
   SRAM when a big app needs it, down to their floor.

With 1–4 the pool of 10.2 would hold the six small apps in maybe 30 KB
at its top (to be measured, step 1 of §7), and the big app's 100 KB at the
bottom, with room left; with 5, a big app is refused only when SRAM *and*
PSRAM together have no room.

## 10.4 What it changes

| Area | Change |
|---|---|
| loader (`exec`) | three blocks instead of one; the sizes from the record kept for the app, else the defaults |
| exit | measure the stack (pattern) and the heap peak; keep them |
| `blk_alloc` | a placement by size (two ends); size classes for small blocks |
| heap | first region small; growth as a list; guests grow too (mailbox call) |
| big blocks | the PSRAM fallback for globals and stacks (heaps have it) |
| `free` | the largest free block at each end, the pool's use by small and big |
| tests | fill the pool with small apps in a sweep of orders, end some, start a big one: it must fit whenever the sum fits within one block's limit; fault injection on every block (`smart-tests`) |

## 10.5 Order for this goal

1. Measure (stack high-water mark, heap peak per app). *Implemented
   (base branch `micro-os-tlb-smmu-elf-opt-dyn`, and this
   `code-reloc-dyn` copy with dynamic table growth): `memstat`, also printed at the
   end of the self-test. Each run is measured when it is reaped and kept
   per app as the most over its runs: the main stack and the second
   thread's (the µOS++ magic words left untouched), the native heap
   counted exactly (blocks with headers, all regions), a guest's stack and
   heap filled with the magic word by Core 0 before it starts and measured
   as how far they were touched. What an app is given does not change.*
2. Right-size from the measures; small first heap that grows (native).
   *Implemented (decided 18 December 2026: kept in RAM only, lost at
   reboot; stack margin +50 %, at least 1 KB). Learned only from runs that
   end with exit 0 and were not killed. Next run: stack = most used +
   50 % (at least + 1 KB), rounded to 256 B, above µOS++'s minimum for a
   native thread (256 B ARM, 2,048 B RISC-V: below it µOS++ takes the
   stack from its own heap); a native heap's first region = its peak,
   rounded, at most 8 KB (it grows past that); a guest's first heap region =
   its peak with the stack's margin (guests may still grow up to 4 extra
   regions via `RV_RPC_HEAP_GROW`). `UNIX_APP_NEEDS` stays a minimum.
   A stack with no magic word left at its bottom (it may have overflowed:
   nothing traps it yet) prints a warning and doubles the next run's.
   Measured on the board before this step (`--all`): RISC-V root, 42 apps
   given 1,032,244 B of stack + first heap, used at most 71,660 B. Learned
   from every run that ended by itself: not killed or stopped, and not -1
   (a fatal error in the OS, `rv_sup` and `arm_sup` alike). A killed or
   stopped run counts too, with a bigger margin (what it used + at least
   2 KB, twice past 2 KB, before the +50%), so apps that are only ever
   killed (`case`, `smp`, `prod`, `cons`, `vmem`) learn as well; what is
   learned only grows. 2 self-test checks: `case` native and guest.*
3. Separate blocks; placement by size. *Implemented: the main stack is
   a pool block of its own (`stack_blk`): globals are in PSRAM
   `Cache Data`, so heap and stack are separate pool blocks. A block
   below 8 KB (`kSmallBlk`) is taken from the highest gap
   that fits, a bigger one first fit from the bottom; the bigger of the
   two pieces is taken first. The second thread's stack is placed the
   same way. The self-test checks it on the empty pool (3 checks): 12
   small blocks pack at the top and leave one free block from the bottom;
   every other one freed, that block is unchanged; a big block takes all
   of it.*
4. PSRAM fallback for big globals + heap; guest heaps that grow.
   *PSRAM fallback implemented (ARM root, the only one with a PSRAM heap
   area): when the pool has no gap for a process's globals + heap block,
   it comes from the PSRAM heap area, as the heap's grown regions do.
   Stacks never go there: the flash writer runs on its caller's stack (an
   app may `exec`) while the QMI is in direct mode and PSRAM cannot be
   reached. Learned stacks are small and pack at the pool's top. The
   self-test checks it (2 checks; skipped on the RISC-V root).*

   *Guest heaps that grow, implemented: one more mailbox request,
   `RV_RPC_HEAP_GROW = 29` (a0 = bytes needed; rpc_out = the region,
   rpc_ret = its size), in both bridge headers; no field added or moved.
   When `malloc` in `rv_sup` / `arm_sup` finds no room in the first region
   or the grown ones, it asks Core 0, up to 4 regions per task. Core 0
   takes them as for a native heap (8 KB, then twice the previous one, at
   least what is needed; the pool, then the PSRAM heap area on the ARM
   root) and keeps them in the process's list of grown regions, freed when
   the process ends. A guest's memstat heap counts its grown regions. The
   self-test's guest `oom` run checks that the heap grew (at least 2
   regions) and that the pool is as before once the app has ended (1 check
   per root).*
5. One SRAM manager with the frames as the reserve (§5.1), only if 1–4
   are not enough.

   *Implemented (first form of §5.1): the TLB frames (`frames_kb`) and
   the process pool (`sram_pool_kb`) are one SRAM arena, `s_sram`: 388 KB
   on the ARM root (97 frames), 344 KB on the RISC-V root (86). The TLB
   uses every frame that no pool block covers. When the pool takes a
   block, `tlb_frames_lend` takes the frames under it out of the TLB
   (a frame shared by two blocks is counted twice: `lent` in its
   metadata); a frame holding a page has it evicted first, as the clock
   does (shot down on every core, written back if dirty). A pinned frame,
   or the floor, makes the pool's allocation fail. `blk_free` /
   `blk_shrink` give back the frames no block covers any more. The TLB
   always keeps `frames_min_kb` (64 KB, 16 frames), so the pool can hold
   up to 324 KB (ARM) / 280 KB (RISC-V) instead of the initially fixed
   212 / 164 KB, and an idle system gives the VRAM cache 388 / 344 KB
   instead of 128 KB. No
   reclaimer thread is needed: the frames are taken back when the pool
   allocates, under the pool's lock, then the TLB's. `free` shows the
   TLB's frames now and the pool's maximum. Self-test (4 checks): an
   empty pool borrows nothing; a 64 KB block borrows its 16 frames and
   gives them back; the pool takes all but the floor, not a page more;
   pages in frames the pool takes are evicted and read back intact.*

   *Frame checks (added after one ARM run where `cons-arm.elf` read bad
   frames from one SHM ring page, not seen again since):
   (a) a frame is evicted (by the pool or the clock) only if its page
   still points back to it; otherwise the eviction is refused and
   counted (`stale_frames`). (b) `tlb_frames_check` counts frames whose
   page does not point back, or that are both used and lent.
   (c) `TLB_POISON_FREE` (on): a frame that becomes free is filled with a
   pattern, its first two words saying how (page released: ASID and vpn;
   pool return: the block's first frame, its size, the pid freeing it);
   a 1-bit-per-frame bitmap marks the filled ones. When such a frame is
   taken again (a page or the pool) a changed word is counted
   (`poison_bad`) with the frame, the offset and that tag. `free` shows
   one line, `Frame chk`; the self-test checks all three are 0 after the
   SHM test and at the end (2 checks). Cost: no RAM tables beyond the
   bitmap; a 4 KB fill and scan per freed frame.*

Steps 1–3 are local to `main.cpp` and need no change to `tlb_smmu`, the
guests or the linker scripts.
