/* h2_checkpoint.c -- checkpoints that cannot be read, and profiles that lose their folder while they get a new name.
 *
 * Checkpoints. The game keeps two files, savegame0.bin and savegame1.bin, and writes them in turn. To go back it takes the
 * running game apart first and then reads the file until the state in memory fits, without a limit: with a damaged file
 * it stood still for good, and with a file that ended early it went on with half a checkpoint. Here the file is read
 * once before anything is taken apart. If it is not whole, the older copy serves, and without one the level starts anew,
 * as the game does itself when a checkpoint was not written. A checkpoint that could not be written is told to the player.
 *
 * Names. A profile with a new name gets a new folder: the campaign save is copied, the old folder deleted, and only then
 * the profile written, so that a full disk or a crash in between left neither. The old folder now goes last, after the new
 * profile is whole; if it is not, the new folder goes and the old one stays. A campaign save that is there but cannot
 * be opened stops the change instead of being left behind, and a name that is taken deletes nothing. The game's list of
 * saves gets the new name too: its lock compares thread ids, which are all 0 here, so the list kept the old name.
 *
 * Patch 68 of analysis/apply-gen-patches.py has the hooks. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gen/recomp_types.h"

#define SLOT        0x4F0434u       /* 16 bits: the copy that serves */
#define SELECTED    0x4F0432u       /* 8 bits: there is one */
#define PREVIOUS    0x4F0433u       /* 8 bits: and an older one */
#define HEADERS     0x4F0438u       /* the headers of both, HEADER_SIZE each */
#define HEADER_SIZE 0x1288u
#define CACHE_SIZE  0x50EBB8u
#define CACHE_VALID 0x50EBCAu       /* 8 bits a slot: written whole */
#define CACHE_FILES 0x50EBD0u
#define TRIES       5

/* the toolkit (kernel_saveguard.c, kernel_bridge.c, kernel_file.c) */
extern void (*xbox_save_failed_hook)(int restored);
void *xbox_HostHandle(uint32_t token);
long long xbox_FileCheckRead(void *h, uint32_t size, void *first, uint32_t keep);

static int s_tries;

/* the file of a slot is whole and is the checkpoint whose header the game kept */
static int whole(uint32_t slot)
{
    const uint32_t size = MEM32(CACHE_SIZE), kept = HEADERS + slot * HEADER_SIZE;
    uint8_t first[0x1250];
    long long got;
    if (!MEM8(CACHE_VALID + slot)) return 0;
    got = xbox_FileCheckRead(xbox_HostHandle(MEM32(CACHE_FILES + slot * 4)), size, first, sizeof first);
    if (got < 0) return 1;                      /* no way to tell: the game finds out by itself */
    if (got == (long long)size && !memcmp(first, (const void *)XBOX_PTR(kept), 8) &&
        !strncmp((const char *)first + 8, (const char *)XBOX_PTR(kept + 8), 0x100) &&
        !memcmp(first + 0x128, (const void *)XBOX_PTR(kept + 0x128), 4) &&
        !memcmp(first + 0x1248, (const void *)XBOX_PTR(kept + 0x1248), 2)) return 1;
    fprintf(stderr, "  [SAVE] checkpoint %u cannot be used: %lld of %u bytes read%s\n", slot, got, size,
            got == (long long)size ? ", but they are not the ones written" : "");
    fflush(stderr);
    return 0;
}

/* The game is about to go back to its checkpoint; nothing is taken apart yet. */
void h2_checkpoint_pick(void)
{
    const uint32_t slot = MEM16(SLOT) & 1u;
    s_tries = 0;
    if (whole(slot)) return;
    if (MEM8(PREVIOUS) && whole(slot ^ 1u)) {
        MEM16(SLOT) = (uint16_t)(slot ^ 1u);
        MEM8(PREVIOUS) = 0;                     /* the newer one is given up, as after five deaths in a row */
        fprintf(stderr, "  [SAVE] going back to the checkpoint before it\n");
    } else {
        MEM8(CACHE_VALID + slot) = 0;           /* the game starts the level anew */
        fprintf(stderr, "  [SAVE] no checkpoint is left: the level starts anew\n");
    }
    fflush(stderr);
}

/* After a read into the running game: 0 it is there, 1 read again, 2 give up. */
int h2_checkpoint_read(int complete, int fits)
{
    if (complete && fits) return 0;
    if (++s_tries < TRIES) return 1;
    fprintf(stderr, "  [SAVE] the checkpoint could not be read %d times: the level starts anew\n", s_tries);
    fflush(stderr);
    return 2;
}

/* A checkpoint's write has ended. */
void h2_checkpoint_written(uint32_t slot)
{
    slot &= 1u;
    if (MEM8(CACHE_VALID + slot)) return;
    fprintf(stderr, "  [SAVE] checkpoint %u was not written whole (is the disk full?)\n", slot);
    fflush(stderr);
    if (xbox_save_failed_hook) xbox_save_failed_hook(MEM8(PREVIOUS) && MEM8(CACHE_VALID + (slot ^ 1u)));
}

/* One change of a name runs at a time: the game waits for the last one. */
static uint32_t s_renamed;      /* the job whose new folder is ready for the profile */
static int s_made;              /* the new folder is this job's own */

void h2_rename_folder(int made) { s_made = made; }
int  h2_rename_folder_made(void) { return s_made; }
void h2_rename_ready(uint32_t file) { s_renamed = file; }
int  h2_rename_finish(uint32_t file)
{
    if (!file || s_renamed != file) return 0;       /* a save without a new name */
    s_renamed = 0;
    return 1;
}
/* 1: the campaign save is there but would not open (error: the game's own number) */
int  h2_rename_blocked(uint32_t error)
{
    if (error == 2 || error == 3) return 0;         /* no such file, no such folder */
    fprintf(stderr, "  [SAVE] the campaign save could not be opened (error %u): the profile keeps its name\n", error);
    fflush(stderr);
    if (xbox_save_failed_hook) xbox_save_failed_hook(1);
    return 1;
}
/* a number of its own for each thread, never 0 */
uint32_t h2_rename_thread(void)
{
    static RECOMP_TLS char t_own;
    const uint32_t id = (uint32_t)((uintptr_t)&t_own >> 2);
    return id ? id : 1;
}
