/* The same world as kjs.c on JavaScriptCore, whose compiler makes heavy page scripts run at browser speed. */
#define _GNU_SOURCE
#include <JavaScriptCore/JavaScript.h>
#ifdef _WIN32
#include "win.h"
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#include <mach-o/dyld.h>
#else
#include <malloc.h>
#endif
#endif
#include "swap.h"

#ifdef __linux__
/* Pictures come and go with every frame. Kept in the heap they do not cost a trip to the system and fresh pages each time. */
__attribute__((constructor)) static void keep_memory(void) { mallopt(M_MMAP_THRESHOLD, 32 << 20); mallopt(M_TRIM_THRESHOLD, 512 << 20); mallopt(M_TOP_PAD, 16 << 20); }
#endif

static struct { _Atomic uint64_t *words; uint64_t n; char path[4200]; } tables[8]; static int n_tables;
#define MAX_ARGS 12
#define STACK_BYTES (32u << 20)

enum { DONE = 0, ASKED = 1, FAILED = 2 };
enum { R_UNDEF, R_NUM, R_STR, R_NULL, R_NUMS, R_BYTES };

static JSGlobalContextRef cx;
static char *stack;
static int status, inside;

static int n_args;
static struct { int kind; double num; char *str; size_t cap; const uint8_t *bytes; size_t len; } args[MAX_ARGS];
static struct { int kind; double num; char *str; size_t len, cap; } reply;

static const char *src, *src_name;
static char *err;
static size_t err_len;

/* The engine asks which stack its thread runs on once. Scripts run on a stack of our own, so that is the answer it needs. */
#ifdef __APPLE__
void kjs_stack_is(char *top, size_t n); /* stack.c */
#elif defined(__linux__)
int pthread_getattr_np(pthread_t t, pthread_attr_t *a) {
    static int (*real)(pthread_t, pthread_attr_t *);
    if (!real) real = (int (*)(pthread_t, pthread_attr_t *))dlsym(RTLD_NEXT, "pthread_getattr_np");
    int r = real(t, a);
    if (!r && inside && pthread_equal(t, pthread_self())) pthread_attr_setstack(a, stack, STACK_BYTES);
    return r;
}
#endif

#ifndef _WIN32 /* win.h */
/* Where this program lies, with every link followed. Gives the length, or 0. */
uint64_t kjs_program(char *out, size_t n) {
    char at[4200], real[PATH_MAX];
#ifdef __APPLE__
    uint32_t room = sizeof at; if (_NSGetExecutablePath(at, &room)) return 0;
#else
    strcpy(at, "/proc/self/exe");
#endif
    if (!realpath(at, real)) return 0;
    size_t k = strlen(real); if (k > n) return 0;
    memcpy(out, real, k); return k;
}
static double clock_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
#endif

static void to_utf8(int i, JSStringRef s) {
    size_t most = JSStringGetMaximumUTF8CStringSize(s);
    if (most > args[i].cap) { args[i].cap = most * 2; args[i].str = realloc(args[i].str, args[i].cap); }
    size_t n = JSStringGetUTF8CString(s, args[i].str, args[i].cap);
    args[i].len = n ? n - 1 : 0;
}
static JSStringRef from_utf8(const char *s, size_t n) {
    static JSChar *wide; static size_t cap;
    if (n + 1 > cap) { cap = (n + 1) * 2; wide = realloc(wide, cap * sizeof *wide); }
    size_t k = 0;
    for (size_t i = 0; i < n;) {
        uint32_t c = (uint8_t)s[i++];
        int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
        if (more) { c &= 0x3f >> more; while (more-- && i < n) c = c << 6 | ((uint8_t)s[i++] & 0x3f); }
        if (c > 0xffff) { c -= 0x10000; wide[k++] = 0xd800 | c >> 10; wide[k++] = 0xdc00 | (c & 0x3ff); } else wide[k++] = c;
    }
    return JSStringCreateWithCharacters(wide, k);
}
static void drop(void *p, void *q) { (void)q; free(p); }

static int timed; static double op_time[128]; static long op_count[128];
static JSValueRef host_call(JSContextRef c, JSObjectRef f, JSObjectRef self, size_t argc, const JSValueRef argv[], JSValueRef *bad) {
    (void)f; (void)self;
    /* Objects become words first, through their own `toString`, which may ask something itself. Only then are the arguments written down. */
    JSValueRef v[MAX_ARGS]; int n = argc > MAX_ARGS ? MAX_ARGS : argc;
    for (int i = 0; i < n; i++) {
        v[i] = argv[i]; if (!JSValueIsObject(c, v[i]) || JSValueGetTypedArrayType(c, v[i], bad) < kJSTypedArrayTypeArrayBuffer) continue;
        JSStringRef s = JSValueToStringCopy(c, v[i], bad); if (!s) return JSValueMakeUndefined(c);
        v[i] = JSValueMakeString(c, s); JSStringRelease(s);
    }
    n_args = n;
    for (int i = 0; i < n; i++) {
        args[i].bytes = NULL; args[i].len = 0; args[i].num = 0;
        switch (JSValueGetType(c, v[i])) {
        case kJSTypeNumber: case kJSTypeBoolean: args[i].kind = R_NUM; args[i].num = JSValueToNumber(c, v[i], bad); break;
        case kJSTypeUndefined: args[i].kind = R_UNDEF; break;
        case kJSTypeNull: args[i].kind = R_NULL; break;
        case kJSTypeObject: {
            JSObjectRef o = (JSObjectRef)v[i];
            uint8_t *p = JSObjectGetTypedArrayBytesPtr(c, o, bad);
            args[i].kind = R_BYTES; args[i].bytes = p ? p + JSObjectGetTypedArrayByteOffset(c, o, bad) : NULL; args[i].len = p ? JSObjectGetTypedArrayByteLength(c, o, bad) : 0;
            break; }
        default: {
            JSStringRef s = JSValueToStringCopy(c, v[i], bad);
            if (!s) return JSValueMakeUndefined(c);
            args[i].kind = R_STR; to_utf8(i, s); JSStringRelease(s); }
        }
    }
    reply.kind = R_UNDEF;
    status = ASKED;
    int op = timed && n_args && args[0].num >= 0 && args[0].num < 128 ? args[0].num : -1; double from = op < 0 ? 0 : clock_now();
    to_host();
    if (op >= 0) { op_time[op] += clock_now() - from; op_count[op]++; }
    switch (reply.kind) {
    case R_NUM: return JSValueMakeNumber(c, reply.num);
    case R_STR: { JSStringRef s = from_utf8(reply.str, reply.len); JSValueRef v = JSValueMakeString(c, s); JSStringRelease(s); return v; }
    case R_NULL: return JSValueMakeNull(c);
    case R_BYTES: { char *p = malloc(reply.len ? reply.len : 1); memcpy(p, reply.str, reply.len); return JSObjectMakeArrayBufferWithBytesNoCopy(c, p, reply.len, drop, NULL, bad); }
    case R_NUMS: {
        size_t n = reply.len / 8; const double *d = (const double *)reply.str;
        JSValueRef few[64], *v = n > 64 ? malloc(n * sizeof *v) : few;
        for (size_t i = 0; i < n; i++) v[i] = JSValueMakeNumber(c, d[i]);
        JSObjectRef a = JSObjectMakeArray(c, n, v, bad);
        if (v != few) free(v);
        return a; }
    }
    return JSValueMakeUndefined(c);
}

/* A classic script: its top-level let and const stay visible to later scripts, which eval cannot do. */
static JSValueRef run_call(JSContextRef c, JSObjectRef f, JSObjectRef self, size_t argc, const JSValueRef argv[], JSValueRef *bad) {
    (void)f; (void)self;
    if (argc < 2) return JSValueMakeUndefined(c);
    JSStringRef code = JSValueToStringCopy(c, argv[0], bad), url = code ? JSValueToStringCopy(c, argv[1], bad) : NULL;
    JSValueRef v = url ? JSEvaluateScript(c, code, NULL, url, 1, bad) : NULL;
    if (code) JSStringRelease(code);
    if (url) JSStringRelease(url);
    return v ? v : JSValueMakeUndefined(c);
}

static void name_in(JSContextRef c, const char *k, JSObjectRef v) { JSStringRef s = JSStringCreateWithUTF8CString(k); JSObjectSetProperty(c, JSContextGetGlobalObject(c), s, v, kJSPropertyAttributeDontEnum, NULL); JSStringRelease(s); }
/* A second global object with classes of its own, for a worker: [its global object, a function that runs a script there]. */
static JSValueRef realm_call(JSContextRef c, JSObjectRef f, JSObjectRef self, size_t argc, const JSValueRef argv[], JSValueRef *bad) {
    (void)f; (void)self; (void)argc; (void)argv;
    JSGlobalContextRef n = JSGlobalContextCreateInGroup(JSContextGetGroup(c), NULL);
    JSStringRef s = JSStringCreateWithUTF8CString("run"); JSObjectRef run = JSObjectMakeFunctionWithCallback(n, s, run_call); JSStringRelease(s);
    name_in(n, "__run", run);
    JSValueRef v[2] = { JSContextGetGlobalObject(n), run };
    return JSObjectMakeArray(c, 2, v, bad);
}

static char *plain(JSValueRef v) {
    JSStringRef s = JSValueToStringCopy(cx, v, NULL);
    if (!s) return strdup("?");
    size_t n = JSStringGetMaximumUTF8CStringSize(s); char *p = malloc(n); JSStringGetUTF8CString(s, p, n); JSStringRelease(s); return p;
}
static void set_name(const char *k, JSObjectRef v) { JSStringRef s = JSStringCreateWithUTF8CString(k); JSObjectSetProperty(cx, JSContextGetGlobalObject(cx), s, v, kJSPropertyAttributeDontEnum, NULL); JSStringRelease(s); }

/* BM_SAMPLES=<file>: where scripts spend their time, as JavaScriptCore samples it. For work on this program only. */
static JSValueRef put_samples(JSContextRef c, JSObjectRef f0, JSObjectRef self, size_t argc, const JSValueRef argv[], JSValueRef *bad) {
    (void)f0; (void)self; (void)argc; (void)argv; (void)bad;
    JSStringRef (*take)(JSContextGroupRef) = (void *)dlsym(RTLD_DEFAULT, "JSContextGroupTakeSamplesFromSamplingProfiler"); JSStringRef s = take ? take(JSContextGetGroup(cx)) : NULL; if (!s) return JSValueMakeUndefined(c);
    size_t n = JSStringGetMaximumUTF8CStringSize(s); char *p = malloc(n); n = JSStringGetUTF8CString(s, p, n); FILE *f = fopen(getenv("BM_SAMPLES"), "w"); if (f) { fwrite(p, 1, n ? n - 1 : 0, f); fclose(f); }
    return JSValueMakeUndefined(c);
}
static void last_samples(void);
#ifndef _WIN32
/* The number behind a word in a small file of the system, or the one it begins with. -1 when there is none. */
static int64_t number_in(const char *dir, const char *name, const char *word) {
    char path[4400], text[16384]; snprintf(path, sizeof path, "%s/%s", dir, name);
    int f = open(path, O_RDONLY | O_CLOEXEC); if (f < 0) return -1;
    ssize_t n = read(f, text, sizeof text - 1); close(f); if (n <= 0) return -1;
    text[n] = 0; char *at = word ? strstr(text, word) : text; if (!at) return -1;
    if (word) at += strlen(word);
    while (*at == ' ' || *at == ':' || *at == '\t') at++;
    return *at >= '0' && *at <= '9' ? strtoll(at, NULL, 10) : -1;
}
/* Whether the system counts all memory that a process sets aside, also what it never uses: with vm.overcommit_memory=2 for all processes together, with `ulimit -v` for each. */
static int counts_all(void) { struct rlimit r; return number_in("/proc/sys/vm", "overcommit_memory", NULL) == 2 || (!getrlimit(RLIMIT_AS, &r) && r.rlim_cur != RLIM_INFINITY); }
#endif
/* The last and dearest compiler only for what runs ten times longer than usual. For a film it cost more than it saved: 20 to 30 % of all seeking. A loop over many pixels still gets it.
   JavaScriptCore reads this once, at the first string made, so it is set before anything else runs. */
__attribute__((constructor)) static void settings(void) {
    setenv("JSC_thresholdForFTLOptimizeAfterWarmUp", "1000000", 0); setenv("JSC_thresholdForFTLOptimizeSoon", "100000", 0);
    /* Its helper threads get in the way of the other drawing processes, and a process with threads cannot split. */
    setenv("JSC_useConcurrentJIT", "0", 0); setenv("JSC_useConcurrentGC", "0", 0); setenv("JSC_numberOfGCMarkers", "1", 0);
    /* It sets 5 GB aside for compiled code and the shapes of objects, and a film uses some MB of that. Where all of it counts, a render with many processes is refused memory at any moment.
       Below 256 MB it keeps compiled code in another way, and on arm64 that ends it at the first function it compiles. */
    if (counts_all()) { setenv("JSC_jitMemoryReservationSize", "268435456", 0); setenv("JSC_structureHeapSizeInKB", "262144", 0); }
}

#ifndef _WIN32 /* win.h */
/* A process that has opened a page splits into `n` copies of itself, which share its memory until they write to it. Gives the number of
   the copy, from 1 on, or 0 in the process that was there before. When something in it does not survive that, `anew` makes each copy
   start the program again, with the words `--seat <number>` in place of `--crew <n>`. */
static pid_t copies[256]; static int n_copies;
static void begin_anew(int seat) {
    static char number[16], self[PATH_MAX + 1]; static char *list[8192]; int n = 0, crew = 0;
#ifdef __APPLE__
    char **words = *_NSGetArgv();
#else
    static char text[1 << 20], *words[8192]; int k = 0;
    FILE *f = fopen("/proc/self/cmdline", "r"); size_t size = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f) fclose(f);
    for (char *w = text; w < text + size && k < 8191; w += strlen(w) + 1) words[k++] = w;
#endif
    snprintf(number, sizeof number, "%d", seat);
    for (int i = 0; words[i] && n < 8191; i++) {
        char *w = words[i];
        if (crew) { crew = 0; list[n++] = number; } else if (!strcmp(w, "--crew")) { crew = 1; list[n++] = "--seat"; } else if (strcmp(w, "--first")) list[n++] = w;
    }
    if (n && kjs_program(self, PATH_MAX)) execv(self, list);
}
/* Begins this program again with the same words, but so that it can split later: nothing in it starts a thread. Comes back when it already is like that. */
void kjs_alone(void) {
#ifndef __APPLE__ /* There no copy can go on by itself (`kgl_splits`), so threads are of more use. */
    if (getenv("BLOOD_THREADS")) return;
    setenv("BLOOD_THREADS", "1", 1); setenv("LP_NUM_THREADS", "0", 0); setenv("MESA_SHADER_CACHE_DISABLE", "true", 0);
    begin_anew(0);
#endif
}
#ifndef __APPLE__
/* A copy has none of the threads that libraries started, so nobody may wait for them at the end. */
static void leave_now(int how, void *x) { (void)x; fflush(NULL); _exit(how); }
#endif
int32_t kjs_split(int32_t n, int32_t anew) {
    fflush(NULL);
    for (int i = 0; i < n && n_copies < 256; i++) {
        pid_t p = fork();
        if (p == 0) { n_copies = 0; if (anew) { begin_anew(i); _exit(127); }
#ifndef __APPLE__
            on_exit(leave_now, NULL);
#endif
            return i + 1; }
        if (p < 0) return i ? 0 : -1;
        copies[n_copies++] = p;
    }
    return n_copies ? 0 : -1;
}
/* The next copy that ends: how it ended, or -1 when there are none left. Without `wait` it is -2 while all of them go on. */
int32_t kjs_gather(int32_t wait) {
    while (n_copies) {
        int how; pid_t p = waitpid(-1, &how, wait ? 0 : WNOHANG);
        if (p < 0) return -1;
        if (!p) return -2;
        for (int i = 0; i < n_copies; i++) if (copies[i] == p) { copies[i] = copies[--n_copies]; return WIFEXITED(how) ? WEXITSTATUS(how) : 128; }
    }
    return -1;
}
/* How many MiB are left until the system, or a group this process is in, runs out of memory. -1 when nobody says. Asked again at most every 50 ms. */
int64_t kjs_spare(void) {
    static double asked; static int64_t least; double now = clock_now(); if (asked && now - asked < .05) return least;
    asked = now; least = number_in("/proc", "meminfo", "MemAvailable"); if (least > 0) least >>= 10;
    if (number_in("/proc/sys/vm", "overcommit_memory", NULL) == 2) {
        int64_t left = (number_in("/proc", "meminfo", "CommitLimit") - number_in("/proc", "meminfo", "Committed_AS")) >> 10; if (left < 0) left = 0;
        if (least < 0 || left < least) least = left;
    }
    char line[4200]; FILE *f = fopen("/proc/self/cgroup", "re");
    while (f && fgets(line, sizeof line, f)) {
        int new = !strncmp(line, "0::", 3); char *at = new ? line + 3 : strstr(line, ":memory:"); if (!at) continue;
        if (!new) at += 8;
        at[strcspn(at, "\n")] = 0;
        /* The limits of the groups around it count as well. In a container the path may be the one outside, and only the last of these is there. */
        for (char *cut; ; *cut = 0) {
            size_t n = strlen(at); while (n && at[n - 1] == '/') at[--n] = 0;
            char dir[4300]; snprintf(dir, sizeof dir, "/sys/fs/cgroup%s%s", new ? "" : "/memory", at);
            int64_t max = number_in(dir, new ? "memory.max" : "memory.limit_in_bytes", NULL), used = number_in(dir, new ? "memory.current" : "memory.usage_in_bytes", NULL), idle = number_in(dir, "memory.stat", new ? "inactive_file" : "total_inactive_file");
            if (max >= 0 && max < 1LL << 50 && used >= 0) { int64_t left = (max - used + (idle > 0 ? idle : 0)) >> 20; if (left < 0) left = 0; if (least < 0 || left < least) least = left; }
            if (!(cut = strrchr(at, '/'))) break;
        }
    }
    if (f) fclose(f);
    /* BM_LESS=<MiB>: as if there were so much less, to try what happens then. */
    const char *less = getenv("BM_LESS"); if (less && least >= 0) { least -= atoll(less); if (least < 0) least = 0; }
    return least;
}
/* How many MiB a copy of this process takes from that as soon as it begins. With vm.overcommit_memory=2 it is all that this process may write to, everywhere else nothing. */
int64_t kjs_weight(void) { int64_t k = number_in("/proc/sys/vm", "overcommit_memory", NULL) == 2 ? number_in("/proc/self", "status", "VmData") : 0; return k > 0 ? k >> 10 : 0; }
/* A table that all processes of a render see at once: a word for each unit of work, nothing at first. It is a file that everybody maps.
   Where that does not work next to the film, it lies in the memory file system. Gives the number of the table, or -1. */
static int table_path(char *to, size_t size, const char *path, uint64_t len, int place) {
    if (!place) return snprintf(to, size, "%.*s", (int)len, path);
    uint64_t h = 14695981039346656037u; for (uint64_t i = 0; i < len; i++) h = (h ^ (uint8_t)path[i]) * 1099511628211u;
    return snprintf(to, size, "%s/bloodmotion-%016llx", place == 1 ? "/dev/shm" : "/tmp", (unsigned long long)h);
}
int32_t kjs_table(const char *path, uint64_t len, uint64_t n) {
    char at[4200];
    table_path(at, sizeof at, path, len, 0);
    for (int i = 0; i < n_tables; i++) if (tables[i].n == n && !strcmp(tables[i].path, at)) return i;
    if (n_tables == 8 || !n) return -1;
    for (int place = 0; place < 3; place++) {
        table_path(at, sizeof at, path, len, place);
        int f = open(at, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
        if (f < 0) continue;
        void *m = ftruncate(f, n * 8) ? MAP_FAILED : mmap(NULL, n * 8, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        close(f);
        if (m == MAP_FAILED) continue;
        tables[n_tables].words = m; tables[n_tables].n = n; table_path(tables[n_tables].path, sizeof tables[0].path, path, len, 0);
        return n_tables++;
    }
    return -1;
}
/* Takes away what lies outside the folder of the render. */
void kjs_table_gone(const char *path, uint64_t len) { char at[4200]; for (int place = 1; place < 3; place++) { table_path(at, sizeof at, path, len, place); unlink(at); } }
#endif
/* Writes `v` where nothing stood. Says whether this process was the one that did. */
int32_t kjs_claim(int32_t t, uint64_t k, uint64_t v) { uint64_t none = 0; return atomic_compare_exchange_strong(&tables[t].words[k], &none, v); }
void kjs_note(int32_t t, uint64_t k, uint64_t v) { atomic_store(&tables[t].words[k], v); }
uint64_t kjs_noted(int32_t t, uint64_t k) { return atomic_load(&tables[t].words[k]); }
#ifdef _WIN32
#include "win_split.h"
#else
static void *room_for(size_t n) { return mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0); }
#endif
static void script_main(void) {
    if (!cx) {
        cx = JSGlobalContextCreate(NULL);
        if (getenv("BM_SAMPLES")) { timed = 1; bool (*on)(JSContextGroupRef) = (void *)dlsym(RTLD_DEFAULT, "JSContextGroupEnableSamplingProfiler"); if (on && on(JSContextGetGroup(cx))) atexit(last_samples); JSStringRef s = JSStringCreateWithUTF8CString("__samples"); set_name("__samples", JSObjectMakeFunctionWithCallback(cx, s, put_samples)); JSStringRelease(s); }
        JSStringRef s = JSStringCreateWithUTF8CString("__host"); set_name("__host", JSObjectMakeFunctionWithCallback(cx, s, host_call)); set_name("__run", JSObjectMakeFunctionWithCallback(cx, s, run_call)); set_name("__realm", JSObjectMakeFunctionWithCallback(cx, s, realm_call)); JSStringRelease(s);
    }
    JSStringRef code = from_utf8(src, strlen(src)), url = JSStringCreateWithUTF8CString(src_name);
    JSValueRef bad = NULL;
    JSEvaluateScript(cx, code, NULL, url, 1, &bad);
    JSStringRelease(code); JSStringRelease(url);
    status = DONE;
    if (bad) {
        JSStringRef k = JSStringCreateWithUTF8CString("stack");
        char *m = plain(bad), *t = JSValueIsObject(cx, bad) ? plain(JSObjectGetProperty(cx, (JSObjectRef)bad, k, NULL)) : strdup("");
        JSStringRelease(k); free(err);
        err_len = strlen(m) + strlen(t) + 1; err = malloc(err_len + 1); snprintf(err, err_len + 1, "%s\n%s", m, t); free(m); free(t);
        status = FAILED;
    }
    to_host();
}

#ifdef __APPLE__
static int32_t go(void) { kjs_stack_is(stack + STACK_BYTES, STACK_BYTES); to_script(); kjs_stack_is(NULL, 0); return status; }
#else
static int32_t go(void) { inside = 1; to_script(); inside = 0; return status; }
#endif

/* A new page gets a world of its own. */
void kjs_open(void) {
    /* A thread that gives memory back now and then. It would hold locks while the process splits. */
    static int once; if (!once) { once = 1; void (*off)(void) = (void (*)(void))dlsym(RTLD_DEFAULT, "_ZN3WTF20fastDisableScavengerEv"); if (off) off(); }
    if (cx) { JSGlobalContextRelease(cx); cx = NULL; } if (!stack) stack = room_for(STACK_BYTES); }

int32_t kjs_eval(const char *s, size_t n, const char *name, size_t name_n) {
    static char *keep, keep_name[256];
    free(keep);
    keep = malloc(n + 1); memcpy(keep, s, n); keep[n] = 0;
    if (name_n > 255) name_n = 255;
    memcpy(keep_name, name, name_n); keep_name[name_n] = 0;
    src = keep; src_name = keep_name;
    fresh(stack, STACK_BYTES, script_main);
    return go();
}
int32_t kjs_resume(void) { return go(); }
static void last_samples(void) {
    for (int i = 0; i < 128; i++) if (op_count[i]) fprintf(stderr, "call %d: %ld times, %.1f ms\n", i, op_count[i], op_time[i] * 1e3);
    kjs_eval("__samples()", 11, "samples", 7); }

int32_t kjs_argc(void) { return n_args; }
int32_t kjs_arg_kind(int32_t i) { return i < n_args ? args[i].kind : R_UNDEF; }
double kjs_arg_num(int32_t i) { return i < n_args ? args[i].num : 0; }
uint64_t kjs_arg_len(int32_t i) { return i < n_args ? args[i].len : 0; }
void kjs_arg_copy(int32_t i, char *out, size_t n) {
    if (i >= n_args || n > args[i].len || !n) return;
    if (args[i].bytes) memcpy(out, args[i].bytes, n); else if (args[i].str) memcpy(out, args[i].str, n);
}
void kjs_reply_num(double v) { reply.kind = R_NUM; reply.num = v; }
void kjs_reply_null(void) { reply.kind = R_NULL; }
static void put(int kind, const void *s, size_t n) {
    if (n > reply.cap) { reply.cap = n * 2; reply.str = realloc(reply.str, reply.cap); }
    if (n) memcpy(reply.str, s, n);
    reply.len = n; reply.kind = kind;
}
void kjs_reply_str(const char *s, size_t n) { put(R_STR, s, n); }
void kjs_reply_bytes(const char *s, size_t n) { put(R_BYTES, s, n); }
void kjs_reply_nums(const double *d, size_t n) { put(R_NUMS, d, n * 8); }
uint64_t kjs_err_len(void) { return err ? err_len : 0; }
void kjs_err_copy(char *out, size_t n) { if (err && n <= err_len) memcpy(out, err, n); }
