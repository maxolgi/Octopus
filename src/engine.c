/*
 * engine.c — Engine core for the Octopus port (single translation unit).
 *
 * Pulls in the entire firmware (same include chain as the original main.c)
 * and provides the engine lifecycle API used by both the standalone
 * binary (engine_main.c) and the hosted Rust GUI/CLI (via FFI).
 */

#include "hal_linux.h"

static cyg_bool host_midi_mbox_tryput(cyg_handle_t handle, void *item);
static void host_firmware_midi_send_event(int type, int val0, int val1, int val2,
                                          unsigned int timestamp);

extern cyg_handle_t page_refreshAlarm_hdl;
extern cyg_alarm page_refreshAlarm_obj;
extern void page_refreshAlarm_handler(cyg_handle_t, cyg_addrword_t);

/* The host renderer owns periodic page refresh and blinking. Skip only
 * the page-refresh alarm; all other firmware alarms retain HAL behavior. */
static void host_cyg_alarm_initialize(cyg_handle_t handle,
                                      cyg_tick_count_t trigger,
                                      cyg_tick_count_t interval) {
    if (page_refreshAlarm_obj.handler == page_refreshAlarm_handler &&
        handle == page_refreshAlarm_hdl)
        return;
    cyg_alarm_initialize(handle, trigger, interval);
}

/* Intercept firmware MIDI output; other mailboxes retain the HAL
 * implementation. */
#define cyg_mbox_tryput host_midi_mbox_tryput
#define midi_send_event host_firmware_midi_send_event
#define cyg_alarm_initialize host_cyg_alarm_initialize

/* Pull in the entire firmware — same include chain as original main.c. */
#include "_OCT_global/includes.h"
#include "_OCT_global/flash-block.h"
#include "_OCT_objects/PersistentV2.h"

/* Include the .c files into this single TU to match the original architecture */
#include "_OCT_objects/PersistentV1.c"
#include "_OCT_objects/PersistentV2.c"
#include "_OCT_objects/Persistent.c"
#include "_OCT_objects/Phrase.c"
#include "_OCT_objects/Phrase-presets.c"
#include "_OCT_global/flash-block.c"
#define cpu_load_reset firmware_cpu_load_reset
#define cpu_load_at_max firmware_cpu_load_at_max
#include "_OCT_interrupts/cpu-load.c"
#undef cpu_load_at_max
#undef cpu_load_reset

#undef cyg_mbox_tryput
#undef midi_send_event
#undef cyg_alarm_initialize

/* Re-arm the host timer with the firmware reset and retain the firmware
 * overload threshold. */
void cpu_load_reset(unsigned int timerStartTicks, unsigned int timerPeriodTicks) {
    firmware_cpu_load_reset(timerStartTicks, timerPeriodTicks);
    hal_cpu_load_timer_reset(timerStartTicks);
}

int cpu_load_at_max(void) {
    return (G_cpu_load_perc >= 85);
}

#include "engine_api.h"

#include <stddef.h>

#ifndef _WIN32
#include <sys/mman.h>
#endif

static int host_midi_output_ready = 0;

/* The host sequencer is the sole sender of MIDI clock pulses. Firmware
 * START/STOP and all other MIDI messages retain their normal path. */
static void host_firmware_midi_send_event(int type, int val0, int val1, int val2,
                                          unsigned int timestamp) {
    if (type == MIDI_CLOCK && val0 == MIDICLOCK_CLOCK)
        return;
    midi_send_event(type, val0, val1, val2, timestamp);
}

static void host_send_midi_clock(void) {
    midi_send_event(MIDI_CLOCK, MIDICLOCK_CLOCK, 0, 0, G_MIDI_timestamp);
}

/* MIDI_send has already selected the UART and adjusted UART1 channels. */
static cyg_bool host_midi_mbox_tryput(cyg_handle_t handle, void *item) {
    unsigned int message;
    unsigned int type;
    unsigned int val0;
    unsigned int val1;
    unsigned int val2;
    int uart1;

    if (!host_midi_output_ready)
        return cyg_mbox_tryput(handle, item);

    /* Virtual channels use these globals only in G_midi_interpret_VIRTUAL. */
    if (item == &G_status_byte || item == &G_data_byte1 || item == &G_data_byte2) {
        if (item == &G_status_byte) {
            message = G_out_MIDI[G_out_MIDI_ndx];
            type = (message >> 24) & 0xFF;
            val0 = ((message >> 16) & 0xFF) + 32;
            val1 = (message >> 8) & 0xFF;
            val2 = message & 0xFF;
            midi_send_event(type, val0, val1, val2, G_MIDI_timestamp);
        }
        return 1;
    }

    if (handle != UART0_OUT_mbox_handle && handle != UART1_OUT_mbox_handle)
        return cyg_mbox_tryput(handle, item);

    message = *(unsigned int *)item;
    type = (message >> 24) & 0xFF;
    val0 = (message >> 16) & 0xFF;
    val1 = (message >> 8) & 0xFF;
    val2 = message & 0xFF;
    uart1 = handle == UART1_OUT_mbox_handle;

    /* Track transport is queued as a bare START/STOP status byte. */
    if (message == MIDI_START || message == MIDI_STOP) {
        midi_send_event(message & 0xFF, uart1 ? 17 : 1, 0, 0,
                        G_MIDI_timestamp);
        return 1;
    }

    if (type == MIDI_CLOCK) {
        /* The host sends clock pulses directly; firmware only sends other
         * realtime messages through this mailbox path. */
        if (val0 == MIDICLOCK_CLOCK)
            return 1;
        if (!uart1)
            midi_send_event(type, val0, val1, val2, G_MIDI_timestamp);
        return 1;
    }

    if (uart1) val0 += 16;
    midi_send_event(type, val0, val1, val2, G_MIDI_timestamp);
    return 1;
}

/* ============================================================ */
/* Sequencer thread — replaces Timer1 ISR + driveSequencer      */
/* ============================================================ */
static volatile int sequencer_running = 0;
static int sequencer_thread_started = 0;
static pthread_t sequencer_pthread;
volatile int main_running = 1;

/* Hosted mode flag: set when running inside another process (Rust GUI/CLI).
 * Suppresses the /quit kill(getpid(), SIGINT) in osc_server.c, which would
 * otherwise terminate the host process. */
int g_oct_hosted = 0;

/* MIDI tap callback (see engine_api.h). Called from midi_send_event in
 * the MIDI backends, on the sequencer thread. */
oct_midi_cb_t g_oct_midi_tap = NULL;

/* State file path (may be overridden by opts) */
char g_oct_state_path[512] = "octopus_state.bin";

/* Firmware's G_TIMER_REFILL_update() writes this; host timing uses
 * G_TIMER_REFILL directly, but the symbol must exist for the link. */
volatile long g_tick_ns = 0;

static void *sequencer_thread_func(void *arg) {
    (void)arg;

#ifdef _WIN32
    /* Windows: use MMCSS (Multimedia Class Scheduler) for pro-audio priority,
     * plus high thread priority. This is the Windows equivalent of SCHED_FIFO.
     *
     * Note: we use void* instead of HANDLE because the firmware defines
     * HANDLE as 5 (a display mode constant in defs_general.h:198). */
    DWORD taskIndex = 0;
    void* hMmTask = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    if (hMmTask) {
        fprintf(stderr, "sequencer: MMCSS \"Pro Audio\" task activated\n");
    } else {
        fprintf(stderr, "sequencer: MMCSS unavailable, using THREAD_PRIORITY_TIME_CRITICAL\n");
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    /* Windows does not have mlockall. VirtualLock could lock pages but needs
     * privilege. Skip for now — jitter is bounded by the busy-wait spin. */
#else
    struct sched_param sp;
    sp.sched_priority = 80;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
        fprintf(stderr, "sequencer: SCHED_FIFO not available, using default scheduler\n");
    }

    /* Lock all memory pages to prevent page-fault jitter.
     * Requires CAP_IPC_LOCK or root; non-fatal if unavailable. */
    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        fprintf(stderr, "sequencer: mlockall failed (jitter may increase): %s\n", strerror(errno));
    }
#endif

    /* Absolute-deadline timing with hybrid sleep + busy-wait.
     *
     * On Linux: clock_nanosleep(TIMER_ABSTIME) wakes with 50-300 μs of
     * variable latency on a non-RT kernel. We sleep until ~300 μs before
     * the deadline, then busy-wait on clock_gettime.
     *
     * On Windows: Sleep() has ~1ms granularity (after timeBeginPeriod(1)).
     * We Sleep until ~2ms before the deadline, then busy-wait on
     * QueryPerformanceCounter for sub-microsecond precision.
     *
     * The busy-wait uses the vDSO TSC / QPC read (~20 ns resolution). */
#ifdef _WIN32
    #define BUSY_WAIT_NS  2000000   /* 2 ms (Sleep granularity margin) */
#else
    #define BUSY_WAIT_NS  300000    /* 300 μs */
#endif

#ifdef _WIN32
    /* Windows high-resolution timer */
    LARGE_INTEGER qpc_freq;
    QueryPerformanceFrequency(&qpc_freq);
    LARGE_INTEGER qpc_next;
    QueryPerformanceCounter(&qpc_next);

    while (sequencer_running) {
        long add_ns = (long)G_TIMER_REFILL * 20L;

        /* Advance to the next absolute deadline (in QPC ticks) */
        long long add_qpc = (long long)((double)add_ns * qpc_freq.QuadPart / 1e9 + 0.5);
        qpc_next.QuadPart += add_qpc;

        /* Sleep until ~BUSY_WAIT_NS before the deadline */
        LARGE_INTEGER qpc_now;
        QueryPerformanceCounter(&qpc_now);
        long long remaining_ns = (long long)((double)(qpc_next.QuadPart - qpc_now.QuadPart) * 1e9 / qpc_freq.QuadPart);

        if (remaining_ns > BUSY_WAIT_NS) {
            DWORD sleep_ms = (DWORD)((remaining_ns - BUSY_WAIT_NS) / 1000000);
            if (sleep_ms > 0) Sleep(sleep_ms);
        }

        /* Busy-wait the final stretch for precision */
        do {
            QueryPerformanceCounter(&qpc_now);
        } while (qpc_now.QuadPart < qpc_next.QuadPart);
#else
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);

    while (sequencer_running) {
        /* Timer1 runs at 50 MHz; firmware updates the refill on tempo changes. */
        long add_ns = (long)G_TIMER_REFILL * 20L;

        /* Advance to the next absolute deadline */
        next.tv_sec  += (time_t)(add_ns / 1000000000L);
        next.tv_nsec += add_ns % 1000000000L;
        if (next.tv_nsec >= 1000000000L) {
            next.tv_sec++;
            next.tv_nsec -= 1000000000L;
        }

        /* Sleep until just before the deadline */
        struct timespec sleep_target = next;
        sleep_target.tv_nsec -= BUSY_WAIT_NS;
        if (sleep_target.tv_nsec < 0) {
            sleep_target.tv_sec--;
            sleep_target.tv_nsec += 1000000000L;
        }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &sleep_target, NULL);

        /* Busy-wait the final stretch for precision */
        struct timespec now;
        do {
            clock_gettime(CLOCK_MONOTONIC, &now);
        } while (now.tv_sec < next.tv_sec ||
                 (now.tv_sec == next.tv_sec && now.tv_nsec < next.tv_nsec));
#endif

        /* Send the host clock pulse before taking the scheduler lock so
         * render and OSC contention cannot delay it. Firmware's duplicate
         * pulse is filtered at the MIDI boundary. EXT mode is driven and
         * echoed by oct_send_midi_realtime() when passthrough is enabled. */
        {
            unsigned char next_ttc = (G_TTC_abs_value % 12) + 1;
            if (next_ttc % 2 == 1) {
                if (G_clock_source == INT) {
                    host_send_midi_clock();
                }
            }
        }

        cyg_scheduler_lock();
        if (G_clock_source != EXT) {
            /* EXT mode: the sequencer advances on injected clock pulses
             * (oct_send_midi_realtime), like Timer1_DSR does nothing on
             * external clock in the original firmware. */
            cpu_load_reset(G_TIMER_REFILL, G_TIMER_REFILL);
            driveSequencer();
        }
        cyg_scheduler_unlock();
    }

#ifdef _WIN32
    if (hMmTask) AvRevertMmThreadCharacteristics(hMmTask);
#endif
    return NULL;
}

static int start_sequencer_thread(void) {
    int rc;

    sequencer_running = 1;
    rc = pthread_create(&sequencer_pthread, NULL, sequencer_thread_func, NULL);
    if (rc != 0) {
        sequencer_running = 0;
        fprintf(stderr, "sequencer: pthread_create failed: %s\n", strerror(rc));
        return -1;
    }
    sequencer_thread_started = 1;
    return 0;
}

/* ============================================================ */
/* State save/load (PersistentV2 format)                         */
/* ============================================================ */

/* State files are host-endian: this record header and the PersistentV2
 * payload are both native-layout dumps, so files only load on the
 * architecture that wrote them. */
static int write_state_record(FILE *f, const char *tag, const card8 *buf, unsigned sz) {
    return fwrite(tag, 1, 4, f) == 4 &&
           fwrite(&sz, 4, 1, f) == 1 &&
           fwrite(buf, 1, sz, f) == sz;
}

typedef struct {
    GridPersistentV2 grid;
    PagePersistentV2 pages[MAX_NROF_PAGES];
} state_snapshot_t;

/* Serialize file I/O because every save uses the same temporary path. */
static pthread_mutex_t state_save_mutex = PTHREAD_MUTEX_INITIALIZER;

void save_state(const char *filepath) {
    FILE *f = NULL;
    char *tmp_path;
    state_snapshot_t *snapshot;
    size_t path_len;
    int ok = 1;
    int temp_created = 0;
    unsigned int p;

    extern void PersPageExport(const Pagestruct*, card8*, size_t);
    extern void PersGridExport(card8*, size_t);

    if (!filepath) return;
    path_len = strlen(filepath);
    tmp_path = malloc(path_len + 5);
    if (!tmp_path) {
        fprintf(stderr, "save_state: cannot allocate temporary path\n");
        return;
    }
    memcpy(tmp_path, filepath, path_len);
    memcpy(tmp_path + path_len, ".tmp", 5);

    snapshot = malloc(sizeof(*snapshot));
    if (!snapshot) {
        fprintf(stderr, "save_state: cannot allocate state snapshot\n");
        free(tmp_path);
        return;
    }
    memset(snapshot, 0, sizeof(*snapshot));

    /* Export live firmware state under the scheduler lock, then write only
     * the owned snapshot after releasing it. */
    cyg_scheduler_lock();
    PersGridExport((card8 *)&snapshot->grid, sizeof(snapshot->grid));
    for (p = 0; p < MAX_NROF_PAGES; p++) {
        PersPageExport(&Page_repository[p], (card8 *)&snapshot->pages[p],
                       sizeof(snapshot->pages[p]));
    }
    cyg_scheduler_unlock();

    pthread_mutex_lock(&state_save_mutex);
    f = fopen(tmp_path, "wb");
    if (!f) {
        ok = 0;
        goto done;
    }
    temp_created = 1;

    if (!write_state_record(f, "GRID", (const card8 *)&snapshot->grid,
                            sizeof(snapshot->grid))) {
        ok = 0;
        goto done;
    }

    for (p = 0; p < MAX_NROF_PAGES; p++) {
        if (!write_state_record(f, "PAGE", (const card8 *)&snapshot->pages[p],
                                sizeof(snapshot->pages[p]))) {
            ok = 0;
            goto done;
        }
    }

done:
    if (f) {
        if (fclose(f) != 0) ok = 0;
        f = NULL;
    }
    if (ok) {
#ifdef _WIN32
        if (!MoveFileExA(tmp_path, filepath,
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            ok = 0;
#else
        if (rename(tmp_path, filepath) != 0) ok = 0;
#endif
    }
    if (!ok) {
        if (temp_created) remove(tmp_path);
        fprintf(stderr, "save_state: could not save '%s'\n", filepath);
    } else {
        fprintf(stderr, "save_state: saved %u pages + grid to '%s'\n",
                MAX_NROF_PAGES, filepath);
    }
    free(snapshot);
    free(tmp_path);
    pthread_mutex_unlock(&state_save_mutex);
}

int g_oct_state_loaded = 0;

/* Page import clears its target before validating the persistent data. */
static int state_record_valid(const card8 *buf, size_t size, int grid,
                              unsigned *page_index) {
    const PersistentHeaderTp *header;
    size_t expected;
    size_t i;
    card16 sum = 0;

    if (size < sizeof(PersistentHeaderTp)) return 0;
    header = (const PersistentHeaderTp *)buf;
    if (grid) {
        if (header->magic1 != PERSISTENT_GRID_MAGIC1 ||
            header->magic2 != PERSISTENT_GRID_MAGIC2) return 0;
    } else {
        if (header->magic1 != PERSISTENT_PAGE_MAGIC1 ||
            header->magic2 != PERSISTENT_PAGE_MAGIC2) return 0;
    }

    if (header->version == 1) {
        expected = grid ? sizeof(GridPersistentV1) : sizeof(PagePersistentV1);
    } else if (header->version == 2) {
        expected = grid ? sizeof(GridPersistentV2) : sizeof(PagePersistentV2);
    } else {
        return 0;
    }
    if (size < expected || header->sizeBt != expected) return 0;

    for (i = 0; i < expected; i++) {
        if (i == offsetof(PersistentHeaderTp, checkSum) ||
            i == offsetof(PersistentHeaderTp, checkSum) + 1) continue;
        sum += buf[i];
    }
    if (sum != header->checkSum) return 0;

    if (!grid) {
        if (header->version == 1) {
            const PagePersistentV1 *page = (const PagePersistentV1 *)buf;
            if (page->pageNdx >= MAX_NROF_PAGES) return 0;
            *page_index = page->pageNdx;
        } else {
            const PagePersistentV2 *page = (const PagePersistentV2 *)buf;
            if (page->pageNdx >= MAX_NROF_PAGES) return 0;
            *page_index = page->pageNdx;
        }
    }
    return 1;
}

static void assign_loaded_track_pointers(void) {
    unsigned int p, row;
    for (p = 0; p < MAX_NROF_PAGES; p++) {
        for (row = 0; row < MATRIX_NROF_ROWS; row++) {
            Page_repository[p].Track[row] =
                &Track_repository[row + p * MATRIX_NROF_ROWS];
        }
    }
}

static void load_state(const char *filepath) {
    extern void PersPageImport(const card8*, size_t, Pagestruct*);
    extern void PersGridImport(const card8*, size_t);
    extern void Page_repository_assign_Steps(void);

    FILE *f = fopen(filepath, "rb");
    char tag[4];
    card8 *data = NULL;
    size_t size = 0, pos = 0;
    unsigned sz;
    int pages_loaded = 0, grid_loaded = 0;

    if (!f) return;

    /* The MIDI input thread is already running; keep file I/O off the
     * scheduler lock and parse only the in-memory copy (mirrors save_state). */
    if (fseek(f, 0, SEEK_END) == 0) {
        long len = ftell(f);
        if (len >= 0) size = (size_t)len;
    }
    data = malloc(size ? size : 1);
    if (fseek(f, 0, SEEK_SET) != 0 || !data ||
        (size > 0 && fread(data, 1, size, f) != size)) {
        fprintf(stderr, "engine: cannot read state file '%s'\n", filepath);
        free(data);
        fclose(f);
        return;
    }
    fclose(f);

    cyg_scheduler_lock();

    while (pos + 8 <= size) {
        card8 buf[65536];
        unsigned page_index = 0;
        int is_grid, is_page;

        memcpy(tag, data + pos, 4);
        memcpy(&sz, data + pos + 4, 4);
        pos += 8;
        if (sz > sizeof(buf)) break;
        if (size - pos < sz) break;
        memcpy(buf, data + pos, sz);
        pos += sz;

        is_grid = memcmp(tag, "GRID", 4) == 0;
        is_page = memcmp(tag, "PAGE", 4) == 0;
        if (!is_grid && !is_page) continue;
        if (!state_record_valid(buf, sz, is_grid, &page_index)) {
            fprintf(stderr, "engine: ignoring invalid %s record\n",
                    is_grid ? "GRID" : "PAGE");
            continue;
        }

        if (is_grid) {
            PersGridImport(buf, sz);
            if (GRID_CURSOR >= MAX_NROF_PAGES) {
                fprintf(stderr, "engine: invalid grid cursor in state; using page 0\n");
                GRID_CURSOR = 0;
            }
            grid_loaded = 1;
        } else {
            PersPageImport(buf, sz, &Page_repository[page_index]);
            pages_loaded++;
        }
    }

    /* Pointer assignment must not reset imported track attributes. */
    Page_repository_assign_Steps();
    assign_loaded_track_pointers();

    cyg_scheduler_unlock();
    free(data);
    fprintf(stderr, "engine: state loaded (%d pages, grid=%d)\n", pages_loaded, grid_loaded);
    if (pages_loaded > 0 || grid_loaded > 0)
        g_oct_state_loaded = 1;
}

/* ============================================================ */
/* Hosted engine API                                             */
/* ============================================================ */

/* Failed starts are one-shot too; engine_started tracks only the running state. */
static int engine_started = 0;
static int engine_start_attempted = 0;
int oct_engine_start(const oct_engine_opts_t *opts) {
    oct_engine_opts_t def;
    unsigned int pvalue = 0;

    if (engine_start_attempted) {
        fprintf(stderr, "engine: already started (one start per process)\n");
        return -1;
    }
    engine_start_attempted = 1;

    /* Initialize the scheduler mutex before any worker can contend for it. */
    cyg_scheduler_lock();
    cyg_scheduler_unlock();

    if (!opts) {
        def.osc_udp_port = 8000;
        def.out_a = -1;
        def.out_b = -1;
        def.midi_in = -1;
        def.state_file = NULL;
        def.hosted = 0;
        opts = &def;
    }

    if (opts->hosted) g_oct_hosted = 1;
    if (opts->state_file && opts->state_file[0]) {
        strncpy(g_oct_state_path, opts->state_file, sizeof(g_oct_state_path) - 1);
        g_oct_state_path[sizeof(g_oct_state_path) - 1] = '\0';
    }

    fprintf(stderr, "engine: starting\n");

    /* Flash init */
    flash_init(diag_printf);

    /* Initialize mailboxes and mutexes */
    init_mailboxes();
    host_midi_output_ready = 1;
    init_muxes();

    /* Initialize sem_readKeys before init_alarms (TV alarm posts to it) */
    cyg_semaphore_init(&sem_readKeys, 0);

    /* Create all alarms (double-click, quickturn, timeout, TV, overload) */
    init_alarms();

    /* Seed the randomizer */
    HAL_CLOCK_READ(&pvalue);
    srand(pvalue);

    /* Initialize MIDI (device selection from opts) */
    midi_set_device(0, opts->out_a);
    midi_set_device(1, opts->out_b);
    midi_set_device(2, opts->midi_in);
    midi_init(24);

    /* Initialize all memory, repositories, defaults */
    fprintf(stderr, "engine: calling Octopus_memory_init()...\n");
    Octopus_memory_init();
    fprintf(stderr, "engine: Octopus_memory_init() completed\n");

    /* Auto-load saved state (AFTER init) */
    load_state(g_oct_state_path);

    /* Set clock to internal */
    G_clock_source = INT;

    /* Update timer refill (tempo) */
    G_TIMER_REFILL_update();

    /* Commands may arrive as soon as the OSC server starts. */
    engine_started = 1;

    /* Start OSC server (input from control surface) — optional when hosted;
     * the host injects commands directly via oct_send_osc(). */
    if (opts->osc_udp_port > 0 && osc_server_init(opts->osc_udp_port) != 0) {
        oct_engine_stop();
        return -1;
    }

    /* Start OSC renderer (output to control surface). When a frame callback
     * is registered (hosted mode), MIR frames go to the callback instead of
     * the UDP loopback on port 9000. */
    if (osc_render_start() != 0) {
        oct_engine_stop();
        return -1;
    }

    /* Start the sequencer */
    sequencer_START();
    if (start_sequencer_thread() != 0) {
        oct_engine_stop();
        return -1;
    }

    {
        int client_id = midi_get_client_id();
        fprintf(stderr, "engine: running (ALSA client %d, OSC UDP %d, tempo %d BPM)\n",
                client_id, opts->osc_udp_port, G_master_tempo);
    }
    return 0;
}

int oct_engine_running(void) {
    return engine_started;
}

int oct_engine_wants_quit(void) {
    return main_running == 0;
}

int oct_state_was_loaded(void) {
    return g_oct_state_loaded;
}

int oct_clock_source(void) {
    return G_clock_source;
}

/* Per-track MIDI channel — the MCH attribute in midi_send_event's val0
 * encoding (1-16 out_A, 17-32 out_B, 33-48 out_A, 49-64 out_B). The
 * player sends notes on attr_MCH + event_offset[ATTR_MIDICH]. */
int oct_track_midi_channel(int track) {
    int ch;
    Trackstruct* t;
    if (track < 0 || track >= MATRIX_NROF_ROWS) return -1;
    cyg_scheduler_lock();
    t = Page_repository[GRID_CURSOR].Track[track];
    ch = t->attr_MCH + t->event_offset[ATTR_MIDICH];
    cyg_scheduler_unlock();
    return ch;
}

void oct_set_track_midi_channel(int track, int channel) {
    if (track < 0 || track >= MATRIX_NROF_ROWS) return;
    if (channel < 1 || channel > 64) return;
    cyg_scheduler_lock();
    Page_repository[GRID_CURSOR].Track[track]->attr_MCH = channel;
    cyg_scheduler_unlock();
    Page_requestRefresh();
}

/* External clock pulse: echo (passthrough), measure tempo, and drive the
 * sequencer twice per 24-PPQN MIDI clock byte (48-PPQN internal rate).
 * Mirrors G_midi_interpret_REALTIME()'s CLOCK case without the E7T
 * hardware-timer access, which does not exist on this platform. */
static void oct_ext_clock_pulse(void) {
    static long long last_ns = 0;
    static double pulse_ticks[8];
    static int pulse_ix = 0;
    struct timespec now;
    long long ns;
    unsigned char i;

    if (G_clock_source != EXT) return;

    /* Echo to MIDI out when slaved with passthrough (firmware behavior) */
    if (MIDICLOCK_PASSTHROUGH == TRUE) {
        host_send_midi_clock();
    }

    /* Tempo: same 8-pulse averaging as MIDI_IN_interpreter.h */
    clock_gettime(CLOCK_MONOTONIC, &now);
    ns = (long long)now.tv_sec * 1000000000LL + now.tv_nsec;
    if (last_ns != 0) {
        double ticks = (double)(ns - last_ns) * (double)TIMER_TICKS_PER_SEC / 1e9;
        pulse_ticks[pulse_ix++] = ticks;
        if (pulse_ix >= 8) {
            double avg = 0, beat_ticks;
            unsigned bpm;
            pulse_ix = 0;
            for (i = 0; i < 8; i++) avg += pulse_ticks[i];
            avg /= 8;
            if (avg > 0) {
                beat_ticks = avg * 24;
                bpm = (unsigned)(((double)TIMER_TICKS_PER_SEC * 60 + beat_ticks / 2) / beat_ticks);
                if (bpm >= MIN_TEMPO && bpm <= MAX_TEMPO && bpm != G_master_tempo) {
                    G_master_tempo = bpm;
                    G_TIMER_REFILL_update();
                }
            }
        }
    }
    last_ns = ns;

    /* Drive the sequencer: 2 internal ticks per MIDI clock byte. The caller
     * holds the scheduler lock and has checked that the engine is running. */
    cpu_load_reset(G_TIMER_REFILL, G_TIMER_REFILL);
    driveSequencer();
    driveSequencer();
}

void oct_send_midi_realtime(unsigned char byte) {
    cyg_scheduler_lock();
    if (!engine_started) {
        cyg_scheduler_unlock();
        return;
    }
    if (byte == MIDICLOCK_CLOCK) {
        oct_ext_clock_pulse();
    } else {
        /* START/CONTINUE/STOP — same interpreter as MIDI-in. It checks
         * G_clock_source == EXT itself and touches no hardware timers. */
        G_midi_interpret_REALTIME(byte);
    }
    cyg_scheduler_unlock();
}

void oct_send_midi_virtual(int type, int val0, int val1, int val2) {
    unsigned char status;
    unsigned char channel;
    unsigned char uart;

    if (val0 < 33 || val0 > 64) return;
    if (val0 <= 48) {
        channel = val0 - 32;
        uart = 0;
    } else {
        channel = val0 - 48;
        uart = 1;
    }

    switch (type) {
        case MIDI_NOTE:
            status = val2 == 0 ? MIDI_CMD_NOTE_OFF : MIDI_CMD_NOTE_ON;
            break;
        case MIDI_PGMCH:
            status = MIDI_CMD_PGM_CHANGE;
            break;
        case MIDI_CC:
            status = MIDI_CMD_CONTROL;
            break;
        case MIDI_BENDER:
            status = MIDI_CMD_BENDER;
            break;
        case MIDI_PRESSURE:
            status = MIDI_CMD_CHANNEL_PRESSURE;
            break;
        default:
            return;
    }

    cyg_scheduler_lock();
    if (engine_started) {
        read_MIDI_STATUS_BYTE(status | (channel - 1), uart);
        read_MIDI_DATA_BYTE(val1, uart);
        if (type != MIDI_PGMCH && type != MIDI_PRESSURE)
            read_MIDI_DATA_BYTE(val2, uart);
    }
    cyg_scheduler_unlock();
}

void oct_set_midi_callback(oct_midi_cb_t cb) {
    g_oct_midi_tap = cb;
}

void oct_save_state(const char *filepath) {
    save_state(filepath ? filepath : g_oct_state_path);
}

void oct_engine_stop(void) {
    if (!engine_started) return;
    engine_started = 0;
    sequencer_running = 0;

    fprintf(stderr, "engine: shutting down...\n");
    fflush(stderr);

    /* Stop control-surface callbacks before touching firmware state. */
    osc_server_stop();
    osc_render_stop();

#ifdef _WIN32
    /* Give the sequencer thread a moment to notice sequencer_running=0
     * and exit its loop. Don't pthread_join — the MMCSS thread may
     * take too long to clean up. */
    if (sequencer_thread_started)
        Sleep(50);
#else
    if (sequencer_thread_started) {
        int rc = pthread_join(sequencer_pthread, NULL);
        if (rc != 0)
            fprintf(stderr, "sequencer: pthread_join failed: %s\n", strerror(rc));
        sequencer_thread_started = 0;
    }
#endif

    /* MIDI input checks engine_started under the same lock, so it cannot
     * interpret another byte after this point. */
    cyg_scheduler_lock();
    sequencer_STOP(true);
    cyg_scheduler_unlock();

    /* Close MIDI devices after the last firmware call. If winmm handles are
     * still open at process exit, DLL detach can hang on open handles. */
    midi_cleanup();
    hal_alarm_shutdown();
    fprintf(stderr, "engine: stopped\n");
    fflush(stderr);
}
