// A libvulkan.so.1 that is the real one until told otherwise: when the file
// $VKFAULT appears, holding "<call> <VkResult>", the next such call returns
// that result without being made, and the file is removed. Calls: acquire,
// present, submit, wait. A lost device (-4) or surface (-1000000000) stays
// lost, as real ones do: every call fails until a new device is made. For
// gpu_lost.sh.
//   cc -shared -fPIC -o dir/libvulkan.so.1 vkfault.c   LD_LIBRARY_PATH=dir
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void (*fn)(void);
typedef fn (*gpa)(void*, const char*);

static gpa real_gipa, real_gdpa;
static fn real_acquire, real_present, real_submit, real_wait, real_create;
static int lost;

static int fault(const char* call) {
    if (lost) return lost;
    const char* path = getenv("VKFAULT");
    if (!path || access(path, F_OK) != 0) return 0;
    FILE* f = fopen(path, "r");
    char want[32] = "";
    int code = 0;
    const int n = f ? fscanf(f, "%31s %d", want, &code) : 0;
    if (f) fclose(f);
    if (n != 2 || strcmp(want, call) != 0) return 0;
    unlink(path);
    fprintf(stderr, "vkfault: %s -> %d\n", call, code);
    if (code == -4 || code == -1000000000) lost = code;
    return code;
}

static int32_t acquire(void* d, void* sc, uint64_t t, void* sem, void* fence, uint32_t* i) {
    const int r = fault("acquire");
    return r ? r : ((int32_t(*)(void*, void*, uint64_t, void*, void*, uint32_t*))real_acquire)(d, sc, t, sem, fence, i);
}
static int32_t present(void* q, const void* info) {
    const int r = fault("present");
    return r ? r : ((int32_t(*)(void*, const void*))real_present)(q, info);
}
static int32_t submit(void* q, uint32_t n, const void* s, void* fence) {
    const int r = fault("submit");
    return r ? r : ((int32_t(*)(void*, uint32_t, const void*, void*))real_submit)(q, n, s, fence);
}
static int32_t wait_fences(void* d, uint32_t n, const void* f, uint32_t all, uint64_t t) {
    const int r = fault("wait");
    return r ? r : ((int32_t(*)(void*, uint32_t, const void*, uint32_t, uint64_t))real_wait)(d, n, f, all, t);
}

static int32_t create_device(void* phys, const void* info, const void* alloc, void** out) {
    const int32_t r = ((int32_t(*)(void*, const void*, const void*, void**))real_create)(phys, info, alloc, out);
    if (r == 0) lost = 0;
    return r;
}

static fn gdpa(void* d, const char* name) {
    const fn p = real_gdpa(d, name);
#define TAKE(vk, mine) if (strcmp(name, vk) == 0) { real_##mine = p; return (fn)mine##_; }
#define acquire_ acquire
#define present_ present
#define submit_ submit
#define wait_ wait_fences
    TAKE("vkAcquireNextImageKHR", acquire)
    TAKE("vkQueuePresentKHR", present)
    TAKE("vkQueueSubmit", submit)
    TAKE("vkWaitForFences", wait)
    return p;
}

__attribute__((visibility("default"))) fn vkGetInstanceProcAddr(void* i, const char* name) {
    if (!real_gipa) {
        const char* lib = getenv("VKFAULT_REAL");
        void* h = dlopen(lib ? lib : "/usr/lib/libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (!h) { fprintf(stderr, "vkfault: %s\n", dlerror()); return 0; }
        real_gipa = (gpa)dlsym(h, "vkGetInstanceProcAddr");
    }
    const fn p = real_gipa(i, name);
    if (strcmp(name, "vkGetDeviceProcAddr") == 0) { real_gdpa = (gpa)p; return (fn)gdpa; }
    if (strcmp(name, "vkCreateDevice") == 0) { real_create = p; return (fn)create_device; }
    return p;
}
