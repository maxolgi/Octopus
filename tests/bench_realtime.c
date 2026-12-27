/* Real-time benchmark: clock jitter and note delay during repeated saves.
 *
 * Run: make bench-realtime
 * Optional arguments: [render 0|1] [save 0|1] (both default to 1).
 * The first phase is a control; the second repeatedly sends /save when enabled.
 */
#include "engine_api.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

extern void osc_render_stop(void);

#define MAX_EVENTS 131072
#define PHASE_MS 2000
#define CLOCK_PERIOD_NS 20833333LL /* 120 BPM, 24 PPQN */

typedef struct {
    int type;
    int val0;
    int val1;
    int val2;
    long long ns;
} event_t;

static event_t events[MAX_EVENTS];
static volatile int event_count;
static pthread_mutex_t mir_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned char or_mir[170];
static volatile int or_active;

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void frame_cb(const unsigned char *buf, int len) {
    const unsigned char *p;
    int blen;
    if (len < 16 || memcmp(buf, "/mir", 4) != 0) return;
    p = buf + 12;
    blen = (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
    if (blen != 170 || p + 4 + 170 > buf + len) return;
    p += 4;
    pthread_mutex_lock(&mir_mutex);
    if (or_active) {
        int i;
        for (i = 0; i < 170; i++) or_mir[i] |= p[i];
    }
    pthread_mutex_unlock(&mir_mutex);
}

static void tap_cb(int type, int val0, int val1, int val2) {
    int i = __sync_fetch_and_add(&event_count, 1);
    if (i < MAX_EVENTS) {
        events[i].type = type;
        events[i].val0 = val0;
        events[i].val1 = val1;
        events[i].val2 = val2;
        events[i].ns = now_ns();
    }
}

static int pad4(int n) { return (n + 3) & ~3; }

static void put_i32(unsigned char *p, int v) {
    p[0] = (v >> 24) & 255;
    p[1] = (v >> 16) & 255;
    p[2] = (v >> 8) & 255;
    p[3] = v & 255;
}

static int pack_ii(unsigned char *buf, const char *addr, int a, int b) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf, addr, alen + 1);
    pos = pad4(alen + 1);
    memcpy(buf + pos, ",ii", 4);
    pos += 4;
    put_i32(buf + pos, a);
    pos += 4;
    put_i32(buf + pos, b);
    return pos + 4;
}

static int pack_i(unsigned char *buf, const char *addr, int a) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf, addr, alen + 1);
    pos = pad4(alen + 1);
    memcpy(buf + pos, ",i", 3);
    pos = pad4(pos + 3);
    put_i32(buf + pos, a);
    return pos + 4;
}

static int pack_s(unsigned char *buf, const char *addr, const char *s) {
    int pos = 0;
    int alen = strlen(addr);
    int slen = strlen(s);
    memcpy(buf, addr, alen + 1);
    pos = pad4(alen + 1);
    memcpy(buf + pos, ",s", 3);
    pos = pad4(pos + 3);
    memcpy(buf + pos, s, slen + 1);
    return pos + pad4(slen + 1);
}

static void send_key(int idx, int press) {
    unsigned char pkt[64];
    oct_send_osc(pkt, pack_ii(pkt, "/key", idx, press));
}

static void send_i(const char *addr, int value) {
    unsigned char pkt[64];
    oct_send_osc(pkt, pack_i(pkt, addr, value));
}

static void send_s(const char *addr, const char *value) {
    unsigned char pkt[64];
    oct_send_osc(pkt, pack_s(pkt, addr, value));
}

static void send_save(void) {
    unsigned char pkt[12];
    memcpy(pkt, "/save", 6);
    memset(pkt + 6, 0, 2);
    pkt[8] = ',';
    pkt[9] = 0;
    memset(pkt + 10, 0, 2);
    oct_send_osc(pkt, sizeof(pkt));
}

static int led_or(int set, int row, int plane, int bit, double seconds) {
    int on;
    pthread_mutex_lock(&mir_mutex);
    memset(or_mir, 0, sizeof(or_mir));
    or_active = 1;
    pthread_mutex_unlock(&mir_mutex);
    usleep((useconds_t)(seconds * 1e6));
    pthread_mutex_lock(&mir_mutex);
    or_active = 0;
    on = (or_mir[set * 85 + row * 5 + plane] >> bit) & 1;
    pthread_mutex_unlock(&mir_mutex);
    return on;
}

/* Use the same deterministic prelude as test_tap, then fill one row. */
static void prepare_pattern(void) {
    int i;
    send_i("/tempo", 120);
    send_s("/transport", "stop");
    usleep(400000);
    send_i("/zoom", 2);
    usleep(600000);
    send_key(218, 1);
    usleep(150000);
    send_key(189, 1);
    usleep(300000);
    send_key(189, 0);
    usleep(200000);
    send_key(218, 0);
    usleep(500000);
    send_i("/zoom", 2);
    usleep(600000);
    if (led_or(0, 16, 2, 4, 1.0) && !led_or(0, 16, 2, 1, 1.0)) {
        send_key(229, 1);
        usleep(200000);
        send_key(229, 0);
        usleep(800000);
    }
    send_i("/zoom", 3);
    usleep(600000);
    send_s("/transport", "start");
    usleep(300000);
    for (i = 0; i < 16; i++) {
        int key = 11 + i * 11;
        send_key(key, 1);
        usleep(150000);
        send_key(key, 0);
        usleep(150000);
    }
}

static void report(const char *name, long long start, long long end) {
    long long previous_clock = 0;
    long long clock_sum = 0, clock_max = 0, clock_jitter_max = 0;
    long long note_sum = 0, note_max = 0;
    int clocks = 0, intervals = 0, notes = 0, note_over_1ms = 0, i;

    for (i = 0; i < event_count && i < MAX_EVENTS; i++) {
        event_t *e = &events[i];
        if (e->ns < start || e->ns > end) continue;
        if (e->type == 3 && e->val0 == 0xF8) {
            if (previous_clock) {
                long long d = e->ns - previous_clock;
                long long jitter = d - CLOCK_PERIOD_NS;
                if (jitter < 0) jitter = -jitter;
                clock_sum += d;
                if (d > clock_max) clock_max = d;
                if (jitter > clock_jitter_max) clock_jitter_max = jitter;
                intervals++;
            }
            previous_clock = e->ns;
            clocks++;
        } else if (e->type == 0 && e->val2 > 0 && previous_clock) {
            long long d = e->ns - previous_clock;
            if (d >= 0) {
                note_sum += d;
                if (d > note_max) note_max = d;
                if (d > 1000000) note_over_1ms++;
                notes++;
            }
        }
    }

    printf("%s: clocks=%d intervals=%d clock_avg_us=%.1f "
           "clock_max_us=%lld clock_jitter_max_us=%lld notes=%d "
           "note_clock_avg_us=%.1f note_clock_max_us=%lld note_over_1ms=%d\n",
           name, clocks, intervals,
           intervals ? (double)clock_sum / intervals / 1000.0 : 0.0,
           clock_max / 1000, clock_jitter_max / 1000, notes,
           notes ? (double)note_sum / notes / 1000.0 : 0.0,
           note_max / 1000, note_over_1ms);
}

int main(int argc, char **argv) {
    oct_engine_opts_t opts;
    long long control_start, control_end, stress_start, stress_end;
    int render = argc < 2 || atoi(argv[1]) != 0;
    int saves = argc < 3 || atoi(argv[2]) != 0;

    unlink("build/bench_realtime_state.bin");
    oct_set_frame_callback(frame_cb);
    oct_set_midi_callback(tap_cb);
    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = -1;
    opts.state_file = "build/bench_realtime_state.bin";
    if (oct_engine_start(&opts) != 0) return 2;

    prepare_pattern();
    if (!render) osc_render_stop();

    control_start = now_ns();
    usleep(PHASE_MS * 1000);
    control_end = now_ns();
    stress_start = now_ns();
    if (saves) {
        while (now_ns() - stress_start < PHASE_MS * 1000000LL) {
            send_save();
            usleep(10000);
        }
    } else {
        usleep(PHASE_MS * 1000);
    }
    stress_end = now_ns();
    oct_engine_stop();

    report("control", control_start, control_end);
    report(saves ? "save-stress" : "second-phase", stress_start, stress_end);
    printf("render=%d saves=%d events=%d stress_duration_ms=%lld\n",
           render, saves, event_count, (stress_end - stress_start) / 1000000);
    return 0;
}
