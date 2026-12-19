// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the NXAevora contributors
#pragma once
#include <stdint.h>
#include <string.h>

enum { OWN_BYTES = 64u << 20, OWN_MIN = 256, OWN_MAX = 65536, OWN_CLASSES = 9 };

/* One link per possible start offset. Indices are one based so even offset zero can be retired.
   A live slot needs no link. A dropped slot belongs to the submit FIFO, then its size class. */
typedef struct {
    uint64_t submit;
    uint32_t next, bucket;
} OwnLink;

typedef struct {
    uint32_t bump, head, tail, free_head[OWN_CLASSES];
    OwnLink link[OWN_BYTES / OWN_MIN];
} OwnArena;

static inline uint32_t own_capacity(uint64_t len, uint64_t align) {
    if (!len || len > OWN_MAX || !align || align > OWN_MAX || (align & (align - 1))) return 0;
    uint32_t cap = OWN_MIN;
    while (cap < len || cap < align) cap *= 2;
    return cap;
}

static inline unsigned own_bucket(uint32_t cap) {
    return (unsigned)__builtin_ctz(cap / OWN_MIN);
}

/* The device alignment is fixed over an arena's lifetime. Every capacity is a multiple of it. */
static inline int own_take(OwnArena* a, uint32_t cap, uint32_t* off) {
    if (cap < OWN_MIN || cap > OWN_MAX || (cap & (cap - 1))) return 0;
    uint32_t* head = &a->free_head[own_bucket(cap)];
    if (*head) {
        const uint32_t i = *head - 1;
        *head = a->link[i].next;
        *off = i * OWN_MIN;
    } else {
        if (a->bump > OWN_BYTES - cap) return 0;
        *off = a->bump;
        a->bump += cap;
    }
    return 1;
}

static inline void own_retire(OwnArena* a, uint32_t off, uint32_t cap, uint64_t submit) {
    const uint32_t id = off / OWN_MIN + 1;
    a->link[id - 1] = (OwnLink){submit, 0, own_bucket(cap)};
    if (a->tail) a->link[a->tail - 1].next = id;
    else a->head = id;
    a->tail = id;
}

static inline void own_collect(OwnArena* a, uint64_t done) {
    while (a->head) {
        const uint32_t id = a->head;
        OwnLink* link = &a->link[id - 1];
        if (link->submit > done) break;
        a->head = link->next;
        link->next = a->free_head[link->bucket];
        a->free_head[link->bucket] = id;
    }
    if (!a->head) a->tail = 0;
}

/* Only after GPU idle. Old links are unreachable and overwritten before use. */
static inline void own_reset(OwnArena* a) {
    a->bump = a->head = a->tail = 0;
    memset(a->free_head, 0, sizeof a->free_head);
}
