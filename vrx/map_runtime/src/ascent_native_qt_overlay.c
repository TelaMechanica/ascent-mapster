/* Exact-profile native Qt widget adapter, qualified separately per receiver.
 * GlassesUI SHA256: 4da6a97374139187246fd7b0869720ccafb5c8cf531951d72a5c1c03b5022b06.
 * The guarded launcher MUST verify this complete executable hash first.
 * Widgets are composed on the native GUI thread into the existing framebuffer
 * allocation. No new scanout allocation, RF controller or UART reader exists.
 * Build with timer, frames, native redraw and native UI foreground enabled.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>

/* Cross headers select newer C23 sscanf; the pinned target exports C99.
 * Only hexadecimal integers and a fixed-width string are parsed here. */
extern int target_sscanf(const char *, const char *, ...) __asm__("__isoc99_sscanf");

static unsigned updates;
static int logfd = -1;
static int (*const original_event)(void *, void *) = (void *)0x4fb748;

#ifdef ASCENT_PROBE_TIMER
/* Native QObject timer, registered only while executing this object's event
 * on its GUI thread. Qt owns dispatch and removes timers with the QObject.
 * There is no worker, foreign callback, or dereference outside an event. */
static int timer_id;
static unsigned timer_ticks;
static int (*const native_start_timer)(void *, int, int) = (void *)0xd94ba0;
#endif

/* Refuse any range that does not fit wholly inside one current readable map.
 * GUI-thread use only: no foreign worker retains a pointer or copies pixels. */
static int mapped(uintptr_t address, uint64_t size, int write_access)
{
    if (!address || !size || size > 64u * 1024u * 1024u || address + size < address)
        return 0;
    FILE *maps = fopen("/proc/self/maps", "r");
    if (!maps) return 0;
    char line[512], permissions[5];
    unsigned long low, high;
    int found = 0;
    while (fgets(line, sizeof line, maps)) {
        if (target_sscanf(line, "%lx-%lx %4s", &low, &high, permissions) == 3 &&
            permissions[0] == 'r' && (!write_access || permissions[1] == 'w') &&
            address >= low && address + size <= high) {
            found = 1;
            break;
        }
    }
    fclose(maps);
    return found;
}

static int readable(uintptr_t address, uint64_t size)
{
    return mapped(address, size, 0);
}

#ifdef ASCENT_PROBE_RECT
/* Tiny, opaque, temporary diagnostic only. Uses the native allocation and
 * reacquires every pointer on the GUI thread. The clean base is never edited.
 * Restoration runs before native composition, drawing runs after it. */
static int painted;
static int rectangle_images(void *screen, uint32_t **base, uint32_t **fb)
{
    uintptr_t s = (uintptr_t)screen;
    if (!readable(s, 232) || *(uintptr_t *)s != 0x1758f60) return 0;
    uintptr_t a = *(uintptr_t *)(s + 128), b = *(uintptr_t *)(s + 192);
    if (!readable(a, 64) || !readable(b, 64)) return 0;
    for (unsigned i = 0; i < 2; ++i) {
        uintptr_t d = i ? b : a;
        if (*(int *)(d+4) != 1280 || *(int *)(d+8) != 720 ||
            *(int *)(d+12) != 32 || *(int *)(d+48) != 5 ||
            *(uint64_t *)(d+16) != 3686400 || *(uint64_t *)(d+56) != 5120)
            return 0;
    }
    uintptr_t ap = *(uintptr_t *)(a+40), bp = *(uintptr_t *)(b+40);
    if (!mapped(ap, 3686400, 0) || !mapped(bp, 3686400, 1) ||
        bp != *(uintptr_t *)(s+208) ||
        (ap < bp + 3686400 && bp < ap + 3686400)) return 0;
    *base = (uint32_t *)ap;
    *fb = (uint32_t *)bp;
    return 1;
}

static void rectangle_restore(void *screen)
{
    if (!painted) return;
    uint32_t *base, *fb;
    if (!rectangle_images(screen, &base, &fb)) {
        dprintf(logfd, "RECT_RESTORE_REFUSED changed image contract\n");
        painted = 0;
        return;
    }
    for (unsigned y = 100; y < 160; ++y)
        for (unsigned x = 32; x < 152; ++x)
            fb[y*1280+x] = base[y*1280+x];
    painted = 0;
}

static void rectangle_draw(void *screen)
{
    uint32_t *base, *fb;
    if (access("/tmp/ascent_native_rect.enable", F_OK) ||
        !rectangle_images(screen, &base, &fb)) return;
    (void)base;
    for (unsigned y = 100; y < 160; ++y)
        for (unsigned x = 32; x < 152; ++x)
            fb[y*1280+x] = (x < 36 || x >= 148 || y < 104 || y >= 156)
                ? 0xffffffffu : 0xff20c080u;
    painted = 1;
    static unsigned draws;
    if (++draws <= 4) dprintf(logfd, "RECT_DRAW=%u gui_tid=%ld rect=32,100,120,60\n",
                            draws, syscall(SYS_gettid));
}
#endif

#ifdef ASCENT_PROBE_FRAMES
#include "ascent_native_qt_frames.inc"
#endif
#ifdef ASCENT_PROBE_NATIVE_REDRAW
#include "ascent_native_qt_redraw.inc"
#endif

static void image(const char *name, uintptr_t object)
{
    if (!readable(object, 32)) {
        dprintf(logfd, "%s invalid QImage range\n", name);
        return;
    }
    uintptr_t data = *(uintptr_t *)(object + 24);
    if (!readable(data, 64)) {
        dprintf(logfd, "%s absent/invalid QImageData=%lx\n", name, data);
        return;
    }
    int w = *(int *)(data + 4), h = *(int *)(data + 8);
    int depth = *(int *)(data + 12), format = *(int *)(data + 48);
    uint64_t bytes = *(uint64_t *)(data + 16);
    uintptr_t pixels = *(uintptr_t *)(data + 40);
    uint64_t stride = *(uint64_t *)(data + 56);
    dprintf(logfd, "%s object=%lx data=%lx width=%d height=%d depth=%d "
            "format=%d bytes=%lu stride=%lu pixels=%lx readable=%d\n",
            name, object, data, w, h, depth, format, bytes, stride,
            pixels, readable(pixels, bytes));
}

static int probe_event(void *screen, void *event)
{
    unsigned type = *(uint16_t *)((uintptr_t)event + 16);
#ifdef ASCENT_PROBE_TIMER
    if (type == 1 && timer_id > 0 && *(int *)((uintptr_t)event + 20) == timer_id) {
#ifdef ASCENT_PROBE_FRAMES
        frames_restore(screen);
        frames_tick(screen);
#endif
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        ++timer_ticks;
        if (timer_ticks <= 8 || timer_ticks % 50 == 0)
            dprintf(logfd, "NATIVE_TIMER tick=%u id=%d pid=%d tid=%ld ms=%ld\n",
                    timer_ticks, timer_id, getpid(), syscall(SYS_gettid),
                    now.tv_sec*1000 + now.tv_nsec/1000000);
        return 1;
    }
#endif
#ifdef ASCENT_PROBE_RECT
    if (type == 77) rectangle_restore(screen);
#endif
#ifdef ASCENT_PROBE_FRAMES
    if (type == 77) frames_restore(screen);
#endif
    int result = original_event(screen, event);
#ifdef ASCENT_PROBE_TIMER
    if (type == 77 && !timer_id) {
        timer_id = native_start_timer(screen, 200, 1 /* Qt::CoarseTimer */);
        dprintf(logfd, "NATIVE_TIMER_REGISTERED id=%d tid=%ld interval_ms=200\n",
                timer_id, syscall(SYS_gettid));
    }
#endif
#if defined(ASCENT_PROBE_FRAMES) && !defined(ASCENT_PROBE_NATIVE_REDRAW)
    if (type == 77) frames_tick(screen);
#endif
#ifdef ASCENT_PROBE_RECT
    if (type == 77) rectangle_draw(screen);
#endif
    if (type != 77 || updates >= 4) return result;
    ++updates;
    uintptr_t s = (uintptr_t)screen;
    if (!readable(s, 232)) return result;
    dprintf(logfd, "UPDATE=%u pid=%d tid=%ld screen=%lx vtable=%lx "
            "geometry=%d,%d,%d,%d depth=%d format=%d "
            "fb_stride=%d mmap=%lx mmap_offset=%d mmap_size=%d\n",
            updates, getpid(), syscall(SYS_gettid), s, *(uintptr_t *)s,
            *(int *)(s+64), *(int *)(s+68), *(int *)(s+72), *(int *)(s+76),
            *(int *)(s+80), *(int *)(s+84), *(int *)(s+200),
            *(uintptr_t *)(s+208), *(int *)(s+216), *(int *)(s+220));
    image("native_base", s + 104);
    image("native_fb", s + 168);
    return result;
}

__attribute__((constructor)) static void initialize(void)
{
    /* Stderr is captured by the bounded bench launcher, not the console. */
    logfd = 2;
    uintptr_t *vtable = (uintptr_t *)0x1758f60;
#ifdef ASCENT_PROBE_NATIVE_REDRAW
    /* Validate the final linked function pointer too: v4's local-assembly
     * GOT alias incorrectly selected the reverse ABI helper. Refuse before
     * changing either vtable entry if the x8 -> x1 adaptation is absent. */
    uintptr_t entry=(uintptr_t)ascent_native_redraw_entry;
    if (!readable(entry,8) || *(const uint32_t *)entry!=0xaa0803e1u ||
        (((const uint32_t *)entry)[1]&0xfc000000u)!=0x14000000u) {
        dprintf(logfd,"ASCENT_PROBE_REFUSED linked redraw entry ABI\n");return;
    }
    static const uint32_t base_redraw_prefix[4]={0xa9ac7bfdu,0x910003fdu,0xf9000bf3u,0xaa0003f3u};
    if (!readable(0x4fb1e0,sizeof base_redraw_prefix)) return;
    for (unsigned n=0;n<4;++n)
        if (((const uint32_t *)0x4fb1e0)[n]!=base_redraw_prefix[n]) {
            dprintf(logfd,"ASCENT_PROBE_REFUSED native base compositor preimage\n");return;
        }
#endif
#ifdef ASCENT_PROBE_TIMER
    static const uint32_t timer_prefix[4] = {0xa9ba7bfdu, 0x910003fdu, 0xa901d7f4u, 0xf9400414u};
    if (!readable(0xd94ba0, sizeof timer_prefix)) return;
    for (unsigned n = 0; n < 4; ++n)
        if (((const uint32_t *)0xd94ba0)[n] != timer_prefix[n]) {
            dprintf(logfd, "ASCENT_PROBE_REFUSED native timer preimage\n");
            return;
        }
#endif
    if (sysconf(_SC_PAGESIZE) != 4096 || !readable((uintptr_t)vtable, 29*8) ||
        vtable[0] != 0x494ce0 || vtable[3] != 0x493190 ||
        vtable[4] != 0x493338 || vtable[5] != 0x4fb748 ||
        vtable[12] != 0x493368 || vtable[27] != 0x494968 ||
        vtable[28] != 0x494a90) {
        dprintf(logfd, "ASCENT_PROBE_REFUSED profile preimage mismatch\n");
        return;
    }
    void *page = (void *)((uintptr_t)vtable & ~(uintptr_t)4095);
    size_t page_bytes=4096;
#ifdef ASCENT_PROBE_NATIVE_REDRAW
    /* Slot 27 is on the NEXT RELRO page; protect the complete verified span. */
    page_bytes=(((uintptr_t)(vtable+29)+4095)&~(uintptr_t)4095)-(uintptr_t)page;
#endif
    if (mprotect(page, page_bytes, PROT_READ | PROT_WRITE)) {
        dprintf(logfd, "ASCENT_PROBE_REFUSED mprotect writable\n");
        return;
    }
    vtable[5] = (uintptr_t)probe_event;
#ifdef ASCENT_PROBE_NATIVE_REDRAW
    vtable[27]=(uintptr_t)ascent_native_redraw_entry;
#endif
    if (mprotect(page, page_bytes, PROT_READ)) {
        dprintf(logfd, "ASCENT_PROBE_FATAL restoring RELRO protection\n");
        _exit(125);
    }
#if defined(ASCENT_PROBE_FRAMES)
    dprintf(logfd, "ASCENT_PROBE_INSTALLED pid=%d widget_frames=1 gui_timer=1\n", getpid());
#elif defined(ASCENT_PROBE_RECT)
    dprintf(logfd, "ASCENT_PROBE_INSTALLED pid=%d diagnostic_rectangle=1\n", getpid());
#elif defined(ASCENT_PROBE_TIMER)
    dprintf(logfd, "ASCENT_PROBE_INSTALLED pid=%d gui_timer_only=1\n", getpid());
#else
    dprintf(logfd, "ASCENT_PROBE_INSTALLED pid=%d observation_only=1\n", getpid());
#endif
}
