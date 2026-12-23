/*
 * dltest.c — smoke test: resolves rack/plugin.so against the vendored
 * libRack.so with RTLD_NOW, verifying all plugin symbols link.
 *
 * Build & run:  make -C rack dltest
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv) {
    char racklib[512], plugin[512];
    if (argc != 3) {
        fprintf(stderr, "usage: dltest <libRack.so> <plugin.so>\n");
        return 2;
    }
    snprintf(racklib, sizeof(racklib), "%s", argv[1]);
    snprintf(plugin, sizeof(plugin), "%s", argv[2]);

    void* rack = dlopen(racklib, RTLD_NOW | RTLD_GLOBAL);
    if (!rack) {
        printf("FAIL libRack: %s\n", dlerror());
        return 1;
    }
    void* plug = dlopen(plugin, RTLD_NOW | RTLD_LOCAL);
    if (!plug) {
        printf("FAIL plugin: %s\n", dlerror());
        return 1;
    }
    void* init = dlsym(plug, "init");
    if (!init) {
        printf("FAIL: init() not exported\n");
        return 1;
    }
    printf("LOAD_OK: plugin resolves against libRack; init() exported\n");
    return 0;
}
