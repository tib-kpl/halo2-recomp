/* downloader_stubs.c - halo2_downloader (the disc's Downloader.xbe): the names of the game's own files (h2_server.c,
 * h2_coop.c) that the shared ones call. No server and no lockstep trace here. */
#include <stdint.h>

volatile int g_h2_ctrace;                       /* the game's recomp_types.h: a call trace, never on */
void h2_ctrace_ret(uint32_t va) { (void)va; }

int h2_server_on(void) { return 0; }
int h2_server_headless(void) { return 0; }
int h2_server_cmd(const char *line, char *out, int n) { (void)line; if (n > 0) out[0] = 0; return 0; }
int h2_server_web_url(char *out, int n) { if (n > 0) out[0] = 0; return 0; }
int h2_server_web_set_password(const char *pw) { (void)pw; return 0; }
void h2_account_result_file(int result) { (void)result; }     /* h2_account.c: no recovery run here */

/* the capture build (-DH2_BUGCAPTURE=ON): its renderer, shared with the game, calls these; there is no capture in here */
#include <stdint.h>
void h2cap_frame(void) {}
int h2cap_write_jpg(const char *path, const uint8_t *bgra, uint32_t w, uint32_t h, uint32_t pitch, uint32_t max_w)
{ (void)path; (void)bgra; (void)w; (void)h; (void)pitch; (void)max_w; return 0; }
