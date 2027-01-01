/* The solo campaign: data\bot_ckpt.bin, a kept copy of a checkpoint (data\Cache\savegame0/1.bin), back into the running game
 * (2026-12-28: Save and Quit missed its row, the game was closed, and the menu's save was an hour old; the checkpoint itself was
 * still in the copies). It goes into the game's two checkpoint files through its own handles, and its header into the two the game
 * keeps in memory: the game takes only a file that fits its header, and goes to the level's part named there (+0x1248) before it
 * reads (h2_checkpoint.c). Then as the pause menu's Revert to Checkpoint. */
HANDLE xbox_HostHandle(uint32_t token);
#define CKP_SIZE 0x40B000u
/* 2026-12-29, after a night of 950 deaths on one checkpoint with two empty guns: he keeps a copy of the last checkpoint that had
 * rounds (data\bot_keep.bin) and goes back to it after 15 deaths on an empty one; and five minutes on one spot (three hours in a
 * corner, the same night): back to the last checkpoint */
static int s_ckp_rounds; static DWORD s_life_t; static V3 s_solo_me;
static DWORD s_ckp_back, s_ck_seen_t, s_think_t;
/* the pause menu's Save and Quit: when bot_quit.txt asks for it, or when nobody has looked for half an hour (the watcher renews
 * bot_ping.txt) and he gets nowhere: 40 deaths, or 45 minutes, without a new checkpoint. Getting on, he plays on alone */
static void ckp_quit(DWORD now, uint32_t sum)
{
    static uint32_t was; static DWORD t0, life, asked; static int dead; WIN32_FILE_ATTRIBUTE_DATA fa; FILETIME ft; ULARGE_INTEGER a, b; char p[MAX_PATH], q[MAX_PATH]; int want = 0;
    if (asked && now - asked < 60000) return;
    if (!t0 || (sum != was && now - s_ckp_back > 8000)) { t0 = now; dead = 0; }
    was = sum;
    if (life != s_life_t) { life = s_life_t; dead++; }
    bot_path(p, sizeof p, "bot_quit.txt");
    if (GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES) { bot_path(q, sizeof q, "bot_quit.done"); want = MoveFileExA(p, q, MOVEFILE_REPLACE_EXISTING); }
    else if (dead >= 40 || now - t0 > 2700000) {
        bot_path(p, sizeof p, "bot_ping.txt");
        if (GetFileAttributesExA(p, GetFileExInfoStandard, &fa)) {
            GetSystemTimeAsFileTime(&ft); a.LowPart = ft.dwLowDateTime; a.HighPart = ft.dwHighDateTime; b.LowPart = fa.ftLastWriteTime.dwLowDateTime; b.HighPart = fa.ftLastWriteTime.dwHighDateTime;
            if (a.QuadPart > b.QuadPart && (a.QuadPart - b.QuadPart) / 10000000 > 1800) want = 2;
        }
    }
    if (!want) return;
    asked = now; t0 = 0;
    bot_log("[BOT] save and quit: %s (%d deaths since the last new checkpoint)\n", want == 1 ? "asked for" : "nobody is watching and he gets nowhere", dead);
    MEM8(0x556E01) = 1;
}
static void ckp_guard(DWORD now)
{
    static uint32_t sum; static DWORD at, life, look, still_t; static int saved = 1, dead, empty, first; static V3 spot;
    uint32_t h = MEM16(0x4F0434), i; char a[MAX_PATH], b[MAX_PATH], nm[40];
    if (!MEM8(0x4F0432)) return;
    for (i = 0; i < 0x1288; i += 4) h = h * 31 + MEM32(0x4F0438 + (MEM16(0x4F0434) & 1) * 0x1288 + i);
    if (h != sum) { first = !sum; sum = h; at = now; saved = 0; dead = empty = 0; }
    ckp_quit(now, sum);
    if (!saved && now - at > 2500) {
        saved = 1;
        s_ck_seen_t = now;
        if (s_ckp_rounds >= (first ? 100 : 40)) {      /* the one a game was loaded from is old: a poor one is not kept over a good one */
            snprintf(nm, sizeof nm, "Cache\\savegame%d.bin", MEM16(0x4F0434) & 1);
            bot_path(a, sizeof a, nm); bot_path(b, sizeof b, "bot_keep.bin");
            bot_log("[BOT] checkpoint with %d rounds: %s\n", s_ckp_rounds, CopyFileA(a, b, FALSE) ? "kept" : "not copied");
        } else bot_log("[BOT] checkpoint with only %d rounds: the one kept before stays\n", s_ckp_rounds);
    }
    if (life != s_life_t) { life = s_life_t; look = now; still_t = now; spot = s_solo_me; dead++; }
    if (look && now - look > 1500) { look = 0; if (s_ckp_rounds < 10) empty++; }
    if (dead >= 5 && empty >= 4) {
        dead = empty = 0;
        bot_path(a, sizeof a, "bot_keep.bin"); bot_path(b, sizeof b, "bot_ckpt.bin");
        bot_log("[BOT] 5 deaths on a checkpoint with empty guns: %s\n", CopyFileA(a, b, FALSE) ? "back to the kept one" : "none kept");
    }
    if (now - s_think_t > 3000) still_t = now;      /* a cutscene: it went back to the start of the end scene of Uprising */
    if (dist3d(s_solo_me, spot) > 2.5f || !still_t) { spot = s_solo_me; still_t = now; }
    else if (now - still_t > (s_maus_t0 && now - s_maus_t0 < 900000 && strstr(s_mem_map, "07a_") ? 720000u : 300000u)      /* the Mausoleum's hall ends by itself after ten minutes */) {
        still_t = now;
        bot_log("[BOT] five minutes at %.1f %.1f %.1f: back to the last checkpoint\n", spot.x, spot.y, spot.z);
        MEM8(0x556E04) = 1; MEM8(0x556E05) = 1; MEM8(0x556DFF) = 1;
    }
}
static DWORD s_ckp_back;      /* when it went back to a kept checkpoint */
static void ckp_tick(void)      /* game thread, every tick */
{
    static DWORD look; static uint8_t *b;
    DWORD now = GetTickCount(), got = 0, put; char p[MAX_PATH], q[MAX_PATH]; HANDLE f; int ok, k, n = 0;
    if (!s_solo || s_mode != BOT_LEAD || now - look < 1000) return;      /* s_solo keeps its last value once the bot is off: a player goes on alone */
    look = now;
    ckp_guard(now);
    bot_path(p, sizeof p, "bot_ckpt.bin");
    if (GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) return;
    if (!b && !(b = (uint8_t *)malloc(CKP_SIZE))) return;
    f = CreateFileA(p, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;      /* still being copied */
    ok = ReadFile(f, b, CKP_SIZE, &got, NULL) && got == CKP_SIZE;
    CloseHandle(f);
    bot_path(q, sizeof q, "bot_ckpt.done"); MoveFileExA(p, q, MOVEFILE_REPLACE_EXISTING);
    if (!ok || !s_mem_map[0] || memchr(b + 8, 0, 0x100) == NULL || !strstr((char *)b + 8, s_mem_map)) { bot_log("[BOT] kept checkpoint: not used (%u bytes, not of %s)\n", got, s_mem_map); return; }
    if (!MEM8(0x4F0432)) { bot_log("[BOT] kept checkpoint: not used, the game has none of its own yet\n"); return; }
    for (k = 0; k < 2; k++) {
        LARGE_INTEGER zero = { 0 }, was;
        HANDLE h = MEM8(0x50EBCA + k) ? xbox_HostHandle(MEM32(0x50EBD0 + k * 4)) : NULL;
        if (!h || h == INVALID_HANDLE_VALUE || !SetFilePointerEx(h, zero, &was, FILE_CURRENT)) continue;
        SetFilePointerEx(h, zero, NULL, FILE_BEGIN);
        ok = WriteFile(h, b, CKP_SIZE, &put, NULL) && put == CKP_SIZE;
        SetFilePointerEx(h, was, NULL, FILE_BEGIN);
        if (ok) { memcpy((void *)XBOX_PTR(0x4F0438 + k * 0x1288), b, 0x1288); n |= 1 << k; }
        else bot_log("[BOT] kept checkpoint: file %d not written (error %lu)\n", k, GetLastError());
    }
    if (!(n >> (MEM16(0x4F0434) & 1) & 1)) { bot_log("[BOT] kept checkpoint: not used, the file that serves (%d) was not written\n", MEM16(0x4F0434) & 1); return; }
    s_ckp_back = now;
    MEM8(0x556E04) = 1; MEM8(0x556E05) = 1; MEM8(0x556DFF) = 1;
    bot_log("[BOT] kept checkpoint: %s, part %d, in files %d: reverting to it\n", s_mem_map, (int)(int16_t)(b[0x1248] | b[0x1249] << 8), n);
}
