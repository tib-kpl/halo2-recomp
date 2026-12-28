/* h2_pace.c -- effects that take one step a picture, at the console's speed.
 *
 * The Xbox draws the game 30 times a second, and a number of effects move by a fixed step each time it draws: cloth and
 * its wind, how antennas bend, lights and shadows fading in and out, the light on moving objects, the wind of a level,
 * drifting fog and rain, electric arcs, and the counters behind zoom and view levelling. At 60 pictures a second all of
 * those ran twice as fast. The hooks of patch 67 (analysis/apply-gen-patches.py) take their step from here: a picture's
 * length as a share of the console's. That is 1 at 30 fps and below, where nothing changes. */
#include <stdint.h>
#include <string.h>
#include <math.h>
#include "gen/recomp_types.h"

static int      s_interval = 2;     /* screen refreshes the console gives the picture: 2, or 1 in some menus */
static float    s_pace = 1.0f;      /* this picture's length over the console's */
static float    s_ratio = 1.0f;     /* over the picture's before it */
static uint32_t s_sum;              /* refreshes since the last whole console picture */
static int      s_step = 1;         /* a console picture ends with this one */

void h2_pace_interval(int refreshes)
{
    s_interval = refreshes < 1 ? 1 : refreshes;
}

/* Once a picture, with its length in refreshes. */
void h2_pace_picture(uint32_t refreshes)
{
    const uint32_t n = (uint32_t)s_interval;
    const float before = s_pace;
    if (refreshes < 1) refreshes = 1;
    if (refreshes > n) refreshes = n;           /* the console takes one step for a slow picture too */
    s_pace = (float)refreshes / (float)n;
    s_ratio = s_pace / before;
    s_sum += refreshes;
    s_step = s_sum >= n;
    if (s_step) s_sum = refreshes >= n ? 0 : (s_sum - n) % n;
}

/* A step that adds up. */
float h2_pace(void) { return s_pace; }
/* A step whose speed adds up as well. */
float h2_pace_squared(void) { return s_pace * s_pace; }
/* A random step. */
float h2_pace_walk(void) { return s_pace >= 1.0f ? 1.0f : sqrtf(s_pace); }
/* Counters: once for each picture of the console. */
int h2_pace_step(void) { return s_step; }
/* Pictures counted, in the console's. */
uint32_t h2_pace_count(uint32_t pictures)
{
    return s_pace >= 1.0f ? pictures : (uint32_t)((float)pictures * s_pace);
}
/* The share of the way to go, each picture. */
float h2_pace_share(float share)
{
    return s_pace >= 1.0f || share <= 0.0f || share >= 1.0f ? share : 1.0f - powf(1.0f - share, s_pace);
}
/* Electric arcs with no object: 1/30 s for each drawing. */
uint32_t h2_pace_arc(void)
{
    float seconds = s_pace / 30.0f;
    uint32_t bits;
    if (s_pace >= 1.0f) return 0x3D088889u;
    memcpy(&bits, &seconds, 4);
    return bits;
}

/* A cloth's step: some passes that pull its links back to length (sub_00119E70), then each point keeps its movement since
 * the picture before, less the damping, and gets gravity and wind (sub_0011A820). The four numbers stand in the cloth's
 * tag; they are set for the length of this picture and put back after it. */
#define CLOTH_PASSES       0x1Eu    /* 16 bits */
#define CLOTH_GRAVITY      0x20u
#define CLOTH_DAMPING      0x24u
#define CLOTH_WIND         0x28u
#define WIND_STRENGTH      0x56E9A8u
#define WIND_LAST_PICTURE  0x56E1E0u
#define PICTURE_NUMBER     0x4C6854u

static uint32_t s_cloth;
static uint16_t s_passes;
static float s_gravity, s_damping, s_wind, s_strength;

void h2_pace_cloth_begin(uint32_t slot)
{
    float keep, drop, push;
    s_cloth = 0;
    if (s_pace >= 1.0f && s_ratio == 1.0f) return;
    {
        const uint32_t record = MEM32(MEM32(0x4ECC08) + 0x44) + slot * 0x1258u;
        s_cloth = MEM32(MEM32(0x4F0414) + (MEM32(record + 4) & 0xFFFFu) * 16u + 8u);
    }
    if (!s_cloth) return;
    s_passes = MEM16(s_cloth + CLOTH_PASSES);
    s_gravity = MEMF(s_cloth + CLOTH_GRAVITY);
    s_damping = MEMF(s_cloth + CLOTH_DAMPING);
    s_wind = MEMF(s_cloth + CLOTH_WIND);
    s_strength = MEMF(WIND_STRENGTH);
    keep = 1.0f - s_damping;
    if (keep < 0.0f) keep = 0.0f;
    drop = keep > 0.0f ? 1.0f - powf(keep, s_pace) : 1.0f;
    /* the same speed in the end: push / drop for a short picture is its share of that for a whole one */
    push = s_damping > 0.001f ? s_pace * drop / s_damping : s_pace * s_pace;
    if (s_passes > 1 && s_passes < 100)     /* as many in the console's picture: 3 are 1 and 2 */
        MEM16(s_cloth + CLOTH_PASSES) = (uint16_t)((float)s_passes * s_pace + (s_step ? 0.5f : 0.0f));
    MEMF(s_cloth + CLOTH_GRAVITY) = s_gravity * push;
    MEMF(s_cloth + CLOTH_WIND) = s_wind * push;
    MEMF(s_cloth + CLOTH_DAMPING) = 1.0f - (1.0f - drop) * s_ratio;
    if (!s_step) MEM32(WIND_LAST_PICTURE) = MEM32(PICTURE_NUMBER);  /* the wind turns with the console's pictures */
}

void h2_pace_cloth_end(void)
{
    if (!s_cloth) return;
    MEM16(s_cloth + CLOTH_PASSES) = s_passes;
    MEMF(s_cloth + CLOTH_GRAVITY) = s_gravity;
    MEMF(s_cloth + CLOTH_DAMPING) = s_damping;
    MEMF(s_cloth + CLOTH_WIND) = s_wind;
    if (!s_step) MEMF(WIND_STRENGTH) = s_strength;
    s_cloth = 0;
}
