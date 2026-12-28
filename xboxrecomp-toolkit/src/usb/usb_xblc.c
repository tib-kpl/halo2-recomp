/*
 * usb_xblc.c -- an Xbox Live Communicator. See usb_xblc.h.
 *
 * The device runs on the OHCI controller thread (ohci.c), its only caller. The
 * host microphone has a thread of its own (mic_thread), because opening one can
 * take a good part of a second and the controllers must not wait for it. The two
 * meet in the ring of captured samples, under s_ring_lock.
 */
#include "usb_xblc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
#  include <mmsystem.h>
#  pragma comment(lib, "winmm.lib")
#else
#  include "../platform/win32_compat.h"
#  if defined(XBOXRECOMP_SDL3) && !defined(__ANDROID__)
#    include <SDL3/SDL.h>
#    define MIC_SDL 1                   /* the Linux game's microphone */
#  elif defined(XBLC_SDL2)
#    include <SDL.h>                    /* asks for the permission */
#    include <aaudio/AAudio.h>
#    define MIC_AAUDIO 1                /* the Android app's */
#  endif
#endif

/* ---- descriptors ------------------------------------------------------- */

static const uint8_t s_device_desc[18] = {
    18,             /* bLength                                    */
    0x01,           /* bDescriptorType: DEVICE                    */
    0x10, 0x01,     /* bcdUSB 1.10                                */
    0x00,           /* bDeviceClass: per interface                */
    0x00,           /* bDeviceSubClass                            */
    0x00,           /* bDeviceProtocol                            */
    0x08,           /* bMaxPacketSize0: 8                         */
    0x5E, 0x04,     /* idVendor  0x045E Microsoft                 */
    0x83, 0x02,     /* idProduct 0x0283 Xbox Live Communicator    */
    0x10, 0x01,     /* bcdDevice                                  */
    0x00,           /* iManufacturer: none                        */
    0x00,           /* iProduct: none                             */
    0x00,           /* iSerialNumber: none                        */
    0x01            /* bNumConfigurations                         */
};

/* Configuration, both interfaces and their endpoints. The endpoint
 * descriptors are the 9-byte audio form (bRefresh, bSynchAddress), as the
 * real device reports them. */
static const uint8_t s_config_desc[45] = {
    /* configuration: 2 interfaces, bus powered, 100 mA */
    9, 0x02, 45, 0x00, 0x02, 0x01, 0x00, 0x80, 50,
    /* interface 0: the earpiece, class 0x78 */
    9, 0x04, 0x00, 0x00, 0x01, 0x78, 0x00, 0x00, 0x00,
    /* endpoint 0x04 OUT, isochronous asynchronous, 48 bytes, every frame */
    9, 0x05, 0x04, 0x05, 0x30, 0x00, 0x01, 0x00, 0x00,
    /* interface 1: the microphone, class 0x78 */
    9, 0x04, 0x01, 0x00, 0x01, 0x78, 0x00, 0x00, 0x00,
    /* endpoint 0x85 IN, isochronous asynchronous, 48 bytes, every frame */
    9, 0x05, 0x85, 0x05, 0x30, 0x00, 0x01, 0x00, 0x00
};

static const unsigned s_rates[5] = { 8000, 11025, 16000, 22050, 24000 };

static uint8_t  s_address;
static uint8_t  s_configuration;
static unsigned s_rate = 16000;         /* the device's default */
static int      s_trace = -1;

static unsigned long s_mic_frames, s_mic_underruns, s_speaker_frames;
static int s_tone;                      /* RECOMP_XBLC_MIC=tone */

uint8_t usb_xblc_address(void)   { return s_address; }
int usb_xblc_configured(void)    { return s_configuration != 0; }

static int trace_on(void)
{
    if (s_trace < 0)
        s_trace = getenv("RECOMP_USB_TRACE") != NULL;
    return s_trace;
}

/* ---- the host microphone ----------------------------------------------- */

/* Captured samples waiting for the console, oldest first. Kept to at most
 * 100 ms, so a console that reads slower than the microphone records (the
 * controller thread runs late now and then) costs a skip, not latency that
 * grows for the rest of the session. */
#define RING_SAMPLES 8192u
static int16_t  s_ring[RING_SAMPLES];
static unsigned s_ring_head, s_ring_count;
static int      s_ring_flowing;         /* 0: filling up before the next talk */
static CRITICAL_SECTION s_ring_lock;    /* made in usb_xblc_start */

static void ring_push(const int16_t *src, unsigned n)
{
    unsigned cap = s_rate / 10u;        /* 100 ms */
    unsigned i;

    EnterCriticalSection(&s_ring_lock);

    for (i = 0; i < n; i++) {
        s_ring[(s_ring_head + s_ring_count) % RING_SAMPLES] = src[i];
        if (s_ring_count < RING_SAMPLES)
            s_ring_count++;
        else
            s_ring_head = (s_ring_head + 1u) % RING_SAMPLES;
    }
    if (s_ring_count > cap) {
        /* Keep the newest half of the cap: dropping only the excess would
         * leave the queue sitting at the cap and skipping every frame. */
        unsigned drop = s_ring_count - cap / 2u;
        s_ring_head = (s_ring_head + drop) % RING_SAMPLES;
        s_ring_count -= drop;
    }
    LeaveCriticalSection(&s_ring_lock);
}

static unsigned ring_pop(int16_t *dst, unsigned n)
{
    unsigned i;
    EnterCriticalSection(&s_ring_lock);
    /* Samples arrive 20 ms at a time and leave 1 ms at a time. Once it has run
     * dry, 30 ms are let in first, or every block that comes a little late
     * would leave a click-sized hole in the voice. */
    if (!s_ring_flowing && s_ring_count >= s_rate * 3u / 100u)
        s_ring_flowing = 1;
    if (!s_ring_flowing)
        n = 0;
    else if (n > s_ring_count) {
        n = s_ring_count;
        s_ring_flowing = 0;
    }
    for (i = 0; i < n; i++)
        dst[i] = s_ring[(s_ring_head + i) % RING_SAMPLES];
    s_ring_head = (s_ring_head + n) % RING_SAMPLES;
    s_ring_count -= n;
    LeaveCriticalSection(&s_ring_lock);
    return n;
}

/* ---- the high-pass filter ---------------------------------------------- */

/* Laptop mics carry fan and mains hum (74 Hz on one test laptop, 85% of its
 * background below 300 Hz). The 3.2 kbit/s SC3 codec turns that into a
 * buzz under the voice, and it hides speech from the gate. Xbox voice is
 * a 300-3400 Hz channel anyway, so a 4th-order Butterworth high-pass at
 * RECOMP_XBLC_HIGHPASS Hz (default 150; 0 = off) costs the voice nothing:
 * on that laptop it took the background from -34 to -41 dBFS and left
 * speech within 1 dB. */
typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } Biquad;
static Biquad   s_hp[2];
static unsigned s_hp_rate;
static double   s_hp_hz = -1.0;

static void hp_design(Biquad *q, double f0, double qf, unsigned rate)
{
    double w0 = 2.0 * 3.14159265358979 * f0 / (double)rate;
    double al = sin(w0) / (2.0 * qf), c = cos(w0), a0 = 1.0 + al;
    q->b0 = (1.0 + c) / 2.0 / a0;
    q->b1 = -(1.0 + c) / a0;
    q->b2 = (1.0 + c) / 2.0 / a0;
    q->a1 = -2.0 * c / a0;
    q->a2 = (1.0 - al) / a0;
    q->x1 = q->x2 = q->y1 = q->y2 = 0.0;
}

static void highpass_block(int16_t *pcm, unsigned n, unsigned rate)
{
    unsigned i;
    int k;

    if (s_hp_hz < 0.0) {
        const char *e = getenv("RECOMP_XBLC_HIGHPASS");
        s_hp_hz = e && *e ? atof(e) : 150.0;
        if (s_hp_hz > 0.0)
            fprintf(stderr, "  [XBLC] high-pass %.0f Hz on the microphone "
                            "(RECOMP_XBLC_HIGHPASS)\n", s_hp_hz);
        else
            fprintf(stderr, "  [XBLC] high-pass off (RECOMP_XBLC_HIGHPASS=0)\n");
        fflush(stderr);
    }
    if (s_hp_hz <= 0.0 || s_hp_hz >= rate / 2.0)
        return;
    if (s_hp_rate != rate) {
        /* The two Q values of a 4th-order Butterworth. */
        hp_design(&s_hp[0], s_hp_hz, 0.5412, rate);
        hp_design(&s_hp[1], s_hp_hz, 1.3066, rate);
        s_hp_rate = rate;
    }
    for (i = 0; i < n; i++) {
        double v = (double)pcm[i];
        for (k = 0; k < 2; k++) {
            Biquad *q = &s_hp[k];
            double y = q->b0 * v + q->b1 * q->x1 + q->b2 * q->x2
                     - q->a1 * q->y1 - q->a2 * q->y2;
            q->x2 = q->x1; q->x1 = v;
            q->y2 = q->y1; q->y1 = y;
            v = y;
        }
        if (v > 32767.0) v = 32767.0;
        if (v < -32768.0) v = -32768.0;
        pcm[i] = (int16_t)v;
    }
}

/* ---- the noise gate ---------------------------------------------------- */

/* A real Communicator is a close-talk boom mic. A laptop's built-in mic
 * hears its own fan and hiss at a level XHV's voice detector takes for
 * speech, so the console transmits a steady noise to everyone. The gate
 * passes a block only when it is clearly louder than the background, and
 * otherwise sends silence.
 *
 * The background is the quietest 20 ms block of the last 3 s (minimum
 * statistics): speech has gaps, so the minimum stays at the noise level
 * while someone talks, and it follows a fan that speeds up within 3 s.
 * The gate opens when a block is RECOMP_XBLC_GATE dB above that (default
 * 10; 0 turns the gate off), holds 400 ms after the last loud block so
 * word endings and short pauses go through, and fades over one block
 * instead of clicking. */
#define GATE_WINDOW   150               /* blocks of history: 3 s at 20 ms */
#define GATE_HOLD_MS  400u
#define GATE_AHEAD    2                 /* blocks of look-ahead: 40 ms */
#define GATE_BLOCK    480               /* the longest block: 20 ms at 24 kHz */
#ifdef __ANDROID__
#define GATE_MIN_RMS  82.0              /* -52 dBFS. A phone or tablet speaks at -45
                                         * or louder; what its echo removal leaves
                                         * of the game is at -55 to -63, and the
                                         * automatic gain made speech of it. */
#else
#define GATE_MIN_RMS  12.0              /* about -69 dBFS: never open below.
                                         * An Xbox controller headset at full
                                         * Windows level speaks at -60 dBFS. */
#endif

static double   s_gate_ratio = -1.0;    /* amplitude ratio; 0 = off */
static double   s_gate_stay;            /* the same while it is open */
static double   s_gate_hist[GATE_WINDOW];
static unsigned s_gate_n, s_gate_pos;
static unsigned s_gate_hold_ms;
static double   s_gate_gain;            /* gain at the end of the last block */
static unsigned long s_gate_blocks, s_gate_open_blocks;
static double   s_gate_floor;
#define GATE_STAY_DB  5.0               /* once open, this much less is enough */

/* What the player chose (xbox_mic_set). The microphone starts off, and is not
 * even opened until it is wanted. */
#define TALK_TAIL_MS 300u               /* push to talk: sent on after the key is let go, for the word's end */
static volatile int s_mode;             /* 0 off, 1 always on, 2 push to talk */
static volatile int s_volume = 100;     /* percent */
static volatile int s_auto_level = 1;
static volatile int s_noise = 2;        /* 0 off, 1 low, 2 medium, 3 high */
static volatile int s_echo = 1;
static volatile unsigned s_set_gen;     /* counts the changes, for the microphone's thread */
static volatile int s_ask_again;        /* Android: turned on again, so a refused permission is asked for again */
static volatile int s_talked;
static volatile DWORD s_talk_at;

void xbox_mic_set(int mode, int volume, int auto_level, int noise, int echo)
{
    static int saved = -1, test = -1;
    if (saved < 0) {                    /* RECOMP_XBLC_MODE, tests: the mode at the start, until it is changed */
        const char *e = getenv("RECOMP_XBLC_MODE");
        saved = mode;
        if (e && *e) test = atoi(e);
    }
    if (mode != saved) test = -1;
    if (test >= 0) mode = test;
    if (mode < 0 || mode > 2) mode = 0;
    if (volume < 0) volume = 0;
    if (volume > 400) volume = 400;
    if (noise < 0 || noise > 3) noise = 2;
    if (mode && !s_mode) s_ask_again = 1;
    if (mode != 2 || s_mode != 2) s_talked = 0;
    s_volume = volume;
    s_auto_level = auto_level != 0;
    s_noise = noise;
    s_echo = echo != 0;
    s_mode = mode;
    s_set_gen++;
}

int xbox_mic_mode(void) { return s_mode; }

/* The talk button is down now: called at every poll of it, so it also lets go
 * when the polls stop (a menu, another window). */
void xbox_mic_talk(void)
{
    s_talk_at = GetTickCount();
    s_talked = 1;
}

static int mic_sending(void)
{
    return s_mode == 1 || (s_mode == 2 && s_talked && GetTickCount() - s_talk_at < TALK_TAIL_MS);
}

/* A microphone was opened: what was learned from the one before is over. */
static void gate_new_mic(void);

static void gate_config(void)
{
    const char *e = getenv("RECOMP_XBLC_GATE");
    static const double DB[4] = { 0.0, 6.0, 10.0, 15.0 };
    double db = DB[s_noise & 3];
    if (e && *e)
        db = atof(e);
    s_gate_ratio = db > 0.0 ? pow(10.0, db / 20.0) : 0.0;
    s_gate_stay = pow(10.0, (db < GATE_STAY_DB ? db : GATE_STAY_DB) / 20.0);
    if (s_gate_ratio > 0.0)
        fprintf(stderr, "  [XBLC] noise gate %.1f dB over the background "
                        "(RECOMP_XBLC_GATE)\n", db);
    else
        fprintf(stderr, "  [XBLC] noise gate off (RECOMP_XBLC_GATE=0)\n");
    fflush(stderr);
}

/* Gate one block of n samples covering ms milliseconds, in place. Returns
 * nonzero when the block was passed.
 *
 * What comes back is the block GATE_AHEAD earlier: the gate opens on the
 * block that is loud enough, and by then the word has often begun softly
 * ("s", "h", "f"), so the 40 ms before it are let through as well. */
static int gate_block(int16_t *pcm, unsigned n, unsigned ms)
{
    static int16_t  ahead[GATE_AHEAD][GATE_BLOCK];
    static unsigned ahead_n, ahead_pos;
    double sum = 0.0, rms, floor_rms, gain, step;
    unsigned i;
    int open;

    if (s_gate_ratio < 0.0)
        gate_config();
    if (s_gate_ratio == 0.0 || n == 0)
        return 1;

    for (i = 0; i < n; i++)
        sum += (double)pcm[i] * (double)pcm[i];
    rms = sqrt(sum / (double)n);

    /* A microphone that is starting up, or muted, gives plain zeros. That is
     * no room: learned as one, it made the real room count as speech for the
     * three seconds until it was forgotten. */
    if (rms >= 1.0) {
        s_gate_hist[s_gate_pos] = rms;
        s_gate_pos = (s_gate_pos + 1u) % GATE_WINDOW;
        if (s_gate_n < GATE_WINDOW)
            s_gate_n++;
    }
    floor_rms = rms;
    for (i = 0; i < s_gate_n; i++)
        if (s_gate_hist[i] < floor_rms)
            floor_rms = s_gate_hist[i];
    /* The quietest block sits a little under the noise's average level. */
    floor_rms *= 1.5;
    s_gate_floor = floor_rms;

    /* A word opens the gate with its loudest part; its softer parts, and the
     * words after it, then only have to be a little over the room. */
    open = rms > floor_rms * (s_gate_hold_ms ? s_gate_stay : s_gate_ratio)
        && rms > GATE_MIN_RMS;
    if (open)
        s_gate_hold_ms = GATE_HOLD_MS + GATE_AHEAD * ms;   /* the hold counts from the sound itself */
    else if (s_gate_hold_ms > ms)
        s_gate_hold_ms -= ms;
    else
        s_gate_hold_ms = 0;
    gain = (open || s_gate_hold_ms) ? 1.0 : 0.0;

    s_gate_blocks++;
    if (gain > 0.0)
        s_gate_open_blocks++;

    if (n <= GATE_BLOCK) {
        if (ahead_n != n) {             /* first block, or the rate changed */
            memset(ahead, 0, sizeof ahead);
            ahead_n = n;
            ahead_pos = 0;
        }
        for (i = 0; i < n; i++) {
            int16_t now = pcm[i];
            pcm[i] = ahead[ahead_pos][i];
            ahead[ahead_pos][i] = now;
        }
        ahead_pos = (ahead_pos + 1u) % GATE_AHEAD;
    }

    /* Ramp from the last block's gain to this one across the block. */
    step = (gain - s_gate_gain) / (double)n;
    if (s_gate_gain != 1.0 || gain != 1.0) {
        double g = s_gate_gain;
        for (i = 0; i < n; i++) {
            g += step;
            pcm[i] = (int16_t)((double)pcm[i] * g);
        }
    }
    s_gate_gain = gain;
    return gain > 0.0;
}

/* ---- automatic gain ---------------------------------------------------- */

/* The real Communicator has automatic gain control, which XHV switches on
 * (vendor request index 1). Host mics vary by 40 dB: a laptop mic
 * speaks at -24 dBFS, an Xbox controller headset at -60 to -65 dBFS even at
 * full Windows level, which the SC3 codec renders as near silence. After the
 * gate, the gain brings speech toward -20 dBFS: it learns the speech level
 * only from blocks the gate passed, so background never pumps it, moves up
 * at about 13 dB a second and down within a block, stays between 1x
 * and 100x (+40 dB), and a soft limiter keeps peaks from clipping.
 * RECOMP_XBLC_AGC=0 turns it off. */
#define AGC_TARGET_RMS 3277.0           /* -20 dBFS */
#define AGC_MAX_GAIN   100.0

static int    s_agc_on = -1;
static double s_agc_level;              /* speech level, rms */
static double s_agc_gain = 1.0;

static void gate_new_mic(void)
{
    s_gate_n = s_gate_pos = 0;
    s_gate_hold_ms = 0;
    s_agc_level = 0.0;
    s_agc_gain = 1.0;
}

static void agc_block(int16_t *pcm, unsigned n, int passed)
{
    double sum = 0.0, rms, want, g0, step;
    unsigned i;

    if (s_agc_on < 0) {
        const char *e = getenv("RECOMP_XBLC_AGC");
        s_agc_on = s_auto_level && !(e && *e == '0');
        fprintf(stderr, "  [XBLC] automatic gain %s (RECOMP_XBLC_AGC)\n",
                s_agc_on ? "on, speech to -20 dBFS" : "off");
        fflush(stderr);
    }
    if (!s_agc_on || n == 0)
        return;

    if (passed) {
        for (i = 0; i < n; i++)
            sum += (double)pcm[i] * (double)pcm[i];
        rms = sqrt(sum / (double)n);
        if (rms > GATE_MIN_RMS) {
            /* Loud blocks count at once; quieter ones bring the estimate
             * down over about a second of speech, so one loud bump (the
             * headset being handled) does not hold the gain down. */
            if (rms > s_agc_level)
                s_agc_level = s_agc_level * 0.5 + rms * 0.5;
            else
                s_agc_level = s_agc_level * 0.95 + rms * 0.05;
        }
    }
    want = s_agc_level > 0.0 ? AGC_TARGET_RMS / s_agc_level : 1.0;
    if (want > AGC_MAX_GAIN) want = AGC_MAX_GAIN;
    if (want < 1.0) want = 1.0;
    g0 = s_agc_gain;
    if (want < s_agc_gain)
        s_agc_gain = want;                       /* down at once */
    else
        s_agc_gain *= want / s_agc_gain > 1.03 ? 1.03 : want / s_agc_gain;
    step = (s_agc_gain - g0) / (double)n;
    for (i = 0; i < n; i++) {
        double v = (double)pcm[i] * (g0 + step * (double)(i + 1));
        /* Soft limit above -6 dBFS. */
        if (v > 16384.0)
            v = 16384.0 + 16383.0 * tanh((v - 16384.0) / 16383.0);
        else if (v < -16384.0)
            v = -16384.0 - 16384.0 * tanh((-v - 16384.0) / 16384.0);
        pcm[i] = (int16_t)v;
    }
}

/* The player's microphone volume, after everything else. */
static void volume_block(int16_t *pcm, unsigned n)
{
    int vol = s_volume;
    unsigned i;
    if (vol == 100)
        return;
    for (i = 0; i < n; i++) {
        int v = pcm[i] * vol / 100;
        pcm[i] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
    }
}

/* One line every 30 s: how loud the background is and how often the gate
 * was open, for tuning RECOMP_XBLC_GATE. */
static void gate_report(void)
{
    static unsigned long last_blocks;
    static unsigned long last_open;
    unsigned long b = s_gate_blocks - last_blocks;
    if (s_gate_ratio <= 0.0 || b < 1500u)          /* 30 s of 20 ms blocks */
        return;
    fprintf(stderr, "  [XBLC] gate: background %.0f rms (%.1f dBFS), open %lu%% "
                    "of the last 30 s; gain %.1fx, speech %.1f dBFS\n", s_gate_floor,
            s_gate_floor > 0.0 ? 20.0 * log10(s_gate_floor / 32768.0) : -99.0,
            (s_gate_open_blocks - last_open) * 100u / b, s_agc_gain,
            s_agc_level > 0.0 ? 20.0 * log10(s_agc_level / 32768.0) : -99.0);
    fflush(stderr);
    last_blocks = s_gate_blocks;
    last_open = s_gate_open_blocks;
}

/* A microphone turned up so far that it is overloaded all the time (Linux on a
 * laptop: 100 % and +36 dB of boost) is one long roar. The gate rightly takes
 * that for the room and never opens, so nobody hears the player, who is not
 * told why. A room is never this loud: nearly every block of 5 seconds over
 * -16 dBFS; shouting has gaps. The game is told, and tells the player. */
#define LOUD_BLOCKS  250u               /* 5 s of 20 ms blocks */
#define LOUD_RMS     5200.0             /* -16 dBFS */

void (*xbox_mic_loud_hook)(int loud);   /* 1: too loud, 0: right; every block, on the microphone's thread */
static uint8_t  s_loud_hist[LOUD_BLOCKS];
static unsigned s_loud_n, s_loud_pos, s_loud_count;
static int      s_loud;

static void loud_new_mic(void)
{
    memset(s_loud_hist, 0, sizeof s_loud_hist);
    s_loud_n = s_loud_pos = s_loud_count = 0;
}

static void loud_block(const int16_t *pcm, unsigned n)
{
    double sum = 0.0;
    unsigned i;
    int now;

    for (i = 0; i < n; i++)
        sum += (double)pcm[i] * (double)pcm[i];
    now = n && sum / (double)n > LOUD_RMS * LOUD_RMS;
    s_loud_count += (unsigned)now - s_loud_hist[s_loud_pos];
    s_loud_hist[s_loud_pos] = (uint8_t)now;
    s_loud_pos = (s_loud_pos + 1u) % LOUD_BLOCKS;
    if (s_loud_n < LOUD_BLOCKS)
        s_loud_n++;
    if (s_loud_n < LOUD_BLOCKS)
        return;

    if (!s_loud && s_loud_count * 10u >= LOUD_BLOCKS * 9u) {
        s_loud = 1;
        fprintf(stderr, "  [XBLC] the microphone is overloaded: too loud all the time, nothing is sent\n");
        fflush(stderr);
    } else if (s_loud && s_loud_count * 2u < LOUD_BLOCKS) {
        s_loud = 0;
        fprintf(stderr, "  [XBLC] the microphone's level is right again\n");
        fflush(stderr);
    }
    if (xbox_mic_loud_hook)
        xbox_mic_loud_hook(s_loud);     /* the game may start listening later than the microphone */
}

/* A source of microphone sound gives blocks of 20 ms:
 *   dev_open   starts it at a rate; 0, or an error number
 *   dev_read   the next whole block, if there is one: 1, else 0
 *   dev_close  lets it go
 * Only the microphone thread calls them. */
#define CAP_MS       20
#define CAP_SAMPLES  (24000 * CAP_MS / 1000)

#if defined(_WIN32)
/* Eight capture buffers that go round, oldest first. */
#define CAP_BUFS     8
static HWAVEIN  s_wavein;
static WAVEHDR  s_hdr[CAP_BUFS];
static int16_t  s_capbuf[CAP_BUFS][CAP_SAMPLES];
static unsigned s_cap_next;

static void dev_close(void)
{
    int i;
    if (!s_wavein)
        return;
    waveInReset(s_wavein);
    for (i = 0; i < CAP_BUFS; i++)
        waveInUnprepareHeader(s_wavein, &s_hdr[i], sizeof s_hdr[i]);
    waveInClose(s_wavein);
    s_wavein = NULL;
}

static unsigned dev_open(unsigned rate)
{
    WAVEFORMATEX wf;
    MMRESULT r;
    int i;

    memset(&wf, 0, sizeof wf);
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 1;
    wf.nSamplesPerSec  = rate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = 2;
    wf.nAvgBytesPerSec = rate * 2u;

    r = waveInGetNumDevs() ? waveInOpen(&s_wavein, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL)
                           : MMSYSERR_NODRIVER;
    if (r != MMSYSERR_NOERROR) {
        s_wavein = NULL;
        return (unsigned)r;
    }
    for (i = 0; i < CAP_BUFS; i++) {
        memset(&s_hdr[i], 0, sizeof s_hdr[i]);
        s_hdr[i].lpData = (LPSTR)s_capbuf[i];
        s_hdr[i].dwBufferLength = rate * CAP_MS / 1000u * 2u;
        waveInPrepareHeader(s_wavein, &s_hdr[i], sizeof s_hdr[i]);
        waveInAddBuffer(s_wavein, &s_hdr[i], sizeof s_hdr[i]);
    }
    s_cap_next = 0;
    waveInStart(s_wavein);
    return 0;
}

static int dev_read(int16_t *pcm, unsigned n)
{
    WAVEHDR *h = &s_hdr[s_cap_next];
    unsigned got;

    if (!(h->dwFlags & WHDR_DONE))
        return 0;
    got = h->dwBytesRecorded / 2u;
    if (got > n) got = n;
    memcpy(pcm, h->lpData, got * 2u);
    memset(pcm + got, 0, (n - got) * 2u);
    h->dwFlags &= ~WHDR_DONE;
    h->dwBytesRecorded = 0;
    waveInAddBuffer(s_wavein, h, sizeof *h);
    s_cap_next = (s_cap_next + 1u) % CAP_BUFS;
    return got != 0;                    /* a device that is gone gives them back empty */
}
#elif defined(MIC_SDL)
static SDL_AudioStream *s_sdl_mic;

static void dev_close(void)
{
    if (s_sdl_mic)
        SDL_DestroyAudioStream(s_sdl_mic);
    s_sdl_mic = NULL;
}

static unsigned dev_open(unsigned rate)
{
    SDL_AudioSpec spec;
    int count = 0;
    SDL_AudioDeviceID *list;

    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return 1;
    list = SDL_GetAudioRecordingDevices(&count);
    SDL_free(list);
    if (count < 1)
        return 6;                       /* what Windows says for none */
    memset(&spec, 0, sizeof spec);
    spec.freq = (int)rate;
    spec.format = SDL_AUDIO_S16;
    spec.channels = 1;
    s_sdl_mic = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, NULL, NULL);
    if (!s_sdl_mic || !SDL_ResumeAudioStreamDevice(s_sdl_mic)) {
        dev_close();
        return 2;
    }
    return 0;
}

static int dev_read(int16_t *pcm, unsigned n)
{
    if (SDL_GetAudioStreamAvailable(s_sdl_mic) < (int)(n * 2u))
        return 0;
    return SDL_GetAudioStreamData(s_sdl_mic, pcm, (int)(n * 2u)) == (int)(n * 2u);
}
#elif defined(MIC_AAUDIO)
/* Android: straight to AAudio, for its "voice communication" input. With it the
 * phone takes its own speaker's sound out of the microphone; without, the game's
 * music and shots went out as speech. RECOMP_XBLC_AEC=0: the plain input. */
static AAudioStream *s_aa;
static int16_t  s_aa_part[CAP_SAMPLES];
static unsigned s_aa_n;

static void dev_close(void)
{
    if (s_aa)
        AAudioStream_close(s_aa);
    s_aa = NULL;
}

/* Android asks the player the first time; this waits for the answer, on the
 * microphone's thread only. A no is kept until the player turns the
 * microphone on again. An app built
 * without the permission in its manifest (H2_VOICE, build_apk.sh) is told no
 * without a question. */
static unsigned dev_open(unsigned rate)
{
    static int allowed = -1;
    const char *e = getenv("RECOMP_XBLC_AEC");
    AAudioStreamBuilder *b = NULL;
    aaudio_result_t r;

    if (!SDL_WasInit(SDL_INIT_AUDIO))
        return 1;                       /* the game is not up yet */
    if (allowed < 0 || (!allowed && s_ask_again))
        allowed = SDL_AndroidRequestPermission("android.permission.RECORD_AUDIO") == SDL_TRUE;
    s_ask_again = 0;
    if (!allowed)
        return 5;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK)
        return 2;
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setSampleRate(b, (int32_t)rate);
    AAudioStreamBuilder_setInputPreset(b, (e && *e == '0') || !s_echo ? AAUDIO_INPUT_PRESET_VOICE_RECOGNITION
                                                         : AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
    r = AAudioStreamBuilder_openStream(b, &s_aa);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) {
        s_aa = NULL;
        return 3;
    }
    if (AAudioStream_getSampleRate(s_aa) != (int32_t)rate || AAudioStream_getChannelCount(s_aa) != 1
        || AAudioStream_getFormat(s_aa) != AAUDIO_FORMAT_PCM_I16
        || AAudioStream_requestStart(s_aa) != AAUDIO_OK) {
        dev_close();
        return 4;
    }
    s_aa_n = 0;
    return 0;
}

static int dev_read(int16_t *pcm, unsigned n)
{
    aaudio_result_t r = AAudioStream_read(s_aa, s_aa_part + s_aa_n, (int32_t)(n - s_aa_n), 0);

    if (r > 0)
        s_aa_n += (unsigned)r;
    if (s_aa_n < n)
        return 0;                       /* a headset change ends the stream: no sound, opened again */
    memcpy(pcm, s_aa_part, n * 2u);
    s_aa_n = 0;
    return 1;
}
#else
static void dev_close(void) {}
static unsigned dev_open(unsigned rate) { (void)rate; return 6; }
static int dev_read(int16_t *pcm, unsigned n) { (void)pcm; (void)n; return 0; }
#endif

/* RECOMP_XBLC_MIC=<file.wav>: a recording in place of the microphone, over and
 * over with a second between, for testing with real speech and nobody there. It
 * goes the microphone's whole way. 16-bit, any rate; of two channels the left. */
static int16_t *s_file;
static unsigned s_file_n, s_file_rate;
static double   s_file_at;
static ULONGLONG s_file_t0;
static unsigned long s_file_blocks;

static unsigned le(const uint8_t *p, int n) { unsigned v = 0; while (n--) v = v << 8 | p[n]; return v; }

static int file_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    uint8_t h[24];
    unsigned ch = 0, bits = 0, len, i;

    if (!f || fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        goto bad;
    while (fread(h, 1, 8, f) == 8) {
        len = le(h + 4, 4);
        if (!memcmp(h, "fmt ", 4) && len >= 16) {
            if (fread(h, 1, 16, f) != 16) break;
            ch = le(h + 2, 2); s_file_rate = le(h + 4, 4); bits = le(h + 14, 2);
            fseek(f, (long)(len - 16 + (len & 1)), SEEK_CUR);
        } else if (!memcmp(h, "data", 4)) {
            if (bits != 16 || ch < 1 || ch > 2 || s_file_rate < 1000 || len > 0x8000000u) break;
            s_file = (int16_t *)malloc(len + 4u);
            if (!s_file) break;
            s_file_n = (unsigned)(fread(s_file, 2u * ch, len / (2u * ch), f));
            for (i = 0; ch == 2 && i < s_file_n; i++) s_file[i] = s_file[2 * i];
            break;
        } else
            fseek(f, (long)(len + (len & 1)), SEEK_CUR);
    }
bad:
    if (f) fclose(f);
    return s_file && s_file_n > 1;
}

static int file_read(int16_t *pcm, unsigned n, unsigned rate)
{
    unsigned i;
    if (GetTickCount64() - s_file_t0 < s_file_blocks * CAP_MS)
        return 0;
    s_file_blocks++;
    for (i = 0; i < n; i++) {
        unsigned k = (unsigned)s_file_at;
        double t = s_file_at - k;
        pcm[i] = k + 1u < s_file_n ? (int16_t)(s_file[k] * (1.0 - t) + s_file[k + 1u] * t) : 0;
        s_file_at += (double)s_file_rate / rate;
        if (s_file_at >= (double)s_file_n + s_file_rate) s_file_at = 0.0;
    }
    return 1;
}

/* RECOMP_XBLC_MIC_WAV=<file>: record the microphone as a stereo WAV, left
 * as captured and right after the high-pass and the noise gate (what the
 * console is given),
 * for RECOMP_XBLC_MIC_WAV_SECS seconds (default 300). The header's sizes
 * are rewritten every second, so the file plays even if the game is
 * killed. */
static FILE    *s_wav;
static int      s_wav_state = -1;       /* -1 not checked, 0 off, 1 recording */
static unsigned long s_wav_frames, s_wav_max, s_wav_rate;

static void wav_header(unsigned long frames)
{
    uint8_t h[44];
    unsigned long data = frames * 4ul;
    memcpy(h, "RIFF", 4);
    h[4] = (uint8_t)(data + 36); h[5] = (uint8_t)((data + 36) >> 8);
    h[6] = (uint8_t)((data + 36) >> 16); h[7] = (uint8_t)((data + 36) >> 24);
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16; h[17] = h[18] = h[19] = 0;
    h[20] = 1; h[21] = 0;                       /* PCM */
    h[22] = 2; h[23] = 0;                       /* stereo */
    h[24] = (uint8_t)s_wav_rate; h[25] = (uint8_t)(s_wav_rate >> 8);
    h[26] = (uint8_t)(s_wav_rate >> 16); h[27] = 0;
    h[28] = (uint8_t)(s_wav_rate * 4); h[29] = (uint8_t)((s_wav_rate * 4) >> 8);
    h[30] = (uint8_t)((s_wav_rate * 4) >> 16); h[31] = 0;
    h[32] = 4; h[33] = 0; h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4);
    h[40] = (uint8_t)data; h[41] = (uint8_t)(data >> 8);
    h[42] = (uint8_t)(data >> 16); h[43] = (uint8_t)(data >> 24);
    fseek(s_wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, s_wav);
    fseek(s_wav, 0, SEEK_END);
}

static void wav_write(const int16_t *raw, const int16_t *gated, unsigned n,
                      unsigned rate)
{
    int16_t st[2 * 480];
    unsigned i;

    if (s_wav_state < 0) {
        const char *p = getenv("RECOMP_XBLC_MIC_WAV");
        const char *s = getenv("RECOMP_XBLC_MIC_WAV_SECS");
        s_wav_state = 0;
        if (p && *p && (s_wav = fopen(p, "wb")) != NULL) {
            s_wav_rate = rate;
            s_wav_max = (unsigned long)rate * (unsigned long)(s && atoi(s) > 0 ? atoi(s) : 300);
            wav_header(0);
            s_wav_state = 1;
            fprintf(stderr, "  [XBLC] recording the microphone to %s "
                            "(left as captured, right after the gate)\n", p);
            fflush(stderr);
        }
    }
    if (s_wav_state != 1 || rate != s_wav_rate || n > 480)
        return;
    for (i = 0; i < n; i++) {
        st[2 * i] = raw[i];
        st[2 * i + 1] = gated[i];
    }
    fwrite(st, 4, n, s_wav);
    s_wav_frames += n;
    if (s_wav_frames / rate != (s_wav_frames - n) / rate || s_wav_frames >= s_wav_max)
        wav_header(s_wav_frames);
    if (s_wav_frames >= s_wav_max) {
        fclose(s_wav);
        s_wav = NULL;
        s_wav_state = 0;
        fprintf(stderr, "  [XBLC] microphone recording finished\n");
        fflush(stderr);
    }
}

/* The microphone's thread. One that is not there, or was pulled out, is looked
 * for again every two seconds; the last few changes are not logged, for one
 * with a bad contact. */
#define MIC_RETRY_MS 2000u              /* between looks for a microphone */
#define MIC_DEAD_MS  1000u              /* no sound for this long: unplugged */
#define MIC_LOG_MOST 40

static void mic_say(const char *what, unsigned a, unsigned b)
{
    static int said;
    if (said++ >= MIC_LOG_MOST)
        return;
    fprintf(stderr, "  [XBLC] ");
    fprintf(stderr, what, a, b);
    fprintf(stderr, "\n");
    fflush(stderr);
}

static DWORD WINAPI mic_thread(LPVOID unused)
{
    static int16_t raw[CAP_SAMPLES], pcm[CAP_SAMPLES];
    unsigned open_rate = 0;             /* 0: not open */
    int missing = 0, tried = 0, sent = 0;
    int echo = s_echo;
    unsigned gen = s_set_gen;
    ULONGLONG last_try = 0, heard = 0;

    (void)unused;
    for (;;) {
        unsigned rate = s_rate, n;
        ULONGLONG now = GetTickCount64();

        if (!s_mode) {                  /* off: nothing is open, nothing is kept */
            if (open_rate) {
                if (!s_file) dev_close();
                open_rate = 0;
                mic_say("the microphone is closed: turned off", 0, 0);
            }
            EnterCriticalSection(&s_ring_lock);
            s_ring_count = 0;
            s_ring_flowing = 0;
            LeaveCriticalSection(&s_ring_lock);
            if (s_loud) {
                s_loud = 0;
                if (xbox_mic_loud_hook) xbox_mic_loud_hook(0);
            }
            missing = tried = 0;
            Sleep(20);
            continue;
        }
        if (gen != s_set_gen) {
            gen = s_set_gen;
            s_gate_ratio = -1.0;        /* read again at the next block */
            s_agc_on = -1;
            if (echo != s_echo) {
                echo = s_echo;
#if defined(MIC_AAUDIO)
                if (open_rate && !s_file) { dev_close(); open_rate = 0; tried = 0; }
#endif
            }
        }

        if (open_rate && !s_file && now - heard > MIC_DEAD_MS) {
            mic_say("the microphone stopped", 0, 0);
            dev_close();
            open_rate = 0;
            last_try = now;
        }
        if (open_rate && open_rate != rate) {
            if (!s_file) dev_close();
            open_rate = 0;
            tried = 0;                  /* at once: only the rate changed */
        }
        if (!open_rate) {
            unsigned err = 0;
            if (tried && now - last_try < MIC_RETRY_MS) {
                Sleep(20);
                continue;
            }
            if (!s_file) err = dev_open(rate);
            now = GetTickCount64();     /* opening can take a while */
            tried = 1;
            last_try = now;
            if (err) {
                if (!missing)
                    mic_say("no microphone (%u Hz: error %u); the headset sends "
                            "silence until there is one", rate, err);
                missing = 1;
                continue;
            }
            missing = 0;
            open_rate = rate;
            heard = now;
            s_file_t0 = now;
            s_file_blocks = 0;
            gate_new_mic();
            loud_new_mic();
            mic_say(s_file ? "recording in place of the microphone, at %u Hz"
                           : "microphone open at %u Hz", rate, 0);
        }
        n = open_rate * CAP_MS / 1000u;
        while (s_file ? file_read(raw, n, open_rate) : dev_read(raw, n)) {
            heard = GetTickCount64();
            memcpy(pcm, raw, n * 2u);
            highpass_block(pcm, n, open_rate);
            loud_block(pcm, n);
            agc_block(pcm, n, gate_block(pcm, n, CAP_MS));
            volume_block(pcm, n);
            gate_report();
            wav_write(raw, pcm, n, open_rate);
            if (mic_sending()) {
                if (!sent && s_mode == 2) mic_say("push to talk: sending", 0, 0);
                sent = 1;
                ring_push(pcm, n);
            } else
                sent = 0;
        }
        Sleep(2);
    }
}

void usb_xblc_start(void)
{
    static int started;
    const char *e = getenv("RECOMP_XBLC_MIC");
    HANDLE th;

    if (started++)
        return;
    InitializeCriticalSection(&s_ring_lock);
    s_tone = e && strcmp(e, "tone") == 0;
    if (s_tone) {
        mic_say("microphone replaced by a test tone (RECOMP_XBLC_MIC=tone)", 0, 0);
        return;
    }
    if (e && strcmp(e, "0") == 0) {
        mic_say("microphone off (RECOMP_XBLC_MIC=0)", 0, 0);
        return;
    }
    if (e && strstr(e, ".wav") && !file_load(e)) {
        mic_say("RECOMP_XBLC_MIC: not a 16-bit WAV file; the headset sends silence", 0, 0);
        return;
    }
    th = CreateThread(NULL, 0, mic_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
}

/* RECOMP_XBLC_MIC=tone: a test signal in place of the microphone, for
 * checking the voice path with nobody talking. Bursts of a warbling tone,
 * 400 ms on and 300 ms off, so a voice-activity detector hears "speech" with
 * gaps between. */
static void tone_fill(int16_t *pcm, unsigned n)
{
    static double phase;
    static unsigned long t;           /* samples since start */
    unsigned i;

    /* RECOMP_XBLC_TONE_HZ sets the base pitch (default 180), so two
     * machines sending tones at once can be told apart in a recording. */
    static double base = -1.0;
    if (base < 0.0) {
        const char *e = getenv("RECOMP_XBLC_TONE_HZ");
        base = e && atof(e) > 50.0 ? atof(e) : 180.0;
    }
    for (i = 0; i < n; i++, t++) {
        double sec = (double)t / (double)s_rate;
        unsigned long ms = (unsigned long)(sec * 1000.0) % 700ul;
        double f = base + base / 3.0 * sin(sec * 2.0 * 3.14159265 * 3.0);
        phase += 2.0 * 3.14159265 * f / (double)s_rate;
        if (phase > 2.0 * 3.14159265) phase -= 2.0 * 3.14159265;
        pcm[i] = ms < 400ul
               ? (int16_t)(6000.0 * (sin(phase) + 0.5 * sin(2.0 * phase)
                                     + 0.25 * sin(3.0 * phase)))
               : 0;
    }
}

/* ---- isochronous data -------------------------------------------------- */

int usb_xblc_mic_frame(uint8_t *out, int max)
{
    /* One millisecond of samples. 11025 and 22050 Hz do not divide into
     * whole milliseconds, so the remainder is carried and a frame now and
     * then has one sample more, as the device does it. */
    static unsigned carry;
    unsigned n = s_rate / 1000u, got;
    int16_t pcm[24];

    carry += s_rate % 1000u;
    if (carry >= 1000u) {
        carry -= 1000u;
        n++;
    }
    if (n > 24u) n = 24u;
    if ((int)(n * 2u) > max)
        n = (unsigned)max / 2u;

    if (!s_mode || (s_tone && !mic_sending())) {
        memset(out, 0, n * 2u);
        s_mic_frames++;
        return (int)(n * 2u);
    }
    if (s_tone) {
        tone_fill(pcm, n);
        s_mic_frames++;
        memcpy(out, pcm, n * 2u);
        return (int)(n * 2u);
    }
    got = ring_pop(pcm, n);
    if (got < n) {
        memset(pcm + got, 0, (n - got) * sizeof pcm[0]);
        if (mic_sending())
            s_mic_underruns++;
    }
    s_mic_frames++;
    memcpy(out, pcm, n * 2u);
    return (int)(n * 2u);
}

/* ---- the earpiece -------------------------------------------------------- */

/* With a Communicator plugged in, XHV mixes the voices of the other players
 * into the headset and sends them down the earpiece endpoint, one
 * millisecond of 16-bit mono PCM a frame at the device's rate (32 bytes at
 * 16 kHz). On the recomp that stream is silent: the headset mix becomes
 * earpiece PCM through a GP DSP effect (SRC) that is not emulated. It is
 * not needed either. Halo 2 also sends talker voice to a speaker mixbin,
 * and the APU mixdown plays every mixbin, so a player with the Communicator
 * hears the others through the normal game sound. Tested 2026-11-25: two
 * PCs, both with the Communicator, each heard the other and not itself.
 *
 * So playback is off by default; RECOMP_XBLC_EARPIECE=1 turns it on, for
 * the day the earpiece carries audio. It plays through the host's default
 * sound output in 20 ms buffers. The console's frame clock and the sound
 * card's clock are never exactly equal, so the queue is kept under 120 ms:
 * a starved queue gets 20 ms of silence put in front, and a full one drops
 * a buffer.
 * RECOMP_XBLC_EAR_WAV=<file> records the stream (mono, RECOMP_XBLC_EAR_WAV_SECS
 * seconds, default 300). */
#if defined(_WIN32)
#define EAR_BUFS     12
#define EAR_MS       20
#define EAR_SAMPLES  (24000 * EAR_MS / 1000)
#define EAR_MAX_Q    6                  /* 120 ms */
static HWAVEOUT s_waveout;
static WAVEHDR  s_ehdr[EAR_BUFS];
static int16_t  s_ebuf[EAR_BUFS][EAR_SAMPLES];
static int16_t  s_epend[EAR_SAMPLES];
static unsigned s_epend_n, s_ear_rate;
static int      s_ear_on = -1;
static unsigned long s_ear_dropped, s_ear_padded;

static void ear_close(void)
{
    int i;
    if (!s_waveout)
        return;
    waveOutReset(s_waveout);
    for (i = 0; i < EAR_BUFS; i++)
        waveOutUnprepareHeader(s_waveout, &s_ehdr[i], sizeof s_ehdr[i]);
    waveOutClose(s_waveout);
    s_waveout = NULL;
    s_ear_rate = 0;
}

static void ear_open(unsigned rate)
{
    WAVEFORMATEX wf;
    MMRESULT r;
    int i;

    ear_close();
    memset(&wf, 0, sizeof wf);
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 1;
    wf.nSamplesPerSec  = rate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = 2;
    wf.nAvgBytesPerSec = rate * 2u;
    r = waveOutOpen(&s_waveout, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        static int warned;
        s_waveout = NULL;
        s_ear_rate = rate;              /* don't retry every frame */
        if (!warned++) {
            fprintf(stderr, "  [XBLC] no sound output for the earpiece "
                            "(waveOutOpen %u Hz: error %u)\n", rate, (unsigned)r);
            fflush(stderr);
        }
        return;
    }
    for (i = 0; i < EAR_BUFS; i++) {
        memset(&s_ehdr[i], 0, sizeof s_ehdr[i]);
        s_ehdr[i].lpData = (LPSTR)s_ebuf[i];
        s_ehdr[i].dwBufferLength = rate * EAR_MS / 1000u * 2u;
        waveOutPrepareHeader(s_waveout, &s_ehdr[i], sizeof s_ehdr[i]);
    }
    s_ear_rate = rate;
    s_epend_n = 0;
    fprintf(stderr, "  [XBLC] earpiece playing through the default sound "
                    "output at %u Hz (RECOMP_XBLC_EARPIECE)\n", rate);
    fflush(stderr);
}

static int ear_free_buf(int *queued)
{
    int i, free_i = -1;
    *queued = 0;
    for (i = 0; i < EAR_BUFS; i++) {
        if (s_ehdr[i].dwFlags & WHDR_INQUEUE)
            (*queued)++;
        else if (free_i < 0)
            free_i = i;
    }
    return free_i;
}

static void ear_queue(const int16_t *pcm, unsigned n)
{
    int queued, b = ear_free_buf(&queued);
    if (b < 0 || queued >= EAR_MAX_Q) {
        s_ear_dropped++;
        return;
    }
    if (queued == 0) {
        /* Starting, or starved: put 20 ms of silence ahead so the next
         * buffer has time to arrive before this one runs out. */
        memset(s_ebuf[b], 0, n * 2u);
        waveOutWrite(s_waveout, &s_ehdr[b], sizeof s_ehdr[b]);
        s_ear_padded++;
        b = ear_free_buf(&queued);
        if (b < 0)
            return;
    }
    memcpy(s_ebuf[b], pcm, n * 2u);
    waveOutWrite(s_waveout, &s_ehdr[b], sizeof s_ehdr[b]);
}

static void ear_play(const int16_t *pcm, unsigned n)
{
    unsigned block, i;

    if (s_ear_on < 0) {
        const char *e = getenv("RECOMP_XBLC_EARPIECE");
        s_ear_on = e && *e == '1';
    }
    if (!s_ear_on)
        return;
    if (s_ear_rate != s_rate)
        ear_open(s_rate);
    if (!s_waveout)
        return;
    block = s_rate * EAR_MS / 1000u;
    for (i = 0; i < n; i++) {
        s_epend[s_epend_n++] = pcm[i];
        if (s_epend_n >= block) {
            ear_queue(s_epend, block);
            s_epend_n = 0;
        }
    }
}
#else
static void ear_play(const int16_t *pcm, unsigned n) { (void)pcm; (void)n; }
#endif

static FILE    *s_ewav;
static int      s_ewav_state = -1;
static unsigned long s_ewav_frames, s_ewav_max, s_ewav_rate;

static void ewav_header(unsigned long frames)
{
    uint8_t h[44];
    unsigned long data = frames * 2ul, r = s_ewav_rate;
    memcpy(h, "RIFF", 4);
    h[4] = (uint8_t)(data + 36); h[5] = (uint8_t)((data + 36) >> 8);
    h[6] = (uint8_t)((data + 36) >> 16); h[7] = (uint8_t)((data + 36) >> 24);
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16; h[17] = h[18] = h[19] = 0;
    h[20] = 1; h[21] = 0;                       /* PCM */
    h[22] = 1; h[23] = 0;                       /* mono */
    h[24] = (uint8_t)r; h[25] = (uint8_t)(r >> 8); h[26] = (uint8_t)(r >> 16); h[27] = 0;
    h[28] = (uint8_t)(r * 2); h[29] = (uint8_t)((r * 2) >> 8);
    h[30] = (uint8_t)((r * 2) >> 16); h[31] = 0;
    h[32] = 2; h[33] = 0; h[34] = 16; h[35] = 0;
    memcpy(h + 36, "data", 4);
    h[40] = (uint8_t)data; h[41] = (uint8_t)(data >> 8);
    h[42] = (uint8_t)(data >> 16); h[43] = (uint8_t)(data >> 24);
    fseek(s_ewav, 0, SEEK_SET);
    fwrite(h, 1, sizeof h, s_ewav);
    fseek(s_ewav, 0, SEEK_END);
}

static void ewav_write(const int16_t *pcm, unsigned n)
{
    if (s_ewav_state < 0) {
        const char *p = getenv("RECOMP_XBLC_EAR_WAV");
        const char *s = getenv("RECOMP_XBLC_EAR_WAV_SECS");
        s_ewav_state = 0;
        if (p && *p && (s_ewav = fopen(p, "wb")) != NULL) {
            s_ewav_rate = s_rate;
            s_ewav_max = (unsigned long)s_rate * (unsigned long)(s && atoi(s) > 0 ? atoi(s) : 300);
            ewav_header(0);
            s_ewav_state = 1;
            fprintf(stderr, "  [XBLC] recording the earpiece to %s\n", p);
            fflush(stderr);
        }
    }
    if (s_ewav_state != 1 || s_rate != s_ewav_rate)
        return;
    fwrite(pcm, 2, n, s_ewav);
    s_ewav_frames += n;
    if (s_ewav_frames / s_ewav_rate != (s_ewav_frames - n) / s_ewav_rate
        || s_ewav_frames >= s_ewav_max)
        ewav_header(s_ewav_frames);
    if (s_ewav_frames >= s_ewav_max) {
        fclose(s_ewav);
        s_ewav = NULL;
        s_ewav_state = 0;
        fprintf(stderr, "  [XBLC] earpiece recording finished\n");
        fflush(stderr);
    }
}

void usb_xblc_speaker_frame(const uint8_t *data, int len)
{
    int16_t pcm[32];
    unsigned n = (unsigned)(len > 0 ? len : 0) / 2u, i;

    s_speaker_frames++;
    if (n > 32u)
        n = 32u;
    for (i = 0; i < n; i++)
        pcm[i] = (int16_t)(data[2 * i] | (data[2 * i + 1] << 8));
    ewav_write(pcm, n);
    ear_play(pcm, n);
#if defined(_WIN32)
    {
        /* One line a minute: how the earpiece queue is coping. */
        static unsigned long last;
        if (s_waveout && s_speaker_frames - last >= 60000ul) {
            fprintf(stderr, "  [XBLC] earpiece: %lu buffers dropped, %lu padded "
                            "in total\n", s_ear_dropped, s_ear_padded);
            fflush(stderr);
            last = s_speaker_frames;
        }
    }
#endif
}

void usb_xblc_stats(unsigned long *mic_frames, unsigned long *mic_underruns,
                    unsigned long *speaker_frames, unsigned *rate)
{
    *mic_frames = s_mic_frames;
    *mic_underruns = s_mic_underruns;
    *speaker_frames = s_speaker_frames;
    *rate = s_rate;
}

/* ---- control transfers ------------------------------------------------- */

#define REQ_GET_STATUS         0x00
#define REQ_CLEAR_FEATURE      0x01
#define REQ_SET_FEATURE        0x03
#define REQ_SET_ADDRESS        0x05
#define REQ_GET_DESCRIPTOR     0x06
#define REQ_GET_CONFIGURATION  0x08
#define REQ_SET_CONFIGURATION  0x09
#define REQ_GET_INTERFACE      0x0A
#define REQ_SET_INTERFACE      0x0B

static int copy_out(uint8_t *out, int max, const uint8_t *src, int len,
                    uint16_t wLength)
{
    if (len > (int)wLength) len = (int)wLength;
    if (len > max)          len = max;
    if (len > 0)            memcpy(out, src, (size_t)len);
    return len;
}

int usb_xblc_control(const UsbSetup *setup, uint8_t *out, int max)
{
    int is_in = (setup->bmRequestType & 0x80) != 0;
    int type  = (setup->bmRequestType >> 5) & 3;   /* 0 standard, 2 vendor */

    if (trace_on()) {
        fprintf(stderr, "  [XBLC] SETUP %02X %02X value %04X index %04X len %u\n",
                setup->bmRequestType, setup->bRequest, setup->wValue,
                setup->wIndex, setup->wLength);
        fflush(stderr);
    }

    if (type == 0) {
        switch (setup->bRequest) {
        case REQ_GET_DESCRIPTOR:
            switch (setup->wValue >> 8) {
            case 0x01:
                return copy_out(out, max, s_device_desc,
                                (int)sizeof s_device_desc, setup->wLength);
            case 0x02:
                return copy_out(out, max, s_config_desc,
                                (int)sizeof s_config_desc, setup->wLength);
            default:
                return -1;              /* no strings, nothing else */
            }

        case REQ_SET_ADDRESS:
            s_address = (uint8_t)(setup->wValue & 0x7F);
            return 0;

        case REQ_SET_CONFIGURATION:
            s_configuration = (uint8_t)(setup->wValue & 0xFF);
            fprintf(stderr, "  [XBLC] configured (%u) at address %u\n",
                    s_configuration, s_address);
            fflush(stderr);
            return 0;

        case REQ_GET_CONFIGURATION:
            if (!is_in || max < 1) return -1;
            out[0] = s_configuration;
            return 1;

        case REQ_GET_INTERFACE:
            if (!is_in || max < 1) return -1;
            out[0] = 0;                 /* one alternate setting each */
            return 1;

        case REQ_GET_STATUS:
            if (!is_in || max < 2) return -1;
            out[0] = 0; out[1] = 0;
            return 2;

        case REQ_CLEAR_FEATURE:
        case REQ_SET_FEATURE:
        case REQ_SET_INTERFACE:
            return 0;

        default:
            return -1;
        }
    }

    /* Vendor, to the device: 41 03 SET_FEATURE.
     *   index 0: sample rate, value & 0xFF indexing s_rates
     *   index 1: automatic gain control on/off, accepted and ignored */
    if (type == 2 && !is_in && setup->bRequest == REQ_SET_FEATURE) {
        if (setup->wIndex == 0) {
            unsigned i = setup->wValue & 0xFFu;
            if (i < sizeof s_rates / sizeof s_rates[0]) {
                if (s_rate != s_rates[i]) {
                    fprintf(stderr, "  [XBLC] sample rate %u Hz\n", s_rates[i]);
                    fflush(stderr);
                }
                s_rate = s_rates[i];
            }
            return 0;
        }
        if (setup->wIndex == 1)
            return 0;
    }

    fprintf(stderr, "  [XBLC] unhandled request %02X %02X value %04X index %04X\n",
            setup->bmRequestType, setup->bRequest, setup->wValue, setup->wIndex);
    fflush(stderr);
    return -1;
}
