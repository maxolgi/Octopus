/*
 * hal_linux.c — Linux implementation of the eCos compatibility shim.
 *
 * Backs all cyg_* APIs with pthreads, pipes, POSIX semaphores, and timerfd.
 * This allows ~50k lines of original Octopus/Nemo firmware code to compile
 * and run on Linux with minimal modification.
 */

#include "hal_linux.h"

#ifndef _WIN32
#include <poll.h>
#endif
#include <limits.h>

/* Sentinel for create calls that fail: every handle lookup rejects
 * values >= the registry count, so a failed object stays inert. */
#define HAL_INVALID_HANDLE ((cyg_handle_t)-1)

/* Global state */
int hal_debug_enabled = 0;
unsigned long long hal_clock_counter = 0;

/* Timer1 runs at 50 MHz. Count down from the last reset and saturate at
 * zero; the firmware's overload threshold remains the policy. */
unsigned int hal_cpu_load_timer_start = 1;
static unsigned long long hal_cpu_load_timer_reset_ns = 0;
static int hal_cpu_load_timer_initialized = 0;

static unsigned long long hal_cpu_load_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}

void hal_cpu_load_timer_reset(unsigned int start) {
    hal_cpu_load_timer_start = start;
    hal_cpu_load_timer_reset_ns = hal_cpu_load_now_ns();
    hal_cpu_load_timer_initialized = 1;
}

unsigned int hal_cpu_load_timer_read(void) {
    unsigned long long now;
    unsigned long long elapsed;

    if (!hal_cpu_load_timer_initialized) {
        hal_cpu_load_timer_reset(hal_cpu_load_timer_start);
        return hal_cpu_load_timer_start;
    }

    now = hal_cpu_load_now_ns();
    if (now <= hal_cpu_load_timer_reset_ns)
        return hal_cpu_load_timer_start;

    /* One 50 MHz tick is 20 ns. */
    elapsed = (now - hal_cpu_load_timer_reset_ns) / 20ULL;
    if (elapsed >= hal_cpu_load_timer_start)
        return 0;
    return hal_cpu_load_timer_start - (unsigned int)elapsed;
}

/* In-memory flash buffer — replaces raw memory-mapped flash.
 * MY_FLASH_BASE is 0x01900000 in the firmware. We allocate a flat buffer
 * large enough to hold all page blocks + grid.
 * Flash layout: 15 blocks × 64KB = ~960KB. We allocate 1MB to be safe.
 */
#define HAL_FLASH_SIZE  (1024 * 1024)
unsigned char *hal_flash_base = NULL;

/* ============================================================ */
/* Flash API — backed by in-memory buffer                       */
/* The firmware treats MY_FLASH_BASE (0x01900000) as a raw      */
/* memory pointer. We replace it with a malloc'd buffer and     */
/* implement flash_read/erase/program as memory operations.     */
/* ============================================================ */

static void hal_flash_ensure_init(void) {
    if (hal_flash_base == NULL) {
        hal_flash_base = (unsigned char *)calloc(1, HAL_FLASH_SIZE);
        if (hal_flash_base == NULL) {
            fprintf(stderr, "hal_linux: FATAL: cannot allocate flash buffer\n");
            abort();
        }
    }
}

/* Translate the firmware's source/dest pointers (which are MY_FLASH_BASE + offset)
 * into our in-memory buffer offsets.
 */
static unsigned char *hal_flash_xlate(void *firmware_ptr, unsigned int len) {
    uintptr_t fw_addr = (uintptr_t)firmware_ptr;
    uintptr_t base_addr = (uintptr_t)0x01900000;
    uintptr_t offset;

    hal_flash_ensure_init();
    if (fw_addr >= base_addr) {
        offset = fw_addr - base_addr;
    } else {
        /* Already a relative pointer? */
        offset = fw_addr;
    }

    if (offset >= HAL_FLASH_SIZE || len > HAL_FLASH_SIZE - offset) {
        fprintf(stderr, "hal_linux: WARNING: flash access out of bounds: offset=%llu len=%u\n",
                (unsigned long long)offset, len);
        return NULL;
    }
    return hal_flash_base + offset;
}

/* Firmware declares 'unsigned int err' and passes &err as (void**)err_address.
 * On ARM sizeof(void*)==sizeof(unsigned int)==4, but on x86_64 sizeof(void*)==8
 * while sizeof(unsigned int)==4. Writing *err_addr = (void*)0 would overflow
 * the 4-byte unsigned int by 4 bytes, smashing the stack. Write through as
 * unsigned int to match the firmware's allocation. */
#define HAL_ERR_CLEAR(err_addr) do { if (err_addr) *(unsigned int *)(err_addr) = 0; } while (0)
#define HAL_FLASH_ERR_INVALID 1

int flash_read(void *src, void *dest, unsigned int len, void **err_addr) {
    unsigned char *s = hal_flash_xlate(src, len);
    if (!s) return HAL_FLASH_ERR_INVALID;
    memcpy(dest, s, len);
    HAL_ERR_CLEAR(err_addr);
    return 0;
}

int flash_erase(void *dest, unsigned int len, void **err_addr) {
    unsigned char *d = hal_flash_xlate(dest, len);
    if (!d) return HAL_FLASH_ERR_INVALID;
    memset(d, 0xFF, len);  /* erased flash reads as 0xFF */
    HAL_ERR_CLEAR(err_addr);
    return 0;
}

int flash_program(void *dest, void *src, unsigned int len, void **err_addr) {
    unsigned char *d = hal_flash_xlate(dest, len);
    if (!d) return HAL_FLASH_ERR_INVALID;
    memcpy(d, src, len);
    HAL_ERR_CLEAR(err_addr);
    return 0;
}

/* ============================================================ */
/* Thread API — backed by pthreads                              */
/* ============================================================ */

/* Internal structure to pass entry+data to the pthread trampoline */
typedef struct {
    void (*entry)(cyg_addrword_t);
    cyg_addrword_t data;
} hal_thread_arg_t;

static void *hal_thread_trampoline(void *arg) {
    hal_thread_arg_t *targ = (hal_thread_arg_t *)arg;
    void (*entry)(cyg_addrword_t) = targ->entry;
    cyg_addrword_t data = targ->data;
    free(targ);
    entry(data);
    return NULL;
}

void cyg_thread_create(
    unsigned int        priority,
    void              (*entry)(cyg_addrword_t),
    cyg_addrword_t      data,
    const char         *name,
    void               *stack_base,
    unsigned int        stack_size,
    cyg_handle_t       *handle,
    cyg_thread         *thread_obj
) {
    (void)priority;
    (void)stack_base;
    (void)stack_size;

    /* Store info in the thread object */
    thread_obj->entry = entry;
    thread_obj->data = data;
    thread_obj->priority = (int)priority;
    thread_obj->started = 1;
    strncpy(thread_obj->name, name ? name : "unnamed", sizeof(thread_obj->name) - 1);
    thread_obj->name[sizeof(thread_obj->name) - 1] = '\0';

    /* Set handle to the thread object pointer. */
    *handle = (cyg_handle_t)(uintptr_t)thread_obj;

    /* We do NOT create the pthread yet — that happens on cyg_thread_resume */
}

void cyg_thread_resume(cyg_handle_t handle) {
    cyg_thread *thread_obj = (cyg_thread *)(uintptr_t)handle;
    if (!thread_obj->started) return;

    /* Allocate the trampoline arg */
    hal_thread_arg_t *targ = (hal_thread_arg_t *)malloc(sizeof(hal_thread_arg_t));
    targ->entry = thread_obj->entry;
    targ->data = thread_obj->data;

    /* Create the pthread */
    if (pthread_create(&thread_obj->tid, NULL, hal_thread_trampoline, targ) != 0) {
        fprintf(stderr, "hal_linux: ERROR: pthread_create failed; thread '%s' not started\n",
                thread_obj->name);
        free(targ);
        thread_obj->started = 0;
        return;
    }
}

void cyg_thread_delay(unsigned int ticks) {
    /* eCos ticks are ~10ms each */
    usleep(ticks * 10000);
}

cyg_bool cyg_thread_get_next(cyg_handle_t *thread, unsigned short *id) {
    (void)thread;
    (void)id;
    return 0;  /* no more threads */
}

cyg_bool cyg_thread_get_info(cyg_handle_t thread, unsigned short id, cyg_thread_info *info) {
    (void)thread;
    (void)id;
    (void)info;
    return 0;
}

/* ============================================================ */
/* Mailbox API — backed by pipes (Linux) or ring buffer (Win)   */
/* ============================================================ */

/* Mailbox handles map to our cyg_mbox struct via the handle value.
 * In eCos, the handle is set by cyg_mbox_create and used in subsequent calls.
 * We use the handle as an index into a registry of mailbox structs.
 */
#define HAL_MAX_MBOXS 16
static cyg_mbox *hal_mbox_registry[HAL_MAX_MBOXS];
static int hal_mbox_count = 0;

void cyg_mbox_create(cyg_handle_t *handle, cyg_mbox *mbox) {
    int idx;

    *handle = HAL_INVALID_HANDLE;

    if (hal_mbox_count >= HAL_MAX_MBOXS) {
        fprintf(stderr, "hal_linux: ERROR: mailbox registry full (%d)\n",
                HAL_MAX_MBOXS);
        return;
    }

#ifdef _WIN32
    InitializeCriticalSection(&mbox->cs);
    InitializeConditionVariable(&mbox->cv);
    mbox->head = 0;
    mbox->tail = 0;
    mbox->count = 0;
    memset(mbox->items, 0, sizeof(mbox->items));
#else
    int fds[2];
    if (pipe(fds) != 0) {
        fprintf(stderr, "hal_linux: ERROR: pipe() failed for mbox\n");
        return;
    }
    mbox->fd_read = fds[0];
    mbox->fd_write = fds[1];

    /* Set the write end to non-blocking for tryput */
    int flags = fcntl(mbox->fd_write, F_GETFL, 0);
    fcntl(mbox->fd_write, F_SETFL, flags | O_NONBLOCK);
#endif

    idx = hal_mbox_count;
    hal_mbox_registry[idx] = mbox;
    *handle = (cyg_handle_t)idx;
    hal_mbox_count++;
}

static cyg_mbox *hal_mbox_lookup(cyg_handle_t handle) {
    if (handle >= (cyg_handle_t)hal_mbox_count) return NULL;
    return hal_mbox_registry[handle];
}

void *cyg_mbox_get(cyg_handle_t handle) {
    cyg_mbox *mbox = hal_mbox_lookup(handle);
    if (!mbox) return NULL;
#ifdef _WIN32
    void *item = NULL;
    EnterCriticalSection(&mbox->cs);
    while (mbox->count == 0) {
        SleepConditionVariableCS(&mbox->cv, &mbox->cs, INFINITE);
    }
    item = mbox->items[mbox->head];
    mbox->head = (mbox->head + 1) % 64;
    mbox->count--;
    LeaveCriticalSection(&mbox->cs);
    return item;
#else
    void *item = NULL;
    if (read(mbox->fd_read, &item, sizeof(void *)) != (ssize_t)sizeof(void *))
        return NULL;
    return item;
#endif
}

cyg_bool cyg_mbox_tryput(cyg_handle_t handle, void *item) {
    cyg_mbox *mbox = hal_mbox_lookup(handle);
    if (!mbox) return 0;
#ifdef _WIN32
    int ok = 0;
    EnterCriticalSection(&mbox->cs);
    if (mbox->count < 64) {
        mbox->items[mbox->tail] = item;
        mbox->tail = (mbox->tail + 1) % 64;
        mbox->count++;
        ok = 1;
    }
    LeaveCriticalSection(&mbox->cs);
    if (ok) WakeConditionVariable(&mbox->cv);
    return ok;
#else
    ssize_t n = write(mbox->fd_write, &item, sizeof(void *));
    return (n == (ssize_t)sizeof(void *)) ? 1 : 0;
#endif
}

int cyg_mbox_peek_item(cyg_handle_t handle) {
    cyg_mbox *mbox = hal_mbox_lookup(handle);
    if (!mbox) return 0;
#ifdef _WIN32
    return mbox->count;
#else
    int count = 0;
    ioctl(mbox->fd_read, FIONREAD, &count);
    return count / (int)sizeof(void *);
#endif
}

/* ============================================================ */
/* Mutex API                                                    */
/* ============================================================ */

void cyg_mutex_init(cyg_mutex_t *mutex) {
    pthread_mutex_init(mutex, NULL);
}

void cyg_mutex_lock(cyg_mutex_t *mutex) {
    pthread_mutex_lock(mutex);
}

void cyg_mutex_unlock(cyg_mutex_t *mutex) {
    pthread_mutex_unlock(mutex);
}

/* ============================================================ */
/* Semaphore API                                                */
/* ============================================================ */

void cyg_semaphore_init(cyg_sem_t *sem, unsigned int val) {
    sem_init(sem, 0, val);
}

void cyg_semaphore_post(cyg_sem_t *sem) {
    sem_post(sem);
}

void cyg_semaphore_wait(cyg_sem_t *sem) {
    sem_wait(sem);
}

int cyg_semaphore_trywait(cyg_sem_t *sem) {
    return sem_trywait(sem);
}

void cyg_semaphore_peek(cyg_sem_t *sem, int *count) {
    int val = 0;
    sem_getvalue(sem, &val);
    if (count) *count = val;
}

/* ============================================================ */
/* Alarm API — backed by timerfd                                */
/* ============================================================ */

#define HAL_MAX_ALARMS 16
static cyg_alarm *hal_alarm_registry[HAL_MAX_ALARMS];
static int hal_alarm_count = 0;

typedef struct {
    cyg_alarm *alarm;
    pthread_mutex_t lock;
    unsigned long generation;
    cyg_tick_count_t interval;
    int watcher_started;
    int shutdown;
#ifdef _WIN32
    HANDLE wake_event;
#else
    int wake_fds[2];
#endif
} hal_alarm_control;

static hal_alarm_control hal_alarm_controls[HAL_MAX_ALARMS];

/* Counter/clock handles — dummy */
static cyg_handle_t hal_counter_handle = 1;

cyg_handle_t cyg_real_time_clock(void) {
    return hal_counter_handle;
}

void cyg_clock_to_counter(cyg_handle_t clock, cyg_handle_t *counter) {
    (void)clock;
    *counter = hal_counter_handle;
}

static void hal_alarm_signal_wake(hal_alarm_control *control) {
#ifdef _WIN32
    if (control->wake_event) SetEvent(control->wake_event);
#else
    unsigned char byte = 1;
    if (control->wake_fds[1] >= 0) {
        ssize_t written = write(control->wake_fds[1], &byte, 1);
        (void)written;
    }
#endif
}

static void hal_alarm_clear_wake(hal_alarm_control *control) {
#ifndef _WIN32
    unsigned char buffer[64];
    while (read(control->wake_fds[0], buffer, sizeof(buffer)) > 0) {
    }
#else
    (void)control;
#endif
}

static void hal_alarm_disarm(cyg_alarm *alarm) {
#ifdef _WIN32
    if (alarm->htimer) CancelWaitableTimer(alarm->htimer);
#else
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (alarm->tfd >= 0) timerfd_settime(alarm->tfd, 0, &its, NULL);
#endif
}

static void hal_alarm_drain_timer(cyg_alarm *alarm) {
#ifndef _WIN32
    uint64_t expirations;
    if (alarm->tfd >= 0) {
        while (read(alarm->tfd, &expirations, sizeof(expirations)) ==
               (ssize_t)sizeof(expirations)) {
        }
    }
#else
    /* CancelWaitableTimer leaves a pending signal; consume it so a
     * re-armed timer cannot fire the handler one period early. */
    if (alarm->htimer) WaitForSingleObject(alarm->htimer, 0);
#endif
}

#ifndef _WIN32
static void hal_alarm_ticks_to_timespec(cyg_tick_count_t ticks, struct timespec *ts) {
    ts->tv_sec = (time_t)(ticks / 100);
    ts->tv_nsec = (long)((ticks % 100) * 10000000ULL);
}
#endif

static int hal_alarm_arm(cyg_alarm *alarm, cyg_tick_count_t trigger, cyg_tick_count_t interval) {
    cyg_tick_count_t now = cyg_current_time();

#ifdef _WIN32
    cyg_tick_count_t delay = trigger > now ? trigger - now : 0;
    LARGE_INTEGER due;
    LONG period = 0;

    /* Waitable timers use UTC for absolute due times; use a relative delay. */
    if (delay > (cyg_tick_count_t)(LLONG_MAX / 100000ULL)) {
        due.QuadPart = -LLONG_MAX;
    } else {
        due.QuadPart = -(LONGLONG)(delay * 100000ULL);
        if (due.QuadPart == 0) due.QuadPart = -1;
    }
    if (interval > 0) {
        if (interval > (cyg_tick_count_t)LONG_MAX / 10)
            period = LONG_MAX;
        else
            period = (LONG)(interval * 10);
    }
    return SetWaitableTimer(alarm->htimer, &due, period, NULL, NULL, FALSE) != 0;
#else
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (interval > 0) hal_alarm_ticks_to_timespec(interval, &its.it_interval);

    if (trigger > now) {
        hal_alarm_ticks_to_timespec(trigger, &its.it_value);
        return timerfd_settime(alarm->tfd, TFD_TIMER_ABSTIME, &its, NULL) == 0;
    }

    /* A zero it_value disarms timerfd, so expired triggers fire immediately. */
    its.it_value.tv_nsec = 1;
    return timerfd_settime(alarm->tfd, 0, &its, NULL) == 0;
#endif
}

/* One watcher stays alive for each created alarm; reinitialization only rearms it. */
static void *hal_alarm_watcher(void *arg) {
    hal_alarm_control *control = (hal_alarm_control *)arg;
    cyg_alarm *alarm = control->alarm;
    unsigned long generation;
#ifdef _WIN32
    DWORD result;
    HANDLE handles[2];
#else
    struct pollfd fds[2];
    int ready;
    uint64_t expirations;
    ssize_t s;

    fds[0].fd = control->wake_fds[0];
    fds[0].events = POLLIN;
    fds[1].fd = alarm->tfd;
    fds[1].events = POLLIN;
#endif

    for (;;) {
        pthread_mutex_lock(&control->lock);
        if (control->shutdown) {
            pthread_mutex_unlock(&control->lock);
            break;
        }
        generation = control->generation;
        pthread_mutex_unlock(&control->lock);

#ifdef _WIN32
        handles[0] = control->wake_event;
        handles[1] = alarm->htimer;
        result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0) {
            hal_alarm_clear_wake(control);
            continue;
        }
        if (result != WAIT_OBJECT_0 + 1) {
            if (result == WAIT_FAILED) Sleep(1);
            continue;
        }
#else
        ready = poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) continue;
            usleep(1000);
            continue;
        }
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) {
            hal_alarm_clear_wake(control);
            continue;
        }
        if (!(fds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) continue;
#endif

        pthread_mutex_lock(&control->lock);
        if (generation != control->generation || !alarm->active) {
            pthread_mutex_unlock(&control->lock);
            continue;
        }
#ifndef _WIN32
        s = read(alarm->tfd, &expirations, sizeof(expirations));
        if (s != (ssize_t)sizeof(expirations)) {
            pthread_mutex_unlock(&control->lock);
            continue;
        }
#endif
        if (control->interval == 0) {
            alarm->active = 0;
            hal_alarm_disarm(alarm);
            hal_alarm_drain_timer(alarm);
        }
        if (!alarm->handler) {
            pthread_mutex_unlock(&control->lock);
            continue;
        }

        /* eCos delivers alarm callbacks from counter-tick context with
         * the scheduler locked, so handlers are serialized against key
         * dispatch and the sequencer like any other firmware entry
         * point. Re-check the generation after taking the lock: a
         * re-arm or disable that ran during the wait owns the next
         * callback, so drop this stale wakeup. */
        pthread_mutex_unlock(&control->lock);
        cyg_scheduler_lock();
        pthread_mutex_lock(&control->lock);
        if (generation != control->generation) {
            pthread_mutex_unlock(&control->lock);
            cyg_scheduler_unlock();
            continue;
        }
        pthread_mutex_unlock(&control->lock);
        alarm->handler(alarm->handle, alarm->data);
        cyg_scheduler_unlock();
    }
    return NULL;
}

void cyg_alarm_create(
    cyg_handle_t    counter,
    cyg_alarm_t     alarm_fn,
    cyg_addrword_t  data,
    cyg_handle_t   *handle,
    cyg_alarm      *alarm_obj
) {
    int idx;
    hal_alarm_control *control;
    (void)counter;

    /* Set before any early return: callers never check, and a garbage
     * handle could pass the registry-count guards below. */
    *handle = HAL_INVALID_HANDLE;

    if (hal_alarm_count >= HAL_MAX_ALARMS) {
        fprintf(stderr, "hal_linux: ERROR: alarm registry full (%d)\n",
                HAL_MAX_ALARMS);
        return;
    }

    alarm_obj->handler = alarm_fn;
    alarm_obj->data = data;
    alarm_obj->active = 0;

#ifdef _WIN32
    /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION requires Win10 1803+ */
    alarm_obj->htimer = CreateWaitableTimerExW(NULL, NULL,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!alarm_obj->htimer) {
        alarm_obj->htimer = CreateWaitableTimerW(NULL, FALSE, NULL);
    }
    if (!alarm_obj->htimer) {
        fprintf(stderr, "hal_linux: WARNING: CreateWaitableTimer failed\n");
        return;
    }
#else
    alarm_obj->tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    if (alarm_obj->tfd < 0) {
        fprintf(stderr, "hal_linux: WARNING: timerfd_create failed\n");
        return;
    }
#endif

    idx = hal_alarm_count;
    control = &hal_alarm_controls[idx];
    memset(control, 0, sizeof(*control));
    control->alarm = alarm_obj;
#ifndef _WIN32
    control->wake_fds[0] = -1;
    control->wake_fds[1] = -1;
#endif
    if (pthread_mutex_init(&control->lock, NULL) != 0) {
        fprintf(stderr, "hal_linux: WARNING: alarm mutex init failed\n");
        return;
    }

#ifdef _WIN32
    control->wake_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!control->wake_event) {
        fprintf(stderr, "hal_linux: WARNING: CreateEvent failed\n");
        CloseHandle(alarm_obj->htimer);
        pthread_mutex_destroy(&control->lock);
        return;
    }
#else
    if (pipe(control->wake_fds) != 0) {
        fprintf(stderr, "hal_linux: WARNING: alarm wake pipe failed\n");
        close(alarm_obj->tfd);
        pthread_mutex_destroy(&control->lock);
        return;
    }
    fcntl(control->wake_fds[0], F_SETFL,
          fcntl(control->wake_fds[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(control->wake_fds[1], F_SETFL,
          fcntl(control->wake_fds[1], F_GETFL, 0) | O_NONBLOCK);
#endif

    hal_alarm_registry[idx] = alarm_obj;
    alarm_obj->handle = (cyg_handle_t)idx;
    *handle = (cyg_handle_t)idx;
    hal_alarm_count++;
}

void cyg_alarm_initialize(cyg_handle_t handle, cyg_tick_count_t trigger, cyg_tick_count_t interval) {
    cyg_alarm *alarm;
    hal_alarm_control *control;

    if (handle >= (cyg_handle_t)hal_alarm_count) return;
    alarm = hal_alarm_registry[handle];
    if (!alarm) return;
    control = &hal_alarm_controls[handle];

    pthread_mutex_lock(&control->lock);
    control->generation++;
    control->interval = interval;
    alarm->active = 1;
    hal_alarm_disarm(alarm);
    hal_alarm_drain_timer(alarm);

    if (!hal_alarm_arm(alarm, trigger, interval)) {
        alarm->active = 0;
        control->generation++;
        fprintf(stderr, "hal_linux: WARNING: could not arm alarm\n");
    } else if (!control->watcher_started) {
        if (pthread_create(&alarm->watcher_tid, NULL, hal_alarm_watcher, control) != 0) {
            alarm->active = 0;
            control->generation++;
            hal_alarm_disarm(alarm);
            fprintf(stderr, "hal_linux: WARNING: alarm watcher create failed\n");
        } else {
            control->watcher_started = 1;
        }
    }
    hal_alarm_signal_wake(control);
    pthread_mutex_unlock(&control->lock);
}

void cyg_alarm_disable(cyg_handle_t handle) {
    cyg_alarm *alarm;
    hal_alarm_control *control;

    if (handle >= (cyg_handle_t)hal_alarm_count) return;
    alarm = hal_alarm_registry[handle];
    if (!alarm) return;
    control = &hal_alarm_controls[handle];

    pthread_mutex_lock(&control->lock);
    alarm->active = 0;
    control->generation++;
    hal_alarm_disarm(alarm);
    hal_alarm_drain_timer(alarm);
    hal_alarm_signal_wake(control);
    pthread_mutex_unlock(&control->lock);
}

void hal_alarm_shutdown(void) {
    int i;

    for (i = 0; i < hal_alarm_count; i++) {
        cyg_alarm *alarm = hal_alarm_registry[i];
        hal_alarm_control *control = &hal_alarm_controls[i];
        if (!alarm) continue;

        pthread_mutex_lock(&control->lock);
        control->shutdown = 1;
        alarm->active = 0;
        control->generation++;
        hal_alarm_disarm(alarm);
        hal_alarm_drain_timer(alarm);
        hal_alarm_signal_wake(control);
        pthread_mutex_unlock(&control->lock);
    }

    for (i = 0; i < hal_alarm_count; i++) {
        cyg_alarm *alarm = hal_alarm_registry[i];
        hal_alarm_control *control = &hal_alarm_controls[i];
        if (!alarm) continue;
        if (control->watcher_started &&
            !pthread_equal(pthread_self(), alarm->watcher_tid))
            pthread_join(alarm->watcher_tid, NULL);
        control->watcher_started = 0;

        pthread_mutex_lock(&control->lock);
#ifdef _WIN32
        if (alarm->htimer) {
            CloseHandle(alarm->htimer);
            alarm->htimer = NULL;
        }
        if (control->wake_event) {
            CloseHandle(control->wake_event);
            control->wake_event = NULL;
        }
#else
        if (alarm->tfd >= 0) {
            close(alarm->tfd);
            alarm->tfd = -1;
        }
        if (control->wake_fds[0] >= 0) {
            close(control->wake_fds[0]);
            control->wake_fds[0] = -1;
        }
        if (control->wake_fds[1] >= 0) {
            close(control->wake_fds[1]);
            control->wake_fds[1] = -1;
        }
#endif
        pthread_mutex_unlock(&control->lock);
        pthread_mutex_destroy(&control->lock);
        hal_alarm_registry[i] = NULL;
    }
    hal_alarm_count = 0;
}

/* ============================================================ */
/* Interrupt API — no-ops (Linux uses threads, not ISRs)        */
/* ============================================================ */

void cyg_interrupt_create(
    cyg_vector_t    vector,
    int             priority,
    cyg_addrword_t  data,
    unsigned int  (*isr)(cyg_vector_t, cyg_addrword_t),
    void          (*dsr)(cyg_vector_t, cyg_ucount32, cyg_addrword_t),
    cyg_handle_t  *handle,
    cyg_interrupt *intr_obj
) {
    (void)vector;
    (void)priority;
    (void)data;
    (void)isr;
    (void)dsr;
    intr_obj->vector = vector;
    *handle = (cyg_handle_t)(uintptr_t)intr_obj;
}

void cyg_interrupt_attach(cyg_handle_t handle) {
    (void)handle;
}

void cyg_interrupt_unmask(cyg_vector_t vector) {
    (void)vector;
}

void cyg_interrupt_mask(cyg_vector_t vector) {
    (void)vector;
}

/* Nest interrupt-disable critical sections in the scheduler mutex.
 * The counter is thread-local; only the outermost disable locks. */
#ifdef _WIN32
#define HAL_THREAD_LOCAL __declspec(thread)
#else
#define HAL_THREAD_LOCAL __thread
#endif
static HAL_THREAD_LOCAL int hal_intr_disable_count = 0;

void cyg_interrupt_enable(void) {
    if (hal_intr_disable_count > 0) {
        hal_intr_disable_count--;
        if (hal_intr_disable_count == 0)
            cyg_scheduler_unlock();
    }
}

void cyg_interrupt_disable(void) {
    if (hal_intr_disable_count++ == 0)
        cyg_scheduler_lock();
}

void cyg_interrupt_acknowledge(cyg_vector_t vector) {
    (void)vector;
}

/* ============================================================ */
/* Scheduler lock — backed by a global recursive mutex           */
/* ============================================================ */

static pthread_mutex_t hal_scheduler_mutex;
static int hal_scheduler_initialized = 0;

static void hal_scheduler_init(void) {
    if (!hal_scheduler_initialized) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
        /* Priority inheritance prevents the SCHED_FIFO sequencer thread from
         * being blocked indefinitely by a lower-priority thread holding the
         * scheduler lock (priority inversion). */
        pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
        if (pthread_mutex_init(&hal_scheduler_mutex, &attr) != 0) {
            /* PRIO_INHERIT may be unsupported on some kernels; fall back */
            pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_NONE);
            pthread_mutex_init(&hal_scheduler_mutex, &attr);
        }
        pthread_mutexattr_destroy(&attr);
        hal_scheduler_initialized = 1;
    }
}

void cyg_scheduler_lock(void) {
    hal_scheduler_init();
    pthread_mutex_lock(&hal_scheduler_mutex);
}

void cyg_scheduler_unlock(void) {
    hal_scheduler_init();
    pthread_mutex_unlock(&hal_scheduler_mutex);
}

/* ============================================================ */
/* Time functions                                               */
/* ============================================================ */

cyg_tick_count_t cyg_current_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    /* eCos ticks are ~10ms (100 Hz) */
    return (cyg_tick_count_t)(ts.tv_sec * 100 + ts.tv_nsec / 10000000);
}
