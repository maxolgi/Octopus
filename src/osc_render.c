/*
 * osc_render.c — MIR → OSC output bridge.
 *
 * Replaces VIEWER_show_MIR() from show_hwdriver.h. After the firmware's
 * fill/show pipeline populates the MIR (Matrix Intermediate Representation),
 * this module broadcasts the LED state over OSC to a control surface.
 *
 * Also provides a 60 Hz render thread that calls Page_full_refresh() and
 * a blinker timer for blink/shine LED animation.
 */

#include "hal_linux.h"
#ifndef _WIN32
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#endif

/* ============================================================ */
/* Minimal OSC sender (UDP)                                     */
/* ============================================================ */

#ifdef _WIN32
#define RENDER_CLOSE(fd) closesocket(fd)
#else
#define RENDER_CLOSE(fd) close(fd)
#endif

static int render_sockfd = -1;
static struct sockaddr_in render_addr;

/* Hosted mode: when a frame callback is registered, packed OSC frames are
 * delivered to the host (Rust GUI/CLI, in-process) instead of being sent
 * over UDP. Set BEFORE osc_render_start(). */
#include "engine_api.h"
static oct_frame_cb_t render_frame_cb = NULL;

void osc_render_set_callback(oct_frame_cb_t cb) {
    render_frame_cb = cb;
    /* If a UDP socket was already created, drop it — callback takes over. */
    if (cb && render_sockfd >= 0) {
        RENDER_CLOSE(render_sockfd);
        render_sockfd = -1;
    }
}

/* engine_api.h shim — same function, stable FFI name */
void oct_set_frame_callback(oct_frame_cb_t cb) {
    osc_render_set_callback(cb);
}

/* Ensure a UDP send socket exists (standalone path only — no callback). */
static void render_socket_init(void) {
    if (render_sockfd >= 0 || render_frame_cb) return;
    osc_render_init("127.0.0.1", 9000);
}

/* Big-endian int32 writer */
static void osc_write_int32(unsigned char *buf, int val) {
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >>  8) & 0xFF;
    buf[3] = val & 0xFF;
}

/* Send an OSC message with a single blob argument */
static void osc_send_blob(const char *address, const void *data, int datalen) {
    unsigned char buf[1024];
    int pos = 0;

    /* Address string (null-terminated, padded to 4 bytes) */
    int alen = strlen(address);
    strcpy((char *)buf + pos, address);
    pos += alen + 1;
    while (pos % 4 != 0) buf[pos++] = 0;

    /* Type tag string: ",b" for one blob */
    buf[pos++] = ',';
    buf[pos++] = 'b';
    buf[pos++] = 0;
    while (pos % 4 != 0) buf[pos++] = 0;

    /* Blob: 4-byte size + data padded to 4 bytes */
    osc_write_int32(buf + pos, datalen);
    pos += 4;
    memcpy(buf + pos, data, datalen);
    pos += datalen;
    while (pos % 4 != 0) buf[pos++] = 0;

    if (render_frame_cb) {
        render_frame_cb(buf, pos);
    } else if (render_sockfd >= 0) {
        sendto(render_sockfd, buf, pos, 0,
               (struct sockaddr *)&render_addr, sizeof(render_addr));
    }
}

/* Send an OSC message with one int argument */
static void osc_send_int(const char *address, int val) {
    unsigned char buf[256];
    int pos = 0;

    int alen = strlen(address);
    strcpy((char *)buf + pos, address);
    pos += alen + 1;
    while (pos % 4 != 0) buf[pos++] = 0;

    buf[pos++] = ',';
    buf[pos++] = 'i';
    buf[pos++] = 0;
    while (pos % 4 != 0) buf[pos++] = 0;

    osc_write_int32(buf + pos, val);
    pos += 4;

    if (render_frame_cb) {
        render_frame_cb(buf, pos);
    } else if (render_sockfd >= 0) {
        sendto(render_sockfd, buf, pos, 0,
               (struct sockaddr *)&render_addr, sizeof(render_addr));
    }
}

/* ============================================================ */
/* MIR → OSC bridge                                             */
/* ============================================================ */

/* The MIR array is defined in the firmware's variables.h */
extern unsigned char MIR[2][17][5];

/* Previous MIR for diffing */
static unsigned char prev_MIR[2][17][5];
static unsigned char pending_MIR[170];
static int mir_pending = 0;
static pthread_mutex_t mir_pending_mutex = PTHREAD_MUTEX_INITIALIZER;

/* Check if MIR changed since last frame */
static int mir_changed(void) {
    return memcmp(MIR, prev_MIR, sizeof(MIR)) != 0;
}

/* The main OSC output function — called instead of VIEWER_show_MIR() */
void VIEWER_show_MIR(void) {
    extern unsigned char G_master_blinker;
    unsigned char mir_out[170];
    int set, row;

    /* Snapshot firmware state under the same lock used by the sequencer. */
    cyg_scheduler_lock();
    memcpy(mir_out, MIR, sizeof(MIR));
    if (G_master_blinker == 0) {
        for (set = 0; set < 2; set++) {
            for (row = 0; row < 17; row++) {
                int base = set * 85 + row * 5;
                mir_out[base + 1] &= ~mir_out[base + 0];
                mir_out[base + 2] &= ~mir_out[base + 0];
            }
        }
    }
    cyg_scheduler_unlock();

    /* Queue delivery so host callbacks run outside firmware critical sections. */
    pthread_mutex_lock(&mir_pending_mutex);
    memcpy(pending_MIR, mir_out, sizeof(pending_MIR));
    mir_pending = 1;
    pthread_mutex_unlock(&mir_pending_mutex);
}

static void osc_render_send_pending(void) {
    unsigned char mir_out[170];
    int have_frame = 0;

    pthread_mutex_lock(&mir_pending_mutex);
    if (mir_pending) {
        memcpy(mir_out, pending_MIR, sizeof(mir_out));
        mir_pending = 0;
        have_frame = 1;
    }
    pthread_mutex_unlock(&mir_pending_mutex);

    if (have_frame && memcmp(mir_out, prev_MIR, sizeof(mir_out)) != 0) {
        osc_send_blob("/mir", mir_out, sizeof(mir_out));
        memcpy(prev_MIR, mir_out, sizeof(mir_out));
    }
}

/* ============================================================ */
/* Render thread — 60 Hz refresh + blinker toggle               */
/* ============================================================ */

extern void Page_full_refresh(void);
extern void Page_requestRefresh(void);
extern unsigned char G_master_blinker;
extern unsigned char G_run_bit;

static volatile int render_running = 0;
static int render_thread_started = 0;
static pthread_t render_pthread;

/* Blink phase counter: G_master_blinker toggles every BLINK_FRAMES frames —
 * 6 times/s at 60 Hz, a 3 Hz blink cycle. */
#define BLINK_FRAMES 10

static void *render_thread_func(void *arg) {
    (void)arg;
    int frame = 0;
    struct timespec ts_60hz = { .tv_sec = 0, .tv_nsec = 16666667 }; /* ~60 Hz */

    fprintf(stderr, "render: thread started (60 Hz)\n");

    while (render_running) {
        int run_bit;

        /* Page_full_refresh() reads and writes live firmware repositories and
         * MIR, so the fill must stay in the scheduler critical section. MIDI
         * clock is sent by the sequencer before it acquires this lock. */
        cyg_scheduler_lock();
        frame++;
        if (frame % BLINK_FRAMES == 0) {
            G_master_blinker ^= 1;
        }
        Page_full_refresh();
        run_bit = G_run_bit;
        cyg_scheduler_unlock();

        /* Host callbacks and UDP output stay outside firmware critical sections. */
        osc_render_send_pending();
        osc_send_int("/transport", run_bit ? 1 : 0);

#ifdef _WIN32
        Sleep(16);  /* ~60 Hz (Sleep granularity is 1ms after timeBeginPeriod) */
#else
        clock_nanosleep(CLOCK_MONOTONIC, 0, &ts_60hz, NULL);
#endif
    }

    return NULL;
}

/* ============================================================ */
/* Public API                                                   */
/* ============================================================ */

void osc_render_init(const char *host, int port) {
#ifdef _WIN32
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
#endif

    render_sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (render_sockfd < 0) {
        fprintf(stderr, "osc_render: socket() failed: %s\n", strerror(errno));
        return;
    }

#ifdef _WIN32
    /* CRITICAL Windows UDP fix: when sending to a port with no listener,
     * Windows receives an ICMP "port unreachable" and then permanently
     * fails all subsequent sendto() calls on the same socket with
     * WSAECONNRESET (10054). This SIO_UDP_CONNRESET ioctl disables that
     * behavior so sendto() silently drops packets instead. Without this,
     * the render thread stops sending the moment web_gui.py restarts. */
    #ifndef SIO_UDP_CONNRESET
    #define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
    #endif
    DWORD dwBytesReturned = 0;
    BOOL bNewBehavior = FALSE;
    WSAIoctl((SOCKET)render_sockfd, SIO_UDP_CONNRESET,
             &bNewBehavior, sizeof(bNewBehavior),
             NULL, 0, &dwBytesReturned, NULL, NULL);
#endif

    memset(&render_addr, 0, sizeof(render_addr));
    render_addr.sin_family = AF_INET;
    render_addr.sin_port = htons(port);
    if (inet_pton(AF_INET, host ? host : "127.0.0.1", &render_addr.sin_addr) != 1) {
        fprintf(stderr, "osc_render: invalid host '%s', using 127.0.0.1\n", host);
        inet_pton(AF_INET, "127.0.0.1", &render_addr.sin_addr);
    }

    fprintf(stderr, "osc_render: sending to %s:%d\n",
            host ? host : "127.0.0.1", port);

    /* Initialize prev_MIR to all-FF so first frame is detected as changed */
    memset(prev_MIR, 0xFF, sizeof(prev_MIR));
}

void osc_render_update_target(const struct sockaddr_in *new_addr) {
    if (new_addr && render_sockfd >= 0) {
        char ipstr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &new_addr->sin_addr, ipstr, sizeof(ipstr));
        fprintf(stderr, "osc_render: target updated to %s:%d\n",
                ipstr, ntohs(new_addr->sin_port));
        render_addr = *new_addr;
    }
}

int osc_render_start(void) {
    int rc;

    /* Standalone path: no callback registered — create the UDP send socket
     * (127.0.0.1:9000) unless osc_render_init() already configured one.
     * Hosted path: callback set, no socket at all. */
    render_socket_init();

    render_running = 1;
    rc = pthread_create(&render_pthread, NULL, render_thread_func, NULL);
    if (rc != 0) {
        render_running = 0;
        fprintf(stderr, "osc_render: pthread_create failed: %s\n", strerror(rc));
        return -1;
    }
    render_thread_started = 1;
    return 0;
}

void osc_render_stop(void) {
    render_running = 0;
    if (render_thread_started) {
        int rc = pthread_join(render_pthread, NULL);
        if (rc != 0)
            fprintf(stderr, "osc_render: pthread_join failed: %s\n", strerror(rc));
        render_thread_started = 0;
    }
    if (render_sockfd >= 0) {
        RENDER_CLOSE(render_sockfd);
        render_sockfd = -1;
    }
#ifdef _WIN32
    WSACleanup();
#endif
}
