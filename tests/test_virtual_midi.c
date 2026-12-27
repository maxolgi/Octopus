/* Virtual MIDI loopback regression test. Include the engine core so the
 * test can observe the firmware input parser's running-status state. */
#include "../src/engine.c"

#include <unistd.h>

static int failures = 0;

static void frame_cb(const unsigned char *buf, int len) {
    (void)buf;
    (void)len;
}

static void check(int condition, int channel, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: channel %d: %s\n", channel, message);
        failures++;
    }
}

int main(void) {
    oct_engine_opts_t opts;
    unsigned char old_zoom;
    int channel;

    unlink("build/test_virtual_midi_state.bin");
    oct_set_frame_callback(frame_cb);
    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = -1;
    opts.state_file = "build/test_virtual_midi_state.bin";

    if (oct_engine_start(&opts) != 0) {
        fprintf(stderr, "FAIL: oct_engine_start\n");
        return 2;
    }

    /* Keep note execution from generating monitoring output while the
     * parser state is inspected. */
    cyg_scheduler_lock();
    old_zoom = G_zoom_level;
    G_zoom_level = zoomDEVICE;
    cyg_scheduler_unlock();

    for (channel = 33; channel <= 64; channel++) {
        int uart = channel <= 48 ? 0 : 1;
        int local_channel = channel <= 48 ? channel - 33 : channel - 49;
        int pitch = 60 + (channel % 12);
        int velocity = 90 + (channel % 20);
        int expected_status = MIDI_CMD_NOTE_ON | local_channel;

        cyg_scheduler_lock();
        G_running_status_byte_IN_UART[0] = 0;
        G_running_status_byte_IN_UART[1] = 0;
        MIDI_send(MIDI_NOTE, channel, pitch, velocity);

        check(G_running_status_byte_IN_UART[uart] == expected_status,
              channel, "wrong input UART or status byte");
        check(G_running_status_byte_IN_UART[1 - uart] == 0,
              channel, "event leaked to the other input UART");
        check(G_midi_in[0] == expected_status && G_midi_in[1] == pitch &&
              G_midi_in[2] == velocity,
              channel, "note data did not reach the firmware interpreter");
        cyg_scheduler_unlock();
    }

    cyg_scheduler_lock();
    G_zoom_level = old_zoom;
    cyg_scheduler_unlock();
    oct_engine_stop();
    unlink("build/test_virtual_midi_state.bin");

    if (failures) return 1;
    printf("PASS: virtual MIDI channels 33-48 and 49-64 feed firmware input\n");
    return 0;
}
