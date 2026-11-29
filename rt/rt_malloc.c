/* MiniOS MiniCC shared runtime - SYS_BRK based freelist allocator.
 * 100% original MIT code.
 *
 * Layout: the kernel maps a private, page-aligned user heap starting at
 * 0x500000 (HEAP_VIRT_BASE) and exposes SYS_BRK (20) to grow it.  Blocks are
 * kept in one address-ordered singly linked list.  The low bit of the size
 * word marks a free block; sizes are always multiples of eight.
 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "rt_syscall.h"

#define RT_HEAP_BASE  0x00500000u
/* M12c/M19c: the kernel grows user heaps up to HEAP_VIRT_MAX (0x05400000),
 * so use the whole window instead of the legacy M2-era 2 MiB cap.  Large
 * self-hosted compilations (the 13-file -O1 stage-3 fixed point, the ISO C23
 * audit) peak above 64 MiB of arena + token storage. */
#define RT_HEAP_LIMIT 0x05400000u
#define RT_HDR_SIZE   8u
#define RT_MIN_BLOCK  (RT_HDR_SIZE + 8u)
/* M12c: batch small growth requests into 64 KiB SYS_BRK calls. */
#define RT_GROW_STEP  0x00010000u

typedef struct rt_block {
    uint32_t size; /* total bytes including this header; bit0 == free */
    struct rt_block *next;
} rt_block;

static rt_block *rt_blocks;
static uint32_t rt_heap_cursor;
static int rt_heap_ready;

static uint32_t rt_block_size(const rt_block *b) {
    return b->size & ~7u;
}

static int rt_block_is_free(const rt_block *b) {
    return (int)(b->size & 1u);
}

static rt_block *rt_block_append(uint32_t start, uint32_t end) {
    rt_block *b = (rt_block *)(uintptr_t)start;
    b->size = (end - start) | 1u;
    b->next = NULL;

    if (!rt_blocks) {
        rt_blocks = b;
        return b;
    }
    rt_block *tail = rt_blocks;
    while (tail->next)
        tail = tail->next;
    tail->next = b;
    return b;
}

static int rt_heap_init(void) {
    if (rt_heap_ready)
        return 1;
    uint32_t cur = sys_brk(0);
    if (cur == 0xFFFFFFFFu || cur < RT_HEAP_BASE || cur >= RT_HEAP_LIMIT)
        return 0;
    rt_heap_cursor = cur;
    rt_blocks = NULL;
    rt_heap_ready = 1;
    /* The kernel pre-maps and zeroes the first 1 MB of the user heap.  Use
     * that already-valid [0x500000, brk) range as the initial free block. */
    if (cur > RT_HEAP_BASE)
        rt_block_append(RT_HEAP_BASE, cur);
    return 1;
}

static int rt_heap_grow(uint32_t need) {
    if (need > RT_HEAP_LIMIT - RT_HEAP_BASE)
        return 0;
    uint32_t start = rt_heap_cursor;
    if (start >= RT_HEAP_LIMIT)
        return 0;

    /* Minimal page-aligned amount the caller actually needs. */
    uint32_t minimal = (need + 4095u) & ~4095u;
    if (minimal < need)
        return 0;
    uint32_t minimal_end = start + minimal;
    if (minimal_end < start || minimal_end > RT_HEAP_LIMIT)
        return 0;

    /* M12c: prefer a 64 KiB batch so big compilations issue far fewer
     * SYS_BRK calls.  The kernel zeroes every new page and reclaims the
     * whole heap on task exit, so unused slack costs no frames at exit. */
    uint32_t want = (need + (RT_GROW_STEP - 1u)) & ~(RT_GROW_STEP - 1u);
    if (want < minimal)
        want = minimal;
    uint32_t end = start + want;
    if (end < start || end > RT_HEAP_LIMIT)
        end = minimal_end;

    uint32_t got = sys_brk(end);
    if (got != end) {
        /* Large batches can be refused under memory pressure; always fall
         * back to the minimal page-aligned request. */
        if (end == minimal_end)
            return 0;
        end = minimal_end;
        got = sys_brk(end);
        if (got != end)
            return 0;
    }

    rt_heap_cursor = end;
    rt_block_append(start, end);
    return 1;
}

static rt_block *rt_find_fit(uint32_t total) {
    for (rt_block *b = rt_blocks; b; b = b->next) {
        if (rt_block_is_free(b) && rt_block_size(b) >= total)
            return b;
    }
    return NULL;
}

static void rt_coalesce(void) {
    rt_block *b = rt_blocks;
    while (b) {
        if (rt_block_is_free(b) && b->next && rt_block_is_free(b->next)) {
            b->size = (rt_block_size(b) + rt_block_size(b->next)) | 1u;
            b->next = b->next->next;
        } else {
            b = b->next;
        }
    }
}

static void rt_split_block(rt_block *b, uint32_t total, int mark_used) {
    uint32_t bsize = rt_block_size(b);
    if (bsize - total >= RT_MIN_BLOCK) {
        rt_block *rest = (rt_block *)((uint8_t *)b + total);
        rest->size = (bsize - total) | 1u;
        rest->next = b->next;
        b->next = rest;
        b->size = total;
    } else {
        b->size = bsize;
    }
    if (!mark_used)
        b->size |= 1u;
}

void *malloc(size_t size) {
    if (size == 0)
        size = 1;
    if (size > 0x7FFFFFF0u)
        return NULL;

    uint32_t total = ((uint32_t)size + RT_HDR_SIZE + 7u) & ~7u;
    if (total < RT_MIN_BLOCK)
        total = RT_MIN_BLOCK;

    if (!rt_heap_init())
        return NULL;

    rt_block *b = rt_find_fit(total);
    if (!b) {
        if (!rt_heap_grow(total))
            return NULL;
        b = rt_find_fit(total);
        if (!b)
            return NULL;
    }

    rt_split_block(b, total, 1);
    rt_coalesce();
    return (void *)(b + 1);
}

void free(void *ptr) {
    if (!ptr)
        return;
    rt_block *b = ((rt_block *)ptr) - 1;
    if (rt_block_is_free(b))
        return;
    b->size |= 1u;
    rt_coalesce();
}

void *calloc(size_t nmemb, size_t size) {
    if (nmemb != 0 && size > 0xFFFFFFFFu / nmemb)
        return NULL;
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p && total)
        memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t size) {
    if (!ptr)
        return malloc(size);
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    if (size > 0x7FFFFFF0u)
        return NULL;

    rt_block *b = ((rt_block *)ptr) - 1;
    uint32_t bsize = rt_block_size(b);
    uint32_t old_payload = bsize - RT_HDR_SIZE;

    if (old_payload >= size) {
        uint32_t total = ((uint32_t)size + RT_HDR_SIZE + 7u) & ~7u;
        if (total < RT_MIN_BLOCK)
            total = RT_MIN_BLOCK;
        rt_split_block(b, total, 1);
        rt_coalesce();
        return ptr;
    }

    if (b->next && rt_block_is_free(b->next)) {
        uint32_t combined = bsize + rt_block_size(b->next);
        if (combined - RT_HDR_SIZE >= size) {
            uint32_t total = ((uint32_t)size + RT_HDR_SIZE + 7u) & ~7u;
            if (total < RT_MIN_BLOCK)
                total = RT_MIN_BLOCK;
            b->next = b->next->next;
            b->size = combined;
            rt_split_block(b, total, 1);
            rt_coalesce();
            return ptr;
        }
    }

    void *fresh = malloc(size);
    if (!fresh)
        return NULL;
    memcpy(fresh, ptr, old_payload < size ? old_payload : size);
    free(ptr);
    return fresh;
}

/* ISO C23 7.24.3.1: aligned allocation that returns a pointer usable with
 * free()/realloc()/memalignment().  The allocator header is 8 bytes and
 * malloc() payloads are always 8-byte aligned, so alignment <= 8 needs no
 * work.  For larger power-of-two alignments we over-allocate, place a real
 * block header immediately before the aligned address, and leave the skipped
 * prefix in the free list as an ordinary split block. */
void *aligned_alloc(size_t alignment, size_t size) {
    uintptr_t base;
    uintptr_t aligned;
    uint32_t bsize;
    uint32_t d;
    uint32_t request;
    void *raw;
    rt_block *b;
    rt_block *nb;
    rt_block *after;

    if (alignment == 0 || (alignment & (alignment - 1)) != 0)
        return NULL;
    if (alignment <= RT_HDR_SIZE)
        return malloc(size);
    if (size > 0x7FFFFF00u || alignment > 0x40000000u)
        return NULL;
    if (size > 0xFFFFFFFFu - (2u * (uint32_t)alignment) - 64u)
        return NULL;

    request = (uint32_t)size + 2u * (uint32_t)alignment + 64u;
    raw = malloc(request);
    if (!raw)
        return NULL;

    b = ((rt_block *)raw) - 1;
    bsize = rt_block_size(b);
    base = (uintptr_t)b;
    aligned = ((uintptr_t)raw + RT_HDR_SIZE + (uintptr_t)alignment - 1u) &
              ~((uintptr_t)alignment - 1u);
    d = (uint32_t)((aligned - RT_HDR_SIZE) - base);
    if (d < RT_MIN_BLOCK) {
        aligned += (uintptr_t)alignment;
        d += (uint32_t)alignment;
    }
    if (d >= bsize || bsize - d < RT_MIN_BLOCK) {
        free(raw);
        return NULL;
    }

    after = b->next;
    nb = (rt_block *)(base + d);
    nb->size = bsize - d; /* used */
    nb->next = after;
    b->size = d | 1u;     /* free prefix block */
    b->next = nb;
    rt_coalesce();
    return (void *)aligned;
}

/* ISO C23 7.24.3.2: sized deallocation is a plain free() in this allocator. */
void free_sized(void *ptr, size_t size) {
    (void)size;
    free(ptr);
}

void free_aligned_sized(void *ptr, size_t alignment, size_t size) {
    (void)alignment;
    (void)size;
    free(ptr);
}
