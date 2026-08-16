/* KripOSReborn - heap allocator: first-fit with allocation tracking and reuse */

#include "common.h"

#define HEAP_SIZE (1024 * 1024)   /* 1 MB kernel heap */

static u8 heap[HEAP_SIZE] __attribute__((aligned(16)));

typedef struct block {
    u32 size;                 /* usable payload size (excl. this header) */
    u8  used;                 /* 1 = allocated, 0 = free */
    struct block *next;
} block_t;

static block_t *head = NULL;
static usize heap_used = 0;

void *kmalloc(usize size)
{
    if (size == 0) size = 1;
    size = (size + 15) & ~15UL;

    if (head == NULL) {
        head = (block_t *)heap;
        head->size = HEAP_SIZE - sizeof(block_t);
        head->used = 0;
        head->next = NULL;
    }

    /* pick the smallest free block that fits */
    block_t *cur = head;
    block_t *best = NULL;
    while (cur) {
        if (!cur->used && cur->size >= size) {
            if (!best || cur->size < best->size)
                best = cur;
        }
        cur = cur->next;
    }
    if (!best) {
        kernel_panic("kmalloc: out of memory!");
        return NULL;
    }

    /* split if there's enough leftover */
    if (best->size >= size + sizeof(block_t) + 16) {
        block_t *nb = (block_t *)((u8 *)best + sizeof(block_t) + size);
        nb->size = best->size - size - sizeof(block_t);
        nb->used = 0;
        nb->next = best->next;
        best->next = nb;
        best->size = size;
    }
    best->used = 1;
    heap_used += best->size;
    return (void *)((u8 *)best + sizeof(block_t));
}

void kfree(void *ptr)
{
    if (!ptr) return;
    block_t *b = (block_t *)((u8 *)ptr - sizeof(block_t));
    if (!b->used) return;
    b->used = 0;
    if (b->size <= heap_used) heap_used -= b->size;
    else heap_used = 0;
}

usize kmalloc_used(void) { return heap_used; }
