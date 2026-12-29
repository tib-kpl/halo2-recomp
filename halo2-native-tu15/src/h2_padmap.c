/*
 * h2_padmap.c -- which button does what in play (a left-handed player's report, 2026-12-28).
 *
 * Hand-written; reads game state, writes only the pads' states as the pad poll builds them.
 *
 * Halo 2's own profile settings Thumbsticks and Button Layout sit between the pad and the game: retail's
 * input_apply_layouts (0x0021E650 here) copies pad n's buttons into the game's actions through the pad's preferences,
 * 0x1C bytes each from 0x52D4A8:
 *   +0x08  char [16]: the Xbox button of each action (0 jump, 1 switch grenade, 2 use or reload, 3 switch weapon,
 *          4 melee, 5 flashlight, 6 grenade, 7 fire, 8 start, 9 back, 10 crouch, 11 zoom, 12 and 13 lean, 14 accept,
 *          15 cancel), buttons numbered as in h2_padmap.h;
 *   +0x18  short, the sticks: 0 left moves, right looks; 1 swapped (Southpaw); 2 the sideways halves swapped (Legacy);
 *          3 the up and down halves swapped (Legacy Southpaw).
 * While dual wielding the trigger opposite the one that fires fires the left weapon, whatever the layout.
 *
 * Keys: the key map (keymap.ini) turns a key into the pad's input, so with Southpaw the Forward key looked up and the
 * Look keys walked, while the controls menu said otherwise. Here the keyboard's state is written as the standard
 * layout and turned round so that, after the game's own layouts, each key does what its row says.
 *
 * Controllers: with every setting at its default a pad goes to the game untouched and the profile's layouts work as
 * always. Buttons of the player's own (CONTROLLER in the menus) replace the profile's Button Layout: the pad's buttons
 * are read as actions and turned round the same way. Thumbsticks can stay the profile's or be set here.
 *
 * Only in play: the menus, the START menu, a pause and our own menus read the real buttons (A accepts, B goes back), so
 * no setting can lock a player out. A changed button held while that changes counts again once it was let go.
 */
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "h2_padmap.h"

static const uint8_t DEF[H2P_COUNT] = H2P_DEFAULTS;
#define NACT (H2P_STICKS)

#ifdef H2_DOWNLOADER        /* another program with other addresses, and only menus */
void h2_padmap_apply(const int v[H2P_COUNT]) { (void)v; }
int h2_padmap_playing(void) { return 0; }
int h2_padmap_prompt(int button, int keys) { (void)keys; return button; }
unsigned h2_padmap_prompt_gen(void) { return 0; }
void h2_padmap_press(unsigned short *b, unsigned char *a, int n) { if (n < 8) a[n] = 255; else *b |= (unsigned short)(1u << (n - 8)); }
void h2_padmap_release(unsigned short *b, unsigned char *a, int n) { if (n < 8) a[n] = 0; else *b &= (unsigned short)~(1u << (n - 8)); }
#else

#include "input/xinput_xbox.h"
#include "gen/recomp_types.h"

/* overrides/xinput_device.c and the toolkit's xinput_device.c (Android) call these for each poll */
extern void (*xbox_input_pad_map)(DWORD port, XBOX_INPUT_STATE *s);
extern void (*xbox_input_key_map)(XBOX_INPUT_STATE *s);
extern int halo2_in_play(void);
extern int halo2_overlay_active(void);

/* setting value -> Xbox button */
static const uint8_t VAL_BTN[H2P_NBUTTON] = { 0, 1, 2, 3, 4, 5, 6, 7, 14, 15, 8, 9, 10, 11, 13, 12 };
/* setting -> the standard layout's Xbox button for that action */
static const uint8_t ACT_BTN[NACT] = { 0, 1, 2, 3, 4, 5, 7, 6, 14, 15, 13, 12 };
/* Xbox button -> the game's action it has in the standard layout; -1 none */
static const int8_t BTN_ACTION[16] = { 0, 4, 2, 3, 1, 5, 6, 7, -1, -1, 12, 13, 8, 9, 10, 11 };

static volatile uint8_t s_src[16];      /* per standard Xbox button: the controller's button that does it (0xFF none) */
static volatile uint16_t s_changed;     /* the controller's buttons that do something else than on their own */
static volatile int s_sticks, s_custom;
static volatile int s_port;             /* the port last played on: the prompts follow its profile */

/* ---- in play? ---- */
#ifdef _WIN32
int h2_mouse_menu_open(void);           /* h2_mouse.c */
static int menu_open(void) { return h2_mouse_menu_open(); }
#else
/* h2_mouse.c's rules: the START menu is screen 195, its object carries the vtable 0x45F568 while it lives; the
 * campaign's pause sets the game time's paused byte */
static volatile uint32_t s_pause_screen;
void h2_mouse_screen_opened(uint32_t id) { if (id == 195u) s_pause_screen = g_edi; }
static int menu_open(void)
{
    uint32_t o = s_pause_screen, gt = MEM32(0x51DF54u);
    if (o >= 0x10000u && o < 0x84000000u && MEM32(o) == 0x0045F568u) return 1;
    return gt >= 0x10000u && gt < 0x84000000u && MEM8(gt + 1) != 0;
}
#endif
static int playing(void) { return halo2_in_play() && !halo2_overlay_active() && !menu_open(); }
int h2_padmap_playing(void) { return playing(); }
/* the prompts keep the buttons of play while our own menu lies over the game */
static int prompts_in_play(void) { return halo2_in_play() && !menu_open(); }

/* ---- the profile's layouts ---- */
#define PREFS(port) (0x52D4A8u + (uint32_t)(port) * 0x1Cu)

/* the Xbox button this profile has for the standard layout's button b */
static int prof_btn(int port, int b)
{
    int a = BTN_ACTION[b], g;
    if (a < 0) return b;
    g = MEM8(PREFS(port) + 8u + (uint32_t)a);
    return g < 16 ? g : b;
}
static int prof_sticks(int port)
{
    int s = (int16_t)MEM16(PREFS(port) + 0x18u);
    return s >= 0 && s <= 3 ? s : 0;
}
static int prof_plain(int port)
{
    int b;
    if (prof_sticks(port)) return 0;
    for (b = 0; b < 16; b++) if (prof_btn(port, b) != b) return 0;
    return 1;
}

/* What the left trigger does now for local player n: 0 a grenade, 1 the left weapon (dual wielding), 2 a vehicle seat.
 * The player's control entry (0x94 bytes each from *0x4F9B54 + 0x14) starts with the unit's datum; unit +0x14 its
 * parent (a vehicle), +0x213 the weapon in its left hand (h2_keys.c). */
static int hand(int n)
{
    uint32_t pc = MEM32(0x4F9B54u), objs = MEM32(0x4ECBD0u), u, data, size, e;
    if (pc < 0x10000u || objs < 0x10000u) return 0;
    u = MEM32(pc + 0x14u + (uint32_t)n * 0x94u);
    size = MEM32(objs + 0x24u); data = MEM32(objs + 0x44u);
    if (u == 0xFFFFFFFFu || !data || !size || size > 0x4000u || (u & 0xFFFFu) >= MEM32(objs + 0x38u)) return 0;
    e = data + (u & 0xFFFFu) * size;
    if (MEM16(e) != (uint16_t)(u >> 16) || !(u = MEM32(e + 8u))) return 0;
    if (MEM32(u + 0x14u) != 0xFFFFFFFFu) return 2;
    return (int8_t)MEM8(u + 0x213u) >= 0 ? 1 : 0;
}

/* the Xbox buttons to press for the standard layout's button b: one, or two in a vehicle */
static int prof_btns(int port, int b, int out[2])
{
    int g = prof_btn(port, b), other;
    out[0] = g;
    if (b != 6) return 1;
    other = prof_btn(port, 7) == 6 ? 7 : 6;         /* the trigger opposite the one that fires */
    if (other == g) return 1;
    switch (hand(port)) {
    case 1: out[0] = other; return 1;
    case 2: out[1] = other; return 2;
    default: return 1;
    }
}

/* ---- a pad's state as 16 buttons ---- */
static void get16(const XBOX_GAMEPAD *g, uint8_t v[16])
{
    int i;
    for (i = 0; i < 8; i++) { v[i] = g->bAnalogButtons[i]; v[8 + i] = (g->wButtons >> i) & 1 ? 255 : 0; }
}
static void put16(XBOX_GAMEPAD *g, const uint8_t v[16])
{
    int i;
    g->wButtons &= (WORD)~0xFFu;
    for (i = 0; i < 8; i++) {
        g->bAnalogButtons[i] = v[i];
        if (v[8 + i] > 30) g->wButtons |= (WORD)(1u << i);
    }
}

/* the standard layout's buttons -> the profile's */
static void to_profile(int port, XBOX_GAMEPAD *g)
{
    uint8_t in[16], out[16];
    int b, i, n, to[2];
    get16(g, in);
    memset(out, 0, sizeof out);
    for (b = 0; b < 16; b++) {
        if (!in[b]) continue;
        n = prof_btns(port, b, to);
        for (i = 0; i < n; i++) if (in[b] > out[to[i]]) out[to[i]] = in[b];
    }
    put16(g, out);
}
/* left moves, right looks -> the profile's sticks (each layout undoes itself) */
static void sticks_to(int layout, XBOX_GAMEPAD *g)
{
    SHORT t;
    if (layout == 1 || layout == 2) { t = g->sThumbLX; g->sThumbLX = g->sThumbRX; g->sThumbRX = t; }
    if (layout == 1 || layout == 3) { t = g->sThumbLY; g->sThumbLY = g->sThumbRY; g->sThumbRY = t; }
}

/* ---- the hooks ---- */
static void key_map(XBOX_INPUT_STATE *s)
{
    static int said = -1;
    int on = playing() && !prof_plain(0);
    if (on != said) {
        said = on;
        if (on) fprintf(stderr, "[PADMAP] keys turned round for the profile's layouts (thumbsticks %d, buttons %s)\n",
                        prof_sticks(0), prof_btn(0, 7) == 7 && prof_btn(0, 1) == 1 ? "default" : "changed");
    }
    if (!on) return;
    to_profile(0, &s->Gamepad);
    sticks_to(prof_sticks(0), &s->Gamepad);
}

static void pad_map(DWORD port, XBOX_INPUT_STATE *s)
{
    static struct { int play; uint16_t held; } was[XBOX_MAX_CONTROLLERS];
    uint8_t in[16], out[16];
    uint16_t down = 0;
    int b, play, custom = s_custom, sticks = s_sticks;
    XBOX_GAMEPAD *g = &s->Gamepad;
    if (port >= XBOX_MAX_CONTROLLERS) return;
    get16(g, in);
    for (b = 0; b < 16; b++) if (in[b] > 30) down |= (uint16_t)(1u << b);
    if (down) s_port = (int)port;
    if (!custom && !sticks) { was[port].held = 0; return; }
    play = playing();
    if (play != was[port].play) {
        was[port].play = play;
        was[port].held = custom ? (uint16_t)(down & s_changed) : 0;
    }
    was[port].held &= down;
    for (b = 0; b < 16; b++) if (was[port].held >> b & 1) in[b] = 0;
    if (!play) { put16(g, in); return; }
    if (custom) {
        memset(out, 0, sizeof out);
        for (b = 0; b < 16; b++) if (s_src[b] < 16) out[b] = in[s_src[b]];
        put16(g, out);
        if (port < 4) to_profile((int)port, g);
    }
    if (sticks) {
        if (sticks == 2) sticks_to(1, g);
        if (port < 4) sticks_to(prof_sticks((int)port), g);
    }
}

void h2_padmap_apply(const int v[H2P_COUNT])
{
    uint8_t src[16];
    uint16_t used = 0, changed = 0;
    int i, b, custom = 0;
    memset(src, 0xFF, sizeof src);
    for (i = 0; i < NACT; i++) {
        int val = v[i] >= 0 && v[i] < H2P_NBUTTON ? v[i] : DEF[i];
        if (val != DEF[i]) custom = 1;
        src[ACT_BTN[i]] = VAL_BTN[val];
        used |= (uint16_t)(1u << VAL_BTN[val]);
        if (VAL_BTN[val] != ACT_BTN[i]) changed |= (uint16_t)(1u << VAL_BTN[val] | 1u << ACT_BTN[i]);
    }
    for (b = 8; b < 12; b++)                    /* a D-pad direction with no action stays itself */
        if (!(used >> b & 1)) src[b] = (uint8_t)b;
    for (b = 0; b < 16; b++) s_src[b] = src[b];
    s_changed = changed;
    i = v[H2P_STICKS] >= 0 && v[H2P_STICKS] <= 2 ? v[H2P_STICKS] : 0;
    if (custom != s_custom || i != s_sticks)
        fprintf(stderr, "[PADMAP] controller buttons: %s, thumbsticks: %s\n", custom ? "the player's own" : "the profile's",
                i == 1 ? "left moves" : i == 2 ? "right moves" : "the profile's");
    s_custom = custom;
    s_sticks = i;
    xbox_input_pad_map = pad_map;
    xbox_input_key_map = key_map;
}

/* ---- h2_keys.c: buttons its own keys press ---- */
void h2_padmap_press(unsigned short *buttons, unsigned char *analog, int button)
{
    int to[2] = { button, 0 }, n = 1, i;
    if (playing()) n = prof_btns(0, button, to);
    for (i = 0; i < n; i++)
        if (to[i] < 8) analog[to[i]] = 255; else *buttons |= (unsigned short)(1u << (to[i] - 8));
}
void h2_padmap_release(unsigned short *buttons, unsigned char *analog, int button)
{
    int g = playing() ? prof_btn(0, button) : button;
    if (g < 8) analog[g] = 0; else *buttons &= (unsigned short)~(1u << (g - 8));
}

/* ---- h2_buttons.c ---- */
int h2_padmap_prompt(int button, int keys)
{
    int port = keys || s_port > 3 ? 0 : s_port, b, i, n, to[2];
    if (button < 0 || button > 15 || (!keys && !s_custom) || !prompts_in_play()) return button;
    for (b = 0; b < 16; b++) {
        n = prof_btns(port, b, to);
        for (i = 0; i < n; i++)
            if (to[i] == button) return keys ? b : (s_src[b] < 16 ? s_src[b] : button);
    }
    return button;
}

unsigned h2_padmap_prompt_gen(void)
{
    unsigned h = 0, b;
    int port = s_port > 3 ? 0 : s_port;
    if (!prompts_in_play()) return 0;
    if (s_custom) for (b = 0; b < 16; b++) h = h * 31u + s_src[b] + 1u;
    for (b = 0; b < 16; b++) h = h * 31u + (unsigned)prof_btn(0, (int)b) + (unsigned)prof_btn(port, (int)b) * 16u;
    return h * 4u + (unsigned)hand(port) + 1u;
}
#endif
