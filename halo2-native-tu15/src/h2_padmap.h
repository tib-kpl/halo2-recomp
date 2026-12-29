/* h2_padmap.h -- which button does what in play: the player's own controller buttons, and keys that do what the
 * controls menu says whatever the Halo 2 profile's Thumbsticks and Button Layout are. See h2_padmap.c. */
#ifndef H2_PADMAP_H
#define H2_PADMAP_H

/* the settings, in this order everywhere (settings.h pad[], settings_table.json, app_menu.c, the menus' rows) */
enum { H2P_JUMP, H2P_MELEE, H2P_ACTION, H2P_SWITCH, H2P_GRENADE_TYPE, H2P_LIGHT, H2P_FIRE, H2P_GRENADE, H2P_CROUCH,
       H2P_ZOOM, H2P_SCORE, H2P_PAUSE, H2P_STICKS, H2P_COUNT };
/* a button setting's value: 0 A, 1 B, 2 X, 3 Y, 4 LB, 5 RB, 6 LT, 7 RT, 8 left stick click, 9 right stick click,
 * 10-13 D-pad up, down, left, right, 14 Back, 15 Start */
#define H2P_NBUTTON 16
/* H2P_STICKS: 0 as in the Halo 2 profile, 1 left moves and right looks, 2 right moves and left looks */
#define H2P_DEFAULTS { 0, 1, 2, 3, 4, 5, 7, 6, 8, 9, 14, 15, 0 }

/* the settings in use from now on (values out of range: the default) */
void h2_padmap_apply(const int v[H2P_COUNT]);
/* the other action a button setting's button has too, or -1 */
static inline int h2_padmap_shared(const int v[H2P_COUNT], int which)
{
    int i;
    for (i = 0; which >= 0 && which < H2P_STICKS && i < H2P_STICKS; i++)
        if (i != which && v[i] == v[which]) return i;
    return -1;
}
/* 1 in play with no menu over it: the layouts and the player's own buttons apply */
int h2_padmap_playing(void);

/* the profile's Xbox buttons, numbered as the game does: 0-7 the analog A, B, X, Y, Black, White, left and right
 * trigger, 8-15 D-pad up, down, left, right, Start, Back, left and right stick click */
/* presses, in pad 0's state, the Xbox button that does the standard layout's `button` (6: the grenade, or the left
 * weapon while dual wielding) */
void h2_padmap_press(unsigned short *buttons, unsigned char *analog, int button);
void h2_padmap_release(unsigned short *buttons, unsigned char *analog, int button);

/* the button prompts (h2_buttons.c): the game names Xbox button `button`; which key map control (keys) or which of the
 * controller's buttons does that now. Numbered as above. */
int h2_padmap_prompt(int button, int keys);
/* changes when a prompt's answer may have */
unsigned h2_padmap_prompt_gen(void);

#endif
