/* State persistence regression tests. Include the engine core to exercise
 * its file loader without adding test-only public API. */
#include "../src/engine.c"

#include <stddef.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>

static int failures = 0;

static void frame_cb(const unsigned char *buf, int len) {
    (void)buf;
    (void)len;
}

static void check(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        failures++;
    }
}

static void write_record(FILE *f, const char *tag, const card8 *data, unsigned size) {
    fwrite(tag, 1, 4, f);
    fwrite(&size, 4, 1, f);
    fwrite(data, 1, size, f);
}

static void set_page_checksum(card8 *data) {
    PagePersistentV2 *page = (PagePersistentV2 *)data;
    card16 sum = 0;
    size_t i;

    page->pageCheckSum = 0;
    for (i = 0; i < sizeof(PagePersistentV2); i++) sum += data[i];
    page->pageCheckSum = sum;
}

static void make_page(card8 *data) {
    PagePersistentV2 *page = (PagePersistentV2 *)data;

    PersPageExport(&Page_repository[0], data, sizeof(PagePersistentV2));
    page->Track[0].attr_PIT = 37;
    set_page_checksum(data);
}

static void write_page_file(const char *path, int kind) {
    card8 data[sizeof(PagePersistentV2)];
    FILE *f = fopen(path, "wb");
    PagePersistentV2 *page = (PagePersistentV2 *)data;

    if (!f) {
        fprintf(stderr, "cannot create %s\n", path);
        exit(2);
    }
    make_page(data);
    if (kind == 1) page->magic1 = 0;
    if (kind == 2) page->version = 3;
    if (kind == 1 || kind == 2) set_page_checksum(data);
    if (kind == 3) page->Track[0].attr_VEL++;

    if (kind == 4)
        write_record(f, "PAGE", data, offsetof(PagePersistentV2, pageNdx) + 1);
    else
        write_record(f, "PAGE", data, sizeof(PagePersistentV2));
    fclose(f);
}

static void reset_loaded_flag(void) {
    g_oct_state_loaded = 0;
    Page_repository[0].Track[0]->attr_PIT = 91;
    Page_repository[0].Track[0]->attr_VEL = 123;
}

static void test_valid_page(void) {
    const char *path = "build/test_state_valid.bin";
    write_page_file(path, 0);
    reset_loaded_flag();
    load_state(path);
    check(g_oct_state_loaded, "valid page was not loaded");
    check(Page_repository[0].Track[0] == &Track_repository[0],
          "loaded page has the wrong track pointer");
    check(Page_repository[0].Track[0]->attr_PIT == 37,
          "loaded track pitch was reset");
    unlink(path);
}

static void test_invalid_pages(void) {
    const char *path = "build/test_state_invalid.bin";
    int kind;

    for (kind = 1; kind <= 4; kind++) {
        write_page_file(path, kind);
        reset_loaded_flag();
        load_state(path);
        check(!g_oct_state_loaded, "invalid page was accepted");
        check(Page_repository[0].Track[0]->attr_VEL == 123,
              "invalid page changed the live track");
    }
    unlink(path);
}

static void test_roundtrip(void) {
    const char *path = "build/test_state_roundtrip.bin";

    unlink(path);
    Page_repository[0].Track[0]->attr_PIT = 37;
    save_state(path);
    Page_repository[0].Track[0]->attr_PIT = 91;
    g_oct_state_loaded = 0;
    load_state(path);
    check(g_oct_state_loaded, "saved state was not loaded");
    check(Page_repository[0].Track[0]->attr_PIT == 37,
          "save/load round trip lost track pitch");
    unlink(path);
}

static void test_truncated_state(void) {
    const char *path = "build/test_state_truncated.bin";

    unlink(path);
    save_state(path);

    /* Cut inside the GRID payload: no complete record, nothing may import. */
    if (truncate(path, 8 + (long)sizeof(GridPersistentV2) / 2) != 0) exit(2);
    g_oct_state_loaded = 0;
    load_state(path);
    check(!g_oct_state_loaded, "truncated grid record was accepted");
    unlink(path);
}

static void test_trailing_garbage(void) {
    const char *path = "build/test_state_tail.bin";
    FILE *f;

    unlink(path);
    Page_repository[0].Track[0]->attr_PIT = 37;
    save_state(path);

    f = fopen(path, "ab");
    if (!f) exit(2);
    fwrite("xyz", 1, 3, f);
    fclose(f);

    Page_repository[0].Track[0]->attr_PIT = 91;
    g_oct_state_loaded = 0;
    load_state(path);
    check(g_oct_state_loaded, "state with trailing garbage was not loaded");
    check(Page_repository[0].Track[0]->attr_PIT == 37,
          "state with trailing garbage lost track pitch");
    unlink(path);
}

static void test_skips_unknown_records(void) {
    const char *path = "build/test_state_junk.bin";
    card8 data[sizeof(PagePersistentV2)];
    FILE *f;

    make_page(data);
    f = fopen(path, "wb");
    if (!f) exit(2);
    write_record(f, "JUNK", data, 16);
    write_record(f, "PAGE", data, sizeof(PagePersistentV2));
    fclose(f);

    reset_loaded_flag();
    load_state(path);
    check(g_oct_state_loaded, "page after unknown record was not loaded");
    check(Page_repository[0].Track[0]->attr_PIT == 37,
          "page after unknown record lost track pitch");
    unlink(path);
}

static void *state_save_worker(void *arg) {
    int i;
    (void)arg;
    for (i = 0; i < 10; i++)
        save_state("build/test_state_concurrent.bin");
    return NULL;
}

static void test_concurrent_saves(void) {
    const char *path = "build/test_state_concurrent.bin";
    pthread_t threads[4];
    int i;

    unlink(path);
    unlink("build/test_state_concurrent.bin.tmp");
    for (i = 0; i < 4; i++) {
        if (pthread_create(&threads[i], NULL, state_save_worker, NULL) != 0)
            exit(2);
    }
    for (i = 0; i < 4; i++) pthread_join(threads[i], NULL);

    g_oct_state_loaded = 0;
    load_state(path);
    check(g_oct_state_loaded, "concurrent saves produced an invalid state file");
    unlink(path);
    unlink("build/test_state_concurrent.bin.tmp");
}

static void test_atomic_failure(void) {
    const char *path = "build/test_state_atomic.bin";
    const char *tmp = "build/test_state_atomic.bin.tmp";
    FILE *f;
    char old[4] = { 'o', 'l', 'd', '!' };
    char new_data[4] = { 0, 0, 0, 0 };

    rmdir(tmp);
    unlink(tmp);
    unlink(path);
    f = fopen(path, "wb");
    if (!f) exit(2);
    fwrite(old, 1, sizeof(old), f);
    fclose(f);
    mkdir(tmp, 0700);

    save_state(path);

    f = fopen(path, "rb");
    if (!f) exit(2);
    if (fread(new_data, 1, sizeof(new_data), f) != sizeof(new_data)) exit(2);
    fclose(f);
    check(memcmp(old, new_data, sizeof(old)) == 0,
          "failed save replaced the existing state");
    rmdir(tmp);
    unlink(path);
}

int main(void) {
    oct_engine_opts_t opts;

    unlink("build/test_state_start.bin");
    unlink("build/test_state_start.bin.tmp");
    oct_set_frame_callback(frame_cb);
    memset(&opts, 0, sizeof(opts));
    opts.hosted = 1;
    opts.osc_udp_port = 0;
    opts.out_a = -1;
    opts.out_b = -1;
    opts.midi_in = -1;
    opts.state_file = "build/test_state_start.bin";
    if (oct_engine_start(&opts) != 0) return 2;
    oct_engine_stop();

    test_valid_page();
    test_invalid_pages();
    test_roundtrip();
    test_truncated_state();
    test_trailing_garbage();
    test_skips_unknown_records();
    test_concurrent_saves();
    test_atomic_failure();

    if (failures) {
        fprintf(stderr, "%d state test(s) failed\n", failures);
        return 1;
    }
    printf("state tests passed\n");
    return 0;
}
