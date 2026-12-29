// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#else
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#endif

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include "BatteryTemperature.h"
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <sys/sysctl.h>
#else
#include <glob.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <poll.h>
#include <sys/ioctl.h>
#endif

#include "FrameTraceAnalyze.h"

static double now_sec(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

#ifndef __APPLE__
static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ULL + (uint64_t)t.tv_nsec;
}
#endif

static void sleep_ms_exact(unsigned ms) {
    struct timespec ts = {(time_t)(ms / 1000u), (long)((ms % 1000u) * 1000000UL)};
    while (nanosleep(&ts, &ts) && errno == EINTR) {}
}

/* ---- Portable reusable pthread barrier (macOS lacks pthread_barrier_t) ---- */
typedef struct ErhaiBarrier {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    unsigned target, arrived, gen;
} ErhaiBarrier;

static void barrier_init(ErhaiBarrier *b, unsigned n) {
    pthread_mutex_init(&b->mu, NULL);
    pthread_cond_init(&b->cv, NULL);
    b->target = n;
    b->arrived = 0;
    b->gen = 0;
}

static void barrier_wait(ErhaiBarrier *b) {
    pthread_mutex_lock(&b->mu);
    unsigned g = b->gen;
    if (++b->arrived == b->target) {
        b->arrived = 0;
        ++b->gen;
        pthread_cond_broadcast(&b->cv);
    } else {
        while (b->gen == g) pthread_cond_wait(&b->cv, &b->mu);
    }
    pthread_mutex_unlock(&b->mu);
}

static void barrier_destroy(ErhaiBarrier *b) {
    pthread_mutex_destroy(&b->mu);
    pthread_cond_destroy(&b->cv);
}

/* ---- 1. CPU microbenchmark (unchanged output contract) ---- */
static pthread_mutex_t cpu_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cpu_cond = PTHREAD_COND_INITIALIZER;
static unsigned cpu_ready;
static int cpu_go;
static double cpu_deadline;

struct cpu_worker {
    uint64_t blocks, checksum;
};

static void *cpu_work(void *arg) {
    struct cpu_worker *w = (struct cpu_worker *)arg;
    pthread_mutex_lock(&cpu_lock);
    ++cpu_ready;
    pthread_cond_broadcast(&cpu_cond);
    while (!cpu_go) pthread_cond_wait(&cpu_cond, &cpu_lock);
    pthread_mutex_unlock(&cpu_lock);
    uint64_t x = 0x9e3779b97f4a7c15ULL;
    do {
        for (unsigned i = 0; i < 65536; ++i) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            x *= 2685821657736338717ULL;
        }
        ++w->blocks;
    } while (now_sec() < cpu_deadline);
    w->checksum = x;
    return NULL;
}

static int cmd_cpu(unsigned n, double seconds) {
    pthread_t *threads = (pthread_t *)calloc(n, sizeof(*threads));
    struct cpu_worker *workers = (struct cpu_worker *)calloc(n, sizeof(*workers));
    if (!threads || !workers) {
        free(threads);
        free(workers);
        return 1;
    }
    cpu_ready = 0;
    cpu_go = 0;
    for (unsigned i = 0; i < n; ++i)
        if (pthread_create(&threads[i], NULL, cpu_work, &workers[i])) exit(1);
    pthread_mutex_lock(&cpu_lock);
    while (cpu_ready < n) pthread_cond_wait(&cpu_cond, &cpu_lock);
    double start = now_sec();
    cpu_deadline = start + seconds;
    cpu_go = 1;
    pthread_cond_broadcast(&cpu_cond);
    pthread_mutex_unlock(&cpu_lock);
    uint64_t blocks = 0, checksum = 0;
    for (unsigned i = 0; i < n; ++i) {
        pthread_join(threads[i], NULL);
        blocks += workers[i].blocks;
        checksum ^= workers[i].checksum;
    }
    double elapsed = now_sec() - start;
    printf("threads=%u seconds=%.6f score_Miterations_s=%.6f checksum=%016llx\n",
           n, elapsed, (double)blocks * 65536.0 / elapsed / 1e6, (unsigned long long)checksum);
    free(threads);
    free(workers);
    return 0;
}

/* ---- Platform IORegistry helpers (macOS) ---- */
#ifdef __APPLE__
static int ioreg_num(const char *service, const char *key, int64_t *value) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(service));
    if (!s) return 1;
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFTypeRef p = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
    int ok = p && CFGetTypeID(p) == CFNumberGetTypeID() && CFNumberGetValue((CFNumberRef)p, kCFNumberSInt64Type, value);
    if (p) CFRelease(p);
    CFRelease(k);
    IOObjectRelease(s);
    return !ok;
}

static int ioreg_u64(const char *service, const char *key, uint64_t *value) {
    int64_t v = 0;
    if (ioreg_num(service, key, &v)) return 1;
    *value = (uint64_t)v;
    return 0;
}

static int ioreg_str(const char *service, const char *key, char *buf, size_t len) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(service));
    if (!s) return 1;
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFTypeRef p = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
    int ok = p && CFGetTypeID(p) == CFStringGetTypeID() &&
             CFStringGetCString((CFStringRef)p, buf, (CFIndex)len, kCFStringEncodingUTF8);
    if (p) CFRelease(p);
    CFRelease(k);
    IOObjectRelease(s);
    return !ok;
}

static size_t ioreg_u32_data(const char *service, const char *key, uint32_t *out, size_t max_n) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(service));
    if (!s) return 0;
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFTypeRef p = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
    size_t n = 0;
    if (p && CFGetTypeID(p) == CFDataGetTypeID()) {
        size_t bytes = (size_t)CFDataGetLength((CFDataRef)p);
        n = bytes / sizeof(uint32_t);
        if (n > max_n) n = max_n;
        if (n) memcpy(out, CFDataGetBytePtr((CFDataRef)p), n * sizeof(uint32_t));
    }
    if (p) CFRelease(p);
    CFRelease(k);
    IOObjectRelease(s);
    return n;
}

static size_t ioreg_u64_array(const char *service, const char *key, uint64_t *out, size_t max_n) {
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(service));
    if (!s) return 0;
    CFStringRef k = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    CFTypeRef p = IORegistryEntryCreateCFProperty(s, k, NULL, 0);
    size_t n = 0;
    if (p && CFGetTypeID(p) == CFArrayGetTypeID()) {
        CFIndex cnt = CFArrayGetCount((CFArrayRef)p);
        for (CFIndex i = 0; i < cnt && n < max_n; ++i) {
            CFTypeRef item = CFArrayGetValueAtIndex((CFArrayRef)p, i);
            int64_t v = 0;
            if (item && CFGetTypeID(item) == CFNumberGetTypeID() &&
                CFNumberGetValue((CFNumberRef)item, kCFNumberSInt64Type, &v)) {
                out[n++] = (uint64_t)v;
            }
        }
    }
    if (p) CFRelease(p);
    CFRelease(k);
    IOObjectRelease(s);
    return n;
}

static int sysctl_set_int(const char *name, int val) {
    return sysctlbyname(name, NULL, NULL, &val, sizeof(val));
}

static int sysctl_read_blob(const char *name, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0;
    size_t sz = 0;
    if (sysctlbyname(name, NULL, &sz, NULL, 0) != 0 || sz == 0) return -1;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) return -1;
    size_t got = sz;
    if (sysctlbyname(name, buf, &got, NULL, 0) != 0) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = got;
    return 0;
}
#endif

/* ---- 2. Frequency & frames (existing subcommands) ---- */
static int cmd_frequency(void) {
#ifdef __APPLE__
    int error = 0;
    for (unsigned i = 0; i < 2; ++i) {
        char key[48];
        uint64_t khz = 0;
        snprintf(key, sizeof(key), "cpu%u-current-khz", i);
        if (ioreg_u64("Sm8750Thermal", key, &khz)) {
            fprintf(stderr, "%s unavailable\n", key);
            error = 1;
        } else {
            printf("domain=%u scmi_khz=%llu\n", i, (unsigned long long)khz);
        }
    }
    return error;
#else
    glob_t paths = {0};
    int error = glob("/sys/devices/system/cpu/cpufreq/policy*/scaling_cur_freq", 0, NULL, &paths);
    for (size_t i = 0; !error && i < paths.gl_pathc; ++i) {
        FILE *f = fopen(paths.gl_pathv[i], "r");
        unsigned long khz = 0;
        if (!f) { error = 1; break; }
        if (fscanf(f, "%lu", &khz) == 1) printf("%s=%lu kHz\n", paths.gl_pathv[i], khz);
        else error = 1;
        fclose(f);
    }
    globfree(&paths);
    return !!error;
#endif
}

#ifdef __APPLE__
/* The panel's frames: the display on the USB-C port is a second NativeGopDisplay, told apart by its role. */
static int panel_frames(uint64_t *value) {
    io_iterator_t it = 0;
    int missing = 1;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("NativeGopDisplay"), &it)) return 1;
    for (io_service_t s; (s = IOIteratorNext(it)); IOObjectRelease(s)) {
        CFTypeRef role = IORegistryEntryCreateCFProperty(s, CFSTR("NativeGopDisplayRole"), NULL, 0);
        CFTypeRef n = role ? NULL : IORegistryEntryCreateCFProperty(s, CFSTR("frames-shown"), NULL, 0);
        if (n) missing = !CFNumberGetValue((CFNumberRef)n, kCFNumberSInt64Type, value);
        if (n) CFRelease(n);
        if (role) CFRelease(role);
    }
    IOObjectRelease(it);
    return missing;
}
#endif

static int cmd_frames(double seconds) {
#ifdef __APPLE__
    uint64_t first = 0, last = 0;
    if (panel_frames(&first)) {
        fprintf(stderr, "NativeGopDisplay frames-shown unavailable; integrate the counter patch\n");
        return 1;
    }
    double start = now_sec();
    struct timespec delay = {(time_t)seconds, (long)((seconds - (time_t)seconds) * 1e9)};
    while (nanosleep(&delay, &delay) && errno == EINTR) {}
    if (panel_frames(&last) || last < first) return 1;
    double elapsed = now_sec() - start;
    printf("shown=%llu elapsed=%.6f driver_fps=%.3f\n",
           (unsigned long long)(last - first), elapsed, (double)(last - first) / elapsed);
    return 0;
#else
    (void)seconds;
    puts("DRM scan timing: sudo trace-cmd record -e drm:drm_vblank_event -e drm:drm_vblank_event_delivered sleep 10");
    puts("sudo trace-cmd report; group by CRTC and count distinct vblank sequences. Vblank is refresh cadence, NOT new-frame FPS.");
    puts("For new-frame FPS, count drm_vblank_event_delivered for the compositor CRTC over the same interaction interval; verify compositor page-flip events are enabled.");
    return 0;
#endif
}

/* ---- 3. Wakeup latency (cyclictest-style, idle or under CPU stress) ---- */
static _Atomic int stress_stop;
static _Atomic unsigned stress_running;

static void *stress_worker(void *arg) {
    uint64_t *sink = (uint64_t *)arg;
    uint64_t x = 0x517cc1b727220a95ULL ^ (uint64_t)(uintptr_t)arg;
    atomic_fetch_add(&stress_running, 1);
    while (!atomic_load_explicit(&stress_stop, memory_order_relaxed)) {
        for (unsigned i = 0; i < 4096; ++i) {
            x ^= x >> 12;
            x ^= x << 25;
            x ^= x >> 27;
            x *= 2685821657736338717ULL;
        }
    }
    *sink = x;
    return NULL;
}

static int cmd_wakeup(double seconds, unsigned interval_us, unsigned stress_threads) {
    size_t max_samples = (size_t)((seconds * 1e6) / (double)interval_us) + 64;
    double *samples = (double *)malloc(max_samples * sizeof(double));
    if (!samples) return 1;

    pthread_t *st = NULL;
    uint64_t *sinks = NULL;
    atomic_store(&stress_stop, 0);
    atomic_store(&stress_running, 0);
    if (stress_threads > 0) {
        st = (pthread_t *)calloc(stress_threads, sizeof(*st));
        sinks = (uint64_t *)calloc(stress_threads, sizeof(*sinks));
        if (!st || !sinks) {
            free(samples); free(st); free(sinks);
            return 1;
        }
        for (unsigned i = 0; i < stress_threads; ++i) {
            if (pthread_create(&st[i], NULL, stress_worker, &sinks[i])) {
                atomic_store(&stress_stop, 1);
                for (unsigned j = 0; j < i; ++j) pthread_join(st[j], NULL);
                free(samples); free(st); free(sinks);
                return 1;
            }
        }
        while (atomic_load(&stress_running) < stress_threads) sleep_ms_exact(1);
    }

    size_t count = 0;
    uint64_t over_1ms = 0, over_5ms = 0;
    uint64_t interval_ns = (uint64_t)interval_us * 1000ULL;

#ifdef __APPLE__
    mach_timebase_info_data_t tb = {1, 1};
    mach_timebase_info(&tb);
    uint64_t step_ticks = (uint64_t)(((double)interval_ns * (double)tb.denom) / (double)tb.numer);
    if (step_ticks == 0) step_ticks = 1;
    uint64_t start_ticks = mach_absolute_time();
    uint64_t end_ticks = start_ticks + (uint64_t)((seconds * 1e9 * (double)tb.denom) / (double)tb.numer);
    uint64_t next_ticks = start_ticks + step_ticks;
    while (count < max_samples) {
        mach_wait_until(next_ticks);
        uint64_t actual = mach_absolute_time();
        uint64_t late_ticks = actual > next_ticks ? actual - next_ticks : 0;
        double late_us = ((double)late_ticks * (double)tb.numer) / ((double)tb.denom * 1e3);
        samples[count++] = late_us;
        if (late_us > 1000.0) ++over_1ms;
        if (late_us > 5000.0) ++over_5ms;
        if (actual >= end_ticks) break;
        next_ticks += step_ticks;
        if (next_ticks <= actual) next_ticks = actual + step_ticks;
    }
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t start_n = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    uint64_t end_n = start_n + (uint64_t)(seconds * 1e9);
    uint64_t next_n = start_n + interval_ns;
    while (count < max_samples) {
        struct timespec target = {(time_t)(next_n / 1000000000ULL), (long)(next_n % 1000000000ULL)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target, NULL) == EINTR) {}
        uint64_t actual = now_ns();
        uint64_t late_ns = actual > next_n ? actual - next_n : 0;
        double late_us = (double)late_ns / 1e3;
        samples[count++] = late_us;
        if (late_us > 1000.0) ++over_1ms;
        if (late_us > 5000.0) ++over_5ms;
        if (actual >= end_n) break;
        next_n += interval_ns;
        if (next_n <= actual) next_n = actual + interval_ns;
    }
#endif

    uint64_t checksum = 0;
    if (stress_threads > 0) {
        atomic_store(&stress_stop, 1);
        for (unsigned i = 0; i < stress_threads; ++i) {
            pthread_join(st[i], NULL);
            checksum ^= sinks[i];
        }
    }

    ErhaiDist d;
    erhaiComputeDist(samples, count, &d);
    printf("samples=%zu interval_us=%u stress_threads=%u min_us=%.2f p50_us=%.2f p95_us=%.2f p99_us=%.2f max_us=%.2f mean_us=%.2f over_1ms=%llu over_5ms=%llu checksum=%016llx\n",
           d.n, interval_us, stress_threads, d.min_v, d.p50, d.p95, d.p99, d.max_v, d.mean,
           (unsigned long long)over_1ms, (unsigned long long)over_5ms, (unsigned long long)checksum);
    free(samples);
    free(st);
    free(sinks);
    return d.n ? 0 : 1;
}

/* ---- 4. Memory bandwidth (McCalpin STREAM: Copy, Scale, Add, Triad) ---- */
typedef struct StreamCtx {
    double *a, *b, *c;
    size_t n;
    unsigned threads, iters;
    double scalar;
    ErhaiBarrier bar;
    double *t_copy, *t_scale, *t_add, *t_triad;
} StreamCtx;

typedef struct StreamWorkerArg {
    StreamCtx *ctx;
    unsigned tid;
    double checksum;
} StreamWorkerArg;

static void *stream_worker(void *arg) {
    StreamWorkerArg *w = (StreamWorkerArg *)arg;
    StreamCtx *ctx = w->ctx;
    size_t chunk = ctx->n / ctx->threads;
    size_t lo = (size_t)w->tid * chunk;
    size_t hi = (w->tid + 1 == ctx->threads) ? ctx->n : lo + chunk;
    double *restrict a = ctx->a;
    double *restrict b = ctx->b;
    double *restrict c = ctx->c;
    double s = ctx->scalar;

    /* First-touch initialization across threads */
    for (size_t i = lo; i < hi; ++i) {
        a[i] = 1.0;
        b[i] = 2.0;
        c[i] = 0.0;
    }

    for (unsigned k = 0; k < ctx->iters; ++k) {
        double t0 = 0.0;

        barrier_wait(&ctx->bar);
        if (w->tid == 0) t0 = now_sec();
        for (size_t i = lo; i < hi; ++i) c[i] = a[i];
        barrier_wait(&ctx->bar);
        if (w->tid == 0) ctx->t_copy[k] = now_sec() - t0;

        barrier_wait(&ctx->bar);
        if (w->tid == 0) t0 = now_sec();
        for (size_t i = lo; i < hi; ++i) b[i] = s * c[i];
        barrier_wait(&ctx->bar);
        if (w->tid == 0) ctx->t_scale[k] = now_sec() - t0;

        barrier_wait(&ctx->bar);
        if (w->tid == 0) t0 = now_sec();
        for (size_t i = lo; i < hi; ++i) c[i] = a[i] + b[i];
        barrier_wait(&ctx->bar);
        if (w->tid == 0) ctx->t_add[k] = now_sec() - t0;

        barrier_wait(&ctx->bar);
        if (w->tid == 0) t0 = now_sec();
        for (size_t i = lo; i < hi; ++i) a[i] = b[i] + s * c[i];
        barrier_wait(&ctx->bar);
        if (w->tid == 0) ctx->t_triad[k] = now_sec() - t0;
    }
    w->checksum = (lo < hi) ? a[lo] + b[hi - 1] + c[(lo + hi) / 2] : 0.0;
    return NULL;
}

static int cmd_stream(unsigned mb, unsigned iters, unsigned threads) {
    size_t bytes = (size_t)mb * 1024ULL * 1024ULL;
    size_t n = bytes / sizeof(double);
    void *pa = NULL, *pb = NULL, *pc = NULL;
    if (posix_memalign(&pa, 64, n * sizeof(double)) ||
        posix_memalign(&pb, 64, n * sizeof(double)) ||
        posix_memalign(&pc, 64, n * sizeof(double))) {
        free(pa); free(pb); free(pc);
        fprintf(stderr, "stream: allocation of 3x%u MiB failed\n", mb);
        return 1;
    }
    StreamCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.a = (double *)pa;
    ctx.b = (double *)pb;
    ctx.c = (double *)pc;
    ctx.n = n;
    ctx.threads = threads;
    ctx.iters = iters;
    ctx.scalar = 3.0;
    ctx.t_copy = (double *)calloc(iters, sizeof(double));
    ctx.t_scale = (double *)calloc(iters, sizeof(double));
    ctx.t_add = (double *)calloc(iters, sizeof(double));
    ctx.t_triad = (double *)calloc(iters, sizeof(double));
    pthread_t *th = (pthread_t *)calloc(threads, sizeof(*th));
    StreamWorkerArg *wa = (StreamWorkerArg *)calloc(threads, sizeof(*wa));
    if (!ctx.t_copy || !ctx.t_scale || !ctx.t_add || !ctx.t_triad || !th || !wa) {
        free(pa); free(pb); free(pc);
        free(ctx.t_copy); free(ctx.t_scale); free(ctx.t_add); free(ctx.t_triad);
        free(th); free(wa);
        return 1;
    }
    barrier_init(&ctx.bar, threads);
    for (unsigned i = 0; i < threads; ++i) {
        wa[i].ctx = &ctx;
        wa[i].tid = i;
        if (pthread_create(&th[i], NULL, stream_worker, &wa[i])) exit(1);
    }
    double csum = 0.0;
    for (unsigned i = 0; i < threads; ++i) {
        pthread_join(th[i], NULL);
        csum += wa[i].checksum;
    }
    barrier_destroy(&ctx.bar);

    /* Convert times to MB/s (1e6 B/s, standard STREAM convention: Copy/Scale 2*8B, Add/Triad 3*8B) */
    double *bw_copy = (double *)malloc(iters * sizeof(double));
    double *bw_scale = (double *)malloc(iters * sizeof(double));
    double *bw_add = (double *)malloc(iters * sizeof(double));
    double *bw_triad = (double *)malloc(iters * sizeof(double));
    double b2 = 2.0 * (double)n * (double)sizeof(double) / 1e6;
    double b3 = 3.0 * (double)n * (double)sizeof(double) / 1e6;
    for (unsigned k = 0; k < iters; ++k) {
        bw_copy[k] = ctx.t_copy[k] > 0.0 ? b2 / ctx.t_copy[k] : 0.0;
        bw_scale[k] = ctx.t_scale[k] > 0.0 ? b2 / ctx.t_scale[k] : 0.0;
        bw_add[k] = ctx.t_add[k] > 0.0 ? b3 / ctx.t_add[k] : 0.0;
        bw_triad[k] = ctx.t_triad[k] > 0.0 ? b3 / ctx.t_triad[k] : 0.0;
    }
    /* Discard iteration 0 (warm-up) when iters > 1 */
    size_t skip = iters > 1 ? 1 : 0;
    ErhaiDist dc, ds, da, dt;
    erhaiComputeDist(bw_copy + skip, iters - skip, &dc);
    erhaiComputeDist(bw_scale + skip, iters - skip, &ds);
    erhaiComputeDist(bw_add + skip, iters - skip, &da);
    erhaiComputeDist(bw_triad + skip, iters - skip, &dt);

    printf("threads=%u array_mb=%u iters=%u copy_mbs=%.2f scale_mbs=%.2f add_mbs=%.2f triad_mbs=%.2f "
           "copy_best_mbs=%.2f scale_best_mbs=%.2f add_best_mbs=%.2f triad_best_mbs=%.2f checksum=%.3e\n",
           threads, mb, iters, dc.p50, ds.p50, da.p50, dt.p50,
           dc.max_v, ds.max_v, da.max_v, dt.max_v, csum);

    free(bw_copy); free(bw_scale); free(bw_add); free(bw_triad);
    free(ctx.t_copy); free(ctx.t_scale); free(ctx.t_add); free(ctx.t_triad);
    free(th); free(wa);
    free(pa); free(pb); free(pc);
    return 0;
}

/* ---- 5. Storage sequential & 4K random I/O (safe temp file in caller's dir) ---- */
static uint64_t xorshift64(uint64_t *s) {
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * 2685821657736338717ULL;
}

static int write_all_at(int fd, const uint8_t *buf, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pwrite(fd, buf + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int read_all_at(int fd, uint8_t *buf, size_t len, off_t off) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, buf + done, len - done, off + (off_t)done);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int cmd_storage(const char *dir, unsigned mb, unsigned rand_ops) {
    char path[512];
    int plen = snprintf(path, sizeof(path), "%s/erhai-bench-io.%ld.bin", dir, (long)getpid());
    if (plen <= 0 || (size_t)plen >= sizeof(path)) {
        fprintf(stderr, "storage: path too long\n");
        return 2;
    }
    const size_t seq_blk = 1024ULL * 1024ULL;
    const size_t rnd_blk = 4096ULL;
    void *pbuf = NULL;
    if (posix_memalign(&pbuf, 4096, seq_blk)) {
        fprintf(stderr, "storage: aligned alloc failed\n");
        return 1;
    }
    uint8_t *buf = (uint8_t *)pbuf;
    uint64_t seed = 0x123456789abcdef0ULL;
    for (size_t i = 0; i < seq_blk; i += 8) {
        uint64_t v = xorshift64(&seed);
        memcpy(buf + i, &v, 8);
    }

    int direct = 0;
    int fd = -1;
#ifdef __APPLE__
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0 && fcntl(fd, F_NOCACHE, 1) == 0) direct = 1;
#else
    fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_DIRECT, 0600);
    if (fd >= 0) {
        direct = 1;
    } else {
        fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    }
#endif
    if (fd < 0) {
        fprintf(stderr, "storage: open %s failed: %s\n", path, strerror(errno));
        free(buf);
        return 1;
    }

    uint64_t total_bytes = (uint64_t)mb * seq_blk;
    uint64_t blocks_4k = total_bytes / rnd_blk;
    int rc = 0;

    /* 1. Sequential write */
    double t0 = now_sec();
    for (unsigned i = 0; i < mb; ++i) {
        buf[0] = (uint8_t)i;
        if (write_all_at(fd, buf, seq_blk, (off_t)((uint64_t)i * seq_blk)) != 0) {
            fprintf(stderr, "storage: seq write failed: %s\n", strerror(errno));
            rc = 1;
            goto done;
        }
    }
    if (fsync(fd) != 0) {
        fprintf(stderr, "storage: seq fsync failed: %s\n", strerror(errno));
        rc = 1;
        goto done;
    }
    double seq_w_s = now_sec() - t0;
#ifndef __APPLE__
    if (!direct) (void)posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
#endif

    /* 2. Sequential read */
    uint64_t csum = 0;
    t0 = now_sec();
    for (unsigned i = 0; i < mb; ++i) {
        if (read_all_at(fd, buf, seq_blk, (off_t)((uint64_t)i * seq_blk)) != 0) {
            fprintf(stderr, "storage: seq read failed: %s\n", strerror(errno));
            rc = 1;
            goto done;
        }
        csum ^= buf[0] ^ ((uint64_t)buf[seq_blk - 1] << 8);
    }
    double seq_r_s = now_sec() - t0;

    /* 3. Random 4K read */
    uint64_t rng = 0xdeadbeefcafebabeULL;
    t0 = now_sec();
    for (unsigned i = 0; i < rand_ops; ++i) {
        uint64_t blk = xorshift64(&rng) % blocks_4k;
        if (read_all_at(fd, buf, rnd_blk, (off_t)(blk * rnd_blk)) != 0) {
            fprintf(stderr, "storage: rand read failed: %s\n", strerror(errno));
            rc = 1;
            goto done;
        }
        csum ^= buf[0] ^ ((uint64_t)buf[rnd_blk - 1] << 16);
    }
    double rnd_r_s = now_sec() - t0;

    /* 4. Random 4K write + trailing fsync */
    rng = 0xfeedface12345678ULL;
    t0 = now_sec();
    for (unsigned i = 0; i < rand_ops; ++i) {
        uint64_t blk = xorshift64(&rng) % blocks_4k;
        buf[0] = (uint8_t)(i & 0xffu);
        if (write_all_at(fd, buf, rnd_blk, (off_t)(blk * rnd_blk)) != 0) {
            fprintf(stderr, "storage: rand write failed: %s\n", strerror(errno));
            rc = 1;
            goto done;
        }
    }
    if (fsync(fd) != 0) {
        fprintf(stderr, "storage: rand fsync failed: %s\n", strerror(errno));
        rc = 1;
        goto done;
    }
    double rnd_w_s = now_sec() - t0;

    double seq_mb = (double)total_bytes / 1e6;
    double rnd_mb = (double)rand_ops * (double)rnd_blk / 1e6;
    printf("mb=%u rand_ops=%u direct=%d seq_write_mbs=%.2f seq_read_mbs=%.2f "
           "rand_read_iops=%.1f rand_read_mbs=%.2f rand_write_iops=%.1f rand_write_mbs=%.2f checksum=%016llx\n",
           mb, rand_ops, direct,
           seq_mb / seq_w_s, seq_mb / seq_r_s,
           (double)rand_ops / rnd_r_s, rnd_mb / rnd_r_s,
           (double)rand_ops / rnd_w_s, rnd_mb / rnd_w_s,
           (unsigned long long)csum);

done:
    close(fd);
    unlink(path);
    free(buf);
    return rc;
}

/* ---- 6. Frame timeline trace (macOS live + cross-platform offline analyze) ---- */
static int read_entire_file(const char *path, uint8_t **out_buf, size_t *out_len) {
    *out_buf = NULL;
    *out_len = 0;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long sz = ftell(fp);
    if (sz < 0) { fclose(fp); return -1; }
    rewind(fp);
    uint8_t *buf = (uint8_t *)malloc(sz ? (size_t)sz : 1);
    if (!buf) { fclose(fp); return -1; }
    if (sz > 0 && fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    *out_buf = buf;
    *out_len = (size_t)sz;
    return 0;
}

#ifdef __APPLE__
static int write_entire_file(const char *path, const uint8_t *buf, size_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    int ok = (len == 0) || (fwrite(buf, 1, len, fp) == len);
    if (fclose(fp) != 0) ok = 0;
    return ok ? 0 : -1;
}
#endif

static int analyze_raw_buffers(const uint8_t *gbuf, size_t glen,
                               const uint8_t *dbuf, size_t dlen,
                               double refresh_hz) {
    ErhaiTraceHeader gh = {0}, dh = {0};
    ErhaiTraceEntry *ge = NULL, *de = NULL;
    size_t gn = 0, dn = 0;
    int gw = 0, dw = 0;
    if (gbuf && erhaiTraceDecode(gbuf, glen, &gh, &ge, &gn, &gw) != 0) {
        fprintf(stderr, "trace: invalid GPU trace buffer\n");
        return 1;
    }
    if (erhaiTraceDecode(dbuf, dlen, &dh, &de, &dn, &dw) != 0) {
        free(ge);
        fprintf(stderr, "trace: invalid display trace buffer\n");
        return 1;
    }
    uint32_t numer = dh.denom ? dh.numer : (gh.denom ? gh.numer : 1);
    uint32_t denom = dh.denom ? dh.denom : (gh.denom ? gh.denom : 1);
    ErhaiTraceSummary sum;
    int rc = erhaiTraceAnalyzeEntries(ge, gn, gw, de, dn, dw, numer, denom, refresh_hz, &sum);
    if (rc == 0) erhaiPrintTraceSummaryJson(stdout, &sum);
    free(ge);
    free(de);
    return rc ? 1 : 0;
}

static int cmd_trace(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: erhai-bench trace on|off|dump <gpu.bin> <disp.bin>|capture [seconds=10] [prefix]|analyze <gpu.bin> <disp.bin> [refresh_hz=120]\n");
        return 2;
    }
    const char *sub = argv[2];
    if (!strcmp(sub, "analyze")) {
        if (argc < 5) {
            fprintf(stderr, "Usage: erhai-bench trace analyze <gpu.bin> <disp.bin> [refresh_hz=120]\n");
            return 2;
        }
        double hz = argc > 5 ? strtod(argv[5], NULL) : 120.0;
        uint8_t *gb = NULL, *db = NULL;
        size_t gl = 0, dl = 0;
        if (strcmp(argv[3], "-") != 0 && read_entire_file(argv[3], &gb, &gl) != 0) {
            fprintf(stderr, "trace: cannot read %s: %s\n", argv[3], strerror(errno));
            return 1;
        }
        if (read_entire_file(argv[4], &db, &dl) != 0) {
            free(gb);
            fprintf(stderr, "trace: cannot read %s: %s\n", argv[4], strerror(errno));
            return 1;
        }
        int rc = analyze_raw_buffers(gb, gl, db, dl, hz);
        free(gb);
        free(db);
        return rc;
    }
#ifdef __APPLE__
    if (!strcmp(sub, "on")) {
        int r1 = sysctl_set_int("machdep.erhai_trace_gpu_on", 1);
        int r2 = sysctl_set_int("machdep.erhai_trace_display_on", 1);
        if (r1 != 0 || r2 != 0) {
            fprintf(stderr, "trace on failed (gpu=%d display=%d errno=%d); run as root on a frame-trace kernel\n",
                    r1, r2, errno);
            return 1;
        }
        return 0;
    }
    if (!strcmp(sub, "off")) {
        int r1 = sysctl_set_int("machdep.erhai_trace_gpu_on", 0);
        int r2 = sysctl_set_int("machdep.erhai_trace_display_on", 0);
        return (r1 != 0 || r2 != 0) ? 1 : 0;
    }
    if (!strcmp(sub, "dump")) {
        if (argc < 5) {
            fprintf(stderr, "Usage: erhai-bench trace dump <gpu.bin> <disp.bin>\n");
            return 2;
        }
        uint8_t *gb = NULL, *db = NULL;
        size_t gl = 0, dl = 0;
        if (sysctl_read_blob("machdep.erhai_trace_gpu", &gb, &gl) != 0 ||
            sysctl_read_blob("machdep.erhai_trace_display", &db, &dl) != 0) {
            free(gb); free(db);
            fprintf(stderr, "trace dump: sysctl read failed: %s\n", strerror(errno));
            return 1;
        }
        int rc = (write_entire_file(argv[3], gb, gl) != 0 || write_entire_file(argv[4], db, dl) != 0) ? 1 : 0;
        free(gb);
        free(db);
        return rc;
    }
    if (!strcmp(sub, "capture")) {
        double secs = argc > 3 ? strtod(argv[3], NULL) : 10.0;
        if (!(secs > 0.0 && secs <= 3600.0)) return 2;
        const char *prefix = argc > 4 ? argv[4] : NULL;
        if (sysctl_set_int("machdep.erhai_trace_gpu_on", 1) != 0 ||
            sysctl_set_int("machdep.erhai_trace_display_on", 1) != 0) {
            fprintf(stderr, "trace capture: enabling sysctls failed (%s)\n", strerror(errno));
            return 1;
        }
        struct timespec delay = {(time_t)secs, (long)((secs - (time_t)secs) * 1e9)};
        while (nanosleep(&delay, &delay) && errno == EINTR) {}
        (void)sysctl_set_int("machdep.erhai_trace_gpu_on", 0);
        (void)sysctl_set_int("machdep.erhai_trace_display_on", 0);
        uint8_t *gb = NULL, *db = NULL;
        size_t gl = 0, dl = 0;
        if (sysctl_read_blob("machdep.erhai_trace_gpu", &gb, &gl) != 0 ||
            sysctl_read_blob("machdep.erhai_trace_display", &db, &dl) != 0) {
            free(gb); free(db);
            fprintf(stderr, "trace capture: reading rings failed (%s)\n", strerror(errno));
            return 1;
        }
        if (prefix) {
            char gp[512], dp[512];
            snprintf(gp, sizeof(gp), "%s.gpu.bin", prefix);
            snprintf(dp, sizeof(dp), "%s.disp.bin", prefix);
            (void)write_entire_file(gp, gb, gl);
            (void)write_entire_file(dp, db, dl);
        }
        int rc = analyze_raw_buffers(gb, gl, db, dl, 120.0);
        free(gb);
        free(db);
        return rc;
    }
    fprintf(stderr, "trace: unknown action %s\n", sub);
    return 2;
#else
    fprintf(stderr, "trace %s: live kernel ring is macOS-only; use 'drmframes' on Linux or 'trace analyze'\n", sub);
    return 2;
#endif
}

/* ---- Linux tracefs DRM page-flip helpers (for drmframes & touchlat) ---- */
#ifndef __APPLE__
static const char *find_tracefs(void) {
    struct stat st;
    if (stat("/sys/kernel/tracing/trace_pipe", &st) == 0) return "/sys/kernel/tracing";
    if (stat("/sys/kernel/debug/tracing/trace_pipe", &st) == 0) return "/sys/kernel/debug/tracing";
    return NULL;
}

static int write_str_file(const char *path, const char *s) {
    int fd = open(path, O_WRONLY | O_TRUNC);
    if (fd < 0) return -1;
    ssize_t n = write(fd, s, strlen(s));
    int rc = (n == (ssize_t)strlen(s)) ? 0 : -1;
    close(fd);
    return rc;
}

/* Parse timestamp (seconds as double) and crtc id from a ftrace drm_vblank_event_delivered line.
 * Example: "... 12345.678901: drm_vblank_event_delivered: file=..., crtc=0, seq=999" */
static int parse_drm_flip_line(const char *line, double *ts_out, int *crtc_out) {
    const char *tag = strstr(line, "drm_vblank_event_delivered:");
    if (!tag) return 0;
    const char *colon = tag;
    while (colon > line && *colon != ':') --colon;
    if (colon <= line) return 0;
    const char *p = colon - 1;
    while (p > line && ((*p >= '0' && *p <= '9') || *p == '.')) --p;
    if (*p != ' ' && *p != '\t') return 0;
    char *end = NULL;
    double ts = strtod(p + 1, &end);
    if (!end || *end != ':') return 0;
    int crtc = -1;
    const char *cp = strstr(tag, "crtc=");
    if (cp) crtc = (int)strtol(cp + 5, NULL, 10);
    if (ts_out) *ts_out = ts;
    if (crtc_out) *crtc_out = crtc;
    return 1;
}

static int cmd_drmframes(double seconds, int want_crtc, double refresh_hz) {
    const char *tfs = find_tracefs();
    if (!tfs) {
        fprintf(stderr, "drmframes: tracefs not mounted (run as root)\n");
        return 1;
    }
    char p_clock[256], p_en[256], p_trace[256], p_pipe[256];
    snprintf(p_clock, sizeof(p_clock), "%s/trace_clock", tfs);
    snprintf(p_en, sizeof(p_en), "%s/events/drm/drm_vblank_event_delivered/enable", tfs);
    snprintf(p_trace, sizeof(p_trace), "%s/trace", tfs);
    snprintf(p_pipe, sizeof(p_pipe), "%s/trace_pipe", tfs);

    if (write_str_file(p_clock, "mono\n") != 0 ||
        write_str_file(p_trace, "") != 0 ||
        write_str_file(p_en, "1\n") != 0) {
        fprintf(stderr, "drmframes: cannot configure %s (need root & drm tracepoints)\n", tfs);
        return 1;
    }
    int fd = open(p_pipe, O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        (void)write_str_file(p_en, "0\n");
        fprintf(stderr, "drmframes: cannot open %s: %s\n", p_pipe, strerror(errno));
        return 1;
    }

    ErhaiVec flips = {0};
    double start = now_sec();
    double deadline = start + seconds;
    char buf[8192];
    size_t carry = 0;
    int chosen_crtc = want_crtc;

    while (1) {
        double rem = deadline - now_sec();
        if (rem <= 0.0) break;
        struct pollfd pfd = {fd, POLLIN, 0};
        int wait_ms = (int)(rem * 1000.0);
        if (wait_ms > 100) wait_ms = 100;
        if (wait_ms < 1) wait_ms = 1;
        int pr = poll(&pfd, 1, wait_ms);
        if (pr <= 0) continue;
        ssize_t n = read(fd, buf + carry, sizeof(buf) - 1 - carry);
        if (n <= 0) continue;
        size_t total = carry + (size_t)n;
        buf[total] = '\0';
        char *line = buf;
        char *nl = NULL;
        while ((nl = strchr(line, '\n')) != NULL) {
            *nl = '\0';
            double ts = 0.0;
            int crtc = -1;
            if (parse_drm_flip_line(line, &ts, &crtc)) {
                if (chosen_crtc < 0 && crtc >= 0) chosen_crtc = crtc;
                if (chosen_crtc < 0 || crtc == chosen_crtc) erhaiVecPush(&flips, ts);
            }
            line = nl + 1;
        }
        carry = total - (size_t)(line - buf);
        if (carry > 0 && carry < sizeof(buf) - 1) memmove(buf, line, carry);
        else carry = 0;
    }

    close(fd);
    (void)write_str_file(p_en, "0\n");

    if (refresh_hz <= 0.0) refresh_hz = 120.0;
    double thresh_ms = 2000.0 / refresh_hz;
    ErhaiVec intervals = {0};
    uint64_t long_frames = 0;
    for (size_t i = 1; i < flips.len; ++i) {
        if (flips.data[i] >= flips.data[i - 1]) {
            double dt_ms = (flips.data[i] - flips.data[i - 1]) * 1000.0;
            erhaiVecPush(&intervals, dt_ms);
            if (dt_ms > thresh_ms) ++long_frames;
        }
    }
    double dur = (flips.len >= 2 && flips.data[flips.len - 1] > flips.data[0])
                     ? (flips.data[flips.len - 1] - flips.data[0]) : seconds;
    double avg_fps = (flips.len >= 2 && dur > 0.0) ? ((double)(flips.len - 1) / dur) : 0.0;
    double long_pct = intervals.len ? (100.0 * (double)long_frames / (double)intervals.len) : 0.0;
    ErhaiDist fd_dist;
    erhaiComputeDist(intervals.data, intervals.len, &fd_dist);

    printf("{\n");
    printf("  \"crtc\": %d, \"duration_s\": %.6f, \"avg_fps\": %.3f,\n", chosen_crtc, dur, avg_fps);
    printf("  \"shown_frames\": %zu, \"long_frames\": %llu, \"long_frame_pct\": %.3f, \"long_frame_threshold_ms\": %.3f,\n",
           flips.len, (unsigned long long)long_frames, long_pct, thresh_ms);
    erhaiPrintDistJson(stdout, "frame_ms", &fd_dist, 0);
    printf("}\n");

    erhaiVecFree(&flips);
    erhaiVecFree(&intervals);
    return 0;
}
#endif

/* ---- 7. Touch-to-display latency (50 samples default, both platforms) ---- */
static int cmd_touchlat(unsigned samples, unsigned settle_ms, int x0, int y0, int dx, int pen) {
    double *lat_ms = (double *)calloc(samples, sizeof(double));
    double *sub_ms = (double *)calloc(samples, sizeof(double));
    if (!lat_ms || !sub_ms) { free(lat_ms); free(sub_ms); return 1; }
    size_t valid = 0, valid_sub = 0;

#ifdef __APPLE__
    mach_timebase_info_data_t tb = {1, 1};
    mach_timebase_info(&tb);
    for (unsigned i = 0; i < samples; ++i) {
        uint64_t played_before = 0;
        if (ioreg_u64("ErhaiTouchHID", "ErhaiTouchInjectPlayed", &played_before) != 0) {
            fprintf(stderr, "touchlat: ErhaiTouchHID inject unavailable (boot with erhai-touch-inject=1)\n");
            free(lat_ms); free(sub_ms);
            return 1;
        }
        if (sysctl_set_int("machdep.erhai_trace_display_on", 1) != 0) {
            fprintf(stderr, "touchlat: machdep.erhai_trace_display_on failed (run as root on frame-trace kernel)\n");
            free(lat_ms); free(sub_ms);
            return 1;
        }
        char script[160];
        /* Hold stationary 80 ms so the down frame settles, move horizontally over 40 ms, then lift. */
        int x1 = x0 + dx;
        const char *p = pen ? "p" : "", *press = pen ? ",8000" : "";
        snprintf(script, sizeof(script), "0:%s%d,%d%s 80:%s%d,%d%s 120:%s%d,%d%s 150:",
                 p, x0, y0, press, p, x0, y0, press, p, x1, y0, press);
        if (sysctlbyname("machdep.erhai_touch_inject", NULL, NULL, script, strlen(script)) != 0) {
            (void)sysctl_set_int("machdep.erhai_trace_display_on", 0);
            fprintf(stderr, "touchlat: machdep.erhai_touch_inject write failed: %s\n", strerror(errno));
            free(lat_ms); free(sub_ms);
            return 1;
        }
        /* Wait for ErhaiTouchHID to finish the 150 ms script. */
        uint64_t played_now = played_before;
        double wait_end = now_sec() + 2.0;
        while (now_sec() < wait_end) {
            sleep_ms_exact(5);
            if (ioreg_u64("ErhaiTouchHID", "ErhaiTouchInjectPlayed", &played_now) == 0 && played_now > played_before)
                break;
        }
        /* Allow the final frame time to latch into the display ring. */
        sleep_ms_exact(60);
        (void)sysctl_set_int("machdep.erhai_trace_display_on", 0);

        char status[256] = {0};
        uint64_t move_abs = 0;
        if (played_now > played_before &&
            ioreg_str("ErhaiTouchHID", "ErhaiTouchInjectStatus", status, sizeof(status)) == 0) {
            const char *m = strstr(status, "move_abs=");
            if (m) move_abs = strtoull(m + 9, NULL, 10);
        }
        uint8_t *dbuf = NULL;
        size_t dlen = 0;
        if (move_abs != 0 && sysctl_read_blob("machdep.erhai_trace_display", &dbuf, &dlen) == 0) {
            ErhaiTraceHeader dh = {0};
            ErhaiTraceEntry *de = NULL;
            size_t dn = 0;
            if (erhaiTraceDecode(dbuf, dlen, &dh, &de, &dn, NULL) == 0) {
                uint64_t shown_abs = 0, submit_abs = 0;
                if (erhaiTraceFindFirstShown(de, dn, move_abs, &shown_abs, &submit_abs)) {
                    lat_ms[valid++] = erhaiTicksToMs(shown_abs - move_abs, tb.numer, tb.denom);
                    if (submit_abs > move_abs)
                        sub_ms[valid_sub++] = erhaiTicksToMs(submit_abs - move_abs, tb.numer, tb.denom);
                }
                free(de);
            }
            free(dbuf);
        }
        sleep_ms_exact(settle_ms);
    }
#else
    if (pen) {
        fprintf(stderr, "touchlat: the pen is injected on macOS only\n");
        free(lat_ms); free(sub_ms);
        return 2;
    }
    const char *tfs = find_tracefs();
    if (!tfs) {
        fprintf(stderr, "touchlat: tracefs not mounted (run as root)\n");
        free(lat_ms); free(sub_ms);
        return 1;
    }
    int ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (ufd < 0) {
        fprintf(stderr, "touchlat: open /dev/uinput failed: %s\n", strerror(errno));
        free(lat_ms); free(sub_ms);
        return 1;
    }
    ioctl(ufd, UI_SET_EVBIT, EV_KEY);
    ioctl(ufd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(ufd, UI_SET_EVBIT, EV_ABS);
    ioctl(ufd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
    static const int abs_codes[] = {ABS_X, ABS_Y, ABS_MT_SLOT, ABS_MT_TRACKING_ID, ABS_MT_POSITION_X, ABS_MT_POSITION_Y};
    for (size_t k = 0; k < sizeof(abs_codes) / sizeof(abs_codes[0]); ++k) {
        ioctl(ufd, UI_SET_ABSBIT, abs_codes[k]);
        struct uinput_abs_setup aset;
        memset(&aset, 0, sizeof(aset));
        aset.code = (uint16_t)abs_codes[k];
        if (abs_codes[k] == ABS_X || abs_codes[k] == ABS_MT_POSITION_X) aset.absinfo.maximum = 3391;
        else if (abs_codes[k] == ABS_Y || abs_codes[k] == ABS_MT_POSITION_Y) aset.absinfo.maximum = 2399;
        else if (abs_codes[k] == ABS_MT_SLOT) aset.absinfo.maximum = 9;
        else aset.absinfo.maximum = 65535;
        ioctl(ufd, UI_ABS_SETUP, &aset);
    }
    struct uinput_setup uset;
    memset(&uset, 0, sizeof(uset));
    uset.id.bustype = BUS_VIRTUAL;
    uset.id.vendor = 0x1d6b;
    uset.id.product = 0xe4a1;
    snprintf(uset.name, sizeof(uset.name), "erhai-bench-touch");
    if (ioctl(ufd, UI_DEV_SETUP, &uset) < 0 || ioctl(ufd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "touchlat: uinput UI_DEV_CREATE failed: %s\n", strerror(errno));
        close(ufd);
        free(lat_ms); free(sub_ms);
        return 1;
    }
    sleep_ms_exact(250);

    char p_clock[256], p_en[256], p_trace[256], p_pipe[256];
    snprintf(p_clock, sizeof(p_clock), "%s/trace_clock", tfs);
    snprintf(p_en, sizeof(p_en), "%s/events/drm/drm_vblank_event_delivered/enable", tfs);
    snprintf(p_trace, sizeof(p_trace), "%s/trace", tfs);
    snprintf(p_pipe, sizeof(p_pipe), "%s/trace_pipe", tfs);
    if (write_str_file(p_clock, "mono\n") != 0 || write_str_file(p_trace, "") != 0 || write_str_file(p_en, "1\n") != 0) {
        fprintf(stderr, "touchlat: cannot enable drm_vblank_event_delivered\n");
        ioctl(ufd, UI_DEV_DESTROY);
        close(ufd);
        free(lat_ms); free(sub_ms);
        return 1;
    }
    int tfd = open(p_pipe, O_RDONLY | O_NONBLOCK);
    if (tfd < 0) {
        (void)write_str_file(p_en, "0\n");
        ioctl(ufd, UI_DEV_DESTROY);
        close(ufd);
        free(lat_ms); free(sub_ms);
        return 1;
    }

    #define EMIT(t_, c_, v_) do { struct input_event _ev; memset(&_ev, 0, sizeof(_ev)); _ev.type = (t_); _ev.code = (c_); _ev.value = (v_); if (write(ufd, &_ev, sizeof(_ev)) < 0) {} } while (0)
    for (unsigned i = 0; i < samples; ++i) {
        int tid = (int)(i + 1);
        /* Touch down and hold stationary 80 ms so the down frame settles */
        EMIT(EV_ABS, ABS_MT_SLOT, 0);
        EMIT(EV_ABS, ABS_MT_TRACKING_ID, tid);
        EMIT(EV_ABS, ABS_MT_POSITION_X, x0);
        EMIT(EV_ABS, ABS_MT_POSITION_Y, y0);
        EMIT(EV_KEY, BTN_TOUCH, 1);
        EMIT(EV_ABS, ABS_X, x0);
        EMIT(EV_ABS, ABS_Y, y0);
        EMIT(EV_SYN, SYN_REPORT, 0);
        sleep_ms_exact(80);

        /* Drain stale trace_pipe events before injecting the move */
        char drain[4096];
        while (read(tfd, drain, sizeof(drain)) > 0) {}

        double t_move = now_sec();
        EMIT(EV_ABS, ABS_MT_POSITION_X, x0 + dx);
        EMIT(EV_ABS, ABS_X, x0 + dx);
        EMIT(EV_SYN, SYN_REPORT, 0);

        /* Wait up to 500 ms for the first DRM page-flip delivered after t_move */
        double deadline = t_move + 0.5;
        char buf[4096];
        size_t carry = 0;
        int got = 0;
        while (!got) {
            double rem = deadline - now_sec();
            if (rem <= 0.0) break;
            struct pollfd pfd = {tfd, POLLIN, 0};
            int pr = poll(&pfd, 1, (int)(rem * 1000.0) + 1);
            if (pr <= 0) continue;
            ssize_t n = read(tfd, buf + carry, sizeof(buf) - 1 - carry);
            if (n <= 0) continue;
            size_t total = carry + (size_t)n;
            buf[total] = '\0';
            char *line = buf, *nl = NULL;
            while ((nl = strchr(line, '\n')) != NULL) {
                *nl = '\0';
                double ts = 0.0;
                if (parse_drm_flip_line(line, &ts, NULL) && ts > t_move) {
                    lat_ms[valid++] = (ts - t_move) * 1000.0;
                    got = 1;
                    break;
                }
                line = nl + 1;
            }
            carry = total - (size_t)(line - buf);
            if (carry > 0 && carry < sizeof(buf) - 1) memmove(buf, line, carry);
            else carry = 0;
        }

        /* Lift finger and settle */
        EMIT(EV_ABS, ABS_MT_TRACKING_ID, -1);
        EMIT(EV_KEY, BTN_TOUCH, 0);
        EMIT(EV_SYN, SYN_REPORT, 0);
        sleep_ms_exact(settle_ms);
    }
    #undef EMIT

    close(tfd);
    (void)write_str_file(p_en, "0\n");
    ioctl(ufd, UI_DEV_DESTROY);
    close(ufd);
#endif

    ErhaiDist dl, ds;
    erhaiComputeDist(lat_ms, valid, &dl);
    erhaiComputeDist(sub_ms, valid_sub, &ds);
    printf("valid=%zu total=%u min_ms=%.3f p50_ms=%.3f p95_ms=%.3f p99_ms=%.3f max_ms=%.3f mean_ms=%.3f submit_p50_ms=%.3f\n",
           valid, samples, dl.min_v, dl.p50, dl.p95, dl.p99, dl.max_v, dl.mean, ds.p50);
    free(lat_ms);
    free(sub_ms);
    return valid ? 0 : 1;
}

/* ---- 8. Telemetry: CPU cluster residency, GPU freq, battery current, thermal ---- */
#ifndef __APPLE__
static int read_i64_file(const char *path, int64_t *out) {
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    long long v = 0;
    int ok = fscanf(fp, "%lld", &v) == 1;
    fclose(fp);
    if (!ok) return -1;
    *out = (int64_t)v;
    return 0;
}

typedef struct LinuxStateTable {
    uint32_t khz[64];
    uint64_t ms[64];
    size_t n;
} LinuxStateTable;

static void read_linux_time_in_state(const char *path, LinuxStateTable *t) {
    memset(t, 0, sizeof(*t));
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    unsigned long f = 0;
    unsigned long long ticks = 0;
    long hz = sysconf(_SC_CLK_TCK);
    if (hz <= 0) hz = 100;
    while (t->n < 64 && fscanf(fp, "%lu %llu", &f, &ticks) == 2) {
        t->khz[t->n] = (uint32_t)f;
        t->ms[t->n] = (ticks * 1000ULL) / (uint64_t)hz;
        ++t->n;
    }
    fclose(fp);
}
#endif

static int cmd_telemetry(unsigned seconds) {
    if (seconds == 0) seconds = 1;
    double *batt_ma = (double *)calloc(seconds + 1, sizeof(double));
    double *gpu_mhz = (double *)calloc(seconds + 1, sizeof(double));
    size_t n_batt = 0, n_gpu = 0;
    int64_t start_temp_mc = 0, end_temp_mc = 0, batt_pct = -1, batt_mv = -1;

#ifdef __APPLE__
    uint32_t lv0[32] = {0}, lv1[32] = {0};
    uint64_t r0_a[32] = {0}, r1_a[32] = {0}, r0_b[32] = {0}, r1_b[32] = {0};
    size_t n0 = ioreg_u32_data("Sm8750Thermal", "cpu0-levels-khz", lv0, 32);
    size_t n1 = ioreg_u32_data("Sm8750Thermal", "cpu1-levels-khz", lv1, 32);
    size_t m0a = ioreg_u64_array("Sm8750Thermal", "cpu0-residency-ms", r0_a, 32);
    size_t m1a = ioreg_u64_array("Sm8750Thermal", "cpu1-residency-ms", r1_a, 32);
    int64_t t_centi = 0;
    if (ioreg_num("AppleSmartBattery", "Temperature", &t_centi) == 0) start_temp_mc = erhaiBatteryMilliC(t_centi);

    for (unsigned s = 0; s <= seconds; ++s) {
        int64_t ua = 0, ma = 0;
        if (ioreg_num("ErhaiPower", "NetChargeCurrentUA", &ua) == 0) {
            batt_ma[n_batt++] = (double)ua / 1000.0;
        } else if (ioreg_num("AppleSmartBattery", "InstantAmperage", &ma) == 0) {
            batt_ma[n_batt++] = (double)ma;
        }
        int64_t pct = 0, mv = 0;
        if (ioreg_num("AppleSmartBattery", "CurrentCapacity", &pct) == 0) batt_pct = pct;
        if (ioreg_num("AppleSmartBattery", "Voltage", &mv) == 0) batt_mv = mv;
        if (s < seconds) sleep_ms_exact(1000);
    }

    size_t m0b = ioreg_u64_array("Sm8750Thermal", "cpu0-residency-ms", r0_b, 32);
    size_t m1b = ioreg_u64_array("Sm8750Thermal", "cpu1-residency-ms", r1_b, 32);
    if (ioreg_num("AppleSmartBattery", "Temperature", &t_centi) == 0) end_temp_mc = erhaiBatteryMilliC(t_centi);

    ErhaiDist db;
    erhaiComputeDist(batt_ma, n_batt, &db);
    printf("{\n");
    printf("  \"platform\": \"macos\", \"seconds\": %u,\n", seconds);
    printf("  \"battery\": {\"capacity_pct\": %lld, \"voltage_mv\": %lld, \"start_temp_c\": %.1f, \"end_temp_c\": %.1f, "
           "\"current_ma_median\": %.2f, \"current_ma_mean\": %.2f, \"samples\": %zu},\n",
           (long long)batt_pct, (long long)batt_mv,
           (double)start_temp_mc / 1000.0, (double)end_temp_mc / 1000.0,
           db.p50, db.mean, db.n);
    printf("  \"cpu_residency_ms\": {\n");
    for (unsigned d = 0; d < 2; ++d) {
        uint32_t *lv = d ? lv1 : lv0;
        uint64_t *ra = d ? r1_a : r0_a;
        uint64_t *rb = d ? r1_b : r0_b;
        size_t n = d ? n1 : n0;
        size_t ma = d ? m1a : m0a;
        size_t mb = d ? m1b : m0b;
        if (ma < n) n = ma;
        if (mb < n) n = mb;
        printf("    \"cluster%u\": {", d);
        for (size_t i = 0; i < n; ++i) {
            uint64_t delta = rb[i] >= ra[i] ? rb[i] - ra[i] : 0;
            printf("%s\"%u\": %llu", i ? ", " : "", lv[i], (unsigned long long)delta);
        }
        printf("}%s\n", d == 0 ? "," : "");
    }
    printf("  }\n}\n");
    (void)gpu_mhz;
    (void)n_gpu;
#else
    glob_t policies = {0};
    glob("/sys/devices/system/cpu/cpufreq/policy*/stats/time_in_state", 0, NULL, &policies);
    size_t npol = policies.gl_pathc > 8 ? 8 : policies.gl_pathc;
    LinuxStateTable st_a[8], st_b[8];
    for (size_t i = 0; i < npol; ++i) read_linux_time_in_state(policies.gl_pathv[i], &st_a[i]);

    glob_t gpu_glob = {0};
    glob("/sys/class/devfreq/*gpu*/cur_freq", 0, NULL, &gpu_glob);
    const char *gpu_freq_path = gpu_glob.gl_pathc ? gpu_glob.gl_pathv[0] : NULL;

    int64_t t_raw = 0;
    if (read_i64_file("/sys/class/power_supply/qcom-battmgr-bat/temp", &t_raw) == 0) start_temp_mc = t_raw * 100;

    for (unsigned s = 0; s <= seconds; ++s) {
        int64_t ua = 0, uv = 0, cap = 0, gf = 0;
        if (read_i64_file("/sys/class/power_supply/qcom-battmgr-bat/current_now", &ua) == 0)
            batt_ma[n_batt++] = (double)ua / 1000.0;
        if (read_i64_file("/sys/class/power_supply/qcom-battmgr-bat/voltage_now", &uv) == 0) batt_mv = uv / 1000;
        if (read_i64_file("/sys/class/power_supply/qcom-battmgr-bat/capacity", &cap) == 0) batt_pct = cap;
        if (gpu_freq_path && read_i64_file(gpu_freq_path, &gf) == 0)
            gpu_mhz[n_gpu++] = (double)gf / 1e6;
        if (s < seconds) sleep_ms_exact(1000);
    }

    for (size_t i = 0; i < npol; ++i) read_linux_time_in_state(policies.gl_pathv[i], &st_b[i]);
    if (read_i64_file("/sys/class/power_supply/qcom-battmgr-bat/temp", &t_raw) == 0) end_temp_mc = t_raw * 100;

    ErhaiDist db, dg;
    erhaiComputeDist(batt_ma, n_batt, &db);
    erhaiComputeDist(gpu_mhz, n_gpu, &dg);
    printf("{\n");
    printf("  \"platform\": \"linux\", \"seconds\": %u,\n", seconds);
    printf("  \"battery\": {\"capacity_pct\": %lld, \"voltage_mv\": %lld, \"start_temp_c\": %.1f, \"end_temp_c\": %.1f, "
           "\"current_ma_median\": %.2f, \"current_ma_mean\": %.2f, \"samples\": %zu},\n",
           (long long)batt_pct, (long long)batt_mv,
           (double)start_temp_mc / 1000.0, (double)end_temp_mc / 1000.0,
           db.p50, db.mean, db.n);
    erhaiPrintDistJson(stdout, "gpu_freq_mhz", &dg, 1);
    printf("  \"cpu_residency_ms\": {\n");
    for (size_t p = 0; p < npol; ++p) {
        size_t n = st_a[p].n < st_b[p].n ? st_a[p].n : st_b[p].n;
        printf("    \"cluster%zu\": {", p);
        for (size_t i = 0; i < n; ++i) {
            uint64_t delta = st_b[p].ms[i] >= st_a[p].ms[i] ? st_b[p].ms[i] - st_a[p].ms[i] : 0;
            printf("%s\"%u\": %llu", i ? ", " : "", st_a[p].khz[i], (unsigned long long)delta);
        }
        printf("}%s\n", p + 1 < npol ? "," : "");
    }
    printf("  }\n}\n");
    globfree(&policies);
    globfree(&gpu_glob);
#endif
    free(batt_ma);
    free(gpu_mhz);
    return 0;
}

static long online_cpus(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0 && n <= 1024) ? n : 8;
}

#ifdef __APPLE__
// The main display's modes, duplicates at half the pixel size included (the HiDPI modes). `modes WxH` switches to the HiDPI
// mode of that size for the console session (kept after exit, until logout or the next switch); run it in that session.
static int cmd_modes(const char *want) {
    unsigned w = 0, h = 0;
    if (want && sscanf(want, "%ux%u", &w, &h) != 2) return 2;
    const void *key[] = {kCGDisplayShowDuplicateLowResolutionModes}, *val[] = {kCFBooleanTrue};
    CFDictionaryRef opt = CFDictionaryCreate(NULL, key, val, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const CGDirectDisplayID display = CGMainDisplayID();
    CFArrayRef all = CGDisplayCopyAllDisplayModes(display, opt);
    CFRelease(opt);
    if (!all) {
        fprintf(stderr, "no display modes (not in a window server session?)\n");
        return 1;
    }
    CGDisplayModeRef current = CGDisplayCopyDisplayMode(display), pick = NULL;
    for (CFIndex i = 0; i < CFArrayGetCount(all); i++) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, i);
        const size_t mw = CGDisplayModeGetWidth(m), mh = CGDisplayModeGetHeight(m);
        const size_t pw = CGDisplayModeGetPixelWidth(m), ph = CGDisplayModeGetPixelHeight(m);
        printf("%c %zux%zu pixels %zux%zu %.0f Hz\n", current && CFEqual(m, current) ? '*' : ' ', mw, mh, pw, ph,
               CGDisplayModeGetRefreshRate(m));
        if (w && !pick && mw == w && mh == h && pw == 2 * mw && ph == 2 * mh) pick = m;
    }
    int rc = 0;
    if (w && !pick) {
        fprintf(stderr, "no HiDPI mode %ux%u\n", w, h);
        rc = 1;
    } else if (pick) {
        CGDisplayConfigRef config;
        CGError err = CGBeginDisplayConfiguration(&config);
        if (!err) err = CGConfigureDisplayWithDisplayMode(config, display, pick, NULL);
        if (!err) err = CGCompleteDisplayConfiguration(config, kCGConfigureForSession);
        else CGCancelDisplayConfiguration(config);
        printf("set %ux%u: %s (CGError %d)\n", w, h, err ? "failed" : "ok", (int)err);
        rc = err ? 1 : 0;
    }
    if (current) CGDisplayModeRelease(current);
    CFRelease(all);
    return rc;
}
#endif

int main(int argc, char **argv) {
    if (argc < 2) goto usage;
    if (!strcmp(argv[1], "freq") && argc == 2) return cmd_frequency();
    if (!strcmp(argv[1], "frames")) {
        char *end = NULL;
        double seconds = argc > 2 ? strtod(argv[2], &end) : 10.0;
        if (!(seconds > 0 && seconds <= 3600) || (argc > 2 && *end)) return 2;
        return cmd_frames(seconds);
    }
    if (!strcmp(argv[1], "cpu")) {
        char *end = NULL;
        double seconds = argc > 2 ? strtod(argv[2], &end) : 5.0;
        if (!(seconds > 0 && seconds <= 3600) || (argc > 2 && *end)) return 2;
        long n = argc > 3 ? strtol(argv[3], &end, 10) : online_cpus();
        if (n < 1 || n > 1024 || (argc > 3 && *end)) return 2;
        if (cmd_cpu(1, seconds)) return 1;
        return cmd_cpu((unsigned)n, seconds);
    }
    if (!strcmp(argv[1], "wakeup")) {
        char *end = NULL;
        double seconds = argc > 2 ? strtod(argv[2], &end) : 10.0;
        if (!(seconds > 0 && seconds <= 3600) || (argc > 2 && *end)) return 2;
        long interval = argc > 3 ? strtol(argv[3], &end, 10) : 1000;
        if (interval < 100 || interval > 1000000 || (argc > 3 && *end)) return 2;
        long stress = argc > 4 ? strtol(argv[4], &end, 10) : 0;
        if (stress < 0 || stress > 1024 || (argc > 4 && *end)) return 2;
        return cmd_wakeup(seconds, (unsigned)interval, (unsigned)stress);
    }
    if (!strcmp(argv[1], "stream")) {
        char *end = NULL;
        long mb = argc > 2 ? strtol(argv[2], &end, 10) : 64;
        if (mb < 1 || mb > 2048 || (argc > 2 && *end)) return 2;
        long iters = argc > 3 ? strtol(argv[3], &end, 10) : 10;
        if (iters < 1 || iters > 200 || (argc > 3 && *end)) return 2;
        long threads = argc > 4 ? strtol(argv[4], &end, 10) : online_cpus();
        if (threads < 1 || threads > 1024 || (argc > 4 && *end)) return 2;
        return cmd_stream((unsigned)mb, (unsigned)iters, (unsigned)threads);
    }
    if (!strcmp(argv[1], "storage")) {
        if (argc < 3) return 2;
        char *end = NULL;
        long mb = argc > 3 ? strtol(argv[3], &end, 10) : 256;
        if (mb < 4 || mb > 4096 || (argc > 3 && *end)) return 2;
        long ops = argc > 4 ? strtol(argv[4], &end, 10) : 4000;
        if (ops < 10 || ops > 500000 || (argc > 4 && *end)) return 2;
        return cmd_storage(argv[2], (unsigned)mb, (unsigned)ops);
    }
    if (!strcmp(argv[1], "trace")) return cmd_trace(argc, argv);
    if (!strcmp(argv[1], "touchlat")) {
        char *end = NULL;
        long samples = argc > 2 ? strtol(argv[2], &end, 10) : 50;
        if (samples < 1 || samples > 1000 || (argc > 2 && *end)) return 2;
        long settle = argc > 3 ? strtol(argv[3], &end, 10) : 150;
        if (settle < 20 || settle > 5000 || (argc > 3 && *end)) return 2;
        long x0 = argc > 4 ? strtol(argv[4], &end, 10) : 1200;
        long y0 = argc > 5 ? strtol(argv[5], &end, 10) : 900;
        long dx = argc > 6 ? strtol(argv[6], &end, 10) : 300;
        int pen = argc > 7;
        if (pen && strcmp(argv[7], "pen")) return 2;
        return cmd_touchlat((unsigned)samples, (unsigned)settle, (int)x0, (int)y0, (int)dx, pen);
    }
    if (!strcmp(argv[1], "telemetry")) {
        char *end = NULL;
        long secs = argc > 2 ? strtol(argv[2], &end, 10) : 10;
        if (secs < 1 || secs > 3600 || (argc > 2 && *end)) return 2;
        return cmd_telemetry((unsigned)secs);
    }
#ifdef __APPLE__
    if (!strcmp(argv[1], "modes") && argc <= 3) return cmd_modes(argc == 3 ? argv[2] : NULL);
#endif
#ifndef __APPLE__
    if (!strcmp(argv[1], "drmframes")) {
        char *end = NULL;
        double secs = argc > 2 ? strtod(argv[2], &end) : 10.0;
        if (!(secs > 0 && secs <= 3600) || (argc > 2 && *end)) return 2;
        long crtc = argc > 3 ? strtol(argv[3], &end, 10) : -1;
        double hz = argc > 4 ? strtod(argv[4], &end) : 120.0;
        return cmd_drmframes(secs, (int)crtc, hz);
    }
#endif
usage:
    fprintf(stderr,
            "Usage: %s cpu [s=5] [threads] | freq | frames [s=10] | wakeup [s=10] [us=1000] [stress=0] |\n"
            "       stream [mb=64] [iters=10] [threads] | storage <dir> [mb=256] [rand_ops=4000] |\n"
            "       trace <on|off|dump|capture|analyze> ... | touchlat [samples=50] [settle_ms=150] [x y dx [pen]] |\n"
            "       telemetry [s=10]"
#ifdef __APPLE__
            " | modes [WxH]"
#else
            " | drmframes [s=10] [crtc=-1] [hz=120]"
#endif
            "\n",
            argv[0]);
    return 2;
}
