/* app_setup.c (libh2setup.so): the app's first-run setup (SetupActivity.java) runs the PC importers in-process:
 * installer/halo2_import.c (--prepare: the game's files from the player's disc image, title update 1.5 made with the
 * included patches) and installer/halo2_mappack.c (the Multiplayer Map Pack disc's maps), on installer/posix.
 *
 * The disc images come from Android's file picker as open file descriptors (an app may not read another app's or
 * the Download folder's files by path), handed to the importers as /proc/self/fd/<n>, which only this process can
 * open: so the importers run here, not as programs of their own. Their stdout (progress lines) is read through a
 * pipe while they run; SetupActivity polls nativeProgress() for the bar.
 *
 * H2_TOOL_DIR (posix.c GetModuleFileNameW): the folder the patches/ were unpacked to, where the importer looks. */
#include <jni.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include "mapzip_manifest.h"

int h2_import_wmain(int argc, wchar_t **argv);
int h2_mappack_wmain(int argc, wchar_t **argv);
int h2_voices_wmain(int argc, wchar_t **argv);
int h2_vista_main(int argc, char **argv);       /* installer/halo2_vista.cpp */

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static double s_frac;                 /* 0..1 of the whole setup */
static char s_text[256];              /* what is being done */
static char s_error[512];             /* the importer's reason, when it fails */
static double s_lo, s_hi;             /* the running step's share of the bar */
static char s_voice[4];               /* the language a voice disc speaks ("es"), once known */

static void set_text(const char *t)
{
    pthread_mutex_lock(&s_lock);
    snprintf(s_text, sizeof s_text, "%s", t);
    pthread_mutex_unlock(&s_lock);
}

/* one line of an importer's output */
static void on_line(char *line)
{
    double f;
    unsigned long long done, total;
    int n = 0;
    pthread_mutex_lock(&s_lock);
    if (sscanf(line, "progress %lf %n", &f, &n) == 1) {             /* halo2_import --prepare */
        s_frac = s_lo + (s_hi - s_lo) * f;
        if (n > 0 && line[n]) snprintf(s_text, sizeof s_text, "%s", line + n);
    } else if (sscanf(line, "PROGRESS %llu %llu", &done, &total) == 2 && total) {   /* halo2_mappack */
        s_frac = s_lo + (s_hi - s_lo) * (double)done / (double)total;
    } else if (!strncmp(line, "wrong-input ", 12)) {                 /* "wrong-input <id> <reason>": the best reason */
        const char *sp = strchr(line + 12, ' ');
        snprintf(s_error, sizeof s_error, "%s", sp ? sp + 1 : line + 12);
    } else if (!strncmp(line, "LANG ", 5)) {                         /* halo2_voices */
        snprintf(s_voice, sizeof s_voice, "%.2s", line + 5);
    } else if (!strncmp(line, "ERROR ", 6) && !s_error[0]) {
        snprintf(s_error, sizeof s_error, "%s", line + 6);
    }
    pthread_mutex_unlock(&s_lock);
}

static void *reader(void *arg)
{
    FILE *f = fdopen((int)(intptr_t)arg, "r");
    char line[1024];
    if (!f) return NULL;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        on_line(line);
    }
    fclose(f);
    return NULL;
}

/* runs one importer with its stdout read by reader() */
static int run_tool(int (*tool)(int, wchar_t **), int argc, const char *const *args)
{
    wchar_t *w[8];
    int fds[2], saved, i, r;
    pthread_t t;
    if (argc > 8 || pipe(fds) != 0) return 6;
    for (i = 0; i < argc; i++) {
        size_t n = mbstowcs(NULL, args[i], 0);
        if (n == (size_t)-1) n = 0;
        w[i] = calloc(n + 1, sizeof(wchar_t));
        if (w[i] && n) mbstowcs(w[i], args[i], n + 1);
    }
    fflush(stdout);
    saved = dup(1);
    dup2(fds[1], 1);
    close(fds[1]);
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_create(&t, NULL, reader, (void *)(intptr_t)fds[0]);
    r = tool(argc, w);
    fflush(stdout);
    dup2(saved, 1);                   /* the pipe's last writer closes: the reader sees its end */
    close(saved);
    pthread_join(t, NULL);
    for (i = 0; i < argc; i++) free(w[i]);
    return r;
}

/* The whole setup: the game files into <install>/game_files, then (map pack fd >= 0) the Map Pack's maps into
 * <install>/data. Returns the importer's exit code: 0 ok, 2-7 the game disc's (halo2_import.c), 8/9 the Map Pack's. */
JNIEXPORT jint JNICALL Java_org_halo2recomp_game_SetupActivity_nativeRun(JNIEnv *env, jclass cls, jstring jtools,
        jstring jinstall, jint game_fd, jint mappack_fd)
{
    const char *tools = (*env)->GetStringUTFChars(env, jtools, NULL);
    const char *install = (*env)->GetStringUTFChars(env, jinstall, NULL);
    char game[64], dest[1024], mappack[64], data[1024];
    int r;
    (void)cls;
    setenv("H2_TOOL_DIR", tools, 1);
    snprintf(game, sizeof game, "--game=/proc/self/fd/%d", (int)game_fd);
    snprintf(dest, sizeof dest, "%s/game_files", install);
    snprintf(data, sizeof data, "%s/data", install);
    pthread_mutex_lock(&s_lock);
    s_frac = 0; s_error[0] = 0;
    s_lo = 0; s_hi = mappack_fd >= 0 ? 0.8 : 1.0;
    pthread_mutex_unlock(&s_lock);
    set_text("Reading the Halo 2 disc image");
    {
        const char *const a[] = { "halo2_import", "--prepare", game, dest };
        r = run_tool(h2_import_wmain, 4, a);
    }
    if (r == 0 && mappack_fd >= 0) {
        pthread_mutex_lock(&s_lock);
        s_lo = 0.8; s_hi = 1.0; s_frac = 0.8;
        pthread_mutex_unlock(&s_lock);
        set_text("Installing the Map Pack maps");
        snprintf(mappack, sizeof mappack, "/proc/self/fd/%d", (int)mappack_fd);
        {
            const char *const a[] = { "halo2_mappack", mappack, data };
            r = run_tool(h2_mappack_wmain, 3, a);
        }
        if (r != 0) r = r == 6 ? 6 : r == 5 ? 9 : 8;
    }
    if (r == 0) {
        pthread_mutex_lock(&s_lock);
        s_frac = 1.0;
        pthread_mutex_unlock(&s_lock);
        set_text("Done");
    }
    (*env)->ReleaseStringUTFChars(env, jtools, tools);
    (*env)->ReleaseStringUTFChars(env, jinstall, install);
    return r;
}

/* A voice pack (VoicesActivity.java, its own process): the disc image open as fd, into <install>/Voices/<Language>.
 * lang "": the disc says which, else the player's choice. Returns halo2_voices.c's exit code. */
JNIEXPORT jint JNICALL Java_org_halo2recomp_game_VoicesActivity_nativeRun(JNIEnv *env, jclass cls, jstring jinstall,
        jint fd, jstring jlang)
{
    const char *install = (*env)->GetStringUTFChars(env, jinstall, NULL), *lang = (*env)->GetStringUTFChars(env, jlang, NULL);
    char disc[64];
    int r;
    (void)cls;
    snprintf(disc, sizeof disc, "/proc/self/fd/%d", (int)fd);
    pthread_mutex_lock(&s_lock);
    s_frac = 0; s_error[0] = 0; s_voice[0] = 0; s_lo = 0; s_hi = 1.0;
    pthread_mutex_unlock(&s_lock);
    {
        const char *const a[] = { "halo2_voices", disc, install, "--lang", lang };
        r = run_tool(h2_voices_wmain, lang[0] ? 5 : 3, a);
    }
    (*env)->ReleaseStringUTFChars(env, jinstall, install);
    (*env)->ReleaseStringUTFChars(env, jlang, lang);
    return r;
}
static int vista_wmain(int argc, wchar_t **argv)
{
    static char a[8][1024];
    char *p[9] = { 0 };
    int i;
    for (i = 0; i < argc && i < 8; i++) {
        if (wcstombs(a[i], argv[i], sizeof a[i] - 1) == (size_t)-1) a[i][0] = 0;
        p[i] = a[i];
    }
    return h2_vista_main(argc, p);
}

/* Add maps (MapsActivity.java, its own process). fd >= 0: a disc image; the Xbox one is the Map Pack's, a PC one Halo 2
 * for Windows Vista's (Uplift and District are built from it and the installed game). Else files: a folder of loose map
 * files (halo2_mappack --files), or with vista set the Vista disc's own map files. Returns the importers' exit codes:
 * 0 ok, 2 not readable, 3/4 not such a disc or no maps, 5 damaged or incomplete, 6 cannot write. */
JNIEXPORT jint JNICALL Java_org_halo2recomp_game_MapsActivity_nativeRun(JNIEnv *env, jclass cls, jstring jinstall,
        jint fd, jstring jfiles, jboolean vista)
{
    static const long long XBOX_AT[] = { 0, 0x18300000, 0xFD90000, 0x2080000 };    /* where the Xbox part can start */
    const char *install = (*env)->GetStringUTFChars(env, jinstall, NULL), *files = (*env)->GetStringUTFChars(env, jfiles, NULL);
    char src[1024], data[1024], maps[1024], v[20];
    int r = 3, xbox = 0;
    size_t i;
    (void)cls;
    snprintf(data, sizeof data, "%s/data", install);
    snprintf(maps, sizeof maps, "%s/game_files/maps", install);
    snprintf(src, sizeof src, "%s", files);
    pthread_mutex_lock(&s_lock);
    s_frac = 0; s_error[0] = 0; s_voice[0] = 0; s_lo = 0; s_hi = 1.0;
    pthread_mutex_unlock(&s_lock);
    if (fd >= 0) {
        snprintf(src, sizeof src, "/proc/self/fd/%d", (int)fd);
        for (i = 0; i < sizeof XBOX_AT / sizeof *XBOX_AT; i++)
            xbox |= pread(fd, v, 20, XBOX_AT[i] + 0x10000) == 20 && !memcmp(v, "MICROSOFT*XBOX*MEDIA", 20);
        vista = !xbox && pread(fd, v, 6, 0x8000) == 6 && !memcmp(v + 1, "CD001", 5);
    }
    if (vista) {
        const char *const a[] = { "halo2_vista", src, maps, data };
        set_text("vista");
        r = run_tool(vista_wmain, 4, a);
        if (r == 4) r = 5;
    } else if (xbox) {
        const char *const a[] = { "halo2_mappack", src, data };
        set_text("maps");
        r = run_tool(h2_mappack_wmain, 3, a);
    } else if (fd < 0) {
        const char *const a[] = { "halo2_mappack", src, data, "--files" };
        set_text("maps");
        r = run_tool(h2_mappack_wmain, 4, a);
    }
    (*env)->ReleaseStringUTFChars(env, jinstall, install);
    (*env)->ReleaseStringUTFChars(env, jfiles, files);
    return r;
}
/* "<permille>\n<maps or vista>\n<error>" */
JNIEXPORT jstring JNICALL Java_org_halo2recomp_game_MapsActivity_nativeProgress(JNIEnv *env, jclass cls)
{
    char out[1024];
    (void)cls;
    pthread_mutex_lock(&s_lock);
    snprintf(out, sizeof out, "%d\n%s\n%s", (int)(s_frac * 1000 + 0.5), s_text, s_error);
    pthread_mutex_unlock(&s_lock);
    return (*env)->NewStringUTF(env, out);
}
/* the files worth taking out of a ZIP or folder: "<name>\t<size>\n" each */
JNIEXPORT jstring JNICALL Java_org_halo2recomp_game_MapsActivity_nativeFiles(JNIEnv *env, jclass cls)
{
    static char out[4096];
    size_t i, n = 0;
    (void)cls;
    for (i = 0; i < sizeof MZ_MANIFEST / sizeof *MZ_MANIFEST && n < sizeof out - 80; i++)
        n += (size_t)snprintf(out + n, sizeof out - n, "%s\t%llu\n", MZ_MANIFEST[i].path + 17, MZ_MANIFEST[i].size);
    return (*env)->NewStringUTF(env, out);
}

/* "<permille>\n<language code>\n<error>" */
JNIEXPORT jstring JNICALL Java_org_halo2recomp_game_VoicesActivity_nativeProgress(JNIEnv *env, jclass cls)
{
    char out[640];
    (void)cls;
    pthread_mutex_lock(&s_lock);
    snprintf(out, sizeof out, "%d\n%s\n%s", (int)(s_frac * 1000 + 0.5), s_voice, s_error);
    pthread_mutex_unlock(&s_lock);
    return (*env)->NewStringUTF(env, out);
}

/* "<permille>\n<text>\n<error>" */
JNIEXPORT jstring JNICALL Java_org_halo2recomp_game_SetupActivity_nativeProgress(JNIEnv *env, jclass cls)
{
    char out[1024];
    (void)cls;
    pthread_mutex_lock(&s_lock);
    snprintf(out, sizeof out, "%d\n%s\n%s", (int)(s_frac * 1000 + 0.5), s_text, s_error);
    pthread_mutex_unlock(&s_lock);
    return (*env)->NewStringUTF(env, out);
}
