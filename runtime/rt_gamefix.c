/* Game functions provided by the runtime because the translated code loses a
 * fractional millisecond at normal frame rates.
 *
 * Ghost of Sparta — vtx_030_boat / The Vortex:
 * FUN_00261854 (0x08A65854) scales a controller's elapsed time by its speed
 * and rounds to an integer millisecond. The Vortex controller runs at 0.026,
 * so at 60 FPS every frame rounds to zero and its timeline never reaches the
 * end. The PSP scene is slow enough for the original code to advance it.
 *
 * We preserve the original calculation for all normal controllers. Only when
 * a positive scaled step rounds to zero do we carry the fractional remainder
 * per controller until it becomes one millisecond. This is deterministic and
 * works on Android ARM64 as well as the desktop runtime.
 */
#include <string.h>

#include "rt_kernel.h"

/* The public 60 FPS Fixed cheats replace the game's two-vblank limiter with a
 * one-vblank call.  In the static recompilation the PSP code cave is not
 * executable guest memory, so the equivalent is a small native replacement
 * for the limiter function. */
#define CO_VBLANK_WAIT 0x08B05BE4u
#define GOS_VBLANK_WAIT 0x08BF719Cu

static void gow_60fps_patch_return(RtCtx *c) {
    /* The original code cave ends with lw ra, 0x10(sp); jr ra; addiu sp, sp, 0x20. */
    uint32_t sp = c->r[29];
    c->r[31] = rt_r32(sp + 0x10u);
    c->r[29] = sp + 0x20u;
}

void rt_co_60fps_vblank(RtCtx *c) {
    /* The patched instruction's delay slot is 'li a0, 0', selecting one vblank. */
    c->r[4] = 0;
    rt_call(c, CO_VBLANK_WAIT);
    gow_60fps_patch_return(c);
}

void rt_gos_60fps_vblank(RtCtx *c) {
    c->r[4] = 0;
    rt_call(c, GOS_VBLANK_WAIT);
    gow_60fps_patch_return(c);
}

#define GOS_CURRENT_CTL 0x08C14EE0u
#define GOS_ADVANCE_RA  0x08A65950u
#define SLOW_SLOTS 1024

static struct { uint32_t ctl; float carry; } g_slow[SLOW_SLOTS];
static uint64_t g_slow_steps;

static float *slow_carry(uint32_t ctl) {
    uint32_t h = (ctl >> 2) * 2654435761u >> 22;
    for (int i = 0; i < 8; i++) {
        uint32_t k = (h + (uint32_t)i) & (SLOW_SLOTS - 1);
        if (g_slow[k].ctl == ctl) return &g_slow[k].carry;
        if (!g_slow[k].ctl) {
            g_slow[k].ctl = ctl;
            g_slow[k].carry = 0.0f;
            return &g_slow[k].carry;
        }
    }
    g_slow[h].ctl = ctl;
    g_slow[h].carry = 0.0f;
    return &g_slow[h].carry;
}

/* The PSP code uses cvt.w.s after adding 0.5: halves round away from zero. */
static int32_t game_round(float f) {
    const float two31 = 2147483648.0f;
    if (f <= 0.0f) {
        float g = -f + 0.5f;
        return g < two31 ? -(int32_t)rt_trunc_w_s(g)
                         : -(int32_t)(rt_trunc_w_s(g - two31) + 0x80000000u);
    }
    float g = f + 0.5f;
    return g < two31 ? (int32_t)rt_trunc_w_s(g)
                     : (int32_t)(rt_trunc_w_s(g - two31) + 0x80000000u);
}

static float rd_f32(uint32_t addr) {
    uint32_t bits = rt_r32(addr);
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

/* Replacement for FUN_00261854. The generated caller supplies ctl in a0 and
 * dt in a1; the rest mirrors the original function's guest stack/register ABI. */
void rt_gos_advance_controller(RtCtx *c) {
    uint32_t ctl = c->r[4];
    uint32_t dt = c->r[5];
    uint32_t timeline = rt_r32(ctl);
    uint32_t sp = c->r[29] - 0x20u;

    rt_w32(sp + 0xCu, c->r[16]);
    rt_w32(sp + 0x10u, c->r[17]);
    rt_w32(sp + 0x14u, c->r[18]);
    rt_w32(sp + 0x18u, c->r[31]);
    c->r[6] = timeline;
    c->r[4] = dt;
    if (!timeline) return;

    uint32_t outer = rt_r32(GOS_CURRENT_CTL);
    rt_w32(GOS_CURRENT_CTL, ctl);

    float scaled = (float)(int32_t)dt * rd_f32(ctl + 0xCu);
    int32_t step = game_round(scaled);
    if (step == 0 && scaled > 0.0f) {
        float *carry = slow_carry(ctl);
        *carry += scaled;
        step = game_round(*carry);
        *carry -= (float)step;
        if (step && !g_slow_steps++)
            rt_log("[gamefix] slow GoS controller %08X advances by carried fractions\n", ctl);
    }

    rt_w32(sp + 0x4u, dt);
    rt_w32(sp + 0x8u, (uint32_t)step);

    uint32_t entry = rt_r32(timeline + 0xCu) + 0x10u;
    uint32_t adj = (uint32_t)(int32_t)(int16_t)rt_r16(entry);
    uint32_t fn = rt_r32(entry + 4u);
    c->r[29] = sp;
    c->r[16] = ctl;
    c->r[17] = outer;
    c->r[18] = 0x08C10000u;
    c->r[4] = timeline + adj;
    c->r[5] = sp + 0x4u;
    c->r[6] = fn;
    c->r[7] = adj;
    c->r[31] = GOS_ADVANCE_RA;
    rt_call(c, fn);
    if (c->r[2]) rt_w32(ctl + 0x10u, rt_r32(ctl + 0x10u) | 1u);

    rt_w32(GOS_CURRENT_CTL, outer);
    c->r[16] = rt_r32(sp + 0xCu);
    c->r[17] = rt_r32(sp + 0x10u);
    c->r[18] = rt_r32(sp + 0x14u);
    c->r[31] = rt_r32(sp + 0x18u);
    c->r[29] = sp + 0x20u;
}
