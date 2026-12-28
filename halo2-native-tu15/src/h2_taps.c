/* h2_taps.c -- quick presses between two game steps. In a file of its own: Android has no h2_keys.c. */
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include "gen/recomp_types.h"

/* Quick presses between two game steps (GitHub issue #66). The game steps 30 times a second and takes each local
 * player's action as it stands then: every picture replaces the one before (0x6A460 hands them over). At 60 pictures
 * a second every other picture has no step, so a press that was over by the next picture was lost, and with it the
 * confirm press, which the game gives for one picture only. Such a press is kept for the next step here. Only what
 * the last step did not have already counts, so held buttons and their release are as before.
 * An action is 0x5C bytes: +0 buttons, +0x14 / +0x18 the two triggers, +0x1C (word) X, Y and confirm. */
#define ACTION_BYTES   0x5Cu
#define TAP_BUTTONS    0x26734076u  /* jump, light, equipment, melee, fire, left trigger, fire keys, switches, grenade, B */
#define TAP_FLAGS      0x0111u      /* X down, Y down, confirm */
#define TAP_KEEP_MS    60u          /* no longer: a press from before a pause must not come out after it */

typedef struct {
    uint32_t sent_b, sent_f;        /* the last picture's action, as handed over */
    uint32_t had_b, had_f;          /* what the last game step was given */
    uint32_t kept_b, kept_f;        /* presses no step has had yet */
    float main, off;                /* the triggers' pressure that went with them */
    uint32_t tick, ms;              /* the step counter then; when a press was last kept */
    int valid;
} Taps;

static void taps_merge(Taps *t, uint32_t tick, uint32_t now, uint32_t *buttons, uint32_t *flags, float *main, float *off)
{
    if (!t->valid || tick != t->tick) {     /* a step took the last picture's action */
        t->had_b = t->valid ? t->sent_b : *buttons;
        t->had_f = t->valid ? t->sent_f : *flags;
        t->kept_b = t->kept_f = 0;
        t->valid = 1;
        t->tick = tick;
    } else if (now - t->ms > TAP_KEEP_MS) {
        t->kept_b = t->kept_f = 0;
    }
    {
        uint32_t new_b = *buttons & ~t->had_b & TAP_BUTTONS, new_f = *flags & ~t->had_f & TAP_FLAGS;
        if (new_b | new_f) {
            t->kept_b |= new_b;
            t->kept_f |= new_f;
            t->ms = now;
            if (*main > 0.0f) t->main = *main;
            if (*off > 0.0f) t->off = *off;
        }
    }
    if ((t->kept_b & 0x00010040u & ~*buttons) && *main <= 0.0f) *main = t->main;
    if ((t->kept_b & 0x00624000u & ~*buttons) && *off <= 0.0f) *off = t->off;
    *buttons |= t->kept_b;
    *flags |= t->kept_f;
    t->sent_b = *buttons;
    t->sent_f = *flags;
}

/* Called just before the hand-over, with the four players' actions and the mask of those in use. */
void h2_keys_actions(uint32_t actions, uint32_t mask)
{
    static Taps taps[4];
    uint32_t now = GetTickCount(), tick = MEM32(0x4F2C5C);
    int i;
    for (i = 0; i < 4; i++) {
        uint32_t a = actions + (uint32_t)i * ACTION_BYTES, b, f, word;
        float m, o;
        if (!(mask & (1u << i))) { taps[i].valid = 0; continue; }
        b = MEM32(a);
        word = MEM32(a + 0x1C);
        f = word & 0xFFFFu;
        { uint32_t v = MEM32(a + 0x14); memcpy(&m, &v, 4); v = MEM32(a + 0x18); memcpy(&o, &v, 4); }
        taps_merge(&taps[i], tick, now, &b, &f, &m, &o);
        MEM32(a) = b;
        MEM32(a + 0x1C) = (word & 0xFFFF0000u) | f;
        { uint32_t v; memcpy(&v, &m, 4); MEM32(a + 0x14) = v; memcpy(&v, &o, 4); MEM32(a + 0x18) = v; }
    }
}
