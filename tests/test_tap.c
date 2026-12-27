/*
 * test_tap.c — in-process test for the hosted engine paths the VCV Rack
 * plugin uses: the MIDI tap callback and the frame callback. Links
 * against build/liboctopus.a.
 *
 * Uses the same deterministic prelude as tests/test_manual.py (grid clear
 * + GRID_EDIT mode) so step toggles actually latch steps and notes play.
 *
 * Run:  make test-tap
 */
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

static void send_key(int idx, int press) {
    unsigned char pkt[64];
    oct_send_osc(pkt, pack_ii(pkt, "/key", idx, press));
}

/* --- tap callback: count events (engine threads run until exit) --- */

static volatile long g_notes_on = 0;
static volatile long g_notes_off = 0;
static volatile long g_clocks = 0;
static volatile long g_other = 0;
static volatile long g_channels_seen = 0;
static volatile int g_first_note[3] = {-1, -1, -1};

static void tap_cb(int type, int val0, int val1, int val2) {
    if (type == 0) {                  /* NOTE */
        if (val0 >= 1 && val0 <= 64)
            __sync_or_and_fetch(&g_channels_seen, 1L << (val0 - 1));
        if (val2 > 0) {
            if (__sync_fetch_and_add(&g_notes_on, 1) == 0) {
                g_first_note[0] = val0; g_first_note[1] = val1; g_first_note[2] = val2;
            }
        } else {
            __sync_fetch_and_add(&g_notes_off, 1);
        }
    } else if (type == 3) {
        __sync_fetch_and_add(&g_clocks, 1);
    } else {
        __sync_fetch_and_add(&g_other, 1);
    }
}

/* --- frame callback: /mir blob + window-OR LED observation --- */

static pthread_mutex_t mir_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned char cur_mir[170];     /* latest frame */
static unsigned char or_mir[170];      /* OR of frames while collecting */
static volatile int or_active = 0;
static volatile long g_mir_frames = 0;
static volatile long g_transport_frames = 0;

/* Parses a minimal OSC message with a single blob argument. */
static void frame_cb(const unsigned char *buf, int len) {
    if (len >= 10 && memcmp(buf, "/transport", 10) == 0) {
        __sync_fetch_and_add(&g_transport_frames, 1);
        return;
    }
    if (len < 16 || memcmp(buf, "/mir", 4) != 0)
        return;

    /* address "/mir" (padded to 8), typetag ",b" (padded to 4), blob */
    const unsigned char *p = buf + 8 + 4;
    if (p + 4 + 170 > buf + len)
        return;
    int blen = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    p += 4;
    if (blen != 170)
        return;

    pthread_mutex_lock(&mir_lock);
    memcpy(cur_mir, p, 170);
    if (or_active) {
        int i;
        for (i = 0; i < 170; i++) or_mir[i] |= p[i];
    }
    pthread_mutex_unlock(&mir_lock);
    __sync_fetch_and_add(&g_mir_frames, 1);
}

/* LED planes in the MIR row format: byte 1 = red, byte 2 = green */
#define PLANE_RED   1
#define PLANE_GREEN 2

/* Blink-safe LED test: OR all frames over a window, then check the bit.
 * Mirrors Octopus.led_or() in tests/octopus_harness.py. */
static int led_or(int set, int row, int plane, int bit, double seconds) {
    pthread_mutex_lock(&mir_lock);
    memset(or_mir, 0, 170);
    pthread_mutex_unlock(&mir_lock);
    or_active = 1;
    usleep((useconds_t)(seconds * 1e6));
    or_active = 0;
    pthread_mutex_lock(&mir_lock);
    int on = (or_mir[set * 85 + row * 5 + plane] >> bit) & 1;
    pthread_mutex_unlock(&mir_lock);
    return on;
}

/* Zoom indicator LEDs (set,row,bit) — same table as the web GUI. */
static int led_trk_green(void) { return led_or(0, 16, 2, 4, 1.0); } /* TRK  */
static int led_page_green(void) { return led_or(0, 16, 2, 1, 1.0); } /* PAGE */

int main(void) {
    unsigned char pkt[64];
    int i;

    unlink("build/test_tap_state.bin");

    oct_set_frame_callback(frame_cb);
    oct_set_midi_callback(tap_cb);

    oct_engine_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;          /* inject via oct_send_osc only */
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = -1;
    opts.state_file = "build/test_tap_state.bin";

    if (oct_engine_start(&opts) != 0) {
        fprintf(stderr, "FAIL: oct_engine_start\n");
        return 1;
    }

    /* --- deterministic prelude (see tests/test_manual.py) --- */
    oct_send_osc(pkt, pack_s(pkt, "/transport", "stop"));
    usleep(400000);
    oct_send_osc(pkt, pack_i(pkt, "/zoom", 2));       /* GRID zoom */
    usleep(600000);

    /* Grid clear: hold GRID (218), press CLR (189), release both */
    send_key(218, 1);
    usleep(150000);
    send_key(189, 1);
    usleep(300000);
    send_key(189, 0);
    usleep(200000);
    send_key(218, 0);
    usleep(500000);
    oct_send_osc(pkt, pack_i(pkt, "/zoom", 2));
    usleep(600000);

    /* Perform mode? (TRK green and not PAGE green) -> press PLAY (229) */
    if (led_trk_green() && !led_page_green()) {
        printf("prelude: perform mode detected, toggling to edit\n");
        send_key(229, 1);
        usleep(200000);
        send_key(229, 0);
        usleep(800000);
    }

    /* PAGE zoom: matrix pads toggle steps (GRID zoom is the page browser) */
    oct_send_osc(pkt, pack_i(pkt, "/zoom", 3));
    usleep(600000);

    /* --- play --- */
    oct_send_osc(pkt, pack_s(pkt, "/transport", "start"));
    usleep(300000);

    /* Toggle steps: matrix key = 11 + col*11 + row */
    {
        int keys[3] = {11, 12, 55};
        for (i = 0; i < 3; i++) {
            send_key(keys[i], 1);
            usleep(150000);
            send_key(keys[i], 0);
            usleep(150000);
        }
    }

    /* Let the sequencer play (default tempo 120 BPM). */
    usleep(1500000);

    /* Diagnostic: matrix LED map (red/green per pad) after the toggles */
    {
        int row, col;
        printf("matrix LEDs (R=red G=green Y=both):\n     ");
        for (col = 0; col < 16; col++) printf("%X", col);
        printf("\n");
        pthread_mutex_lock(&mir_lock);
        for (row = 9; row >= 0; row--) {
            printf("r%d:  ", row);
            for (col = 0; col < 16; col++) {
                int s = col < 8 ? 0 : 1;
                int b = col < 8 ? col : col - 8;
                int red   = (cur_mir[s*85 + row*5 + PLANE_RED]   >> b) & 1;
                int green = (cur_mir[s*85 + row*5 + PLANE_GREEN] >> b) & 1;
                printf("%c", red && green ? 'Y' : red ? 'R' : green ? 'G' : '.');
            }
            printf("\n");
        }
        pthread_mutex_unlock(&mir_lock);
    }

    usleep(2500000);
    long on_int = g_notes_on;

    /* --- EXT clock: per-track channels + external drive ------------- */
    printf("state loaded: %d, default track ch: %d\n",
           oct_state_was_loaded(), oct_track_midi_channel(0));
    if (!oct_state_was_loaded()) {
        /* fresh engine: give tracks unique channels like the Rack plugin */
        for (i = 0; i < 10; i++)
            oct_set_track_midi_channel(i, i + 1);
        printf("assigned track channels 1-10, track 0 now: %d\n",
               oct_track_midi_channel(0));
    }

    /* EXT mode with no pulses: internal drive must stop (no new notes) */
    oct_send_osc(pkt, pack_i(pkt, "/octopus/clocksource", 2));
    usleep(1000000);
    long on_frozen = g_notes_on - on_int;
    printf("EXT, no pulses: %ld new notes (expect 0)\n", on_frozen);

    /* Inject 24-PPQN clocks at ~156 BPM (16 ms interval) */
    for (i = 0; i < 150; i++) {
        oct_send_midi_realtime(0xF8);
        usleep(16000);
    }
    long on_ext = g_notes_on - on_int - on_frozen;
    printf("EXT, injected clocks: %ld new notes\n", on_ext);

    /* Back to INT */
    oct_send_osc(pkt, pack_i(pkt, "/clocksource", 1));
    usleep(1000000);
    long on_back = g_notes_on - on_int - on_frozen - on_ext;
    printf("INT resumed: %ld new notes\n", on_back);
    printf("clock source now: %d\n", oct_clock_source());

    long on = g_notes_on, off = g_notes_off, cl = g_clocks, ot = g_other;
    long mir = g_mir_frames, tr = g_transport_frames;

    printf("tap:      notes_on=%ld notes_off=%ld clocks=%ld other=%ld\n", on, off, cl, ot);
    printf("frames:   /mir=%ld /transport=%ld\n", mir, tr);
    printf("1st note: ch=%d pitch=%d vel=%d\n", g_first_note[0], g_first_note[1], g_first_note[2]);
    printf("channels seen: ch1=%ld ch2=%ld (tracks 0,1 after assignment)\n",
           g_channels_seen & 1, (g_channels_seen >> 1) & 1);

    int ok = (on > 0) && (cl > 0) && (mir > 0)
             && (on_frozen == 0) && (on_ext > 0) && (on_back > 0)
             && ((g_channels_seen & 3) == 3);
    printf("%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
