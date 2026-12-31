---
title: "RP2350-UnixMixt: TLB, SMMU, shared apps, code in flash, big data in VMEM, build and run"
subtitle: "Summary of the fixed-VA shared-library tree with streamed SCL relocation (micro-os-tlb-smmu-code-reloc-dyn)"
date: "21 December 2026"
---

# 1. What this tree is

`micro-os-tlb-smmu-code-reloc-dyn` (branch
`micro-os-tlb-smmu-code-reloc-dyn`) is the copy of
`micro-os-tlb-smmu-elf-opt-dyn-share-stream_reloc`, the RP2350-UnixMixt
dyn-share tree with **SMMU-aliased, fixed-virtual-address shared libraries**
plus **streamed SCL relocation**. Branch `code-in-flash` (22 December
2026) keeps one simple model: code and libraries run only from flash
(XIP); app and `.lib` files stay on the SD card until `exec` links the
app and the libraries it needs into the flash app store; big data goes to
VMEM. The earlier code-VMEM paging, overlays and RAM code loader were
removed (`docs/big_code_and_data.md`, with the `bigcpp` test and its
benchmarks). OS-decided dynamic process admission is implemented up to
`MAX_PROC_SLOTS = 16` (`max_procs` optional cap default 0, pool-allocated
descriptors, runtime library-window bitmap, decoupled guest tasks). The
parent tree adds **streamed SCL relocation**: apps and libraries
are measured and relocated from a `byte_source` (the FAT file or flash
XIP), one chunk at a time, directly into the final flash extent (SCL
patch 0007: `measure_split_set_no_init` / `load_split_set_stream_no_init`).
The 256 KB PSRAM app-area part is only temporary streaming workspace.

The same C++ OS source (`tests/rp2350-unix-lite/main.cpp`) boots on the
Waveshare RP2350-PiZero as either:

- **ARM root:** 2 × Arm Cortex-M33 SMP, with Core 1 switching to Hazard3
  RISC-V to run RISC-V guest apps (`rv_sup`); or
- **RISC-V root:** 2 × Hazard3 RV32 SMP, with Core 1 switching to Cortex-M33
  to run ARM guest apps (`arm_sup`).

Apps and libraries are **ELF relocatable objects (`ET_REL`)**. The OS places,
links and relocates them at `exec` time with the patched SCL `scl::reloc`
loader. Apps are `.elf` files; libraries are `.lib` files discovered by
undefined symbols.

## Current build facts

| Item | Current value |
|---|---|
| Board / clocks | Waveshare RP2350-PiZero, 250 MHz, 16 MB flash, 8 MB PSRAM, 1 GB SD swap |
| Parallel processes | OS-decided dynamic admission up to `MAX_PROC_SLOTS = 16` (`max_procs` optional cap default `0`; descriptors from SRAM pool); `guest_max_tasks = 6` (1..11, decoupled from slots); `TLB_MAX_THREAD_BINDS = 64`, `DL_EXIDX_MAX = 64` |
| VRAM window | 256 MB at `0x60000000`–`0x6FFFFFFF` |
| Named global SHM | 1 MB at `0x6FF00000`–`0x6FFFFFFF`, ASID 0 |
| Fixed shared-library VA window | 15 MB at `0x6F000000`–`0x6FEFFFFF` |
| SRAM arena | ARM 388 KB (97 × 4 KB), RISC-V 344 KB (86 × 4 KB), shared by TLB frames and process pool |
| PSRAM layout | L2 tables 512 KB; app area 512 KB; library-window pool 512 KB (8 × 64 KB runtime bitmap); ARM heap area 1 MB; then swap: **5.5 / 6.5 MB** nominal (top 32 KiB bitmap, 1,400 / 1,656 usable slots) |
| Code | runs only from flash (XIP): one copy per running app in the app store, linked from the SD card at `exec` with only the libraries it needs |
| Flash app store | 12 MB at `0x10400000`–`0x10FFFFFF` |
| Seeded files (`--all`) | 108 files: 64 `.elf` + 44 `.lib` (22 libraries per ISA) |
| ARM kernel image end | `0x10269fe0` (108 seeded files) |
| RISC-V kernel image end | `0x1027d5c8` (108 seeded files) |
| `rv_sup` | 6,320 B SRAM at `0x2007C000`; 34,100 B `rv_sup_xip` at `0x103F0000` |
| `arm_sup` | 19,268 B SRAM at `0x2007A000` (20 KB slot) |
| Host portability gate | 44 passed, 0 failed (includes the `huge` fixture) |
| Host stream-reloc test | byte-for-byte match with the RAM split loader on ARM/RISC-V, exidx, libraries and `huge` fixtures |
| SCL stream patch | `patches/SCL-shared-new/0007-reloc-streamed-split-set.patch`; `MAX_SECTIONS` is now 64 |
| Large-app fixture | `tests/rp2350-unix-mixt/huge/`: 8,000 functions, >300 KB loaded code, >500 KB `.elf`; not in `--all` (optional `--app`) |

# 2. TLB and SMMU: the software MMU

The RP2350 has **no hardware MMU** and no hardware SMMU. `libtlb_smmu`
creates a software MMU by turning the entire 256 MB VRAM window
`0x60000000`–`0x6FFFFFFF` into a protection trap window:

- **ARM root:** ARMv8-M MPU regions mark the window no-access; any load,
  store, FPU access or exclusive access raises `MemManage`.
- **RISC-V root:** a NAPOT PMP entry (applied to M-mode too) marks the window no-access;
  accesses raise load/store access faults (`mcause = 5` / `7`).
- **Guests:** Core 1 runs the guest ISA under a small supervisor
  (`rv_sup` on the ARM root, `arm_sup` on the RISC-V root). The supervisor
  catches the guest trap, decodes/emulates or forwards the access through
  the 1 KB mailbox at `0x2007F000` to the `guest-proxy` thread on Core 0.

## Fault handling and address translation

1. The fault handler decodes the faulting instruction (load/store, width,
   virtual address, PC).
2. It takes RP2350 SIO spinlock 31 and looks up `(ASID, VPN)` in the
   per-core **32-entry, 2-way set-associative Soft-TLB** in SRAM.
3. On a Soft-TLB miss it walks the process's **2-level page tables**:
   - L1 directory and VMA table are taken on demand from the PSRAM table
     pool; a space has up to 85 VMAs;
   - L2 page tables are 2 KB each (256 × 8 B PTEs) from a shared 512 KB
     PSRAM pool; they are allocated lazily on first touch.
4. On a non-resident page it takes a 4 KB SRAM frame and fills it:
   - `ANON`: zeros on first touch;
   - swap: reads back from PSRAM swap or SD cold swap;
   - `DIRECT`/`COW`: copies from flash files or library templates;
   - a write to a private read-only/direct page creates a private copy.
5. It inserts the mapping in the Soft-TLB, emulates the original memory
   access in the SRAM frame, advances PC, and returns.

The Soft-TLB is tagged with a 16-bit ASID, so context switches do not flush
it. All page-table mutations run under SIO spinlock 31 and clear stale
entries directly in **both cores'** SRAM Soft-TLBs (**zero-IPI shootdown**).
A Soft-TLB hit costs about **2.1 µs**; a full PSRAM page walk costs about
4 µs.

## Memory backing tiers and SRAM arena

| Tier | Backing | Current size/role |
|---|---|---|
| 1 | SRAM frames | Share the SRAM arena with the process pool; TLB keeps at least 64 KB (16 frames), up to 388 KB ARM / 344 KB RISC-V (97/86 frames) when the pool is empty |
| 2 | PSRAM fast swap | 5.5 / 6.5 MiB nominal regions at uncached `0x15280000` / `0x15180000`; 1,400 / 1,656 usable 4 KB slots after the 32 KiB top bitmap; 32-bit DMA ~71–89 µs per page |
| 3 | microSD raw swap | Partition 2, 1 GB (~1.16 ms read / ~2 ms write per 4 KB page) |

Clock-LRU eviction picks victims; dirty pages go to PSRAM swap, then SD.
The process pool can borrow SRAM from the TLB frames down to the 64 KB
floor, and returned pool blocks give frames back. `free` reports frames,
pool, `Frame chk` consistency and swap counters.

Apps use VRAM explicitly with `mmap`, `sys_vmalloc`, `sys_vread` /
`sys_vwrite` and `.vram_bss`; large C++ allocations (`new[] >= 8 KB`) also
go through `tlb_vmalloc_global()` with guard pages. **Code never runs from
VRAM** — only data/emulated accesses use it.

## Fixed-VA shared-library window

The top 1 MB of VRAM is the existing global POSIX SHM region
(`0x6FF00000`–`0x6FFFFFFF`, ASID 0). The 15 MB immediately below it is
reserved for globally shared libraries:

- `TLB_LIB_FIXED_BASE = 0x6F000000`;
- `TLB_LIB_FIXED_SIZE = 15 MB`;
- `TLB_LIB_FIXED_END = 0x6FF00000`;
- `TLB_MAP_LIB` is bit 7 of the mapping flags (`tlb_smmu/include/tlb_smmu/posix.h`).

`tlb_vma.c` skips this range in the automatic VA allocator (auto `mmap`
gets 240 MB + 15 MB fixed + 1 MB SHM = 256 MB) and rejects mappings that
overlap the window unless `TLB_MAP_LIB` is set. Page `0x6F000000` holds the
per-process `__unix_sys` API pointer word; library data allocations begin
at `0x6F001000` and move upward, page-aligned.

# 3. Shared apps and shared libraries

An app is an `.ELF` relocatable file with `main(argc, argv)` via libunix
`crt0`; a library is an `.lib` relocatable file with no crt0/main. Exports
are a library's own defined globals; imports are its undefined symbols.
`exec` discovers libraries from the app's missing imports and builds the
dependency closure (the ISA `.lib` files listed dynamically, at most
15 libraries used; cycles are grouped into one unit).

## Per-app, per-slot, and global fixed-VA libraries

| Library kind | Where linked | Code | Writable globals | Store entry |
|---|---|---|---|---|
| Per-app (imports the app or depends on one) | With the app in one `FK_APP` group | Flash XIP with the app | App `Cache Data` PSRAM block | `FK_APP` |
| Ordinary shared self-contained library | Once per process slot (`FK_LIBUNIT`) | Flash XIP extent | Slot's 64 KB PSRAM library window (fresh copy each exec) | `FK_LIBUNIT` |
| `.unix_share` self-contained shared library | Once globally per ISA (`FK_LIBSHARE`) | Flash XIP extent | Private CoW VRAM pages at fixed `share_va` in `0x6F001000+` | `FK_LIBSHARE` |

The `.unix_share` marker is a non-empty ELF section emitted in a source
library:

```c
__attribute__ ((section (".unix_share"), used))
static const char marker[] = "unix-smmu-share-1";
```

The loader marks a unit for the fixed-VA path only when all its members
are shared, marked, and every imported unit is also fixed-VA. An
app-importing or mixed unit stays on the per-app/per-slot path. Without
the flash app store nothing runs: `exec` refuses the app.

### How a fixed-VA shared library runs

1. **Link once globally:** `unit_get()` allocates `share_va` page-aligned
   from `0x6F001000`, avoiding live `FK_LIBSHARE` entries, and measures
   then streams the unit with SCL `measure_split_set_no_init` /
   `load_split_set_stream_no_init`:
   - code runs at its new flash extent address (XIP), streamed there in
     4 KB sectors without a full code buffer;
   - data runs at fixed `share_va`;
   - exports are streamed after the code; `__unix_sys` resolves to the fixed
     `0x6F000000` word.
   The extent stores the object header, streamed code + sorted unwind +
   streamed export table with fixed addresses, and a **page-aligned
   zero-padded initial data template**. Data is staged in the 64 KB slot
   window when it fits, else in a temporary PSRAM/SRAM block (the fixed-VA
   window itself remains 15 MB).

2. **Cache entry:** an app receives a global cache entry (`slot = 0`) only
   when all its shared units are `FK_LIBSHARE`; otherwise its `FK_APP`
   entry is bound to the slot using per-slot units. `has_lib_hdr` records
   whether the app's `lib_hdr_t` is in the PSRAM window or in its global
   `Cache Data` block.

3. **Launch:** after `tlb_space_init`, `share_map_process()` maps each
   unit's `share_va` range with
   `TLB_MAP_FIXED | PRIVATE | DIRECT | LIB` from the flash template, maps
   the `0x6F000000` page `ANON`, and patches `__unix_sys` with `tlb_write`
   (OS table for native, guest supervisor table for a guest). ARM exidx
   registration is refcounted across processes; `tlb_space_destroy`
   releases fixed-VA pages, swap and VMAs at process exit.

4. **Runtime cost:** code and branches run at flash XIP speed, but every
   read/write of a library global traps in the SMMU (~2.1 µs on a native
   Soft-TLB hit; guest accesses add a mailbox RPC; page-in/swap adds
   more). Writes are private CoW pages; evictions swap like other VRAM
   pages. Use this flavor for cold or state-light libraries, not libc or
   hot state.

Test fixtures in the tree:

- `shc` (`libs/shared/shc.c`): C library with a global initialised to 7
  and `shc_sum`, `shc_bump`, `shc_addr`; carries `.unix_share`.
- `cppsh` (`libs/libcppsh/src/widget.cpp`): C++ library with a
  constructor, vtable, `new`/`delete` and a static table; carries
  `.unix_share`; tested by `sh-cppsh-arm.elf`/`sh-cppsh-riscv.elf`.
- `shx` (`libs/shx.c`): checks the fixed address and per-process state.
- `sb`: uses per-slot `shp` + fixed-VA `shc`; `cb`: uses per-app `cbk` +
  fixed-VA `shc`; `sa`: uses per-slot `shp`/`shq`.

### One copy of the library, many app users

“One copy of a library, many app users” means **one copy of the library's
code, but one private copy of its writable variables per process**. This
applies to a marked `.unix_share` library (`FK_LIBSHARE`), for example
`shc-arm.lib`:

```text
FLASH — one FK_LIBSHARE entry per ISA
  code + read-only data:  shc_sum, shc_bump, shc_addr   (XIP, fixed address)
  sorted unwind table
  export table:           names -> fixed code/data addresses
  data template:          s_base = 7, ...               (page-aligned, read-only source)
  share_va = 0x6F001000
  share_bytes = 4096
```

There is one entry for ARM (`shc-arm.lib`) and one for RISC-V
(`shc-riscv.lib`); it is not tied to a slot. Its code, export table and
initial data template are stored once. `share_va` is allocated once
(`0x6F001000`, then `0x6F002000`, ...).

Each app has its own process address space (`tlb_space_t`) with its own
ASID and page tables. At launch, `share_map_process()` maps the same fixed
virtual address in each process:

```text
Process A (ASID 7)                     Process B (ASID 8)

0x6F000000 -> A's __unix_sys page       0x6F000000 -> B's __unix_sys page
0x6F001000 -> A's private SRAM frame    0x6F001000 -> B's private SRAM frame
              (copy of template)                    (copy of template)
```

When `shc_bump()` reads or writes `s_base`:

1. The access to `0x6F001000` traps in the SMMU because it is in VRAM.
2. The trap handler knows the current process/ASID.
3. It walks that process's page tables and finds **that process's** page
   frame.

So A and B both see virtual address `0x6F001000` and run the same `shc`
code from flash, but each starts `s_base = 7` in a private page. A's
`shc_bump()` changes only A's page to 8; B still has 7. The first write
creates a private copy-on-write page from the shared flash template. The
`0x6F000000` page is also private per process: Core 0 writes the native OS
API pointer there, or the guest supervisor pointer for a guest app.

Many apps can use the same entry. In the self-test, `sb-arm.elf` uses
per-slot `shp` + global fixed-VA `shc`, `cb-arm.elf` uses per-app `cbk` +
global fixed-VA `shc`, and `shx-arm.elf` uses global fixed-VA `shc`. All
three app cache entries point at the same `FK_LIBSHARE` entry for
`shc-arm.lib`. If they run concurrently, all three execute `shc` code from
the same flash extent, but each process gets its own `0x6F001000` data page
in its own address space and fresh `s_base = 7`.

The `FK_APP` cache entry for an app whose shared units are all
`FK_LIBSHARE` is global (`slot = 0`) because the library entry is not tied
to a slot; the app's own globals still live in the app's `Cache Data`
block. Only one instance of the same cached app runs from its flash entry
at a time; a second concurrent instance gets its own flash copy. The shared library entry itself remains common. The
`FK_LIBSHARE` entry stays pinned while any live process references it, so
`lib rm` or eviction does not remove the code/template while an app still
maps it.

| Thing | Copies |
|---|---|
| Raw `.lib` file | one `FK_LIBFILE` per file/ISA |
| Marked library code, export table, unwind table | **one** `FK_LIBSHARE` per ISA, shared by all apps/slots |
| Initial library data template | **one** in that flash extent |
| Fixed virtual address `share_va` | same numeric VA in every process |
| `__unix_sys` page at `0x6F000000` | one private page per process |
| Writable library globals (`.data`/`.bss`) | **one private CoW page set per process** |
| App's own code/cache entry | `FK_APP`; slot-bound for `FK_LIBUNIT`, global slot 0 for fixed-VA-only apps |
| App's own globals | private app `Cache Data` block per cached app |

**Key sentence:** the code and initial template are shared; the virtual
address is fixed; the writable state is private per process.

A new concurrent test exercises this with two different apps: for each ISA
it spawns `cb` (per-app `cbk` + global `shc`) together with `shx` (global
`shc`), then waits for both; both must report `0 check(s) failed` while
mapping the same fixed-VA `shc` entry in their own address spaces. This is
checked in the boot self-test and in `test-shell.py`.

### Where the `.unix_share` marker goes, and why it is opt-in

Put the marker in **one source file of the library** (any member compiled
into the `.lib`; not in the app). The linker scripts keep `.unix_share` in
the relocatable library, and the loader checks only that the `.lib` has a
non-empty `.unix_share` section:

```c
/* e.g. libs/shared/shc.c or libs/libcppsh/src/widget.cpp */
__attribute__ ((section (".unix_share"), used))
static const char marker[] = "unix-smmu-share-1";
```

A C++ library with several source files needs the marker in only one of
them; the linker merges the section into the `.lib`. The loader still
requires every member of the unit to be marked and all imported units to
be fixed-VA; if one dependency stays per-slot, the dependent unit stays
per-slot too.

The flavor is opt-in because it is not free or universal:

- every writable library global access traps in the SMMU (~2.1 µs native
  hit; more on page-in/swap; guest accesses add a mailbox RPC), so `libc`,
  `printf`, `malloc`, `errno` and hot C++ state are poor candidates;
- libraries importing app symbols (`cbk`) cannot use one global link for
  all apps, and libraries depending on per-slot units stay per-slot;
- `thread_local` / `__thread` has no loader support;
- each unit's initial data template must fit 64 KB minus the 528-byte
  header, marked units share the 15 MB fixed-VA window, and C++ metadata
  or constructors at fixed VAs are read through trapped accesses;
- ordinary per-slot units already share code per slot with fast PSRAM
  globals (one copy per live slot, up to 16); the 12 MB app store has room, so only cold,
  state-light self-contained libraries should opt in.

Current marked fixtures: `shc` (C mutable state) and `cppsh` (C++
constructor/vtable/new). Both pass on ARM and RISC-V native/guest builds.

## Flash app store and cache behavior

The 12 MB store at `0x10400000` uses two 16 KB directory copies (256 × 64 B
slots per copy, slot 0 a superblock, 255 usable entries; per-sector CRC32;
4 KB aligned extents; last sector is scratch). Entry kinds: `FK_APP`, `FK_DATA`, `FK_LIBFILE`,
`FK_LIBUNIT` (per slot), `FK_LIBSHARE` (global fixed-VA).

- Cache hit: checks app identity, OS build id, library file CRCs and unit
  generations; copies per-slot unit globals to the PSRAM window (or copies
  nothing for fixed-VA units, which map from the flash template at launch).
- Cache miss: opens the app as a FAT `byte_source`, measures the app group
  and missing units, and streams relocated code and exports directly into
  the flash extent (SCL `measure_split_set_no_init` /
  `load_split_set_stream_no_init` -> 4 KB sector sink); only writable
  sections and the small streaming/exidx workspace use RAM. The extent and
  directory entry are written through the SRAM flash writer (Core 1 parked
  per XIP-off sector).
- Eviction when full drops oldest unused entries: cached apps, library file
  copies, units (a dropped unit also drops bound apps).
- **Stale-entry cleanup:** `g_build_id` includes the store object-header
  format tag (`dyn-share-objhdr-v5`). At boot, entries whose object header
  cannot be read with the current layout, whose kind is unknown, whose build
  id is stale are
  dropped in one power-cut-safe directory commit before cached apps are
  counted. A clean store gets no boot-time flash write.

## Current limits of streamed loading

**SCL patch 0007 (`scl::reloc`):**

- **Fixed table sizes:** the loader is freestanding with no heap;
  `MAX_SECTIONS = 64` per module and `MAX_SET = 16` modules in one set
  (app + at most 15 libraries; `LIB_HDR_MAX = 16`). More is refused.
- **One contiguous code range:** the sink receives relocated code
  strictly at ascending, contiguous run addresses starting at `code_run`.
  It cannot scatter code across extents, back-patch bytes already emitted,
  or write in arbitrary order. The sorted `.ARM.exidx` table is appended
  after the code in that same range.
- **Caller-provided RAM workspace:** `stream_options.scratch` must be at
  least 32 B (larger means fewer sink calls), `exidx` scratch must hold
  8 B per unwind entry and be 4-byte aligned, and a RAM data area is still
  needed for writable sections (`.data`/`.bss`). `.ARM.exidx` is sorted in
  RAM, so its scratch grows linearly with the entry count.
- **Caller responsibilities:** no unwind registration, constructor run,
  transaction commit/rollback or store metadata is done by the loader.
  The OS registers/unregisters tables, runs constructors
  (`section_ranges`), writes store entries and rolls back on sink errors.
  A `module` keeps a `loader::byte_source*`; the source must stay valid
  while symbol or section queries are made afterwards.
- **Random-access sources only:** inputs implement `byte_source::read_at`
  and return `SHORT_READ` on gaps. SCL has no I/O cache; the OS supplies a
  FAT `byte_source` (cluster map, one sector cache, `s_fs_mtx`) or a
  flash-XIP `memory_byte_source`. Loads are serialized by the loader and
  filesystem locks.
- **Existing loader rules still apply:** non-PIC `ET_REL`, supported ARM
  or RISC-V relocation types only, no GOT/TLS; `app_elf.ld` must keep the
  section count within 64.
- **No RAM fallback:** an app that cannot be placed in flash is refused.
- **Performance:** streaming removes the whole-code RAM staging, but ELF
  metadata/sections still pass through the source (measure + load) and
  are relocated chunk by chunk; large FAT reads pay SD/FAT-sector costs.
  Board timings: `docs/big_code_and_data.md`.

**OS integration and storage:**

- **Flash app store:** 12 MB total (`0x10400000`–`0x10FFFFFF`) shared by
  cached app/library code, data files and the scratch sector; two 16 KB
  directory copies of 256 × 64 B slots (slot 0 superblock, 255 usable
  entries per copy); 4 KB extents. Eviction drops
  oldest unused entries (apps, library-file copies, units).
- **Cache capacity:** at most 48 cached app entries in PSRAM
  (`kMaxCachedApps`); `Cache Data` is a fixed 256 KB for cached-app
  globals. A second instance of a running app gets its own flash copy.
- **Streaming only removes code staging:** globals, heap, main/second
  stacks, FAT cache, SCL sink/scratch and exidx workspace still need
  SRAM/PSRAM. Current defaults: SRAM arena 388/344 KB (97/86 frames),
  pool max 324/280 KB with a 64 KB TLB floor, 8 dynamically allocated 64 KB
  library windows (`lib_area_kb / lib_window_kb`), and the first 256 KB of
  the PSRAM app area for temporary stream workspace.
- **Current caps:** OS-decided dynamic process admission up to
  `MAX_PROC_SLOTS = 16` (`max_procs = 0` default optional cap), guest tasks 6 (1..11,
  decoupled from slots, mailbox max 11), `TLB_MAX_THREAD_BINDS = 64`,
  `DL_EXIDX_MAX = 64`, 8 app terminals, closure at most 15 libraries,
  seeded `.lib` at most
  1 MB (`LIB_MAX`), seeded app at most the 12 MB app store (the kernel
  image must stay below the store), and `xfer.py --push` at most 216 KB
  (221,184 B; the board's free pool block may be smaller). Fixed-VA
  shared-library data remains limited to its 15 MB window and every
  writable data access still traps (~2.1 µs native hit).
- **Flash writes:** a cache miss erases/programs flash, parks Core 1 per
  XIP-off sector (up to ~81 ms sector erase measured) and can lose typed
  UART input. Cached code executes XIP from flash (slower on an XIP-cache
  miss than SRAM) and cannot execute from VRAM.
- **Validation:** the reduced `huge` fixtures passed the host stream test and
  the ARM board (`--app`); the normal RISC-V image was confirmed working with
  the final streaming fix (user report), with a slow boot self-test/test run.

# 4. How it works: one app from SD card to exit

![Load, link and run workflow](docs/figures/app-load-link-run-workflow.svg){width=100%}

![exec and shared-library flow](docs/figures/shlib-flow.svg){width=100%}

1. **`exec [-u] [-l LIB]... APP.ELF [args]`** (shell command or `spawn`;
   `-u`: user mode, native apps; `-l`: the library files searched first,
   `docs/libraries.md`): choose a free
   process slot (OS-decided admission up to `MAX_PROC_SLOTS = 16`,
   `max_procs` optional cap default 0); open the `.elf` as a FAT stream source
   (no whole-file RAM copy on the cache path); read `.unix_needs`
   (`UNIX_APP_NEEDS`) for stack/heap/thread-stack.
2. **Validate and classify:** ELF magic/`e_machine` (ARM 40 or RISC-V
   243) decides native vs guest; unsupported files are refused.
3. **Library discovery (`lib_scan`):** scan `.lib` files of the app's ISA
   on FAT32, follow undefined symbols to build the closure, classify each
   library as per-app vs shared and (for shared) per-slot vs fixed-VA
   using the `.unix_share` section and dependency graph; group cycles into
   units.
4. **Cache lookup / build:**
   - lookup an `FK_APP` entry for the slot (or global slot 0 when all
     shared units are `FK_LIBSHARE`) by file size/CRC/ISA/build id and
     library/unit keys;
   - hit: set up runtime pointers/header, copy per-slot globals;
   - miss: measure and stream units and app + per-app libraries with SCL
     `scl::reloc` (`measure_split_set_no_init` /
     `load_split_set_stream_no_init`), writing code and exports directly
     through the flash transaction and keeping globals in the slot window,
     fixed-VA template or app `Cache Data`; commit the directory copy last.
5. **Launch (`proc_launch`):** create `tlb_space_t` (ASID, L1/VMA tables
   on demand in PSRAM), allocate process SRAM pool blocks for the heap and
   main stack from the shared arena (globals are in PSRAM `Cache Data`); for fixed-VA units call
   `share_map_process()` after `tlb_space_init`; set up `lib_hdr_t`
   (`__unix_sys`, constructors/destructors, ARM exidx ranges), patch the
   native or guest API table, and start:
   - native app: µOS++ thread (unpinned, runs on either core);
   - guest app: Core 0 fills a mailbox task slot, Core 1 runs the guest
     supervisor and app.
6. **Run:** libraries' constructors run in dependency order before the
   app's `main`; destructors run in reverse at exit. Guest syscalls and
   VRAM traps go through the mailbox to `guest-proxy` on Core 0.
7. **Exit / kill:** destructors, unwind-table release (ARM exidx refcounts
   and RISC-V frame lists), `tlb_space_destroy` frees VRAM pages/swap/VMAs,
   pool blocks return to the arena, library window/cache state is cleared;
   flash entries and the app's Cache Data block remain for reuse.

# 5. How to build now

Prerequisites (once):

```sh
cd /home/dan/Downloads/cortex-m33/cortex-m33-pico2
xpm install                # pinned ARM GCC, RISC-V GCC, OpenOCD in xpacks/.bin
scripts/clone-deps.sh      # fetch µOS++ IIIe SMP and SCL clones into build/xpacks
```

Build both root images:

```sh
cmake --preset arm
cmake --build --preset arm -j4
cmake --preset riscv
cmake --build --preset riscv -j4
```

Build outputs:

- ARM root: `build/arm/rp2350-unix-lite.elf` (map:
  `build/arm/rp2350-unix-lite.map`);
- RISC-V root: `build/riscv/rp2350-unix-mixt-rv.elf` (map:
  `build/riscv/rp2350-unix-mixt-rv.map`).

Run the host-Linux portability/logic gate (apps, libraries, shims):

```sh
make -C tests/rp2350-unix-mixt/host test
# expected: Host tests: 44 passed, 0 failed
```

Regenerate docs figures/PDFs if docs change:

```sh
sh docs/build-pdf.sh
```

Configuration lives in `os_config.json` (read by `cmake/os-config.cmake`,
which validates values and writes `build/<root>/gen/os_config.h`). Key
values: `frames_kb = 128`, `frames_min_kb = 64`, `max_procs = 0` (dynamic
admission up to `MAX_PROC_SLOTS = 16`), `guest_max_tasks = 6` (1..11,
decoupled), `sram_pool_kb_arm = 260`, `sram_pool_kb_riscv = 216`,
app area 512 KB at `0x11080000`, library windows 512 KB at `0x11100000`
(8 × 64 KB runtime pool), ARM PSRAM heap 1 MB at `0x11180000`, app store 12 MB at
`0x10400000`.

# 6. How to run and test

`shell.sh` builds/flashes/talks to the board (serial port auto-detected via
`/dev/serial/by-id/*XV-Link*`; without one, another CMSIS-DAP probe, then
`/dev/ttyACM0`).

```sh
# Flash and open the interactive serial shell (root: arm or riscv)
./shell.sh --root arm
./shell.sh --root riscv

# Build, flash, and run the two automated board test suites
./shell.sh --root arm --test
./shell.sh --root riscv --test

# Attach tests to an already-running board without reflashing
./shell.sh --test

# Flash/run with all apps, standalone examples and libs seeded (108 files)
./shell.sh --root arm --all
./shell.sh --root riscv --all

# Split-screen multiplexed terminal
./shell.sh --root arm --mux
./shell.sh --root riscv --mux

# One command on the running board
./shell.sh --cmd "free"
./shell.sh --cmd "lib ls"

# Push a single file over the serial line (no reflash; `rx` buffers it in
# the largest free SRAM-pool block; xfer.py limit 216 KB = 221,184 B, the smaller root's pool)
./shell.sh --push tests/rp2350-unix-mixt/libs/shx-arm.elf

# Huge stream-reloc fixture: build and seed it in the image with --app
# (not in --all); host stream test checks it without a board too:
make -C tests/rp2350-unix-mixt/huge
./shell.sh --root arm --all --test --app "$PWD/tests/rp2350-unix-mixt/huge/huge-arm.elf" --app "$PWD/tests/rp2350-unix-mixt/huge/huge-riscv.elf"
```

The board tests are:

1. `mux.py --test` — dynamic windows, SMP exec/kill, SHM ring, headless
   quiet app, keyboard input for a window, all frames free, 0 SD errors;
2. `test-shell.py` — shell/FAT32 commands, apps, `vtest`, `ps`, `free`,
   line editing, `shm_cpp` pair, the 14 shared-library/multi-library app
   runs including `sa`, `sb`, `sh`, `cb`, `shx`, `myl`, `pc` for both ISAs,
   and two concurrent `cb` + `shx` pairs on the same fixed-VA `shc` entry.

## Shared-library demonstration on the board

After booting with `--all` (or `--test`):

```text
rp2350-arm:/# lib ls
rp2350-arm:/# exec shx-arm.elf
rp2350-arm:/# wait
rp2350-arm:/# exec shx-riscv.elf          # RISC-V guest via Core 1 on ARM root
rp2350-arm:/# wait
rp2350-arm:/# exec sb-arm.elf             # per-slot shp + fixed-VA shc
rp2350-arm:/# wait
rp2350-arm:/# exec cb-arm.elf             # per-app cbk + fixed-VA shc
rp2350-arm:/# wait
```

On the RISC-V root use `shx-riscv.elf`/`sb-riscv.elf`/`cb-riscv.elf`
natively and `shx-arm.elf`/etc. as ARM guests. `exec shx-arm.elf` prints
checks for the fixed VA in `0x6F000000`–`0x6FEFFFFF`, fresh per-process
state and `0 check(s) failed`; `lib ls` lists global fixed-VA entries such
as `shc-arm.lib` (`0x6f001000`, 4096 B) and `shc-riscv.lib` (`0x6f002000`,
4096 B), plus per-slot units such as `shp`. To force a relink:

```text
rp2350-arm:/# lib rm shc-arm.lib
rp2350-arm:/# exec shx-arm.elf
rp2350-arm:/# wait
```

The next `exec` prints the fixed-VA link line and creates a new global
`FK_LIBSHARE` entry.

## Current verification status (25 December 2026)

- Local builds: both `arm` and `riscv` presets build with no warnings.
  Host portability gate `44 passed / 0 failed` (with `bigcpp`: 24 checks,
  0 failed; also clean under ASan/UBSan); host stream test compares the
  streamed loader byte-for-byte with the RAM split loader on ARM/RISC-V,
  ARM exidx, data and `huge` fixtures.
- Board (Waveshare RP2350-PiZero, `--all`, 108 seeded files): boot
  self-test `check()` framework: ARM root `441 pass / 0 fail`, RISC-V
  root `435 pass / 0 fail` (26 December, read over SWD). `--test` board suites
  over the XV-Link serial port (25 December, with user mode): on
  each root `mux.py --test` 19/19 pass and `test-shell.py` 46/46 pass. `bigcpp` runs
  native and as a guest on both roots, cold and cached
  (`docs/big_code_and_data.md`).
- User mode, first stage (both roots, `exec -u` or `UNIX_NEEDS_USER`): a native
  app without privilege reaches only the flash, its own blocks and the window;
  31 checks in each root's self-test (`docs/TLB-SMMU-MIXT.md`, 6.4); `malloc` /
  `new`, `atexit` and a second thread work in it. Not yet: guests, C++
  exceptions, the µOS++ API.
- Dynamic process admission: the `--all` self-test spawns 12 concurrent
  `case` apps on both roots (6 native + 6 guests) with `max_procs = 0`;
  each instance gets its own flash copy.
- Code health (this branch `nemotron`): a runtime stack-overflow guard
  was added to `proc_reap_slot` (it warns when an app clobbers its stack
  bottom magic), and the fixed RP2350 silicon addresses (ARCHSEL, UART0,
  mailbox, VRAM/SHM window) were centralized into
  `tests/rp2350-unix-lite/platform.h`, replacing duplicated literals in
  `main.cpp` (verified behavior-identical: ARM and RISC-V ELF sizes are
  unchanged). The `crc32_ieee` forward declaration was reviewed and kept
  (it is required: used before its definition).

# 7. Where to look in the tree

| Path | Contents |
|---|---|
| `tests/rp2350-unix-lite/main.cpp` | OS kernel, shell, loader, flash store, guest switch, shared fixed-VA mapping, self-test |
| `tests/rp2350-unix-lite/platform.h` | RP2350 fixed silicon addresses (ARCHSEL, UART0, guest mailbox, VRAM/SHM window) used by main.cpp |
| `tlb_smmu/include/tlb_smmu/posix.h`, `src/tlb_vma.c` | fixed-VA constants, `TLB_MAP_LIB`, auto-VA reservation/overlap checks |
| `tests/rp2350-unix-mixt/libs/shared/shc.c`, `libs/libcppsh/src/widget.cpp`, `libs/shx.c` | `.unix_share` test libraries and fixed-VA test app |
| `docs/libraries.md` | shared-library build rules, fixed-VA flavor, store/cache behavior, fixtures |
| `PIC.md` | PIC/GOT/SCL analysis and §8.8 implementation notes for fixed-VA shared libraries |
| `scl-static.md` | `scl::static` / `scl::xip-static` instead of `scl::reloc` for the whole exec path (apps and libraries in flash); recommends a GOT inside `scl::reloc` as the cheaper route |
| `patches.md` | the local patches: why each one exists, when it came, how `clone-deps.sh` applies them at each build. In this tree (µOS++ 8.1): kernel 3, RISC-V port 2, Cortex-M port 1 applied, kernel 6 and Cortex-M port 1 merged into µOS++ (`merged/`, history); SCL 7, common-elf-reader 1 history (14 when written: 6 µOS++, 7 SCL, 1 common-elf-reader) |
| `docs/figures/app-load-link-run-workflow.svg` | one-exec load/link/run workflow diagram |
| `tests/rp2350-unix-mixt/bigcpp/`, `docs/big_code_and_data.md` | C++ app + 3 shared libraries + 2 MB of VMEM data; the code/data model and benchmarks |
| `tests/rp2350-unix-mixt/huge/` | large-app fixture (>300 KB code, >500 KB file) for streamed relocation |
| `docs/figures/shlib-flow.svg`, `shlib-layout.svg`, `shlib-graph.svg` | shared-library flow, layout and test dependency graph |
| `README.md`, `docs/ABSTRACT.md`, `docs/TLB-SMMU-MIXT.md` | full OS/docs reference and configuration tables |
| `diagrams/`, `docs/figures/`, `docs/build-pdf.sh` | memory maps, diagrams and PDF build pipeline |
