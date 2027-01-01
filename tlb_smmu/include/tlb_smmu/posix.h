/*
 * posix.h - Linux / POSIX-style virtual memory API on top of tlb_smmu.
 *
 * Provides familiar mmap / munmap / mprotect / msync / madvise / vmalloc /
 * vfree backed by the active thread's tlb_space_t (or global space when
 * no per-thread space is bound), with automatic virtual range allocation
 * (VMA allocator) and optional 4 KB guard pages.
 */

#ifndef TLB_SMMU_POSIX_H_
#define TLB_SMMU_POSIX_H_

#include <tlb_smmu/tlb_smmu.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TLB_MAP_FAILED ((void*)(uintptr_t)-1)

/* Linker-script VRAM placement attributes (auto-mapped by tlb_uos_smp_init):
 *   TLB_VRAM_BSS  - huge zero-initialized static arrays (demand-zero, 0 Flash)
 *   TLB_VRAM_DATA - initialized static arrays (stored in Flash, CoW in VRAM)
 */
#define TLB_VRAM_BSS  __attribute__ ((section (".vram_bss")))
#define TLB_VRAM_DATA __attribute__ ((section (".vram_data")))

/* mmap flags (Linux-compatible semantics). */
#define TLB_MAP_ANON      (1u << 0) /* anonymous demand-zero mapping */
#define TLB_MAP_PRIVATE   (1u << 1) /* Copy-on-Write (writes go to swap) */
#define TLB_MAP_SHARED    (1u << 2) /* writes flush back to backend */
#define TLB_MAP_FIXED     (1u << 3) /* map at exact addr */
#define TLB_MAP_DIRECT    (1u << 4) /* direct ROM/Flash pointer in `be_or_ptr` */
#define TLB_MAP_GLOBAL    (1u << 5) /* map in global shared kernel space */
#define TLB_MAP_GUARD     (1u << 6) /* leave 1 unmapped guard page after range */

/* Fixed virtual-data window for SMMU-aliased shared libraries
 * (docs/libraries.md; PIC.md section 8): the 15 MB immediately below the
 * top 1 MB global named SHM (0x6F000000-0x6FEFFFFF on the 256 MB PSRAM
 * window; 0x61B00000-0x61EFFFFF on the 32 MB no-PSRAM SRAM-L2 window).
 * The auto-VA allocator skips it and only a mapping carrying TLB_MAP_LIB
 * (the loader) may map inside it. */
#ifndef TLB_LIB_FIXED_SIZE
#if defined(VRAM_WINDOW_MB) && (VRAM_WINDOW_MB < 64)
#define TLB_LIB_FIXED_SIZE (4u << 20)
#else
#define TLB_LIB_FIXED_SIZE (15u << 20)
#endif
#endif
#ifndef TLB_LIB_FIXED_BASE
#if defined(VRAM_WINDOW_MB)
#define TLB_LIB_FIXED_BASE \
  (0x60000000u + ((uint32_t) (VRAM_WINDOW_MB) << 20) - (1u << 20) \
   - TLB_LIB_FIXED_SIZE)
#else
#define TLB_LIB_FIXED_BASE 0x6F000000u
#endif
#endif
#define TLB_LIB_FIXED_END  (TLB_LIB_FIXED_BASE + TLB_LIB_FIXED_SIZE)
#define TLB_MAP_LIB        (1u << 7) /* kernel loader mapping in the fixed library window */

/* madvise hints. */
#define TLB_MADV_NORMAL   0
#define TLB_MADV_WILLNEED 1 /* prefetch pages into SRAM */
#define TLB_MADV_DONTNEED 2 /* drop frames + swap slots (next read = zero/reload) */

/* Linux-like mmap:
 *   addr      = NULL (auto-allocate free VA range) or page-aligned hint/FIXED
 *   len       = byte length (rounded up to 4 KB pages)
 *   prot      = TLB_PROT_NONE / TLB_PROT_READ / TLB_PROT_RW
 *   flags     = TLB_MAP_ANON | TLB_MAP_PRIVATE | TLB_MAP_SHARED | ...
 *   be_or_ptr = const tlb_backend_t* (for backend) or const void* (TLB_MAP_DIRECT) or NULL
 *   offset    = byte offset into backend (page-aligned)
 * Returns virtual address pointer, or TLB_MAP_FAILED on error.
 */
void* tlb_mmap (void* addr, size_t len, uint32_t prot, uint32_t flags,
                const void* be_or_ptr, uint32_t offset);

int tlb_munmap (void* addr, size_t len);
int tlb_mprotect (void* addr, size_t len, uint32_t prot);
int tlb_msync (void* addr, size_t len);
int tlb_madvise (void* addr, size_t len, int advice);

/* Space-explicit variants (useful when setting up another thread's space). */
void* tlb_mmap_in (tlb_space_t* sp, void* addr, size_t len, uint32_t prot,
                   uint32_t flags, const void* be_or_ptr, uint32_t offset);
int   tlb_munmap_in (tlb_space_t* sp, void* addr, size_t len);
/* Only memory of sp's own mappings; WILLNEED: at most TLB_WILLNEED_MAX pages
 * (more would evict each other), the lock released after each. */
#define TLB_WILLNEED_MAX 16u
int   tlb_madvise_in (tlb_space_t* sp, void* addr, size_t len, int advice);

/* Linux-style vmalloc / vfree:
 * Allocates `bytes` (rounded to 4 KB) of demand-zero virtual memory in the
 * current space (or global space if unbound) with an automatic trailing 4 KB
 * guard page to catch buffer overflows!
 */
void* tlb_vmalloc (size_t bytes);
void* tlb_vmalloc_global (size_t bytes);
void  tlb_vfree (void* ptr);

/* -------------------------------------------------------------------------
 * POSIX-style Named Shared Memory (IPC) in top 1 MB Global Window
 *
 * Reserves the top TLB_SHM_REGION_SIZE (1 MB: 0x6FF00000 - 0x6FFFFFFF on the
 * default 256 MB window) inside G.global (ASID = 0). Because tlb_smmu falls
 * back from any private process ASID to G.global, every process on Core 0 and
 * Core 1 sees the exact same virtual address & coherent physical frames — and
 * ARM LDREX/STREX atomics inside SHM are 100% coherent across BOTH cores!
 * Each named segment automatically gets a trailing 4 KB guard page.
 * ------------------------------------------------------------------------- */

#ifndef TLB_SHM_REGION_SIZE
#define TLB_SHM_REGION_SIZE (1u << 20) /* 1 MB = 1 L2 table (2 KB in PSRAM) */
#endif

#ifndef TLB_MAX_SHM
#define TLB_MAX_SHM 16u
#endif

#define TLB_SHM_NAME_MAX 24u

#define TLB_SHM_CREAT (1u << 0) /* create segment if it does not exist */
#define TLB_SHM_EXCL  (1u << 1) /* with CREAT: fail if segment already exists */
#define TLB_SHM_TRUNC (1u << 2) /* zero/discard pages when opening existing */

typedef struct tlb_shm_info
{
  char     name[TLB_SHM_NAME_MAX];
  uint32_t va;
  uint32_t size;
  uint32_t ref_count;
} tlb_shm_info_t;

void*    tlb_shm_open (const char* name, size_t bytes, uint32_t flags);
int      tlb_shm_close (const char* name);
int      tlb_shm_unlink (const char* name);
int      tlb_shm_stat (const char* name, tlb_shm_info_t* out);
unsigned tlb_shm_list (tlb_shm_info_t* out, unsigned max_out);
void     tlb_shm_region_info (uint32_t* out_base, uint32_t* out_size,
                              uint32_t* out_used_bytes);

#ifdef __cplusplus
}
#endif

#endif /* TLB_SMMU_POSIX_H_ */
