/*
 * multi_test.c — proves the dlopen'd engine DSOs are independent
 * instances: start two, drive only engine A, require notes from A and
 * none from B (while B's render thread is demonstrably alive). Also
 * checks the data segments are separate via per-engine track channels.
 *
 * Links nothing from the engine; dlopens engines/engine{1,2}.so.
 * Run from rack/ (DSO paths are relative):  make multi-test
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include "engine_api.h"

/* --- OSC packing (same wire format as tests/test_osc.py) --- */

static int pad4(int n) { return (n + 3) & ~3; }

static void put_i32(unsigned char *p, int v) {
    p[0] = (v >> 24) & 0xFF;
    p[1] = (v >> 16) & 0xFF;
    p[2] = (v >>  8) & 0xFF;
    p[3] = v & 0xFF;
}

static int pack_ii(unsigned char *buf, const char *addr, int a, int b) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf + pos, addr, alen + 1);
    pos = pad4(pos + alen + 1);
    memcpy(buf + pos, ",ii", 4);
    pos += 4;
    put_i32(buf + pos, a); pos += 4;
    put_i32(buf + pos, b); pos += 4;
    return pos;
}

static int pack_i(unsigned char *buf, const char *addr, int a) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf + pos, addr, alen + 1);
    pos = pad4(pos + alen + 1);
    memcpy(buf + pos, ",i", 3);
    pos = pad4(pos + 3);
    put_i32(buf + pos, a); pos += 4;
    return pos;
}

static int pack_s(unsigned char *buf, const char *addr, const char *s) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf + pos, addr, alen + 1);
    pos = pad4(pos + alen + 1);
    memcpy(buf + pos, ",s", 3);
    pos = pad4(pos + 3);
    int slen = strlen(s);
    memcpy(buf + pos, s, slen + 1);
    pos = pad4(pos + slen + 1);
    return pos;
}

/* --- per-engine taps: the heart of the independence proof --- */

static volatile long g_notes[2] = {0, 0};   /* [0]=A [1]=B, note-ons */
static volatile long g_clocks[2] = {0, 0};
static volatile long g_framesB = 0;

static void tapA(int type, int val0, int val1, int val2) {
    (void)val0; (void)val1;
    if (type == 0 && val2 > 0) g_notes[0]++;
    else if (type == 3) g_clocks[0]++;
}
static void tapB(int type, int val0, int val1, int val2) {
    (void)val0; (void)val1;
    if (type == 0 && val2 > 0) g_notes[1]++;
    else if (type == 3) g_clocks[1]++;
}

/* --- frame callback for A: MIR window-OR (zoom-mode LED check) --- */

static pthread_mutex_t mir_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned char or_mir[170];
static volatile int or_active = 0;

static void frameA(const unsigned char *buf, int len) {
    const unsigned char *p;
    int blen, i;
    if (len < 16 || memcmp(buf, "/mir", 4) != 0)
        return;
    p = buf + 12;
    if (p + 4 + 170 > buf + len)
        return;
    blen = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    p += 4;
    if (blen != 170)
        return;
    pthread_mutex_lock(&mir_lock);
    if (or_active)
        for (i = 0; i < 170; i++) or_mir[i] |= p[i];
    pthread_mutex_unlock(&mir_lock);
}

/* B's frames only prove the render thread is alive. */
static void frameB(const unsigned char *buf, int len) {
    (void)buf; (void)len;
    __sync_fetch_and_add(&g_framesB, 1);
}

/* Blink-safe LED test: OR all frames over a window, then check the bit. */
static int led_or(int set, int row, int plane, int bit, double seconds) {
    int on;
    pthread_mutex_lock(&mir_lock);
    memset(or_mir, 0, 170);
    pthread_mutex_unlock(&mir_lock);
    or_active = 1;
    usleep((useconds_t)(seconds * 1e6));
    or_active = 0;
    pthread_mutex_lock(&mir_lock);
    on = (or_mir[set * 85 + row * 5 + plane] >> bit) & 1;
    pthread_mutex_unlock(&mir_lock);
    return on;
}

/* Zoom indicator LEDs (set,row,bit) — same table as the web GUI. */
static int led_trk_green(void)  { return led_or(0, 16, 2, 4, 1.0); } /* TRK  */
static int led_page_green(void) { return led_or(0, 16, 2, 1, 1.0); } /* PAGE */

/* --- dlopen'd engine API --- */

typedef struct {
    int (*engine_start)(const oct_engine_opts_t *);
    void (*engine_stop)(void);
    void (*send_osc)(const unsigned char *, int);
    void (*set_frame_callback)(oct_frame_cb_t);
    void (*set_midi_callback)(oct_midi_cb_t);
    int (*track_midi_channel)(int);
    void (*set_track_midi_channel)(int, int);
    int (*clock_source)(void);
} engine_api_t;

static void *open_engine(const char *path, engine_api_t *api) {
    void *h = dlopen(path, RTLD_LOCAL | RTLD_NOW);
    if (!h) {
        fprintf(stderr, "FAIL: dlopen %s: %s\n", path, dlerror());
        return NULL;
    }
#define SYM(var, name) do { \
        *(void **)&api->var = dlsym(h, name); \
        if (!api->var) { \
            fprintf(stderr, "FAIL: dlsym %s: %s\n", name, dlerror()); \
            return NULL; \
        } \
    } while (0)
    SYM(engine_start, "oct_engine_start");
    SYM(engine_stop, "oct_engine_stop");
    SYM(send_osc, "oct_send_osc");
    SYM(set_frame_callback, "oct_set_frame_callback");
    SYM(set_midi_callback, "oct_set_midi_callback");
    SYM(track_midi_channel, "oct_track_midi_channel");
    SYM(set_track_midi_channel, "oct_set_track_midi_channel");
    SYM(clock_source, "oct_clock_source");
#undef SYM
    return h;
}

static void sendOsc(engine_api_t *api, unsigned char *pkt, int len) {
    api->send_osc(pkt, len);
}
static void keyA(engine_api_t *api, int idx, int press) {
    unsigned char pkt[64];
    sendOsc(api, pkt, pack_ii(pkt, "/key", idx, press));
}

static int start_engine(engine_api_t *api, const char *state_file) {
    oct_engine_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;   /* inject via send_osc only */
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = -1;
    opts.state_file = state_file;
    return api->engine_start(&opts);
}

int main(void) {
    unsigned char pkt[64];
    void *hA, *hB;
    engine_api_t A, B;
    int failures = 0;

    unlink("build/multi_test_stateA.bin");
    unlink("build/multi_test_stateB.bin");

    hA = open_engine("engines/engine1.so", &A);
    hB = open_engine("engines/engine2.so", &B);
    if (!hA || !hB)
        return 1;

    A.set_frame_callback(frameA);
    A.set_midi_callback(tapA);
    B.set_frame_callback(frameB);
    B.set_midi_callback(tapB);

    if (start_engine(&A, "build/multi_test_stateA.bin") != 0 ||
        start_engine(&B, "build/multi_test_stateB.bin") != 0) {
        fprintf(stderr, "FAIL: engine start\n");
        return 1;
    }
    printf("both engines started\n");

    /* Data segments are separate: a channel write on B must not leak
     * into A (both default every track to channel 1). */
    A.set_track_midi_channel(1, 7);
    if (B.track_midi_channel(1) != 1) {
        printf("FAIL: B saw A's channel write (got %d, want 1)\n",
               B.track_midi_channel(1));
        failures++;
    }
    B.set_track_midi_channel(2, 7);
    if (A.track_midi_channel(2) != 1 || A.track_midi_channel(1) != 7) {
        printf("FAIL: A saw B's channel write (t1=%d t2=%d, want 7/1)\n",
               A.track_midi_channel(1), A.track_midi_channel(2));
        failures++;
    }
    printf("separate data segments: ok\n");

    /* The firmware sends MIDI clock continuously while the engine runs
     * in INT mode — transport state does not gate it (faithful to the
     * hardware's timer DSR). So "B stays silent" can only be proven
     * with B's own clock switched off: set B to OFF and require A to
     * still be INT — a direct read of per-instance globals. */
    sendOsc(&B, pkt, pack_i(pkt, "/clocksource", 0));
    usleep(200000);
    if (A.clock_source() != 1 || B.clock_source() != 0) {
        printf("FAIL: clock sources not independent (A=%d B=%d, want 1/0)\n",
               A.clock_source(), B.clock_source());
        failures++;
    }
    g_notes[0] = g_notes[1] = 0;
    g_clocks[0] = g_clocks[1] = 0;
    printf("clock sources independent (A=INT, B=OFF); taps zeroed\n");

    /* --- deterministic prelude on A only (see tests/test_tap.c) --- */
    sendOsc(&A, pkt, pack_s(pkt, "/transport", "stop"));
    usleep(400000);
    sendOsc(&A, pkt, pack_i(pkt, "/zoom", 2));       /* GRID zoom */
    usleep(600000);

    /* Grid clear: hold GRID (218), press CLR (189), release both */
    keyA(&A, 218, 1);
    usleep(150000);
    keyA(&A, 189, 1);
    usleep(300000);
    keyA(&A, 189, 0);
    usleep(200000);
    keyA(&A, 218, 0);
    usleep(500000);
    sendOsc(&A, pkt, pack_i(pkt, "/zoom", 2));
    usleep(600000);

    /* Perform mode? (TRK green and not PAGE green) -> press PLAY (229) */
    if (led_trk_green() && !led_page_green()) {
        printf("prelude: perform mode detected, toggling to edit\n");
        keyA(&A, 229, 1);
        usleep(200000);
        keyA(&A, 229, 0);
        usleep(800000);
    }

    /* PAGE zoom: matrix pads toggle steps (GRID zoom is the page browser) */
    sendOsc(&A, pkt, pack_i(pkt, "/zoom", 3));
    usleep(600000);

    /* --- play, on A only --- */
    sendOsc(&A, pkt, pack_s(pkt, "/transport", "start"));
    usleep(300000);

    /* Toggle steps: matrix key = 11 + col*11 + row */
    {
        int keys[3] = {11, 12, 55};
        int i;
        for (i = 0; i < 3; i++) {
            keyA(&A, keys[i], 1);
            usleep(150000);
            keyA(&A, keys[i], 0);
            usleep(150000);
        }
    }

    usleep(2500000);

    /* --- verdicts --- */
    printf("A: %ld notes, %ld clocks\n", g_notes[0], g_clocks[0]);
    printf("B: %ld notes, %ld clocks, %ld frames\n",
           g_notes[1], g_clocks[1], g_framesB);

    if (g_notes[0] == 0) {
        printf("FAIL: engine A produced no notes\n");
        failures++;
    }
    if (g_clocks[0] == 0) {
        printf("FAIL: engine A produced no clocks\n");
        failures++;
    }
    if (g_notes[1] != 0 || g_clocks[1] != 0) {
        printf("FAIL: engine B reacted to A's playing\n");
        failures++;
    }
    if (g_framesB == 0) {
        printf("FAIL: engine B produced no frames (not running?)\n");
        failures++;
    }

    A.engine_stop();
    B.engine_stop();

    if (failures == 0)
        printf("PASS: multi-instance engines are independent\n");
    return failures ? 1 : 0;
}
