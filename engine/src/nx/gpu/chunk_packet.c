/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The replay chunk packet (issue #184, option D, unit 1a). The GPU thread takes a channel's header lazily, appends
   the events of the chunk, and ends the chunk at a host submit. There is no lock: a submit on another thread only
   stores a pending cut cause, which the next GPU-thread hook applies. Pure host code. */
#include "nx/gpu/chunk_packet.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int g_replay_chunks;

typedef struct {
    uint64_t draws, gpu_ops;
    uint64_t inline_words;
    uint64_t mismatches, view_mismatches;
} ChunkCounts;

static ChunkPacketLog s_log;
static int s_capture_off;

static uint32_t s_gen; /* a new value at each chunk: a view taken under another generation re-applies from its header */
static uint32_t* s_words;
static uint32_t s_word_n, s_word_cap;
static uint32_t s_event_n; /* the events in the stream, each a tag word plus its payload */
/* the inline indices the draws of the chunk name, in one array: a draw stores its offset and count in the stream */
static uint32_t* s_inline;
static uint32_t s_inline_n, s_inline_cap;
static ChunkChannelState* s_headers;
static uint32_t s_header_n, s_header_cap;
static ChunkCounts s_current;
static uint32_t s_check_r3d[CHUNK_R3D_WORDS];
static ChunkPacketWindow s_window;
/* a cut cause plus one, from a submit on another thread: 0 is none. Applied by the next GPU-thread hook */
static int s_pending_cut;

static void log_line(const char* line) {
    if (s_log) s_log(line);
}

static void log_failure(const char* stage, uint64_t wanted) {
    char line[160];
    s_capture_off = 1;
    s_window.capture_off = 1;
    snprintf(line, sizeof line, "replay-chunks: capture off, no memory for %s at %llu bytes\n", stage,
             (unsigned long long)wanted);
    log_line(line);
}

/* a field that does not fit its tag bits: one line, then no capture. Never truncates */
static int field_fits(uint32_t value, uint32_t bits, const char* name) {
    if (value < (1u << bits)) return 1;
    char line[160];
    s_capture_off = 1;
    s_window.capture_off = 1;
    snprintf(line, sizeof line, "replay-chunks: capture off, %s %u does not fit %u bits\n", name, value, bits);
    log_line(line);
    return 0;
}

static uint32_t field_get(uint32_t word, uint32_t shift, uint32_t bits) {
    return (word >> shift) & ((1u << bits) - 1u);
}

/* a slice above CHUNK_INLINE_MAX, or one the array cannot hold: one line, then no capture */
static int inline_fits(uint32_t have, uint32_t count) {
    if (count <= CHUNK_INLINE_MAX && have <= UINT32_MAX - count) return 1;
    char line[160];
    s_capture_off = 1;
    s_window.capture_off = 1;
    snprintf(line, sizeof line, "replay-chunks: capture off, %u inline indices at %u, above the packet's limit\n", count,
             have);
    log_line(line);
    return 0;
}

static int grow(void** array, uint32_t* cap, uint32_t want, size_t elem, uint32_t initial, const char* stage) {
    if (*array && want <= *cap) return 1; /* the hot path of every event: no allocator call */
    uint32_t next = *cap ? *cap : initial;
    while (next < want) {
        if (next > UINT32_MAX / 2u) {
            log_failure(stage, (uint64_t)want * elem);
            return 0;
        }
        next *= 2u;
    }
    void* grown = realloc(*array, (size_t)next * elem);
    if (!grown) {
        log_failure(stage, (uint64_t)want * elem);
        return 0;
    }
    *array = grown;
    *cap = next;
    return 1;
}

void chunk_packet_reset(void) {
    s_word_n = 0;
    s_event_n = 0;
    s_inline_n = 0;
    s_header_n = 0;
    s_gen++;
    memset(&s_current, 0, sizeof s_current);
}

void chunk_packet_release(void) {
    free(s_words);
    free(s_inline);
    free(s_headers);
    s_words = NULL;
    s_inline = NULL;
    s_headers = NULL;
    s_word_n = s_word_cap = 0;
    s_event_n = 0;
    s_inline_n = s_inline_cap = 0;
    s_header_n = s_header_cap = 0;
}

void chunk_packet_configure(int level) {
    g_replay_chunks = level < 0 || level > 5 ? 0 : level;
    s_capture_off = 0;
    s_pending_cut = 0;
    memset(&s_window, 0, sizeof s_window);
    chunk_packet_reset();
}

void chunk_packet_set_logger(ChunkPacketLog log) { s_log = log; }

int chunk_packet_capture(void) { return g_replay_chunks != 0 && !s_capture_off; }
int chunk_packet_check_on(void) { return g_replay_chunks == 2 && !s_capture_off; }
int chunk_packet_count_cut_on(void) {
    return (g_replay_chunks == 1 || g_replay_chunks == 2) && !s_capture_off;
}
int chunk_packet_view_on(void) {
    return (g_replay_chunks == 4 || g_replay_chunks == 5) && !s_capture_off;
}
int chunk_packet_view_check_on(void) { return g_replay_chunks == 5 && !s_capture_off; }

/* the first header of a channel in the chunk: a copy of the live state, before the event changes it */
static int header_need(const ChunkChannelRef* ch) {
    for (uint32_t i = 0; i < s_header_n; i++)
        if (s_headers[i].channel == ch->channel) return 1;
    if (!ch->r3d || !ch->cbind || !ch->cbind_size) {
        log_line("replay-chunks: capture off, a channel hook gave a null state\n");
        s_capture_off = 1;
        s_window.capture_off = 1;
        return 0;
    }
    if (!grow((void**)&s_headers, &s_header_cap, s_header_n + 1, sizeof s_headers[0], CHUNK_HEADERS_INITIAL, "headers"))
        return 0;
    ChunkChannelState* header = &s_headers[s_header_n++];
    header->channel = ch->channel;
    memcpy(header->r3d, ch->r3d, sizeof header->r3d);
    memcpy(header->cbind, ch->cbind, sizeof header->cbind);
    memcpy(header->cbind_size, ch->cbind_size, sizeof header->cbind_size);
    header->dirty = ch->dirty;
    return 1;
}

/* reserve the next words of the stream; NULL when the capture is off after a failed growth */
static uint32_t* stream_push(uint32_t words) {
    if (!grow((void**)&s_words, &s_word_cap, s_word_n + words, sizeof s_words[0], CHUNK_STREAM_WORDS_INITIAL,
              "stream"))
        return NULL;
    uint32_t* at = &s_words[s_word_n];
    s_word_n += words;
    return at;
}

static uint32_t tag_base(uint32_t kind, uint32_t channel) {
    return (kind << CHUNK_TAG_KIND_SHIFT) | (channel << CHUNK_TAG_CHANNEL_SHIFT);
}

static void end_current(int cause) {
    if (s_capture_off) {
        chunk_packet_reset();
        return;
    }
    if (s_event_n == 0) { /* no event since the last submit: no chunk */
        chunk_packet_reset();
        return;
    }
    const uint64_t entries = s_event_n;
    const uint64_t bytes =
        (uint64_t)s_header_n * sizeof s_headers[0] + (uint64_t)s_word_n * sizeof s_words[0];
    s_window.chunks++;
    s_window.entries_sum += entries;
    if (entries > s_window.entries_max) s_window.entries_max = entries;
    s_window.bytes_sum += bytes;
    if (bytes > s_window.bytes_max) s_window.bytes_max = bytes;
    s_window.draws_sum += s_current.draws;
    if (s_current.draws > s_window.draws_max) s_window.draws_max = s_current.draws;
    s_window.gpu_ops_sum += s_current.gpu_ops;
    if (s_current.gpu_ops > s_window.gpu_ops_max) s_window.gpu_ops_max = s_current.gpu_ops;
    s_window.inline_words += s_current.inline_words;
    if (cause >= 0 && cause < CHUNK_CUT_N) s_window.cuts[cause]++;
    s_window.mismatches += s_current.mismatches;
    s_window.view_mismatches += s_current.view_mismatches;
    chunk_packet_reset();
}

/* a cut cause a submit on another thread stored, applied here before this GPU-thread event */
static void take_pending_cut(void) {
    if (!__atomic_load_n(&s_pending_cut, __ATOMIC_RELAXED)) return; /* no locked exchange on every event */
    const int stored = __atomic_exchange_n(&s_pending_cut, 0, __ATOMIC_ACQUIRE);
    if (stored) end_current(stored - 1);
}

void chunk_packet_end(int cause) {
    if (!g_replay_chunks) return;
    take_pending_cut();
    end_current(cause);
}

void chunk_packet_defer_cut(int cause) {
    if (!g_replay_chunks || s_capture_off) return;
    int none = 0;
    __atomic_compare_exchange_n(&s_pending_cut, &none, cause + 1, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

/* the capture is on and any cut a submit stored applies before this event; the caller then takes the header */
static int event_begin(const ChunkChannelRef* ch) {
    if (!chunk_packet_capture() || !ch) return 0;
    take_pending_cut();
    return 1;
}

int chunk_packet_method(const ChunkChannelRef* ch, uint32_t method, uint32_t value, uint32_t dirty) {
    if (!event_begin(ch)) return 0;
    if (!field_fits(ch->channel, CHUNK_TAG_CHANNEL_BITS, "channel") ||
        !field_fits(method, CHUNK_TAG_METHOD_BITS, "method") ||
        !field_fits(dirty, CHUNK_TAG_DIRTY_BITS, "dirty"))
        return 0;
    if (!header_need(ch)) return 0;
    uint32_t* w = stream_push(CHUNK_METHOD_WORDS);
    if (!w) return 0;
    w[0] = tag_base(CHUNK_EV_METHOD, ch->channel) | (method << CHUNK_TAG_FIELD_SHIFT) | (dirty << CHUNK_TAG_DIRTY_SHIFT);
    w[1] = value;
    s_event_n++;
    return 1;
}

int chunk_packet_bind(const ChunkChannelRef* ch, uint32_t stage, uint32_t slot, uint64_t address, uint32_t size) {
    if (!event_begin(ch)) return 0;
    if (!field_fits(ch->channel, CHUNK_TAG_CHANNEL_BITS, "channel") ||
        !field_fits(stage, CHUNK_TAG_STAGE_BITS, "stage") || !field_fits(slot, CHUNK_TAG_SLOT_BITS, "slot"))
        return 0;
    if (!header_need(ch)) return 0;
    uint32_t* w = stream_push(CHUNK_BIND_WORDS);
    if (!w) return 0;
    w[0] = tag_base(CHUNK_EV_BIND, ch->channel) | (stage << CHUNK_TAG_STAGE_SHIFT) | (slot << CHUNK_TAG_SLOT_SHIFT);
    w[1] = (uint32_t)address;
    w[2] = (uint32_t)(address >> 32);
    w[3] = size;
    s_event_n++;
    return 1;
}

int chunk_packet_draw(const ChunkChannelRef* ch, uint32_t indexed, uint32_t topology, uint32_t first, uint32_t count,
                      uint32_t base_vertex, uint32_t base_instance, uint32_t instances,
                      const uint32_t* inline_indices) {
    if (!event_begin(ch)) return 0;
    if (!field_fits(ch->channel, CHUNK_TAG_CHANNEL_BITS, "channel")) return 0;
    if (!header_need(ch)) return 0;
    uint32_t inline_off = 0, inline_n = 0;
    if (indexed == 3 && inline_indices && count) {
        if (!inline_fits(s_inline_n, count)) return 0;
        if (!grow((void**)&s_inline, &s_inline_cap, s_inline_n + count, sizeof s_inline[0], CHUNK_INLINE_WORDS_INITIAL,
                  "inline indices"))
            return 0;
        inline_off = s_inline_n;
        inline_n = count;
        memcpy(s_inline + s_inline_n, inline_indices + first, (size_t)count * sizeof s_inline[0]);
        s_inline_n += count;
    }
    uint32_t* w = stream_push(CHUNK_DRAW_WORDS);
    if (!w) return 0;
    w[0] = tag_base(CHUNK_EV_DRAW, ch->channel);
    w[1] = indexed;
    w[2] = topology;
    w[3] = first;
    w[4] = count;
    w[5] = base_vertex;
    w[6] = base_instance;
    w[7] = instances;
    w[8] = inline_off;
    w[9] = inline_n;
    s_event_n++;
    s_current.draws++;
    s_current.inline_words += inline_n;
    return 1;
}

int chunk_packet_gpu_op(const ChunkChannelRef* ch, uint32_t op) {
    if (!event_begin(ch)) return 0;
    if (!field_fits(ch->channel, CHUNK_TAG_CHANNEL_BITS, "channel")) return 0;
    if (!header_need(ch)) return 0;
    uint32_t* w = stream_push(CHUNK_GPU_OP_WORDS);
    if (!w) return 0;
    w[0] = tag_base(CHUNK_EV_GPU_OP, ch->channel);
    w[1] = op;
    s_event_n++;
    s_current.gpu_ops++;
    return 1;
}

uint32_t chunk_packet_items(void) {
    if (!chunk_packet_capture()) return 0;
    take_pending_cut();
    const uint64_t items = s_current.draws + s_current.gpu_ops;
    return items > UINT32_MAX ? UINT32_MAX : (uint32_t)items;
}

/* decode the event at word index at into out; next is the word index after it. 0 when the stream is short */
static int decode_at(uint32_t at, ChunkEvent* out, uint32_t* next) {
    if (at >= s_word_n) return 0;
    const uint32_t tag = s_words[at];
    const uint32_t kind = field_get(tag, CHUNK_TAG_KIND_SHIFT, CHUNK_TAG_KIND_BITS);
    const uint32_t channel = field_get(tag, CHUNK_TAG_CHANNEL_SHIFT, CHUNK_TAG_CHANNEL_BITS);
    memset(out, 0, sizeof *out);
    out->kind = (uint8_t)kind;
    switch (kind) {
        case CHUNK_EV_METHOD:
            if (at + CHUNK_METHOD_WORDS > s_word_n) return 0;
            out->u.method.channel = channel;
            out->u.method.method = field_get(tag, CHUNK_TAG_FIELD_SHIFT, CHUNK_TAG_METHOD_BITS);
            out->u.method.value = s_words[at + 1];
            out->u.method.dirty = field_get(tag, CHUNK_TAG_DIRTY_SHIFT, CHUNK_TAG_DIRTY_BITS);
            *next = at + CHUNK_METHOD_WORDS;
            return 1;
        case CHUNK_EV_BIND:
            if (at + CHUNK_BIND_WORDS > s_word_n) return 0;
            out->u.bind.channel = channel;
            out->u.bind.stage = field_get(tag, CHUNK_TAG_STAGE_SHIFT, CHUNK_TAG_STAGE_BITS);
            out->u.bind.slot = field_get(tag, CHUNK_TAG_SLOT_SHIFT, CHUNK_TAG_SLOT_BITS);
            out->u.bind.address = ((uint64_t)s_words[at + 2] << 32) | s_words[at + 1];
            out->u.bind.size = s_words[at + 3];
            *next = at + CHUNK_BIND_WORDS;
            return 1;
        case CHUNK_EV_DRAW:
            if (at + CHUNK_DRAW_WORDS > s_word_n) return 0;
            out->u.draw.channel = channel;
            out->u.draw.indexed = s_words[at + 1];
            out->u.draw.topology = s_words[at + 2];
            out->u.draw.first = s_words[at + 3];
            out->u.draw.count = s_words[at + 4];
            out->u.draw.base_vertex = s_words[at + 5];
            out->u.draw.base_instance = s_words[at + 6];
            out->u.draw.instances = s_words[at + 7];
            out->u.draw.inline_off = s_words[at + 8];
            out->u.draw.inline_n = s_words[at + 9];
            *next = at + CHUNK_DRAW_WORDS;
            return 1;
        case CHUNK_EV_GPU_OP:
            if (at + CHUNK_GPU_OP_WORDS > s_word_n) return 0;
            out->u.gpu_op.channel = channel;
            out->u.gpu_op.op = s_words[at + 1];
            *next = at + CHUNK_GPU_OP_WORDS;
            return 1;
        default: return 0;
    }
}

int chunk_packet_check(const ChunkChannelRef* ch, ChunkMismatch* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!chunk_packet_check_on() || !ch) return 1;
    take_pending_cut();
    if (!header_need(ch)) return 1;
    const ChunkChannelState* header = NULL;
    for (uint32_t i = 0; i < s_header_n; i++)
        if (s_headers[i].channel == ch->channel) header = &s_headers[i];
    if (!header) return 1;
    memcpy(s_check_r3d, header->r3d, sizeof s_check_r3d);
    for (uint32_t at = 0; at < s_word_n;) {
        ChunkEvent e;
        uint32_t next;
        if (!decode_at(at, &e, &next)) break;
        if (e.kind == CHUNK_EV_METHOD && e.u.method.channel == ch->channel)
            s_check_r3d[e.u.method.method] = e.u.method.value;
        at = next;
    }
    if (memcmp(s_check_r3d, ch->r3d, sizeof s_check_r3d) == 0) return 1;
    s_current.mismatches++;
    if (s_current.mismatches == 1 && out) {
        uint32_t method = 0;
        while (method < CHUNK_R3D_WORDS && s_check_r3d[method] == ch->r3d[method]) method++;
        if (method == CHUNK_R3D_WORDS) method = CHUNK_R3D_WORDS - 1;
        out->present = 1;
        out->channel = ch->channel;
        out->method = method;
        out->expected = s_check_r3d[method];
        out->actual = ch->r3d[method];
        out->entries = s_event_n;
    }
    return 0;
}

uint32_t chunk_packet_generation(void) { return s_gen; }

/* the header of a channel, or NULL when the chunk has no event of it yet */
static const ChunkChannelState* header_of(uint32_t channel) {
    for (uint32_t i = 0; i < s_header_n; i++)
        if (s_headers[i].channel == channel) return &s_headers[i];
    return NULL;
}

/* one event's change to the view of a channel: a method sets r3d and its groups, a bind the cbinding; others none */
static void view_apply(ChunkView* v, uint32_t channel, const ChunkEvent* e) {
    if (e->kind == CHUNK_EV_METHOD) {
        if (e->u.method.channel != channel) return;
        v->r3d[e->u.method.method] = e->u.method.value;
        v->dirty |= e->u.method.dirty;
    } else if (e->kind == CHUNK_EV_BIND) {
        if (e->u.bind.channel != channel) return;
        v->cbind[e->u.bind.stage][e->u.bind.slot] = e->u.bind.address;
        v->cbind_size[e->u.bind.stage][e->u.bind.slot] = e->u.bind.size;
    }
}

int chunk_packet_view_sync(ChunkView* v, uint32_t channel) {
    if (!v) return 0;
    const int new_chunk = v->gen != s_gen; /* a new generation: the chunk, not a channel switch inside one */
    if (new_chunk || v->channel != channel) { /* its header, then the stream from 0 */
        const ChunkChannelState* header = header_of(channel);
        v->gen = s_gen;
        v->channel = channel;
        v->cursor = 0;
        v->inline_off = v->inline_n = 0;
        if (header) {
            memcpy(v->r3d, header->r3d, sizeof v->r3d);
            memcpy(v->cbind, header->cbind, sizeof v->cbind);
            memcpy(v->cbind_size, header->cbind_size, sizeof v->cbind_size);
            v->dirty = header->dirty;
        } else {
            memset(v->r3d, 0, sizeof v->r3d);
            memset(v->cbind, 0, sizeof v->cbind);
            memset(v->cbind_size, 0, sizeof v->cbind_size);
            v->dirty = 0;
        }
    }
    while (v->cursor < s_word_n) {
        ChunkEvent e;
        uint32_t next;
        if (!decode_at(v->cursor, &e, &next)) break;
        if (e.kind == CHUNK_EV_DRAW && e.u.draw.channel == channel) {
            v->inline_off = e.u.draw.inline_off;
            v->inline_n = e.u.draw.inline_n;
        }
        view_apply(v, channel, &e);
        v->cursor = next;
    }
    return new_chunk;
}

const uint32_t* chunk_packet_view_inline(const ChunkView* v) {
    if (!v || !v->inline_n || v->inline_off > s_inline_n || v->inline_n > s_inline_n - v->inline_off) return NULL;
    return &s_inline[v->inline_off];
}

/* the first difference between the view and the live state, or NULL when they match; index for cbind is stage*18+slot */
static const char* view_differs(const ChunkView* v, const ChunkChannelRef* live, uint32_t* index, uint64_t* expected,
                                uint64_t* actual) {
    if (v->channel != live->channel) {
        *index = 0;
        *expected = v->channel;
        *actual = live->channel;
        return "channel";
    }
    for (uint32_t i = 0; i < CHUNK_R3D_WORDS; i++)
        if (v->r3d[i] != live->r3d[i]) {
            *index = i;
            *expected = v->r3d[i];
            *actual = live->r3d[i];
            return "r3d";
        }
    for (uint32_t s = 0; s < CHUNK_CB_STAGES; s++)
        for (uint32_t b = 0; b < CHUNK_CB_SLOTS; b++) {
            const uint32_t i = s * CHUNK_CB_SLOTS + b;
            if (v->cbind[s][b] != live->cbind[i]) {
                *index = i;
                *expected = v->cbind[s][b];
                *actual = live->cbind[i];
                return "cbind";
            }
            if (v->cbind_size[s][b] != live->cbind_size[i]) {
                *index = i;
                *expected = v->cbind_size[s][b];
                *actual = live->cbind_size[i];
                return "cbind_size";
            }
        }
    if (v->dirty != live->dirty) {
        *index = 0;
        *expected = v->dirty;
        *actual = live->dirty;
        return "dirty";
    }
    return NULL;
}

int chunk_packet_view_check(const ChunkView* v, const ChunkChannelRef* live, ChunkViewMismatch* out) {
    if (out) memset(out, 0, sizeof *out);
    if (!chunk_packet_view_check_on() || !v || !live) return 1;
    uint32_t index = 0;
    uint64_t expected = 0, actual = 0;
    const char* array = view_differs(v, live, &index, &expected, &actual);
    if (!array) return 1;
    s_current.view_mismatches++;
    if (s_current.view_mismatches == 1) {
        if (out) {
            out->present = 1;
            out->channel = v->channel;
            out->array = array;
            out->index = index;
            out->expected = expected;
            out->actual = actual;
        }
        char line[192];
        snprintf(line, sizeof line, "replay-chunks: view mismatch channel=%u %s[%u] view=%llx live=%llx\n", v->channel,
                 array, index, (unsigned long long)expected, (unsigned long long)actual);
        log_line(line);
    }
    return 0;
}

const ChunkPacketWindow* chunk_packet_window(void) { return &s_window; }

uint32_t chunk_packet_header_count(void) { return s_header_n; }
const ChunkChannelState* chunk_packet_header_at(uint32_t index) {
    return index < s_header_n ? &s_headers[index] : NULL;
}
uint32_t chunk_packet_event_count(void) { return s_event_n; }
uint32_t chunk_packet_word_count(void) { return s_word_n; }
uint32_t chunk_packet_inline_word_count(void) { return s_inline_n; }
int chunk_packet_event_at(uint32_t index, ChunkEvent* out) {
    if (!out || index >= s_event_n) return 0;
    for (uint32_t at = 0, i = 0; at < s_word_n; i++) {
        uint32_t next;
        if (!decode_at(at, out, &next)) return 0;
        if (i == index) return 1;
        at = next;
    }
    return 0;
}

static double mean(uint64_t sum, uint64_t count) { return count ? (double)sum / (double)count : 0.0; }

size_t chunk_packet_line(char* out, size_t size) {
    if (!size) return 0;
    if (!g_replay_chunks) {
        out[0] = '\0';
        return 0;
    }
    const ChunkPacketWindow* w = &s_window;
    const int at = snprintf(
        out, size,
        "replay-chunks: chunks=%llu entries=%.1f/%llu bytes=%.0f/%llu draws=%.1f/%llu gpuops=%.1f/%llu "
        "inline=%llu "
        "cuts=count:%llu time:%llu cap:%llu readback:%llu swapchain:%llu finish:%llu present:%llu other:%llu "
        "channel:%llu check=%llu view=%llu capture=%s",
        (unsigned long long)w->chunks, mean(w->entries_sum, w->chunks), (unsigned long long)w->entries_max,
        mean(w->bytes_sum, w->chunks), (unsigned long long)w->bytes_max, mean(w->draws_sum, w->chunks),
        (unsigned long long)w->draws_max, mean(w->gpu_ops_sum, w->chunks), (unsigned long long)w->gpu_ops_max,
        (unsigned long long)w->inline_words,
        (unsigned long long)w->cuts[CHUNK_CUT_COUNT], (unsigned long long)w->cuts[CHUNK_CUT_TIME],
        (unsigned long long)w->cuts[CHUNK_CUT_CAP],
        (unsigned long long)w->cuts[CHUNK_CUT_READBACK], (unsigned long long)w->cuts[CHUNK_CUT_SWAPCHAIN],
        (unsigned long long)w->cuts[CHUNK_CUT_FINISH], (unsigned long long)w->cuts[CHUNK_CUT_PRESENT],
        (unsigned long long)w->cuts[CHUNK_CUT_OTHER], (unsigned long long)w->cuts[CHUNK_CUT_CHANNEL],
        (unsigned long long)w->mismatches, (unsigned long long)w->view_mismatches, s_capture_off ? "off" : "on");
    memset(&s_window, 0, sizeof s_window);
    return at > 0 ? (size_t)at : 0;
}
