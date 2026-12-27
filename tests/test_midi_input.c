/*
 * test_midi_input.c — physical ALSA MIDI input integration test.
 *
 * A second ALSA client sends an actual sequencer event to the engine's
 * input port. Run: make test-midi-input
 */
#include <alsa/asoundlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "engine_api.h"

extern unsigned int G_MIDI_timestamp;

static int pad4(int n) { return (n + 3) & ~3; }

static void put_i32(unsigned char *p, int v) {
    p[0] = (v >> 24) & 0xFF;
    p[1] = (v >> 16) & 0xFF;
    p[2] = (v >>  8) & 0xFF;
    p[3] = v & 0xFF;
}

static int pack_i(unsigned char *buf, const char *addr, int a) {
    int pos = 0;
    int alen = strlen(addr);
    memcpy(buf + pos, addr, alen + 1);
    pos = pad4(pos + alen + 1);
    memcpy(buf + pos, ",i", 3);
    pos = pad4(pos + 3);
    put_i32(buf + pos, a);
    return pos + 4;
}

static void set_clock_source(int source) {
    unsigned char pkt[64];
    oct_send_osc(pkt, pack_i(pkt, "/clocksource", source));
}

static int send_event(snd_seq_t *seq, int port, int type) {
    snd_seq_event_t ev;
    snd_seq_ev_clear(&ev);
    ev.type = type;
    snd_seq_ev_set_source(&ev, port);
    snd_seq_ev_set_subs(&ev);
    snd_seq_ev_set_direct(&ev);
    if (snd_seq_event_output(seq, &ev) < 0) return -1;
    return snd_seq_drain_output(seq);
}

int main(void) {
    snd_seq_t *seq = NULL;
    oct_engine_opts_t opts;
    unsigned int before, after;
    int source_port, started = 0, failures = 0, i;

    unlink("build/test_midi_input_state.bin");

    if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, 0) < 0) {
        fprintf(stderr, "SKIP: cannot open ALSA sequencer\n");
        return 2;
    }
    snd_seq_set_client_name(seq, "Octopus MIDI input test");
    source_port = snd_seq_create_simple_port(seq, "clock-source",
        SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ,
        SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (source_port < 0) {
        fprintf(stderr, "FAIL: cannot create ALSA source port\n");
        snd_seq_close(seq);
        return 2;
    }

    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = snd_seq_client_id(seq) * 256 + source_port;
    opts.state_file = "build/test_midi_input_state.bin";
    if (oct_engine_start(&opts) != 0) {
        fprintf(stderr, "FAIL: oct_engine_start\n");
        snd_seq_close(seq);
        return 2;
    }
    started = 1;

    set_clock_source(2);
    usleep(100000);
    if (oct_clock_source() != 2) {
        fprintf(stderr, "FAIL: could not select external clock\n");
        failures++;
    }

    /* EXT mode must not advance on the host timer. */
    before = G_MIDI_timestamp;
    usleep(100000);
    if (G_MIDI_timestamp != before) {
        fprintf(stderr, "FAIL: internal clock advanced in EXT mode\n");
        failures++;
    }
    before = G_MIDI_timestamp;

    /* Inject through ALSA rather than calling oct_send_midi_realtime()
     * directly, so this covers midi_input_thread(). */
    if (send_event(seq, source_port, SND_SEQ_EVENT_CLOCK) < 0) {
        fprintf(stderr, "FAIL: could not send ALSA clock event\n");
        failures++;
    } else {
        after = before;
        for (i = 0; i < 100; i++) {
            usleep(10000);
            after = G_MIDI_timestamp;
            if (after != before) break;
        }
        if (after != before + 2) {
            fprintf(stderr, "FAIL: ALSA clock advanced timestamp by %u (expected 2)\n",
                    after - before);
            failures++;
        }
    }

    if (started) oct_engine_stop();
    snd_seq_close(seq);
    unlink("build/test_midi_input_state.bin");

    if (failures) return 1;
    printf("PASS: physical ALSA clock drives the external sequencer\n");
    return 0;
}
