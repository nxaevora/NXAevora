/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the NXAevora contributors */
/* The volumetric fog, fourth unit: it captures the game's fog constants at the lit draws, removes the game's fog mix
   from those draws in a host copy of the constant bank, fills two 160 x 90 x 64 density volumes with one compute pass,
   integrates the current one front to back into a third image, and applies the fog to the lit scene at the AO and
   foliage hook. The noise moves with time, a jittered depth and a two-image history calm it, and the colour, sun and
   debug settings are kept. Replica rebuilds the game fog; Flat colour writes the fog colour; Density shows the volume
   as grey; Fog only writes the fog over black. Stage 2 adds the sun scatter. All host objects; nothing to guest memory. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx/gpu/vk/ao_math.h"
#include "nx/gpu/vk/foliage_math.h"
#include "nx/gpu/vk/post_spv.h"
#include "nx/gpu/vk/vfog.h"
#include "nx/gpu/vk/vfog_math.h"
#include "nx/gpu/vk/vfog_shaft_math.h"
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"

/* The host's monotonic clock in nanoseconds, declared alone as temporal.c does. */
u64 plat_ns(void);

/* The apply's descriptor set: the depth, the scene uniform, the density and the integrated volume. */
#define VFOG_BINDINGS 4u
#define VFOG_SAMPLER_BINDING 0u
#define VFOG_SCENE_BINDING 1u
#define VFOG_VOLUME_BINDING 2u
#define VFOG_INTEGRATED_BINDING 3u
/* The inject's descriptor set: the scene uniform, the density volume as a storage image, the history volume as a
   sampled image, and the two sun shadow maps as sampled images. */
#define VFOG_INJECT_BINDINGS 5u
#define VFOG_INJECT_SCENE_BINDING 0u
#define VFOG_INJECT_VOLUME_BINDING 1u
#define VFOG_INJECT_HISTORY_BINDING 2u
#define VFOG_INJECT_CASCADE0_BINDING 3u
#define VFOG_INJECT_CASCADE1_BINDING 4u
/* The integrate's descriptor set: the density volume as a sampled image and the integrated volume as a storage image. */
#define VFOG_INTEGRATE_BINDINGS 2u
#define VFOG_INTEGRATE_DENSITY_BINDING 0u
#define VFOG_INTEGRATE_VOLUME_BINDING 1u
/* The shaft compute set: the depth as a sampled image and the half-res shafts as a storage image. */
#define VFOG_SHAFT_BINDINGS 2u
#define VFOG_SHAFT_DEPTH_BINDING 1u
#define VFOG_SHAFT_OUT_BINDING 2u
/* The shaft composite set: the half-res shafts as a sampled image. */
#define VFOG_SHAFT_APPLY_BINDINGS 1u
#define VFOG_SHAFT_APPLY_BINDING 0u
/* The shaft compute dispatch: 8 x 8 texels a workgroup. */
#define VFOG_SHAFT_GROUP 8u
/* The compute dispatch: 8 x 8 columns, one invocation per column with a loop over the slices. */
#define VFOG_INJECT_GROUP 8u
/* The volume images' format. */
#define VFOG_VOLUME_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
/* The half-res screen-space shaft image's format. */
#define VFOG_SHAFT_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT
/* The injected frames between two sun shadow stats lines, as the foliage stats period. */
#define VFOG_STAT_FRAMES 300u

typedef struct {
    float c[4];       /* bank 3 element 63: rgb fog colour, a fog alpha */
    float e64[4];     /* bank 3 element 64: x, y distance ramp; z, w height ramp */
    float e19[4];     /* bank 4 element 19: xyz the reference point */
    float m[16];      /* bank 4 elements 12-15: the four columns of M */
    float viewport[4]; /* x, y, width, height of the lit draw's scene viewport */
    float floorv[4];  /* x: the floor of both normalisers; y: 1 when the values are valid */
} VfogScene;
_Static_assert(sizeof(VfogScene) == 144, "the volumetric fog scene uniform is 144 bytes");

typedef struct {
    uint32_t mode[4]; /* x: the debug view, 1 Replica, 2 Flat colour, 3 Density or 4 Fog only */
} VfogPush;
_Static_assert(sizeof(VfogPush) == 16, "the volumetric fog push is 16 bytes");

/* The integrate's push: x the near distance, y the far distance. */
typedef struct {
    float range[4];
} VfogRange;
_Static_assert(sizeof(VfogRange) == 16, "the volumetric fog integrate push is 16 bytes");

/* The shaft compute push: the sun's scene UV and inverse weight sum, the aspect ratio, and the unclamped sun UV for the
   ray pattern. */
typedef struct {
    float p[4];   /* x, y the sun's scene UV; z the inverse weight sum; w the aspect ratio width/height */
    float sun[4]; /* x, y the unclamped sun scene UV for the ray pattern */
} VfogShaftPush;
_Static_assert(sizeof(VfogShaftPush) == 32, "the volumetric fog shaft push is 32 bytes");

/* The shaft composite push: rgb the shaft tint and a the keep; x of flags 1 when the compute ran this frame, y the
   gain and z the largest added value. */
typedef struct {
    float colour[4];
    float flags[4];
} VfogShaftApplyPush;
_Static_assert(sizeof(VfogShaftApplyPush) == 32, "the volumetric fog shaft apply push is 32 bytes");

/* The inject's uniform: the lit draw's values, the two density settings, the noise offset, the previous pose and the
   history state. */
typedef struct {
    float c[4];         /* bank 3 element 63: rgb fog colour, a fog alpha */
    float e64[4];       /* bank 3 element 64: x, y distance ramp; z, w height ramp */
    float e19[4];       /* bank 4 element 19: xyz the reference point */
    float m[16];        /* bank 4 elements 12-15: the four columns of M */
    float viewport[4];  /* x, y, width, height of the lit draw's scene viewport */
    float settings[4];  /* x: density, y: height falloff, z: the floor, w: 1 when the values are valid */
    float offset[4];    /* xyz the value noise offset */
    float prev_e19[4];  /* xyz the previous reference point, w the previous far */
    float prev_inv_m[16]; /* the inverse of the previous M */
    float history[4];   /* x: the jitter, y: 1 when the history is valid */
    float sun_dir[4];   /* xyz the stored sun travel direction, w the anisotropy g */
    float sun_colour[4]; /* rgb the sun colour, a the sun scale (strength * intensity, gated) */
    float cascade_m[VFOG_CASCADE_MAX][16]; /* one world-to-clip matrix a cascade, the map's depth rule folded in */
    float cascade_a[4]; /* x: reach, y: count, z: split0, w: split1 */
    float cascade_b[4]; /* x: split2, y: sign0, z: sign1, w: flags (bit i: cascade i has a map) */
    float light_debug[4]; /* x: the light debug view: 0 Off, 1 Sun only, 2 Sun shadow */
    float haze[4];        /* x: the haze sigma, 0 when the light is off or the setting is 0 */
    float shaft[4];       /* rgb the tinted sun colour of the shaft medium, a: its sigma, 0 when the light is off */
} VfogInject;
_Static_assert(sizeof(VfogInject) == 496, "the volumetric fog inject uniform is 496 bytes");

/* One host image and its view: a density volume or the 2D shaft image. init marks a density volume moved to GENERAL. */
typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    int init;
} VfogImage;

/* One captured sun shadow map: the depth surface's address from its pass, the pass's viewport and the depth rule the
   pass drew with. */
typedef struct {
    int valid;
    uint64_t gva;
    uint32_t w, h;   /* the host image's size, which the shader samples */
    uint32_t gw, gh; /* the guest surface's size, for the probe */
    VkFormat fmt;
    int pass;     /* the draw's pass count when the map was first seen this frame */
    uint64_t hash; /* the draw's first fragment program */
    int zero_to_one;
    float viewport[4]; /* x, y, width, height of the pass's Vulkan viewport (the height can be negative) */
    float depth_translate; /* frag depth = depth_translate + depth_scale * ndc.z */
    float depth_scale;
} VfogMap;

/* The lit draw's inputs, valid for the frame of the capture only. The surfaces' addresses are stored, not their
   Surf pointers, because a later draw can evict and free them. */
typedef struct {
    uint64_t scene_gva;
    uint64_t depth_gva;
    int pass;
    uint64_t hash;
    float c[4];
    float e64[4];
    float e121[4];
    float sun_dir[3];
    float sun_colour[3];
    float sun_intensity;
    float e19[4];
    float m[16];
    float floor_value;
    float viewport[4];
    float cascade_m[VFOG_CASCADE_MAX][16]; /* bank 5: one world-to-clip matrix a cascade */
    float cascade_reach;
    int cascade_count;
    float cascade_split[VFOG_CASCADE_SPLITS];
    int cascade_ok; /* bank 5 was read this frame */
} VfogLit;

/* The sky draw's inputs for the capture frame: the disc direction from its vertex bank 3 +0x4E0. */
typedef struct {
    int valid;        /* 1 when the direction is finite and not zero length */
    uint32_t frame;   /* the frame of the capture */
    float sun_dir[3]; /* vertex bank 3 +0x4E0: the disc direction, points from the sun */
} VfogSky;

/* The values of one probe line. */
typedef struct {
    float c[4];
    float e64[4];
    float e121[4];
    float sun[3];
    float sun_colour[3];
    float intensity;
    float floor_value;
    uint64_t hash;
    uint32_t frame;
    float cascade_reach;
    int cascade_count;
    float cascade_split[VFOG_CASCADE_SPLITS];
    VfogMap maps[VFOG_CASCADE_MAX];
    float cascade_uv[VFOG_CASCADE_MAX][2];
    float cascade_depth[VFOG_CASCADE_MAX];
    int cascade_sign[VFOG_CASCADE_MAX];
    int bank5; /* bank 5 was read at the lit draw */
    int bad;   /* the sun shadow was off this frame at the fill (a map with two transforms, or a third map) */
    uint32_t sun_diff;      /* later lit draws in the frame with another sun */
    uint64_t sun_diff_hash; /* the last such draw's first fragment program */
} VfogLog;

/* Why a line is written, at most once for each cause in the run. */
enum {
    VFOG_SAY_BANK3,
    VFOG_SAY_BANK4,
    VFOG_SAY_BANK1,
    VFOG_SAY_MUTE,
    VFOG_SAY_MUTE_OUT,
    VFOG_SAY_MUTE_SIZE,
    VFOG_SAY_TARGET,
    VFOG_SAY_SIZE,
    VFOG_SAY_VIEW,
    VFOG_SAY_SET,
    VFOG_SAY_INVERSE,
    VFOG_SAY_BANK5,
    VFOG_SAY_CASCADE_DUP,
    VFOG_SAY_CASCADE_THIRD,
    VFOG_SAY_SKY_ADDR,
    VFOG_SAY_SKY_SIZE,
    VFOG_SAY_COUNT
};

static struct {
    int frame_valid;
    uint32_t frame;
    int tried;      /* a lit program was seen this frame */
    int captured;   /* a capture passed all checks this frame */
    int have_lit;   /* the capture may still draw the apply this frame */
    int ran_frame;  /* the apply was recorded this frame */
    VfogLit lit;
    VfogSky sky;
    AoPassKey last_pass;
    int pass_count;
    int disabled;   /* a make step failed: the pass is off for the run */
    uint32_t said;  /* one line for each cause */
    VfogLog printed; /* the last printed probe line */
    VfogLog pending; /* the state that starts the next line */
    int log_valid;
    uint32_t log_frame;
    int log_pending;
    int diff_said;
    VfogMap map[VFOG_CASCADE_MAX]; /* the sun shadow maps given to the shader this frame, in first-sight order */
    VfogMap frame_map[VFOG_CASCADE_MAX]; /* the maps the sun shadow passes drew for this frame */
    VfogMap last_map[VFOG_CASCADE_MAX];  /* the last complete set a frame drew, for a frame that missed the capture */
    int cascade_bad;               /* two passes shared a map or a third came: the sun shadow is off this frame */
    uint32_t sun_diff;             /* later lit draws this frame with another sun */
    uint64_t sun_diff_hash;        /* the last such draw's first fragment program */
    uint32_t stat_frames;          /* injected frames in the stats period */
    uint32_t stat_on;              /* injected frames in the stats period with a map (flags not 0) */
    uint32_t stat_off;             /* injected frames in the stats period with flags 0 */
    int stat_view[VFOG_CASCADE_MAX]; /* the last stats line: 1 when the binding is the captured map, 0 the fallback */
    VkSampler sampler;
    VkSampler volume_sampler;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkPipeline pipe;
    VkFormat format;
    VfogImage density[2];
    VfogImage integrated;
    VfogImage shaft;           /* the half-res screen-space shafts, the value in r */
    VkImageLayout shaft_layout; /* the shaft image's current layout */
    uint32_t shaft_scene_w;    /* the scene colour size the shaft image was made for */
    uint32_t shaft_scene_h;
    uint32_t shaft_w;          /* the shaft image's size */
    uint32_t shaft_h;
    VkSampler shaft_sampler;
    VkDescriptorSetLayout dsl_shaft;
    VkPipelineLayout pl_shaft;
    VkPipeline pipe_shaft;
    VkDescriptorSetLayout dsl_shaft_apply;
    VkPipelineLayout pl_shaft_apply;
    VkPipeline pipe_shaft_apply;
    VkFormat shaft_apply_format;
    int shaft_disabled;        /* a shaft make step failed: the shafts are off for the run */
    int shaft_logged;          /* the lit colour format line was written */
    uint32_t cur;          /* the density image this frame writes and reads, frame & 1 */
    uint32_t inject_frames; /* the count of frames that ran the inject */
    int have_history;      /* the current density image holds a previous frame */
    int new_images;        /* the density images were made this frame */
    int clock_started;
    u64 clock_start;
    float prev_m[16];
    float prev_e19[3];
    float prev_far;
    float prev_dir[3];
    int light_on;          /* volumetric_light of this frame */
    int light_debug;       /* volumetric_light_debug_view of this frame, held to [0, 3]: 0 Off, 1 Sun only, 2 Sun shadow,
                              3 Shafts */
    float haze_sigma;      /* the haze's extinction of this frame, 0 while the light is off */
    float shaft_sigma;     /* the shaft medium's density of this frame, 0 while the light is off */
    int cut_valid;
    uint32_t cut_frame;
    VkDescriptorSetLayout dsl_inject;
    VkPipelineLayout pl_inject;
    VkPipeline pipe_inject;
    VkDescriptorSetLayout dsl_integrate;
    VkPipelineLayout pl_integrate;
    VkPipeline pipe_integrate;
} g_vfog = {.format = VK_FORMAT_UNDEFINED};

int vk_vfog_on(void) {
    if (g_vfog.disabled) return 0;
    return __atomic_load_n(&g_settings.volumetric_fog, __ATOMIC_RELAXED) != 0;
}

/* A 32-bit word of the guest's constant banks as a float. */
static float vfog_f32(u64 gva) {
    const u32 word = gmem_r32(gva);
    float value;
    memcpy(&value, &word, sizeof value);
    return value;
}

/* The text of a refusal cause. */
static const char* vfog_say_text(int cause) {
    switch (cause) {
        case VFOG_SAY_BANK3: return "fragment bank 3 is missing or shorter than 2400 bytes";
        case VFOG_SAY_BANK4: return "fragment bank 4 is missing or shorter than 320 bytes";
        case VFOG_SAY_BANK1: return "fragment bank 1 is missing or shorter than 36 bytes";
        case VFOG_SAY_MUTE: return "fragment bank 3 is missing or shorter than 1040 bytes; the fog is not muted";
        case VFOG_SAY_MUTE_OUT: return "no output for the fog bank copy; the fog is not muted";
        case VFOG_SAY_MUTE_SIZE: return "a constant read is larger than fragment bank 3; the fog is not muted";
        case VFOG_SAY_TARGET: return "the lit draw's colour target 0 or depth is missing";
        case VFOG_SAY_SIZE: return "the scene colour and the depth are of different sizes";
        case VFOG_SAY_VIEW: return "a surface view could not be made";
        case VFOG_SAY_SET: return "the descriptor set or its uniform buffer could not be made";
        case VFOG_SAY_INVERSE: return "the previous M has no inverse; the fog history is dropped";
        case VFOG_SAY_BANK5: return "fragment bank 5 is missing or shorter than 128 bytes; the sun shadow is off";
        case VFOG_SAY_CASCADE_DUP:
            return "one sun shadow depth map came with two viewports or depth rules; the sun shadow is off this frame";
        case VFOG_SAY_CASCADE_THIRD: return "a third sun shadow depth map came; the sun shadow is off this frame";
        case VFOG_SAY_SKY_ADDR: return "the sky draw's vertex bank 3 address is 0; the sky direction is not kept";
        case VFOG_SAY_SKY_SIZE:
            return "the sky draw's vertex bank 3 is shorter than 0x4EC bytes; the sky direction is not kept";
        default: return "the cause is not known";
    }
}

/* One line for a cause, the first time only. */
static void vfog_say(int cause) {
    if (cause < 0 || cause >= VFOG_SAY_COUNT) return;
    const uint32_t bit = 1u << (uint32_t)cause;
    if (g_vfog.said & bit) return;
    g_vfog.said |= bit;
    LOG("vfog: %s\n", vfog_say_text(cause));
}

/* A make step failed: one line with the step, the pass is off for the run, and the objects already made are retired. */
static void vfog_make_fail(const char* step) {
    if (g_vfog.disabled) return;
    g_vfog.disabled = 1;
    LOG("vfog: %s; the volumetric fog is off for this run\n", step);
    vk_vfog_free();
}

/* The draw's pass, from the pass census's key (ao_math.h): the same source as the AO and foliage hooks. */
static int vfog_pass(Surf* const* rt, u32 n, const Surf* zt) {
    AoPassKey key = {0};
    key.valid = 1;
    key.kind = 0;
    key.n = n > AO_PASS_TARGETS ? AO_PASS_TARGETS : (int)n;
    key.has_depth = zt != NULL;
    key.depth = zt ? zt->gva : 0;
    for (int i = 0; i < key.n; ++i) key.color[i] = rt && rt[i] ? rt[i]->gva : 0;
    if (ao_pass_changed(&g_vfog.last_pass, &key)) {
        g_vfog.last_pass = key;
        g_vfog.pass_count++;
    }
    return g_vfog.pass_count;
}

/* 1 when one of the four values differs from the logged one by more than VFOG_LOG_DELTA. */
static int vfog_log_changed4(const float* now, const float* was) {
    for (int i = 0; i < 4; ++i)
        if (fabsf(now[i] - was[i]) > VFOG_LOG_DELTA) return 1;
    return 0;
}

/* 1 when one of the four values differs exactly from the captured one. */
static int vfog_differs4(const float* now, const float* was) {
    for (int i = 0; i < 4; ++i)
        if (now[i] != was[i]) return 1;
    return 0;
}

/* 1 when one of the three values differs from the captured one by more than VFOG_LOG_DELTA. */
static int vfog_log_changed3(const float* now, const float* was) {
    for (int i = 0; i < 3; ++i)
        if (fabsf(now[i] - was[i]) > VFOG_LOG_DELTA) return 1;
    return 0;
}

/* Clears every sun shadow record, the last complete set too; called at a renderer reset. */
static void vfog_maps_clear(void) {
    memset(g_vfog.frame_map, 0, sizeof g_vfog.frame_map);
    memset(g_vfog.map, 0, sizeof g_vfog.map);
    memset(g_vfog.last_map, 0, sizeof g_vfog.last_map);
    g_vfog.cascade_bad = 0;
    g_vfog.sun_diff = 0;
    g_vfog.sun_diff_hash = 0;
}

/* Ends a frame's sun shadow maps: each slot that the frame drew becomes that slot's last map, then the frame's
   records and counts are cleared. A frame with a bad capture keeps the older last set. */
static void vfog_maps_end_frame(void) {
    if (!g_vfog.cascade_bad) {
        for (int i = 0; i < VFOG_CASCADE_MAX; ++i)
            if (g_vfog.frame_map[i].valid) g_vfog.last_map[i] = g_vfog.frame_map[i];
    }
    memset(g_vfog.frame_map, 0, sizeof g_vfog.frame_map);
    memset(g_vfog.map, 0, sizeof g_vfog.map);
    g_vfog.cascade_bad = 0;
    g_vfog.sun_diff = 0;
    g_vfog.sun_diff_hash = 0;
}

/* The maps given to the shader this frame: the frame's own capture, with a slot that this frame did not draw filled
   from the last complete set. The game's map stays valid when its pass came after the lit draw or not at all. */
static void vfog_maps_select(void) {
    memcpy(g_vfog.map, g_vfog.frame_map, sizeof g_vfog.map);
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        if (g_vfog.map[i].valid || !g_vfog.last_map[i].valid) continue;
        int dup = 0;
        for (int j = 0; j < VFOG_CASCADE_MAX; ++j)
            if (g_vfog.map[j].valid && g_vfog.map[j].gva == g_vfog.last_map[i].gva) {
                dup = 1;
                break;
            }
        if (!dup) g_vfog.map[i] = g_vfog.last_map[i];
    }
}

/* One sun shadow pass's depth map as the pass draws it: the surface, its sizes, the pass viewport and the depth rule. */
static VfogMap vfog_map_from_pass(const GpuChannel* ch, const Surf* zt, int pass, uint64_t hash) {
    VfogMap map;
    memset(&map, 0, sizeof map);
    map.valid = 1;
    map.gva = zt->gva;
    /* the shader samples the host image, so the fold uses the host size (sw, sh); gw and gh keep the guest size */
    map.w = zt->sw;
    map.h = zt->sh;
    map.gw = zt->w;
    map.gh = zt->h;
    map.fmt = zt->f.vk;
    map.pass = pass;
    map.hash = hash;
    map.zero_to_one = (int)(ch->r3d[0x35F] & 1);
    /* as vk_render_viewport gives the pass's Vulkan viewport (render.c): the x and y transform maps the clip to the
       map texel, and zero to one leaves the translated z alone while minus one to one halves z + 1 first */
    const VkViewport v = vk_render_viewport(ch->r3d);
    map.viewport[0] = v.x;
    map.viewport[1] = v.y;
    map.viewport[2] = v.width;
    map.viewport[3] = v.height;
    if (map.zero_to_one) {
        map.depth_translate = v.minDepth;
        map.depth_scale = v.maxDepth - v.minDepth;
    } else {
        map.depth_translate = (v.minDepth + v.maxDepth) * 0.5f;
        map.depth_scale = (v.maxDepth - v.minDepth) * 0.5f;
    }
    return map;
}

/* 1 when two draws put the same transform on one map: the same sizes, viewport and depth rule. */
static int vfog_map_same_transform(const VfogMap* a, const VfogMap* b) {
    return a->w == b->w && a->h == b->h && a->zero_to_one == b->zero_to_one &&
           memcmp(a->viewport, b->viewport, sizeof a->viewport) == 0 && a->depth_translate == b->depth_translate &&
           a->depth_scale == b->depth_scale;
}

/* Captures one sun shadow pass's depth map, in the order of first sight this frame. The game draws one map with both
   shadow programs, and a pass split can cut its draws: a repeated map with the same transform keeps its first record.
   A repeated map with another transform (the map holds two cascades) or a third distinct map turns the sun shadow off
   for this frame, with one line. */
static void vfog_map_capture(GpuChannel* ch, Surf* zt, int pass, uint64_t hash) {
    if (!ch || !zt) return;
    const VfogMap map = vfog_map_from_pass(ch, zt, pass, hash);
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        if (!g_vfog.frame_map[i].valid || g_vfog.frame_map[i].gva != zt->gva) continue;
        if (!vfog_map_same_transform(&g_vfog.frame_map[i], &map)) {
            g_vfog.cascade_bad = 1;
            vfog_say(VFOG_SAY_CASCADE_DUP);
        }
        return;
    }
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        if (g_vfog.frame_map[i].valid) continue;
        g_vfog.frame_map[i] = map;
        return;
    }
    g_vfog.cascade_bad = 1;
    vfog_say(VFOG_SAY_CASCADE_THIRD);
}

/* Cascade i's matrix with its map's depth rule and viewport folded in, and the compare sign from the sun. 1 when the
   bank 5 matrix and the map are there; 0 and no change otherwise. */
static int vfog_cascade_matrix(const VfogLit* lit, int i, float out[16], int* sign) {
    if (!lit || !out || !sign) return 0;
    *sign = 0;
    if (i < 0 || i >= VFOG_CASCADE_MAX || !lit->cascade_ok) return 0;
    const VfogMap* map = &g_vfog.map[i];
    if (!map->valid) return 0;
    if (!vfog_cascade_fold(lit->cascade_m[i], map->viewport, map->w, map->h, map->depth_translate,
                           map->depth_scale, out))
        return 0;
    *sign = vfog_cascade_depth_sign(out, lit->e19, lit->sun_dir);
    return 1;
}

/* Fills a probe line from a capture, with the frame that started it. */
static void vfog_log_fill(VfogLog* out, const VfogLit* lit) {
    memcpy(out->c, lit->c, sizeof out->c);
    memcpy(out->e64, lit->e64, sizeof out->e64);
    memcpy(out->e121, lit->e121, sizeof out->e121);
    memcpy(out->sun, lit->sun_dir, sizeof out->sun);
    memcpy(out->sun_colour, lit->sun_colour, sizeof out->sun_colour);
    out->intensity = lit->sun_intensity;
    out->floor_value = lit->floor_value;
    out->hash = lit->hash;
    out->frame = g_vk_present;
    out->cascade_reach = lit->cascade_reach;
    out->cascade_count = lit->cascade_count;
    memcpy(out->cascade_split, lit->cascade_split, sizeof out->cascade_split);
    out->bank5 = lit->cascade_ok;
    out->bad = g_vfog.cascade_bad;
    memcpy(out->maps, g_vfog.map, sizeof out->maps);
    out->sun_diff = g_vfog.sun_diff;
    out->sun_diff_hash = g_vfog.sun_diff_hash;
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        out->cascade_sign[i] = 0;
        out->cascade_uv[i][0] = 0.0f;
        out->cascade_uv[i][1] = 0.0f;
        out->cascade_depth[i] = 0.0f;
        float m[16];
        if (!vfog_cascade_matrix(lit, i, m, &out->cascade_sign[i])) continue;
        float uv[2], depth;
        if (!vfog_cascade_project(m, lit->e19, uv, &depth)) continue;
        out->cascade_uv[i][0] = uv[0];
        out->cascade_uv[i][1] = uv[1];
        out->cascade_depth[i] = depth;
    }
}

/* The probe line, at the first valid capture and then when C, e64 or the floor moved by more than the delta from the
   last printed line, at most one line in VFOG_LOG_FRAMES frames. The line prints the values that started it, with the
   capture hash and the frame, so a flip between two states shows as alternating lines. The sun and e121 are printed but
   do not start a line: they move slowly. */
static void vfog_probe(void) {
    const VfogLit* lit = &g_vfog.lit;
    if (!g_vfog.log_pending) {
        int changed = !g_vfog.log_valid;
        if (!changed) {
            changed = vfog_log_changed4(lit->c, g_vfog.printed.c) ||
                      vfog_log_changed4(lit->e64, g_vfog.printed.e64) ||
                      fabsf(lit->floor_value - g_vfog.printed.floor_value) > VFOG_LOG_DELTA;
        }
        if (!changed) return;
        vfog_log_fill(&g_vfog.pending, lit);
        g_vfog.log_pending = 1;
    }
    if (g_vfog.log_valid && g_vk_present - g_vfog.log_frame < VFOG_LOG_FRAMES) return;
    g_vfog.printed = g_vfog.pending;
    g_vfog.log_pending = 0;
    g_vfog.log_valid = 1;
    g_vfog.log_frame = g_vk_present;
    LOG("vfog: hash=%016llx frame=%u C=(%g,%g,%g,%g) e64=(%g,%g,%g,%g) e121=(%g,%g,%g,%g) "
        "sun=(%g,%g,%g)x%g colour=(%g,%g,%g) floor=%g\n",
        (unsigned long long)g_vfog.printed.hash, g_vfog.printed.frame, (double)g_vfog.printed.c[0],
        (double)g_vfog.printed.c[1], (double)g_vfog.printed.c[2], (double)g_vfog.printed.c[3],
        (double)g_vfog.printed.e64[0], (double)g_vfog.printed.e64[1], (double)g_vfog.printed.e64[2],
        (double)g_vfog.printed.e64[3], (double)g_vfog.printed.e121[0], (double)g_vfog.printed.e121[1],
        (double)g_vfog.printed.e121[2], (double)g_vfog.printed.e121[3], (double)g_vfog.printed.sun[0],
        (double)g_vfog.printed.sun[1], (double)g_vfog.printed.sun[2], (double)g_vfog.printed.intensity,
        (double)g_vfog.printed.sun_colour[0], (double)g_vfog.printed.sun_colour[1],
        (double)g_vfog.printed.sun_colour[2], (double)g_vfog.printed.floor_value);
    {
        const VfogLog* p = &g_vfog.printed;
        const int nmaps = (p->maps[0].valid ? 1 : 0) + (p->maps[1].valid ? 1 : 0);
        LOG("vfog: cascades count=%d bank5=%d bad=%d reach=%g splits=(%g,%g,%g) maps=%d m0=(%llx %ux%u host %ux%u fmt=%d) "
            "m1=(%llx %ux%u host %ux%u fmt=%d) v0=(%g,%g,%g,%g) v1=(%g,%g,%g,%g) c0=(uv %g,%g depth %g sign %d) "
            "c1=(uv %g,%g depth %g sign %d) sun_diff=%u last=%016llx\n",
            p->cascade_count, p->bank5, p->bad, (double)p->cascade_reach, (double)p->cascade_split[0],
            (double)p->cascade_split[1], (double)p->cascade_split[2], nmaps,
            (unsigned long long)p->maps[0].gva, p->maps[0].gw, p->maps[0].gh, p->maps[0].w, p->maps[0].h,
            (int)p->maps[0].fmt,
            (unsigned long long)p->maps[1].gva, p->maps[1].gw, p->maps[1].gh, p->maps[1].w, p->maps[1].h,
            (int)p->maps[1].fmt,
            (double)p->maps[0].viewport[0], (double)p->maps[0].viewport[1], (double)p->maps[0].viewport[2],
            (double)p->maps[0].viewport[3], (double)p->maps[1].viewport[0], (double)p->maps[1].viewport[1],
            (double)p->maps[1].viewport[2], (double)p->maps[1].viewport[3], (double)p->cascade_uv[0][0],
            (double)p->cascade_uv[0][1], (double)p->cascade_depth[0], p->cascade_sign[0],
            (double)p->cascade_uv[1][0], (double)p->cascade_uv[1][1], (double)p->cascade_depth[1],
            p->cascade_sign[1], p->sun_diff, (unsigned long long)p->sun_diff_hash);
    }
}

/* One line, once in the run, when a later lighting draw of the same frame has another C or e64. It also counts the
   later lit draws whose sun direction differs from the captured one, for the probe. */
static void vfog_compare_draw(GpuChannel* ch, uint64_t hash) {
    if (!ch) return;
    const u64 bank3 = ch->cbind[ST_FS][3];
    const u32 size3 = ch->cbind_size[ST_FS][3];
    if (!bank3 || !vfog_bank3_mute_ok(size3)) return;
    if (vfog_bank3_capture_ok(size3)) {
        float sun[3];
        for (int i = 0; i < 3; ++i) sun[i] = vfog_f32(bank3 + VFOG_SUN_DIR_OFFSET + 4u * (u64)i);
        if (vfog_log_changed3(sun, g_vfog.lit.sun_dir)) {
            g_vfog.sun_diff++;
            g_vfog.sun_diff_hash = hash;
            if (g_vfog.log_pending && g_vfog.pending.frame == g_vk_present) {
                g_vfog.pending.sun_diff++;
                g_vfog.pending.sun_diff_hash = hash;
            }
        }
    }
    if (g_vfog.diff_said) return;
    float c[4], e64[4];
    for (int i = 0; i < 4; ++i) {
        c[i] = vfog_f32(bank3 + VFOG_C_OFFSET + 4u * (u64)i);
        e64[i] = vfog_f32(bank3 + VFOG_E64_OFFSET + 4u * (u64)i);
    }
    if (!vfog_differs4(c, g_vfog.lit.c) && !vfog_differs4(e64, g_vfog.lit.e64)) return;
    g_vfog.diff_said = 1;
    LOG("vfog: lighting draws of one frame have different fog constants\n");
}

/* Captures the sky draw's disc direction from its vertex bank 3 +0x4E0. A missing or short bank writes its reason,
   once for each cause, and keeps no value. */
static void vfog_sky_capture(GpuChannel* ch) {
    if (!ch) {
        g_vfog.sky.valid = 0;
        return;
    }
    const u64 bank3 = ch->cbind[ST_VS][3];
    const u32 size3 = ch->cbind_size[ST_VS][3];
    if (!bank3 || size3 < VFOG_SKY_BANK3_MIN) {
        vfog_say(!bank3 ? VFOG_SAY_SKY_ADDR : VFOG_SAY_SKY_SIZE);
        memset(&g_vfog.sky, 0, sizeof g_vfog.sky);
        return;
    }
    VfogSky sky;
    memset(&sky, 0, sizeof sky);
    for (int i = 0; i < 3; ++i) sky.sun_dir[i] = vfog_f32(bank3 + VFOG_SKY_DISC_DIR_OFFSET + 4u * (u64)i);
    sky.valid = vfog_shaft_dir_valid(sky.sun_dir);
    sky.frame = g_vk_present;
    g_vfog.sky = sky;
}

/* Captures the lit draw's inputs from its fragment banks 3, 4 and 1. A missing or short bank keeps the pass out of
   this frame and writes its reason, once for each cause. */
static void vfog_capture(GpuChannel* ch, const VkSh* fs0, Surf* const* rt, u32 n, Surf* zt, int pass) {
    g_vfog.captured = 0;
    g_vfog.have_lit = 0;
    Surf* scene = (rt && n) ? rt[0] : NULL;
    if (!scene || !zt || !ch || !fs0) {
        vfog_say(VFOG_SAY_TARGET);
        return;
    }
    const u64 bank3 = ch->cbind[ST_FS][3];
    const u64 bank4 = ch->cbind[ST_FS][4];
    const u64 bank1 = ch->cbind[ST_FS][1];
    const u32 size3 = ch->cbind_size[ST_FS][3];
    const u32 size4 = ch->cbind_size[ST_FS][4];
    const u32 size1 = ch->cbind_size[ST_FS][1];
    if (!bank3 || !vfog_bank3_capture_ok(size3)) {
        vfog_say(VFOG_SAY_BANK3);
        return;
    }
    if (!bank4 || !vfog_bank4_capture_ok(size4)) {
        vfog_say(VFOG_SAY_BANK4);
        return;
    }
    if (!bank1 || !vfog_bank1_capture_ok(size1)) {
        vfog_say(VFOG_SAY_BANK1);
        return;
    }
    VfogLit lit;
    memset(&lit, 0, sizeof lit);
    for (int i = 0; i < 4; ++i) {
        lit.c[i] = vfog_f32(bank3 + VFOG_C_OFFSET + 4u * (u64)i);
        lit.e64[i] = vfog_f32(bank3 + VFOG_E64_OFFSET + 4u * (u64)i);
        lit.e121[i] = vfog_f32(bank3 + VFOG_E121_OFFSET + 4u * (u64)i);
        lit.e19[i] = vfog_f32(bank4 + VFOG_E19_OFFSET + 4u * (u64)i);
    }
    for (int i = 0; i < 3; ++i) {
        lit.sun_dir[i] = vfog_f32(bank3 + VFOG_SUN_DIR_OFFSET + 4u * (u64)i);
        lit.sun_colour[i] = vfog_f32(bank3 + VFOG_SUN_COLOUR_OFFSET + 4u * (u64)i);
    }
    lit.sun_intensity = vfog_f32(bank3 + VFOG_SUN_INTENSITY_OFFSET);
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row)
            lit.m[4 * col + row] = vfog_f32(bank4 + VFOG_M_OFFSET + 16u * (u64)col + 4u * (u64)row);
    lit.cascade_reach = vfog_f32(bank3 + VFOG_CASCADE_REACH_OFFSET);
    const float count_f = vfog_f32(bank3 + VFOG_CASCADE_COUNT_OFFSET);
    lit.cascade_count = isfinite(count_f) && count_f >= 0.0f && count_f < 1e6f ? (int)count_f : 0;
    lit.cascade_split[0] = vfog_f32(bank3 + VFOG_CASCADE_SPLIT0_OFFSET);
    lit.cascade_split[1] = vfog_f32(bank3 + VFOG_CASCADE_SPLIT1_OFFSET);
    lit.cascade_split[2] = vfog_f32(bank3 + VFOG_CASCADE_SPLIT2_OFFSET);
    const u64 bank5 = ch->cbind[ST_FS][5];
    const u32 size5 = ch->cbind_size[ST_FS][5];
    if (!bank5 || !vfog_bank5_capture_ok(size5)) {
        vfog_say(VFOG_SAY_BANK5);
        lit.cascade_ok = 0;
    } else {
        for (int i = 0; i < VFOG_CASCADE_MAX; ++i)
            for (int col = 0; col < 4; ++col)
                for (int row = 0; row < 4; ++row)
                    lit.cascade_m[i][4 * col + row] =
                        vfog_f32(bank5 + (u64)VFOG_CASCADE_M_STRIDE * (u64)i + 16u * (u64)col + 4u * (u64)row);
        lit.cascade_ok = 1;
    }
    lit.floor_value = vfog_f32(bank1 + VFOG_FLOOR_OFFSET);
    const VkViewport v = vk_render_viewport(ch->r3d);
    lit.viewport[0] = v.x;
    lit.viewport[1] = v.y;
    lit.viewport[2] = v.width;
    lit.viewport[3] = v.height;
    lit.scene_gva = scene->gva;
    lit.depth_gva = zt->gva;
    lit.pass = pass;
    lit.hash = fs0->hash;
    g_vfog.lit = lit;
    g_vfog.captured = 1;
    g_vfog.have_lit = 1;
    vfog_maps_select();
    vfog_probe();
}

static VkDescriptorSetLayout vfog_dsl_make(void) {
    VkDescriptorSetLayoutBinding b[VFOG_BINDINGS];
    for (u32 i = 0; i < VFOG_BINDINGS; ++i)
        b[i] = (VkDescriptorSetLayoutBinding){
            i, i == VFOG_SCENE_BINDING ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                       : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = VFOG_BINDINGS,
                                          .pBindings = b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &dsl))) return VK_NULL_HANDLE;
    return dsl;
}

static VkPipelineLayout vfog_pl_make(VkDescriptorSetLayout dsl) {
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(VfogPush)};
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &dsl,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &pl))) return VK_NULL_HANDLE;
    return pl;
}

/* Drops one volume image and its view after the frames in flight. */
static void vfog_image_drop(VfogImage* image) {
    if (!image) return;
    if (image->view) vk_defer_image(VK_NULL_HANDLE, VK_NULL_HANDLE, image->view, VK_NULL_HANDLE);
    if (image->img) vk_defer_image(image->img, image->mem, VK_NULL_HANDLE, VK_NULL_HANDLE);
    *image = (VfogImage){0};
}

/* Makes one 160 x 90 x 64 RGBA16F volume and its 3D view. 0 and one line when the image or its view could not be
   made; image_step and view_step name the failure. */
static int vfog_image_make(VfogImage* image, const char* image_step, const char* view_step) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_3D,
                            .format = VFOG_VOLUME_FORMAT,
                            .extent = {VFOG_GRID_X, VFOG_GRID_Y, VFOG_SLICES},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (!vk_image_create(&ii, &image->img, &image->mem)) {
        *image = (VfogImage){0};
        vfog_make_fail(image_step);
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = image->img,
                                .viewType = VK_IMAGE_VIEW_TYPE_3D,
                                .format = VFOG_VOLUME_FORMAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vi, NULL, &image->view))) {
        vfog_image_drop(image);
        vfog_make_fail(view_step);
        return 0;
    }
    return 1;
}

/* The two density volumes and the integrated volume, made on demand. 0 when the format has no storage and sampled
   support, or an image or its 3D view could not be made: one line, and the pass is off for the run. */
static int vfog_image_ensure(void) {
    if (g_vfog.disabled) return 0;
    if (g_vfog.density[0].img && g_vfog.density[1].img && g_vfog.integrated.img) return 1;
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VFOG_VOLUME_FORMAT, &props);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((props.optimalTilingFeatures & need) != need) {
        vfog_make_fail("the 3D RGBA16F format has no storage and sampled support");
        return 0;
    }
    const int had_density = g_vfog.density[0].img && g_vfog.density[1].img;
    if (!g_vfog.density[0].img &&
        !vfog_image_make(&g_vfog.density[0], "the first density volume image could not be made",
                         "the first density volume view could not be made"))
        return 0;
    if (!g_vfog.density[1].img &&
        !vfog_image_make(&g_vfog.density[1], "the second density volume image could not be made",
                         "the second density volume view could not be made"))
        return 0;
    if (!had_density) g_vfog.new_images = 1;
    if (!g_vfog.integrated.img &&
        !vfog_image_make(&g_vfog.integrated, "the integrated volume image could not be made",
                         "the integrated volume view could not be made"))
        return 0;
    return 1;
}

/* The inject's set layout: the scene uniform, the density volume as a storage image, the history as a sampled image,
   and the two sun shadow maps as sampled images. */
static VkDescriptorSetLayout vfog_inject_dsl_make(void) {
    const VkDescriptorSetLayoutBinding b[VFOG_INJECT_BINDINGS] = {
        {VFOG_INJECT_SCENE_BINDING, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {VFOG_INJECT_VOLUME_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {VFOG_INJECT_HISTORY_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
         NULL},
        {VFOG_INJECT_CASCADE0_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
         NULL},
        {VFOG_INJECT_CASCADE1_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT,
         NULL}};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = VFOG_INJECT_BINDINGS,
                                          .pBindings = b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &dsl))) return VK_NULL_HANDLE;
    return dsl;
}

static VkPipelineLayout vfog_inject_pl_make(VkDescriptorSetLayout dsl) {
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &dsl};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &pl))) return VK_NULL_HANDLE;
    return pl;
}

/* A compute pipeline from one generated program on a pipeline layout. NULL when the module or the pipeline cannot be
   made. */
static VkPipeline vfog_compute_pipe_make(const u32* spv, u64 spv_size, VkPipelineLayout pl) {
    VkShaderModule module = vk_module_spv(spv, (size_t)(spv_size / 4));
    if (!module) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                .module = module,
                                                .pName = "main"},
                                      .layout = pl};
    VkPipeline pipe = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &pipe))) pipe = VK_NULL_HANDLE;
    vkDestroyShaderModule(g_vk.dev, module, NULL);
    return pipe;
}

static VkPipeline vfog_inject_pipe_make(VkPipelineLayout pl) {
    return vfog_compute_pipe_make(vfog_inject_spv, vfog_inject_spv_size, pl);
}

/* The inject's set layout, pipeline layout and pipeline, made on demand. 0 when one cannot be made, with one line and
   the pass off for the run. */
static int vfog_inject_objects(void) {
    if (g_vfog.disabled) return 0;
    if (!g_vfog.dsl_inject && !(g_vfog.dsl_inject = vfog_inject_dsl_make())) {
        vfog_make_fail("the inject descriptor set layout could not be made");
        return 0;
    }
    if (!g_vfog.pl_inject && !(g_vfog.pl_inject = vfog_inject_pl_make(g_vfog.dsl_inject))) {
        vfog_make_fail("the inject pipeline layout could not be made");
        return 0;
    }
    if (!g_vfog.pipe_inject && !(g_vfog.pipe_inject = vfog_inject_pipe_make(g_vfog.pl_inject))) {
        vfog_make_fail("the inject pipeline could not be made");
        return 0;
    }
    return 1;
}

/* The integrate's set layout: the density volume as a sampled image and the integrated volume as a storage image. */
static VkDescriptorSetLayout vfog_integrate_dsl_make(void) {
    const VkDescriptorSetLayoutBinding b[VFOG_INTEGRATE_BINDINGS] = {
        {VFOG_INTEGRATE_DENSITY_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {VFOG_INTEGRATE_VOLUME_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = VFOG_INTEGRATE_BINDINGS,
                                          .pBindings = b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &dsl))) return VK_NULL_HANDLE;
    return dsl;
}

static VkPipelineLayout vfog_integrate_pl_make(VkDescriptorSetLayout dsl) {
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VfogRange)};
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &dsl,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &pl))) return VK_NULL_HANDLE;
    return pl;
}

static VkPipeline vfog_integrate_pipe_make(VkPipelineLayout pl) {
    return vfog_compute_pipe_make(vfog_integrate_spv, vfog_integrate_spv_size, pl);
}

/* The integrate's set layout, pipeline layout and pipeline, made on demand. 0 when one cannot be made, with one line
   and the pass off for the run. */
static int vfog_integrate_objects(void) {
    if (g_vfog.disabled) return 0;
    if (!g_vfog.dsl_integrate && !(g_vfog.dsl_integrate = vfog_integrate_dsl_make())) {
        vfog_make_fail("the integrate descriptor set layout could not be made");
        return 0;
    }
    if (!g_vfog.pl_integrate && !(g_vfog.pl_integrate = vfog_integrate_pl_make(g_vfog.dsl_integrate))) {
        vfog_make_fail("the integrate pipeline layout could not be made");
        return 0;
    }
    if (!g_vfog.pipe_integrate && !(g_vfog.pipe_integrate = vfog_integrate_pipe_make(g_vfog.pl_integrate))) {
        vfog_make_fail("the integrate pipeline could not be made");
        return 0;
    }
    return 1;
}

/* A full-screen fragment pass into the scene colour. The shader outputs (S, T): the blend writes S + scene * T (source
   ONE, destination SRC_ALPHA), so the sky's S = 0 and T = 1 keep the scene and the alpha stays (source ZERO,
   destination ONE). NULL when a module or the pipeline cannot be made. */
static VkPipeline vfog_pipe_make(VkFormat fmt, const u32* fs_spv, u64 fs_spv_size, VkPipelineLayout pl) {
    VkPipelineShaderStageCreateInfo st[2] = {{.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_VERTEX_BIT,
                                              .pName = "main"},
                                             {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                              .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
                                              .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.blendEnable = VK_TRUE,
                                              .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
                                              .dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
                                              .colorBlendOp = VK_BLEND_OP_ADD,
                                              .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
                                              .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                              .alphaBlendOp = VK_BLEND_OP_ADD,
                                              .colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1,
                                              .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &ri,
                                       .stageCount = 2,
                                       .pStages = st,
                                       .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vp,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pColorBlendState = &cb,
                                       .pDynamicState = &ds,
                                       .layout = pl};
    VkShaderModule vs = vk_module_spv(post_vs_spv, (size_t)(post_vs_spv_size / 4));
    VkShaderModule fs = vk_module_spv(fs_spv, (size_t)(fs_spv_size / 4));
    st[0].module = vs;
    st[1].module = fs;
    VkPipeline pipe = VK_NULL_HANDLE;
    if (vs && fs && !VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &pipe)))
        pipe = VK_NULL_HANDLE;
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    return pipe;
}

/* A pipeline that a recorded frame may still use: destroyed after the frames in flight, as the renderer defers its
   images. */
static void vfog_pipeline_destroy(void* arg) {
    VkPipeline pipe = *(const VkPipeline*)arg;
    free(arg);
    if (pipe) vkDestroyPipeline(g_vk.dev, pipe, NULL);
}
static void vfog_pipeline_retire(VkPipeline pipe) {
    if (!pipe) return;
    VkPipeline* hold = malloc(sizeof *hold);
    if (!hold) {
        vkDestroyPipeline(g_vk.dev, pipe, NULL);
        return;
    }
    *hold = pipe;
    vk_defer_call(vfog_pipeline_destroy, hold);
}

/* One sampler of the pass: nearest for the depth, linear for the density volume. 0 when it cannot be made. */
static int vfog_sampler_make(VkSampler* out, VkFilter filter) {
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .magFilter = filter,
                               .minFilter = filter,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .minLod = 0.0f,
                               .maxLod = 0.0f};
    *out = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, out))) *out = VK_NULL_HANDLE;
    return *out ? 1 : 0;
}

/* The samplers, the set layout, the pipeline layout and the pipeline of the scene format, made on demand. 0 when one
   cannot be made, with one line and the pass off for the run. */
static int vfog_objects(VkFormat fmt) {
    if (g_vfog.disabled) return 0;
    if (!g_vfog.sampler && !vfog_sampler_make(&g_vfog.sampler, VK_FILTER_NEAREST)) {
        vfog_make_fail("the depth sampler could not be made");
        return 0;
    }
    if (!g_vfog.volume_sampler && !vfog_sampler_make(&g_vfog.volume_sampler, VK_FILTER_LINEAR)) {
        vfog_make_fail("the density volume sampler could not be made");
        return 0;
    }
    if (!g_vfog.dsl && !(g_vfog.dsl = vfog_dsl_make())) {
        vfog_make_fail("the descriptor set layout could not be made");
        return 0;
    }
    if (!g_vfog.pl && !(g_vfog.pl = vfog_pl_make(g_vfog.dsl))) {
        vfog_make_fail("the pipeline layout could not be made");
        return 0;
    }
    if (g_vfog.pipe && g_vfog.format == fmt) return 1;
    VkPipeline pipe = vfog_pipe_make(fmt, vfog_apply_spv, vfog_apply_spv_size, g_vfog.pl);
    if (!pipe) {
        vfog_make_fail("the pipeline could not be made");
        return 0;
    }
    vfog_pipeline_retire(g_vfog.pipe);
    g_vfog.pipe = pipe;
    g_vfog.format = fmt;
    return 1;
}

/* Writes a uniform buffer range at an offset into a fresh set. */
static void vfog_set_write_ubo(VkDescriptorSet set, u32 binding, VkBuffer buf, u64 offset, u64 size) {
    VkDescriptorBufferInfo bi = {buf, offset, size};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = set,
                               .dstBinding = binding,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                               .pBufferInfo = &bi};
    vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
}

/* Writes a sampled image binding of a fresh set in the given layout. */
static void vfog_set_write_sampled(VkDescriptorSet set, u32 binding, VkSampler sampler, VkImageView view,
                                   VkImageLayout layout) {
    VkDescriptorImageInfo di = {sampler, view, layout};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = set,
                               .dstBinding = binding,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &di};
    vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
}

/* Writes the density volume as a storage image of a fresh set, in GENERAL. */
static void vfog_set_write_storage(VkDescriptorSet set, u32 binding, VkImageView view) {
    VkDescriptorImageInfo di = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = set,
                               .dstBinding = binding,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                               .pImageInfo = &di};
    vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
}

/* Drops the screen-space shaft pipelines and the half-res image with its view. The set layouts, the pipeline layouts
   and the sampler do not depend on the scene and stay. */
static void vfog_shaft_free(void) {
    vfog_pipeline_retire(g_vfog.pipe_shaft);
    vfog_pipeline_retire(g_vfog.pipe_shaft_apply);
    g_vfog.pipe_shaft = VK_NULL_HANDLE;
    g_vfog.pipe_shaft_apply = VK_NULL_HANDLE;
    g_vfog.shaft_apply_format = VK_FORMAT_UNDEFINED;
    vfog_image_drop(&g_vfog.shaft);
    g_vfog.shaft_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    g_vfog.shaft_scene_w = 0;
    g_vfog.shaft_scene_h = 0;
    g_vfog.shaft_w = 0;
    g_vfog.shaft_h = 0;
}

/* A shaft make step failed: one line with the step, and the shafts are off for the run. */
static void vfog_shaft_fail(const char* step) {
    if (g_vfog.shaft_disabled) return;
    g_vfog.shaft_disabled = 1;
    LOG("vfog: shafts: %s; the screen-space shafts are off for this run\n", step);
    vfog_shaft_free();
}

/* The tinted sun colour used by the P1 shaft medium and by the screen-space shafts: vfog_tint of the sun colour with the
   shaft saturation and a neutral contrast. */
static void vfog_shaft_tint(float saturation, float out[3]) {
    vfog_tint(g_vfog.lit.sun_colour, saturation, 0.0f, 1.0f, out);
}

/* The shaft compute set layout: the depth as a sampled image and the half-res shafts as a storage image. */
static VkDescriptorSetLayout vfog_shaft_dsl_make(void) {
    const VkDescriptorSetLayoutBinding b[VFOG_SHAFT_BINDINGS] = {
        {VFOG_SHAFT_DEPTH_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {VFOG_SHAFT_OUT_BINDING, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = VFOG_SHAFT_BINDINGS,
                                          .pBindings = b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &dsl))) return VK_NULL_HANDLE;
    return dsl;
}

static VkPipelineLayout vfog_shaft_pl_make(VkDescriptorSetLayout dsl) {
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(VfogShaftPush)};
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &dsl,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &pl))) return VK_NULL_HANDLE;
    return pl;
}

/* The shaft composite set layout: the half-res shafts as a sampled image. */
static VkDescriptorSetLayout vfog_shaft_apply_dsl_make(void) {
    const VkDescriptorSetLayoutBinding b[VFOG_SHAFT_APPLY_BINDINGS] = {
        {VFOG_SHAFT_APPLY_BINDING, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                          .bindingCount = VFOG_SHAFT_APPLY_BINDINGS,
                                          .pBindings = b};
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &dsl))) return VK_NULL_HANDLE;
    return dsl;
}

static VkPipelineLayout vfog_shaft_apply_pl_make(VkDescriptorSetLayout dsl) {
    VkPushConstantRange range = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(VfogShaftApplyPush)};
    VkPipelineLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                     .setLayoutCount = 1,
                                     .pSetLayouts = &dsl,
                                     .pushConstantRangeCount = 1,
                                     .pPushConstantRanges = &range};
    VkPipelineLayout pl = VK_NULL_HANDLE;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &ci, NULL, &pl))) return VK_NULL_HANDLE;
    return pl;
}

/* The shaft sampler, set layouts, pipeline layouts and pipelines, made on demand. 0 when one cannot be made, with one
   line and the shafts off for the run. */
static int vfog_shaft_objects(VkFormat fmt) {
    if (g_vfog.shaft_disabled) return 0;
    if (!g_vfog.shaft_sampler && !vfog_sampler_make(&g_vfog.shaft_sampler, VK_FILTER_LINEAR)) {
        vfog_shaft_fail("the shaft sampler could not be made");
        return 0;
    }
    if (!g_vfog.dsl_shaft && !(g_vfog.dsl_shaft = vfog_shaft_dsl_make())) {
        vfog_shaft_fail("the shaft descriptor set layout could not be made");
        return 0;
    }
    if (!g_vfog.pl_shaft && !(g_vfog.pl_shaft = vfog_shaft_pl_make(g_vfog.dsl_shaft))) {
        vfog_shaft_fail("the shaft pipeline layout could not be made");
        return 0;
    }
    if (!g_vfog.pipe_shaft &&
        !(g_vfog.pipe_shaft = vfog_compute_pipe_make(vfog_shaft_spv, vfog_shaft_spv_size, g_vfog.pl_shaft))) {
        vfog_shaft_fail("the shaft pipeline could not be made");
        return 0;
    }
    if (!g_vfog.dsl_shaft_apply && !(g_vfog.dsl_shaft_apply = vfog_shaft_apply_dsl_make())) {
        vfog_shaft_fail("the shaft composite descriptor set layout could not be made");
        return 0;
    }
    if (!g_vfog.pl_shaft_apply && !(g_vfog.pl_shaft_apply = vfog_shaft_apply_pl_make(g_vfog.dsl_shaft_apply))) {
        vfog_shaft_fail("the shaft composite pipeline layout could not be made");
        return 0;
    }
    if (g_vfog.pipe_shaft_apply && g_vfog.shaft_apply_format == fmt) return 1;
    VkPipeline pipe = vfog_pipe_make(fmt, vfog_shaft_apply_spv, vfog_shaft_apply_spv_size, g_vfog.pl_shaft_apply);
    if (!pipe) {
        vfog_shaft_fail("the shaft composite pipeline could not be made");
        return 0;
    }
    vfog_pipeline_retire(g_vfog.pipe_shaft_apply);
    g_vfog.pipe_shaft_apply = pipe;
    g_vfog.shaft_apply_format = fmt;
    return 1;
}

/* Makes one half-res RGBA16F shaft image and its 2D view. 0 and one line when the image or its view could not be made;
   image_step and view_step name the failure. */
static int vfog_shaft_image_make(u32 scene_w, u32 scene_h, const char* image_step, const char* view_step) {
    const u32 w = (scene_w + 1u) / 2u;
    const u32 h = (scene_h + 1u) / 2u;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = VFOG_SHAFT_FORMAT,
                            .extent = {w, h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    if (!vk_image_create(&ii, &g_vfog.shaft.img, &g_vfog.shaft.mem)) {
        g_vfog.shaft = (VfogImage){0};
        vfog_shaft_fail(image_step);
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = g_vfog.shaft.img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = VFOG_SHAFT_FORMAT,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_vfog.shaft.view))) {
        vfog_shaft_fail(view_step);
        return 0;
    }
    g_vfog.shaft_scene_w = scene_w;
    g_vfog.shaft_scene_h = scene_h;
    g_vfog.shaft_w = w;
    g_vfog.shaft_h = h;
    g_vfog.shaft_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return 1;
}

/* The half-res shaft image, made on first use and made again when the scene colour size changes. 0 when the format has
   no storage and sampled support, or an image or its view could not be made: one line, and the shafts are off. */
static int vfog_shaft_image_ensure(const Surf* scene) {
    if (g_vfog.shaft_disabled) return 0;
    if (g_vfog.shaft.img && g_vfog.shaft_scene_w == scene->sw && g_vfog.shaft_scene_h == scene->sh) return 1;
    if (g_vfog.shaft.img) {
        vfog_image_drop(&g_vfog.shaft);
        g_vfog.shaft_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, VFOG_SHAFT_FORMAT, &props);
    const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((props.optimalTilingFeatures & need) != need) {
        vfog_shaft_fail("the half-res RGBA16F format has no storage and sampled support");
        return 0;
    }
    return vfog_shaft_image_make(scene->sw, scene->sh, "the half-res shaft image could not be made",
                                 "the half-res shaft image view could not be made");
}

/* Moves the half-res shaft image to GENERAL for the compute's storage writes. */
static void vfog_shaft_use_general(VkCommandBuffer cb) {
    VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    VkAccessFlags2 src_access = 0;
    VkImageLayout from = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_vfog.shaft_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        src_stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        src_access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        from = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    } else if (g_vfog.shaft_layout == VK_IMAGE_LAYOUT_GENERAL) {
        src_stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        src_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        from = VK_IMAGE_LAYOUT_GENERAL;
    }
    vk_barrier(cb, g_vfog.shaft.img, VK_IMAGE_ASPECT_COLOR_BIT, src_stage, src_access, from,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
    g_vfog.shaft_layout = VK_IMAGE_LAYOUT_GENERAL;
}

/* Moves the half-res shaft image to SHADER_READ_ONLY for the composite's sampled read. */
static void vfog_shaft_use_sampled(VkCommandBuffer cb) {
    VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
    VkAccessFlags2 src_access = 0;
    VkImageLayout from = VK_IMAGE_LAYOUT_UNDEFINED;
    if (g_vfog.shaft_layout == VK_IMAGE_LAYOUT_GENERAL) {
        src_stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        src_access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        from = VK_IMAGE_LAYOUT_GENERAL;
    } else if (g_vfog.shaft_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        return;
    }
    vk_barrier(cb, g_vfog.shaft.img, VK_IMAGE_ASPECT_COLOR_BIT, src_stage, src_access, from,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_vfog.shaft_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* The screen-space stylized sun rays: one compute pass into the half-res image and one composite into the scene colour,
   after the vfog apply in the same command buffer. It runs only when the shafts setting, the light and the fade allow
   it; in the Shafts view a pass that does not run still draws the black composite. */
static void vfog_shaft_record(Surf* scene, Surf* depth, VkImageView depth_view, int light_debug) {
    if (g_vfog.shaft_disabled) return;
    const int shafts_setting = __atomic_load_n(&g_settings.volumetric_light_shafts, __ATOMIC_RELAXED);
    float strength;
    __atomic_load((const float*)&g_settings.volumetric_light_shaft_strength, &strength, __ATOMIC_RELAXED);
    float light;
    __atomic_load((const float*)&g_settings.volumetric_light_strength, &light, __ATOMIC_RELAXED);
    const int shafts_view = g_vfog.light_on && light_debug == VFOG_LIGHT_DEBUG_SHAFTS;

    const float sun_scale = vfog_sun_scale(g_vfog.light_on, light, g_vfog.lit.sun_intensity, g_vfog.lit.sun_dir);
    float vp[16];
    float to_sun[3] = {0.0f, 0.0f, 0.0f};
    const int vp_ok = vfog_mat4_inverse(g_vfog.lit.m, vp);
    const int sky_fresh = g_vfog.sky.valid && vfog_sky_age_ok(g_vfog.sky.frame, g_vfog.frame);
    const int to_sun_ok = sky_fresh && vfog_shaft_to_sun(g_vfog.sky.sun_dir, to_sun);
    float ndc[2] = {0.0f, 0.0f};
    float w = 0.0f;
    float fade = 0.0f;
    const int sun_ndc_ok = vp_ok && to_sun_ok && vfog_shaft_sun_ndc(vp, to_sun, ndc, &w);
    if (sun_ndc_ok) fade = vfog_shaft_behind_fade(w) * vfog_shaft_offscreen_fade(ndc[0], ndc[1]);
    int run = vfog_shaft_should_run(shafts_setting, g_vfog.light_on, strength, sun_scale, fade);
    float sun_uv[2] = {0.5f, 0.5f};
    float scene_sun_uv[2] = {0.5f, 0.5f};
    float scene_sun_raw[2] = {0.5f, 0.5f};
    if (run) {
        float sun_w = 0.0f;
        vfog_shaft_sun_uv(vp, to_sun, sun_uv, &sun_w);
        if (!vfog_shaft_scene_uv(g_vfog.lit.viewport, sun_uv, (float)scene->sw, (float)scene->sh, scene_sun_uv)) run = 0;
        /* The ray pattern uses the sun UV before the VFOG_SHAFT_UV clamp, so the rays stay centred on a sun past the
           screen edge. */
        const float raw_uv[2] = {ndc[0] * 0.5f + 0.5f, ndc[1] * 0.5f + 0.5f};
        if (!vfog_shaft_scene_uv(g_vfog.lit.viewport, raw_uv, (float)scene->sw, (float)scene->sh, scene_sun_raw))
            run = 0;
    }
    if (!run && !shafts_view) return;
    if (!vfog_shaft_objects(scene->f.vk) || !vfog_shaft_image_ensure(scene)) return;
    if (!g_vfog.shaft_logged) {
        g_vfog.shaft_logged = 1;
        LOG("vfog: shafts: lit colour format %d\n", (int)scene->f.vk);
    }

    float colour[3] = {0.0f, 0.0f, 0.0f};
    float gain = 0.0f;
    if (run) {
        float saturation;
        __atomic_load((const float*)&g_settings.volumetric_light_shaft_saturation, &saturation, __ATOMIC_RELAXED);
        float tinted[3];
        vfog_shaft_tint(saturation, tinted);
        for (int i = 0; i < 3; ++i) colour[i] = isfinite(tinted[i]) ? tinted[i] : 0.0f;
        const float sun = isfinite(sun_scale) ? sun_scale : 0.0f;
        gain = strength * fade * sun;
    }
    const float keep = shafts_view ? 0.0f : 1.0f;
    const float inv_sum = run ? vfog_shaft_inv_weight_sum(VFOG_SHAFT_SAMPLES, VFOG_SHAFT_DECAY) : 0.0f;

    VkCommandBuffer cb = vk_cmd();
    VkDescriptorSet compute_set = VK_NULL_HANDLE;
    if (run) {
        compute_set = vk_desc_alloc(g_vfog.dsl_shaft);
        if (!compute_set) {
            vfog_say(VFOG_SAY_SET);
            return;
        }
        vfog_set_write_sampled(compute_set, VFOG_SHAFT_DEPTH_BINDING, g_vfog.sampler, depth_view,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        vfog_set_write_storage(compute_set, VFOG_SHAFT_OUT_BINDING, g_vfog.shaft.view);
    }
    VkDescriptorSet apply_set = vk_desc_alloc(g_vfog.dsl_shaft_apply);
    if (!apply_set) {
        vfog_say(VFOG_SAY_SET);
        return;
    }
    vfog_set_write_sampled(apply_set, VFOG_SHAFT_APPLY_BINDING, g_vfog.shaft_sampler, g_vfog.shaft.view,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    if (run) {
        VfogShaftPush push;
        memset(&push, 0, sizeof push);
        push.p[0] = scene_sun_uv[0];
        push.p[1] = scene_sun_uv[1];
        push.p[2] = inv_sum;
        push.p[3] = (float)scene->sw / (float)scene->sh;
        push.sun[0] = scene_sun_raw[0];
        push.sun[1] = scene_sun_raw[1];
        vk_surf_use(cb, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vfog_shaft_use_general(cb);
        rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pipe_shaft);
        rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pl_shaft, 0, 1, &compute_set, 0, NULL);
        rec_CmdPushConstants(cb, g_vfog.pl_shaft, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        rec_CmdDispatch(cb, (g_vfog.shaft_w + VFOG_SHAFT_GROUP - 1u) / VFOG_SHAFT_GROUP,
                        (g_vfog.shaft_h + VFOG_SHAFT_GROUP - 1u) / VFOG_SHAFT_GROUP, 1);
        vfog_shaft_use_sampled(cb);
        vk_surf_use(cb, scene, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    } else {
        vfog_shaft_use_sampled(cb);
        vk_surf_use(cb, scene, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    }

    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = scene->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRect2D sc = {{0, 0}, {scene->sw, scene->sh}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = sc,
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    VkViewport vpe = {0, 0, (float)scene->sw, (float)scene->sh, 0, 1};
    VfogShaftApplyPush apush;
    memset(&apush, 0, sizeof apush);
    apush.colour[0] = colour[0];
    apush.colour[1] = colour[1];
    apush.colour[2] = colour[2];
    apush.colour[3] = keep;
    apush.flags[0] = run ? 1.0f : 0.0f;
    apush.flags[1] = gain;
    apush.flags[2] = VFOG_SHAFT_ADD_MAX;
    rec_CmdBeginRendering(cb, &ri);
    vk_render_forget_state();
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vfog.pipe_shaft_apply);
    rec_CmdSetViewport(cb, 0, 1, &vpe);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vfog.pl_shaft_apply, 0, 1, &apply_set, 0, NULL);
    rec_CmdPushConstants(cb, g_vfog.pl_shaft_apply, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof apush, &apush);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    vk_surf_wrote(scene);
    vk_rt_drawn(scene);
    vk_render_forget_state();
}

/* Moves one density volume to GENERAL for its first inject write only. After that the image stays GENERAL so that its
   contents survive as the next frame's history. */
static void vfog_density_storage(VkCommandBuffer cb, VfogImage* image) {
    vk_barrier(cb, image->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, 0,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
}

/* Moves the integrated volume to GENERAL for the integrate's writes, as the inject does for the density. */
static void vfog_integrated_storage(VkCommandBuffer cb) {
    vk_barrier(cb, g_vfog.integrated.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
}

/* The view direction of the frame: normalize(unproject(ndc (0, 0), VFOG_DIR_DEPTH) - e19). 0 when the clip w or the
   direction length is not usable. */
static int vfog_view_dir(const float m[16], const float e19[3], float out[3]) {
    const float ndc[2] = {0.0f, 0.0f};
    float clip[4];
    vfog_unproject(m, ndc, VFOG_DIR_DEPTH, clip);
    if (!(fabsf(clip[3]) > 1e-9f)) return 0;
    const float d[3] = {clip[0] / clip[3] - e19[0], clip[1] / clip[3] - e19[1], clip[2] / clip[3] - e19[2]};
    const float len = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(len > 1e-9f)) return 0;
    for (int i = 0; i < 3; ++i) out[i] = d[i] / len;
    return 1;
}

/* One line at a history cut with the move and the turn, at most once in VFOG_LOG_FRAMES frames. */
static void vfog_log_cut(float dist, float angle) {
    if (g_vfog.cut_valid && g_vk_present - g_vfog.cut_frame < VFOG_LOG_FRAMES) return;
    g_vfog.cut_valid = 1;
    g_vfog.cut_frame = g_vk_present;
    LOG("vfog: fog history cut: distance=%g angle=%g\n", (double)dist, (double)angle);
}

/* Counts one injected frame's sun shadow, and writes one line each VFOG_STAT_FRAMES frames: the maps, the flags given
   to the shader, the view of each binding, and how many frames of the period had the shadow on and off. */
static void vfog_shadow_stats(int flags, const int captured[VFOG_CASCADE_MAX]) {
    g_vfog.stat_frames++;
    g_vfog.stat_on += flags != 0;
    g_vfog.stat_off += flags == 0;
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) g_vfog.stat_view[i] = captured[i];
    if (g_vfog.stat_frames < VFOG_STAT_FRAMES) return;
    const int maps = (g_vfog.map[0].valid ? 1 : 0) + (g_vfog.map[1].valid ? 1 : 0);
    LOG("vfog: shadow stats frames=%u on=%u off=%u maps=%d flags=0x%x view0=%s view1=%s\n", g_vfog.stat_frames,
        g_vfog.stat_on, g_vfog.stat_off, maps, (unsigned)flags, g_vfog.stat_view[0] ? "map" : "fallback",
        g_vfog.stat_view[1] ? "map" : "fallback");
    g_vfog.stat_frames = 0;
    g_vfog.stat_on = 0;
    g_vfog.stat_off = 0;
}

/* The inject's dispatch: one invocation per froxel column writes all 64 slices of image frame & 1, mixes the previous
   image at the reprojected coordinate, then a barrier makes the writes a compute and fragment sampled read. The caller
   ended the game's pass. */
static int vfog_inject_record(void) {
    if (!vfog_inject_objects() || !vfog_image_ensure()) return 0;
    const uint32_t frame = g_vfog.inject_frames;
    const uint32_t cur = frame & 1u;
    const int fresh = g_vfog.new_images;
    g_vfog.new_images = 0;
    g_vfog.cur = cur;
    VfogImage* current = &g_vfog.density[cur];
    VfogImage* history = &g_vfog.density[1u - cur];
    VkDescriptorSet set = vk_desc_alloc(g_vfog.dsl_inject);
    if (!set) {
        vfog_say(VFOG_SAY_SET);
        return 0;
    }
    VkBuffer scene_buf;
    u64 scene_off;
    u8* scene_bytes = vk_stage(sizeof(VfogInject), vk_stage_align(), &scene_buf, &scene_off);
    if (!scene_bytes) {
        vfog_say(VFOG_SAY_SET);
        return 0;
    }
    float density, falloff, saturation, temperature, brightness, light, anisotropy, haze;
    float shaft_density, shaft_saturation;
    __atomic_load((const float*)&g_settings.volumetric_fog_density, &density, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_fog_height_falloff, &falloff, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_fog_saturation, &saturation, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_fog_color_temperature, &temperature, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_fog_brightness, &brightness, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_light_strength, &light, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_light_anisotropy, &anisotropy, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_light_haze, &haze, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_light_shaft_density, &shaft_density, __ATOMIC_RELAXED);
    __atomic_load((const float*)&g_settings.volumetric_light_shaft_saturation, &shaft_saturation, __ATOMIC_RELAXED);

    const u64 now = plat_ns();
    if (!g_vfog.clock_started) {
        g_vfog.clock_started = 1;
        g_vfog.clock_start = now;
    }
    const double seconds = (double)(now - g_vfog.clock_start) / 1e9;
    float offset[3];
    vfog_noise_offset(seconds, offset);

    float dir[3];
    const int dir_ok = vfog_view_dir(g_vfog.lit.m, g_vfog.lit.e19, dir);
    int have = g_vfog.have_history && !fresh && dir_ok;
    float prev_inv[16];
    memset(prev_inv, 0, sizeof prev_inv);
    if (have) {
        if (!vfog_mat4_inverse(g_vfog.prev_m, prev_inv)) {
            have = 0;
            vfog_say(VFOG_SAY_INVERSE);
        } else {
            const float dx = g_vfog.lit.e19[0] - g_vfog.prev_e19[0];
            const float dy = g_vfog.lit.e19[1] - g_vfog.prev_e19[1];
            const float dz = g_vfog.lit.e19[2] - g_vfog.prev_e19[2];
            const float cut_dist = sqrtf(dx * dx + dy * dy + dz * dz);
            float dot = g_vfog.prev_dir[0] * dir[0] + g_vfog.prev_dir[1] * dir[1] + g_vfog.prev_dir[2] * dir[2];
            dot = dot < -1.0f ? -1.0f : (dot > 1.0f ? 1.0f : dot);
            const float cut_angle = acosf(dot) * (180.0f / 3.14159265358979323846f);
            if (vfog_history_cut(g_vfog.prev_e19, g_vfog.lit.e19, g_vfog.prev_dir, dir)) {
                have = 0;
                vfog_log_cut(cut_dist, cut_angle);
            }
        }
    }

    /* The sun shadow maps of this frame: a map is used only when its surface still exists at its captured shape and a
       view can be made; a missing map binds a depth fallback and its flag stays 0. */
    int shadow_setting, shadows_setting;
    __atomic_load((const int*)&g_settings.volumetric_light_shadow, &shadow_setting, __ATOMIC_RELAXED);
    __atomic_load((const int*)&g_settings.shadows, &shadows_setting, __ATOMIC_RELAXED);
    const float sun_scale = vfog_sun_scale(g_vfog.light_on, light, g_vfog.lit.sun_intensity, g_vfog.lit.sun_dir);
    const int sun_medium_on = vfog_sun_medium_on(g_vfog.light_on, sun_scale);
    const int shadow_on = g_vfog.light_on &&
                          (sun_medium_on || g_vfog.light_debug == VFOG_LIGHT_DEBUG_SUN_SHADOW) && shadow_setting &&
                          shadows_setting && g_vfog.captured && g_vfog.lit.cascade_ok && !g_vfog.cascade_bad;
    const VkComponentMapping identity = {0};
    VkImageView cascade_view[VFOG_CASCADE_MAX] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    Surf* cascade_surf[VFOG_CASCADE_MAX] = {NULL, NULL};
    int cascade_ok[VFOG_CASCADE_MAX] = {0, 0};
    int cascade_flags = 0;
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        if (!shadow_on || !g_vfog.map[i].valid) continue;
        Surf* map_surf = vk_rt_find(g_vfog.map[i].gva);
        if (!map_surf || map_surf->sw != g_vfog.map[i].w || map_surf->sh != g_vfog.map[i].h ||
            map_surf->f.vk != g_vfog.map[i].fmt)
            continue;
        VkImageView view = vk_tex_view(map_surf, VK_IMAGE_VIEW_TYPE_2D, 0, &identity, 0);
        if (!view) continue;
        cascade_view[i] = view;
        cascade_surf[i] = map_surf;
        cascade_ok[i] = 1;
        cascade_flags |= i == 0 ? VFOG_CASCADE_FLAG_MAP0 : VFOG_CASCADE_FLAG_MAP1;
    }
    VkImageView cascade_fallback = vk_null_view(VK_IMAGE_VIEW_TYPE_2D, 3);
    if (!cascade_fallback) cascade_fallback = vk_null_view(VK_IMAGE_VIEW_TYPE_2D, 0);
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
        if (!cascade_view[i]) cascade_view[i] = cascade_fallback;
        if (!cascade_view[i]) {
            vfog_say(VFOG_SAY_VIEW);
            return 0;
        }
    }
    vfog_shadow_stats(cascade_flags, cascade_ok);

    VfogInject uniform;
    memset(&uniform, 0, sizeof uniform);
    float tinted[3], shaft_tinted[3];
    vfog_tint(g_vfog.lit.c, saturation, temperature, brightness, tinted);
    vfog_shaft_tint(shaft_saturation, shaft_tinted);
    /* The sun-only view drops the fog colour; the game fog keeps its sigma, so its sun in-scatter and extinction
       stay, with the haze and the shaft medium. */
    const int sun_only = g_vfog.light_on && g_vfog.light_debug == VFOG_LIGHT_DEBUG_SUN_ONLY;
    /* The haze scatters only the sun light and is off when the sun medium is off; it is constant over the whole
       volume. */
    const float haze_sigma = vfog_haze_sigma(sun_medium_on ? haze : 0.0f);
    g_vfog.haze_sigma = haze_sigma;
    /* The shaft medium scatters only the sun light with its own tinted colour and density, off with the sun medium. */
    const float shaft_sigma = vfog_shaft_sigma(sun_medium_on ? shaft_density : 0.0f);
    g_vfog.shaft_sigma = shaft_sigma;
    /* The Sun shadow view makes the shader write the cascade visibility and the phase in the volume. The Shafts view
       does not change the volume, so it sends the Off value. */
    const int inject_debug = g_vfog.light_debug <= VFOG_LIGHT_DEBUG_SUN_SHADOW ? g_vfog.light_debug : 0;
    uniform.light_debug[0] = (float)(g_vfog.light_on ? inject_debug : 0);
    uniform.haze[0] = haze_sigma;
    uniform.shaft[3] = shaft_sigma;
    uniform.c[0] = sun_only ? 0.0f : tinted[0];
    uniform.c[1] = sun_only ? 0.0f : tinted[1];
    uniform.c[2] = sun_only ? 0.0f : tinted[2];
    uniform.c[3] = g_vfog.lit.c[3];
    memcpy(uniform.e64, g_vfog.lit.e64, sizeof uniform.e64);
    memcpy(uniform.e19, g_vfog.lit.e19, sizeof uniform.e19);
    memcpy(uniform.m, g_vfog.lit.m, sizeof uniform.m);
    memcpy(uniform.viewport, g_vfog.lit.viewport, sizeof uniform.viewport);
    uniform.settings[0] = density;
    uniform.settings[1] = falloff;
    uniform.settings[2] = g_vfog.lit.floor_value;
    uniform.settings[3] = 1.0f;
    for (int i = 0; i < 3; ++i) {
        uniform.offset[i] = offset[i];
        uniform.prev_e19[i] = g_vfog.prev_e19[i];
        /* a gated sun sends zeros: the game's bank can hold NaN, and NaN times a zero scale stays NaN in the volume */
        uniform.sun_dir[i] = sun_scale > 0.0f ? g_vfog.lit.sun_dir[i] : 0.0f;
        uniform.sun_colour[i] =
            sun_scale > 0.0f && isfinite(g_vfog.lit.sun_colour[i]) ? g_vfog.lit.sun_colour[i] : 0.0f;
        uniform.shaft[i] = sun_scale > 0.0f && isfinite(shaft_tinted[i]) ? shaft_tinted[i] : 0.0f;
    }
    uniform.sun_dir[3] = anisotropy;
    uniform.sun_colour[3] = sun_scale;
    uniform.prev_e19[3] = g_vfog.prev_far;
    memcpy(uniform.prev_inv_m, prev_inv, sizeof uniform.prev_inv_m);
    uniform.history[0] = vfog_jitter(frame);
    uniform.history[1] = have ? 1.0f : 0.0f;
    if (shadow_on && cascade_flags) {
        for (int i = 0; i < VFOG_CASCADE_MAX; ++i) {
            int sign = 0;
            float m[16];
            if (!cascade_ok[i] || !vfog_cascade_matrix(&g_vfog.lit, i, m, &sign)) continue;
            memcpy(uniform.cascade_m[i], m, sizeof m);
            uniform.cascade_b[1 + i] = (float)sign;
        }
        uniform.cascade_a[0] = g_vfog.lit.cascade_reach;
        uniform.cascade_a[1] = (float)g_vfog.lit.cascade_count;
        uniform.cascade_a[2] = g_vfog.lit.cascade_split[0];
        uniform.cascade_a[3] = g_vfog.lit.cascade_split[1];
        uniform.cascade_b[0] = g_vfog.lit.cascade_split[2];
        uniform.cascade_b[3] = (float)cascade_flags;
    }
    memcpy(scene_bytes, &uniform, sizeof uniform);
    vfog_set_write_ubo(set, VFOG_INJECT_SCENE_BINDING, scene_buf, scene_off, sizeof uniform);
    vfog_set_write_storage(set, VFOG_INJECT_VOLUME_BINDING, current->view);
    vfog_set_write_sampled(set, VFOG_INJECT_HISTORY_BINDING, g_vfog.volume_sampler, history->view,
                           VK_IMAGE_LAYOUT_GENERAL);
    vfog_set_write_sampled(set, VFOG_INJECT_CASCADE0_BINDING, g_vfog.sampler, cascade_view[0],
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vfog_set_write_sampled(set, VFOG_INJECT_CASCADE1_BINDING, g_vfog.sampler, cascade_view[1],
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkCommandBuffer cb = vk_cmd();
    if (!current->init) {
        vfog_density_storage(cb, current);
        current->init = 1;
    }
    if (!history->init) {
        vfog_density_storage(cb, history);
        history->init = 1;
    }
    /* the sun shadow maps' last writes are visible to this frame's sampled read */
    for (int i = 0; i < VFOG_CASCADE_MAX; ++i)
        if (cascade_ok[i] && cascade_surf[i])
            vk_surf_use(cb, cascade_surf[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    /* image cur was read before as the history and the integrate input (compute) and by the Density view (fragment):
       those reads end before this write */
    vk_barrier(cb, current->img, VK_IMAGE_ASPECT_COLOR_BIT,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
    /* the history's last write is visible to this frame's sampled read */
    vk_barrier(cb, history->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    /* the host's uniform write is visible to the compute stage */
    VkMemoryBarrier2 host_barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                     .srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                     .srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT,
                                     .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                     .dstAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT};
    VkDependencyInfo host_dep = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &host_barrier};
    rec_CmdPipelineBarrier2(cb, &host_dep);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pipe_inject);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pl_inject, 0, 1, &set, 0, NULL);
    rec_CmdDispatch(cb, (VFOG_GRID_X + VFOG_INJECT_GROUP - 1u) / VFOG_INJECT_GROUP,
                    (VFOG_GRID_Y + VFOG_INJECT_GROUP - 1u) / VFOG_INJECT_GROUP, 1);
    vk_barrier(cb, current->img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    memcpy(g_vfog.prev_m, g_vfog.lit.m, sizeof g_vfog.prev_m);
    for (int i = 0; i < 3; ++i) g_vfog.prev_e19[i] = g_vfog.lit.e19[i];
    g_vfog.prev_far = vfog_far(g_vfog.lit.e64[1]);
    if (dir_ok) {
        for (int i = 0; i < 3; ++i) g_vfog.prev_dir[i] = dir[i];
    }
    /* The Sun shadow view writes debug values, so its frame keeps no history. */
    const int history_drop =
        vfog_history_drop(g_vfog.light_on, g_vfog.light_on, g_vfog.light_debug, g_vfog.light_debug);
    g_vfog.have_history = dir_ok && !history_drop;
    g_vfog.inject_frames++;
    return 1;
}

/* The integrate's dispatch: one invocation per froxel column reads the density slices and writes the integrated
   volume, then a barrier makes the writes a fragment sampled read. It runs each time the inject runs. */
static int vfog_integrate_record(void) {
    if (!vfog_integrate_objects() || !vfog_image_ensure()) return 0;
    VkDescriptorSet set = vk_desc_alloc(g_vfog.dsl_integrate);
    if (!set) {
        vfog_say(VFOG_SAY_SET);
        return 0;
    }
    vfog_set_write_sampled(set, VFOG_INTEGRATE_DENSITY_BINDING, g_vfog.volume_sampler,
                           g_vfog.density[g_vfog.cur].view, VK_IMAGE_LAYOUT_GENERAL);
    vfog_set_write_storage(set, VFOG_INTEGRATE_VOLUME_BINDING, g_vfog.integrated.view);
    VfogRange range;
    memset(&range, 0, sizeof range);
    range.range[0] = VFOG_NEAR;
    range.range[1] = vfog_far(g_vfog.lit.e64[1]);
    VkCommandBuffer cb = vk_cmd();
    vfog_integrated_storage(cb);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pipe_integrate);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_vfog.pl_integrate, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_vfog.pl_integrate, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof range, &range);
    rec_CmdDispatch(cb, (VFOG_GRID_X + VFOG_INJECT_GROUP - 1u) / VFOG_INJECT_GROUP,
                    (VFOG_GRID_Y + VFOG_INJECT_GROUP - 1u) / VFOG_INJECT_GROUP, 1);
    vk_barrier(cb, g_vfog.integrated.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
               VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return 1;
}

/* The pass: the inject and the integrate in every view, then one fullscreen draw into the scene colour. The caller
   ended the game's pass. */
static int vfog_record(Surf* scene, Surf* depth, int debug) {
    if (scene->sw == 0 || scene->sh == 0 || scene->sw != depth->sw || scene->sh != depth->sh) {
        vfog_say(VFOG_SAY_SIZE);
        return 0;
    }
    if (!vfog_objects(scene->f.vk)) return 0;
    const VkComponentMapping identity = {0};
    const VkImageView depth_view = vk_tex_view(depth, VK_IMAGE_VIEW_TYPE_2D, 0, &identity, 0);
    if (!depth_view) {
        vfog_say(VFOG_SAY_VIEW);
        return 0;
    }
    vk_render_end();
    if (!vfog_inject_record()) return 0;
    if (!vfog_integrate_record()) return 0;
    VkDescriptorSet set = vk_desc_alloc(g_vfog.dsl);
    if (!set) {
        vfog_say(VFOG_SAY_SET);
        return 0;
    }
    VkBuffer scene_buf;
    u64 scene_off;
    u8* scene_bytes = vk_stage(sizeof(VfogScene), vk_stage_align(), &scene_buf, &scene_off);
    if (!scene_bytes) {
        vfog_say(VFOG_SAY_SET);
        return 0;
    }
    VfogScene uniform;
    memset(&uniform, 0, sizeof uniform);
    memcpy(uniform.c, g_vfog.lit.c, sizeof uniform.c);
    memcpy(uniform.e64, g_vfog.lit.e64, sizeof uniform.e64);
    memcpy(uniform.e19, g_vfog.lit.e19, sizeof uniform.e19);
    memcpy(uniform.m, g_vfog.lit.m, sizeof uniform.m);
    memcpy(uniform.viewport, g_vfog.lit.viewport, sizeof uniform.viewport);
    uniform.floorv[0] = g_vfog.lit.floor_value;
    uniform.floorv[1] = 1.0f;
    /* the Density view removes the haze and the shaft medium to show the game fog only */
    uniform.floorv[2] = g_vfog.haze_sigma + g_vfog.shaft_sigma;
    memcpy(scene_bytes, &uniform, sizeof uniform);
    vfog_set_write_sampled(set, VFOG_SAMPLER_BINDING, g_vfog.sampler, depth_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vfog_set_write_ubo(set, VFOG_SCENE_BINDING, scene_buf, scene_off, sizeof uniform);
    VfogPush push;
    memset(&push, 0, sizeof push);
    push.mode[0] = (uint32_t)debug;
    vfog_set_write_sampled(set, VFOG_VOLUME_BINDING, g_vfog.volume_sampler, g_vfog.density[g_vfog.cur].view,
                           VK_IMAGE_LAYOUT_GENERAL);
    vfog_set_write_sampled(set, VFOG_INTEGRATED_BINDING, g_vfog.volume_sampler, g_vfog.integrated.view,
                           VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, scene, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    vk_surf_use(cb, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    /* the host's uniform write is visible to the fragment stage */
    VkMemoryBarrier2 uniform_barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                        .srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                                        .srcAccessMask = VK_ACCESS_2_HOST_WRITE_BIT,
                                        .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                        .dstAccessMask = VK_ACCESS_2_UNIFORM_READ_BIT};
    VkDependencyInfo uniform_dep = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                    .memoryBarrierCount = 1,
                                    .pMemoryBarriers = &uniform_barrier};
    rec_CmdPipelineBarrier2(cb, &uniform_dep);
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = scene->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRect2D sc = {{0, 0}, {scene->sw, scene->sh}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = sc,
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    VkViewport vp = {0, 0, (float)scene->sw, (float)scene->sh, 0, 1};
    rec_CmdBeginRendering(cb, &ri);
    vk_render_forget_state();
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vfog.pipe);
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sc);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_vfog.pl, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_vfog.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    vk_surf_wrote(scene);
    vk_rt_drawn(scene);
    vk_render_forget_state();
    vfog_shaft_record(scene, depth, depth_view, g_vfog.light_debug);
    return 1;
}

/* Drops the pass's pipelines and volume images at a renderer reset, after the frames in flight, as foliage.c retires
   its pipeline. The samplers, the set layouts and the pipeline layouts depend on no scene and stay. */
void vk_vfog_free(void) {
    vfog_pipeline_retire(g_vfog.pipe);
    vfog_pipeline_retire(g_vfog.pipe_inject);
    vfog_pipeline_retire(g_vfog.pipe_integrate);
    g_vfog.pipe = VK_NULL_HANDLE;
    g_vfog.pipe_inject = VK_NULL_HANDLE;
    g_vfog.pipe_integrate = VK_NULL_HANDLE;
    g_vfog.format = VK_FORMAT_UNDEFINED;
    vfog_image_drop(&g_vfog.density[0]);
    vfog_image_drop(&g_vfog.density[1]);
    vfog_image_drop(&g_vfog.integrated);
    vfog_shaft_free();
    memset(&g_vfog.sky, 0, sizeof g_vfog.sky);
    g_vfog.have_history = 0;
    g_vfog.new_images = 0;
    g_vfog.inject_frames = 0;
    g_vfog.cur = 0;
    g_vfog.clock_started = 0;
    g_vfog.cut_valid = 0;
    g_vfog.frame_valid = 0;
    g_vfog.tried = 0;
    g_vfog.captured = 0;
    g_vfog.have_lit = 0;
    g_vfog.ran_frame = 0;
    g_vfog.last_pass = (AoPassKey){0};
    g_vfog.pass_count = 0;
    vfog_maps_clear();
}

void vk_vfog_present(void) {
    /* a frame that did not run the inject breaks the history chain */
    if (!g_vfog.ran_frame) g_vfog.have_history = 0;
    g_vfog.frame_valid = 0;
    g_vfog.tried = 0;
    g_vfog.captured = 0;
    g_vfog.have_lit = 0;
    g_vfog.ran_frame = 0;
    g_vfog.last_pass = (AoPassKey){0};
    g_vfog.pass_count = 0;
    vfog_maps_end_frame();
}

/* The host copy of fragment bank 3 with C.a set to 0. Refused, with one line for each cause, when the bank is missing
   or short, or the read is larger than the bank; nothing changes then. */
int vfog_bank_mute_block(u64 address, u32 bound, u32 size, VkBuffer* buffer, u64* offset) {
    if (g_vfog.disabled) return 0;
    if (!g_vfog.captured) return 0;
    if (!buffer || !offset) {
        vfog_say(VFOG_SAY_MUTE_OUT);
        return 0;
    }
    if (!address) {
        vfog_say(VFOG_SAY_MUTE);
        return 0;
    }
    if (!vfog_bank3_mute_ok(bound)) {
        vfog_say(VFOG_SAY_MUTE);
        return 0;
    }
    if (size > bound) {
        vfog_say(VFOG_SAY_MUTE_SIZE);
        return 0;
    }
    u8* bytes = vk_stage(bound, vk_stage_align(), buffer, offset);
    if (!bytes) {
        vfog_say(VFOG_SAY_MUTE);
        return 0;
    }
    gmem_read(address, bytes, bound);
    vfog_mute_alpha(bytes, bound);
    return 1;
}

void vk_vfog_before(GpuChannel* ch, const VkSh* fs0, Surf* const* rt, u32 n, Surf* zt) {
    if (!vk_vfog_on()) {
        g_vfog.frame_valid = 0;
        g_vfog.tried = 0;
        g_vfog.captured = 0;
        g_vfog.have_lit = 0;
        g_vfog.ran_frame = 0;
        vfog_maps_end_frame();
        return;
    }
    if (!g_vfog.frame_valid || g_vfog.frame != g_vk_present) {
        g_vfog.frame = g_vk_present;
        g_vfog.frame_valid = 1;
        g_vfog.tried = 0;
        g_vfog.captured = 0;
        g_vfog.have_lit = 0;
        g_vfog.ran_frame = 0;
        g_vfog.last_pass = (AoPassKey){0};
        g_vfog.pass_count = 0;
        vfog_maps_end_frame();
        const int prev_light_on = g_vfog.light_on;
        const int prev_light_debug = g_vfog.light_debug;
        g_vfog.light_on = __atomic_load_n(&g_settings.volumetric_light, __ATOMIC_RELAXED) != 0;
        const int light_debug =
            vfog_light_debug(__atomic_load_n(&g_settings.volumetric_light_debug_view, __ATOMIC_RELAXED));
        /* A light change, a light debug change or a Sun shadow frame with the light on drops the history so its
           values are not blended into the volume. The fog debug view does not touch the density volume. */
        if (vfog_history_drop(prev_light_on, g_vfog.light_on, prev_light_debug, light_debug)) g_vfog.have_history = 0;
        g_vfog.light_debug = light_debug;
    }
    const int pass = vfog_pass(rt, n, zt);
    Surf* scene = (rt && n) ? rt[0] : NULL;
    int debug = vfog_debug_mode(__atomic_load_n(&g_settings.volumetric_fog_debug_view, __ATOMIC_RELAXED));
    /* Sun only and Sun shadow win over the fog debug view, and only while the light and the fog run. */
    if (g_vfog.light_on && g_vfog.light_debug == VFOG_LIGHT_DEBUG_SUN_ONLY) debug = VFOG_DEBUG_FOG_ONLY;
    else if (g_vfog.light_on && g_vfog.light_debug == VFOG_LIGHT_DEBUG_SUN_SHADOW) debug = VFOG_DEBUG_SUN_SHADOW;
    if (fs0 && vfog_shadow_program(fs0->hash) && zt) vfog_map_capture(ch, zt, pass, fs0->hash);
    if (fs0 && vfog_sky_program(fs0->hash)) vfog_sky_capture(ch);
    if (fs0 && vfog_lit_program(fs0->hash) && scene && zt) {
        if (!g_vfog.tried) {
            g_vfog.tried = 1;
            vfog_capture(ch, fs0, rt, n, zt, pass);
        } else if (g_vfog.captured) {
            vfog_compare_draw(ch, fs0->hash);
        }
    }
    if (g_vfog.have_lit && !g_vfog.ran_frame) {
        const uint64_t color_gva = scene ? scene->gva : 0;
        const uint64_t depth_gva = zt ? zt->gva : 0;
        if (foliage_inject(1, g_vfog.lit.scene_gva, g_vfog.lit.depth_gva, g_vfog.lit.pass, color_gva, depth_gva,
                           pass, g_vfog.ran_frame)) {
            g_vfog.have_lit = 0;
            if (vfog_record(scene, zt, debug)) g_vfog.ran_frame = 1;
        }
    }
}
