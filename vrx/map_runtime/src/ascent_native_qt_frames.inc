/* Exact-profile adapter: existing frame-v3 channels -> existing native Qt allocation.
 * Included after mapped(); called ONLY inside the receiver's GUI event.
 * No RF control, framebuffer allocation, scanout submission or worker thread.
 */
#include <stdlib.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <setjmp.h>
#include <string.h>
#include "ascent_frame.h"
#include "ascent_argb_compose.h"

#ifndef NATIVE_WIDGET_LEASE_PATH
#define NATIVE_WIDGET_LEASE_PATH "/tmp/ascent_native_widgets.enable"
#endif
#ifndef NATIVE_WIDGET_STATUS_PATH
#define NATIVE_WIDGET_STATUS_PATH "/tmp/ascent_native_overlay_status"
#endif
#ifndef NATIVE_WIDGET_STATUS_NEW_PATH
#define NATIVE_WIDGET_STATUS_NEW_PATH "/tmp/ascent_native_overlay_status.new"
#endif
#ifndef NATIVE_BRIDGE_STATUS_PATH
#define NATIVE_BRIDGE_STATUS_PATH "/tmp/ascent_native_overlay_bridge_status"
#define NATIVE_BRIDGE_STATUS_NEW_PATH "/tmp/ascent_native_overlay_bridge_status.new"
#endif
#ifndef NATIVE_MAP_VISIBILITY_PATH
#define NATIVE_MAP_VISIBILITY_PATH "/tmp/ascent_overlay_visible"
#endif

typedef struct {
    const char *name, *path, *geometry;
    a_frame_consumer consumer;
    au32 *scratch;
    au64 capacity;
    int initialized, ready, painted, x, y;
    a_argb_rect previous;
    au64 age, takes, draws, faults, alpha_pixels;
} native_layer;

static native_layer layers[2] = {
#ifdef ASCENT_NATIVE_PICKER_ONLY
    {0},
#else
    {.name="map", .path="/tmp/ascent_map_frame.bin", .geometry="/tmp/ascent_overlay_geom", .x=50, .y=50},
#endif
    {.name="picker", .path="/tmp/ascent_picker_frame.bin", .geometry="/tmp/ascent_picker_geom", .x=80, .y=500}
};
#ifdef ASCENT_NATIVE_PICKER_ONLY
enum { FIRST_NATIVE_LAYER = 1 };
#else
enum { FIRST_NATIVE_LAYER = 0 };
#endif
static __thread sigjmp_buf frame_jump;
static __thread volatile sig_atomic_t frame_armed;
static __thread uintptr_t frame_low, frame_high;
static struct sigaction previous_sigbus;
static int frame_signal_ready;
/* CPU staging only. This allocation is NEVER mapped/submitted to scanout.
 * Build the final native+widget pixels here, then publish final rectangle rows.
 * No clean-then-overlay intermediate is exposed on the native framebuffer. */
static au32 *native_work_pixels;
static au64 native_work_capacity, native_present_rows;
static int native_force_full_present;

static void frame_sigbus(int signal_number, siginfo_t *info, void *context)
{
    uintptr_t address = (uintptr_t)info->si_addr;
    if (frame_armed && address >= frame_low && address < frame_high) {
        frame_armed = 0;
        siglongjmp(frame_jump, 1);
    }
    if (previous_sigbus.sa_handler == SIG_IGN) return;
    if (previous_sigbus.sa_handler != SIG_DFL) {
        if (previous_sigbus.sa_flags & SA_SIGINFO)
            previous_sigbus.sa_sigaction(signal_number, info, context);
        else previous_sigbus.sa_handler(signal_number);
        return;
    }
    sigaction(SIGBUS, &previous_sigbus, 0);
    syscall(SYS_tgkill, getpid(), syscall(SYS_gettid), SIGBUS);
}

static int frame_signals(void)
{
    if (frame_signal_ready) return 1;
    struct sigaction action = {0};
    action.sa_sigaction = frame_sigbus;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGBUS, &action, &previous_sigbus)) return 0;
    frame_signal_ready = 1;
    return 1;
}

static au64 native_now_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
    return (au64)now.tv_sec * 1000u + (au64)now.tv_nsec / 1000000u;
}

static int native_views(void *screen, a_argb_view *base, a_argb_view *fb)
{
    uintptr_t s = (uintptr_t)screen;
    if (!readable(s, 232) || *(uintptr_t *)s != 0x1758f60 ||
        *(int *)(s+64) || *(int *)(s+68) || *(int *)(s+80) != 32 ||
        *(int *)(s+84) != 5 || *(int *)(s+216)) return 0;
    uintptr_t data[2] = {*(uintptr_t *)(s+128), *(uintptr_t *)(s+192)};
    a_argb_view *views[2] = {base, fb};
    for (unsigned n = 0; n < 2; ++n) {
        uintptr_t d = data[n];
        if (!readable(d, 64) || *(int *)(d+12) != 32 || *(int *)(d+48) != 5) return 0;
        a_argb_view *v = views[n];
        v->pixels = *(au32 **)(d+40);
        v->width = *(au32 *)(d+4); v->height = *(au32 *)(d+8);
        v->stride_bytes = *(au64 *)(d+56); v->capacity_bytes = *(au64 *)(d+16);
        if (!a_argb_view_valid(v) || !mapped((uintptr_t)v->pixels, v->capacity_bytes, n==1)) return 0;
    }
    return base->width == fb->width && base->height == fb->height &&
        *(int *)(s+72) == (int)fb->width-1 && *(int *)(s+76) == (int)fb->height-1 &&
        *(int *)(s+200) == (int)fb->stride_bytes &&
        *(uintptr_t *)(s+208) == (uintptr_t)fb->pixels &&
        *(int *)(s+220) >= (as64)fb->capacity_bytes &&
        ((uintptr_t)base->pixels + base->capacity_bytes <= (uintptr_t)fb->pixels ||
         (uintptr_t)fb->pixels + fb->capacity_bytes <= (uintptr_t)base->pixels);
}

static void frames_restore(void *screen)
{
    /* Restoration is part of the staged FINAL composition in frames_tick.
     * In particular, a timer tick must not briefly erase an unchanged bar. */
    (void)screen;
}

static void present_rectangle(a_argb_view *fb, const a_argb_view *work, a_argb_rect r)
{
    as64 x0=r.x<0 ? 0:r.x, y0=r.y<0 ? 0:r.y;
    as64 x1=(as64)r.x+r.width, y1=(as64)r.y+r.height;
    if (x1>fb->width) x1=fb->width;
    if (y1>fb->height) y1=fb->height;
    if (x1<=x0 || y1<=y0) return;
    ausize bytes=(ausize)(x1-x0)*4u;
    for (as64 y=y0;y<y1;++y) {
        au8 *destination=(au8 *)fb->pixels+y*fb->stride_bytes+x0*4;
        const au8 *source=(const au8 *)work->pixels+y*work->stride_bytes+x0*4;
        /* Device memory readback is not proof of current HDMI presentation.
         * Match native QPainter's unconditional final-pixel writes. V2's
         * memcmp optimization coincided with physical empty-bar intervals. */
        memcpy(destination,source,bytes);
        ++native_present_rows;
    }
}

static void frame_refresh(native_layer *layer, au64 now)
{
    a_frame_consumer *c = &layer->consumer;
    if (!layer->initialized) {
        a_frame_consumer_init(c, layer->path);
        layer->initialized = 1;
    }
    if (c->map && a_frame_consumer_replaced(c)) {
        a_frame_consumer_detach(c);
        layer->ready = 0;
    }
    if (!c->map) {
        layer->ready = 0;
        if (!a_frame_consumer_attach(c)) return;
    }
    if (layer->capacity < c->buf_bytes) {
        au32 *fresh = malloc(c->buf_bytes);
        if (!fresh) { layer->ready=0; return; }
        free(layer->scratch);
        layer->scratch = fresh;
        layer->capacity = c->buf_bytes;
        layer->ready = 0;
    }
    if (!frame_signals()) {layer->ready=0;return;}
    if (sigsetjmp(frame_jump, 1)) {
        frame_armed = 0;
        ++layer->faults; layer->ready = 0;
        a_frame_consumer_detach(c);
        dprintf(logfd, "FRAME_SIGBUS layer=%s detached=1\n", layer->name);
        return;
    }
    frame_low = (uintptr_t)c->map; frame_high = frame_low+c->map_bytes;
    frame_armed = 1;
    __sync_synchronize();
    int result = a_frame_consumer_take(c, layer->scratch, layer->capacity);
    if (result == A_FRAME_TAKE_OK) {layer->ready=1;++layer->takes;}
    else if (result != A_FRAME_TAKE_NO_NEW) layer->ready=0;
    au64 publish = c->hdr->publish_ms;
    au32 flags = c->hdr->flags;
    /* A producer may publish while this GUI tick copies its frame. Comparing
     * that later publication with the tick's earlier start falsely rejects a
     * valid frame as future-dated. Sample AFTER reading the publication. A
     * genuinely future/zero timestamp still fails the exact same guard. */
    now = native_now_ms();
    layer->age = !publish || publish > now ? ~(au64)0 : now-publish;
    if (!(flags & A_FF_PRODUCER_LIVE) || layer->age > 1500) layer->ready=0;
    __sync_synchronize();
    frame_armed = 0;
    if (result == A_FRAME_TAKE_OK) {
        au64 alpha=0;
        for (au64 i=0;i<c->buf_bytes/4u;++i) alpha+=layer->scratch[i]>>24 ? 1u:0u;
        if ((alpha==0)!=(layer->alpha_pixels==0))
            dprintf(logfd,"FRAME_CONTENT layer=%s seq=%lu alpha_pixels=%lu age_ms=%lu torn_failures=%lu ms=%lu\n",
                layer->name,c->last_seq,alpha,layer->age,c->torn_giveups,now);
        layer->alpha_pixels=alpha;
    }
}

static int geometry_read(const char *path, int *x, int *y)
{
    char buffer[64];
    int fd=open(path,O_RDONLY);
    if (fd<0) return 0;
    int count=read(fd,buffer,sizeof buffer-1);
    close(fd);
    if (count<=0 || count==(int)sizeof buffer-1) return 0;
    buffer[count]=0;
    const char *p=buffer; int values[2];
    for (unsigned n=0;n<2;++n) {
        while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
        int sign=1;
        if (*p=='-') {sign=-1;++p;}
        if (*p<'0' || *p>'9') return 0;
        au64 value=0;
        while (*p>='0' && *p<='9') {
            value=value*10u+(au32)(*p++-'0');
            if (value>2147483647u) return 0;
        }
        values[n]=sign*(int)value;
    }
    while (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n') ++p;
    if (*p) return 0;
    *x=values[0];*y=values[1];return 1;
}

static void frames_tick(void *screen)
{
    a_argb_view base, fb;
    if (!native_views(screen,&base,&fb)) return;
    au64 now=native_now_ms();
    static int base_characterized;
    if (!base_characterized) {
        au64 zero=0,opaque=0,partial=0;
        for (au32 y=0;y<base.height;++y) {
            const au32 *row=(const au32 *)((const au8 *)base.pixels+y*base.stride_bytes);
            for (au32 x=0;x<base.width;++x) {
                unsigned alpha=row[x]>>24;
                if (!alpha) ++zero;else if (alpha==255) ++opaque;else ++partial;
            }
        }
        dprintf(logfd,"NATIVE_BASE_ALPHA zero=%lu opaque=%lu partial=%lu\n",zero,opaque,partial);
        base_characterized=1;
    }
    au64 needed=(au64)base.width*base.height*4u;
    if (native_work_capacity<needed) {
        au32 *fresh=malloc(needed);
        if (!fresh) {
            /* Allocation failure still clears existing widgets safely. */
            if (native_force_full_present)
                present_rectangle(&fb,&base,(a_argb_rect){0,0,fb.width,fb.height});
            for (unsigned n=FIRST_NATIVE_LAYER;n<2;++n) {
                if (layers[n].painted) a_argb_restore(&fb,&base,layers[n].previous);
                layers[n].painted=0;
            }
            return;
        }
        free(native_work_pixels);native_work_pixels=fresh;native_work_capacity=needed;
    }
    a_argb_view work={native_work_pixels,base.width,base.height,(au64)base.width*4u,native_work_capacity};
    for (au32 y=0;y<base.height;++y)
#ifdef ASCENT_NATIVE_UI_FOREGROUND
        memset((au8 *)work.pixels+y*work.stride_bytes,0,base.width*4u);
#else
        memcpy((au8 *)work.pixels+y*work.stride_bytes,
               (const au8 *)base.pixels+y*base.stride_bytes,base.width*4u);
#endif
    a_argb_rect dirty[4];unsigned dirty_count=0;
    for (unsigned n=FIRST_NATIVE_LAYER;n<2;++n) {
        if (layers[n].painted) dirty[dirty_count++]=layers[n].previous;
        layers[n].painted=0;
    }
    int enabled=access(NATIVE_WIDGET_LEASE_PATH,F_OK)==0;
    int map_hidden=1;
#ifndef ASCENT_NATIVE_PICKER_ONLY
    map_hidden=0;
    int visibility_fd=open(NATIVE_MAP_VISIBILITY_PATH,O_RDONLY);
    if (visibility_fd>=0) {
        char mode=0;
        if (read(visibility_fd,&mode,1)==1 && mode=='h') map_hidden=1;
        close(visibility_fd);
    }
#endif
    for (unsigned n=FIRST_NATIVE_LAYER;n<2;++n) {
        native_layer *layer=&layers[n];
        int was_ready=layer->ready;
        frame_refresh(layer,now);
        if (was_ready!=layer->ready)
            dprintf(logfd,"FRAME_READY layer=%s ready=%d age_ms=%lu seq=%lu ms=%lu\n",
                layer->name,layer->ready,layer->age,layer->consumer.last_seq,now);
        geometry_read(layer->geometry,&layer->x,&layer->y);
        if (!enabled || !layer->ready || (n==0 && map_hidden)) continue;
        a_frame_consumer *c=&layer->consumer;
        int maxx=fb.width>c->w ? (int)(fb.width-c->w) : 0;
        int maxy=fb.height>c->h ? (int)(fb.height-c->h) : 0;
        int x=layer->x<0 ? 0 : layer->x>maxx ? maxx : layer->x;
        int y=layer->y<0 ? 0 : layer->y>maxy ? maxy : layer->y;
        a_argb_view widget={layer->scratch,c->w,c->h,(au64)c->w*4u,layer->capacity};
        if (a_argb_compose(&work,&widget,x,y)) {
            layer->previous=(a_argb_rect){x,y,c->w,c->h};
            dirty[dirty_count++]=layer->previous;
            layer->painted=1;++layer->draws;
            if (layer->draws<=4)
                dprintf(logfd,"FRAME_DRAW layer=%s seq=%lu size=%ux%u x=%d y=%d tid=%ld\n",
                    layer->name,c->last_seq,c->w,c->h,x,y,syscall(SYS_gettid));
        }
    }
#ifdef ASCENT_NATIVE_UI_FOREGROUND
    /* The vendor UI owns foreground pixels, including menus. Its native
     * transparent areas expose widgets; opaque UI always wins. Compose once
     * after both widget layers so overlapping widgets cannot apply UI twice.
     * The clean native image is read-only throughout. */
    if (!a_argb_compose(&work,&base,0,0)) return;
#endif
    if (native_force_full_present)
        present_rectangle(&fb,&work,(a_argb_rect){0,0,fb.width,fb.height});
    for (unsigned n=0;!native_force_full_present && n<dirty_count;++n) {
        int duplicate=0;
        for (unsigned previous=0;previous<n;++previous)
            if (dirty[n].x==dirty[previous].x && dirty[n].y==dirty[previous].y &&
                dirty[n].width==dirty[previous].width && dirty[n].height==dirty[previous].height)
                duplicate=1;
        if (!duplicate) present_rectangle(&fb,&work,dirty[n]);
    }
    static au64 next_status;
    if (now<next_status) return;
    next_status=now+1000;
    char status[1400];
    int count=snprintf(status,sizeof status,
        "{\"scope\":\"bench_native_qt\",\"ms\":%lu,\"pid\":%d,\"tid\":%ld,"
        "\"width\":%u,\"height\":%u,\"lease\":%d,\"present_rows\":%lu,"
        "\"map\":{\"ready\":%d,\"painted\":%d,\"takes\":%lu,\"draws\":%lu,\"faults\":%lu},"
        "\"picker\":{\"ready\":%d,\"painted\":%d,\"takes\":%lu,\"draws\":%lu,\"faults\":%lu,\"alpha_pixels\":%lu,\"seq\":%lu,\"torn_failures\":%lu}}\n",
        now,getpid(),syscall(SYS_gettid),fb.width,fb.height,enabled,native_present_rows,
        layers[0].ready,layers[0].painted,layers[0].takes,layers[0].draws,layers[0].faults,
        layers[1].ready,layers[1].painted,layers[1].takes,layers[1].draws,layers[1].faults,
        layers[1].alpha_pixels,layers[1].consumer.last_seq,layers[1].consumer.torn_giveups);
    if (count<=0 || count>=(int)sizeof status) return;
    int fd=open(NATIVE_WIDGET_STATUS_NEW_PATH,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if (fd<0) return;
    if (write(fd,status,count)==count)
        rename(NATIVE_WIDGET_STATUS_NEW_PATH,NATIVE_WIDGET_STATUS_PATH);
    close(fd);
    count=snprintf(status,sizeof status,
        "status_version=1\nnative_qt_profile=1\ncap_position=1\ncap_resize=1\n"
        "cap_menu_aware=0\npid=%d\nnative_overlay_ms=%lu\nscreen_w=%u\nscreen_h=%u\nframe_w=%u\nframe_h=%u\n"
        "x=%d\ny=%d\nattached=%d\nmap_hidden=%d\nblits=%lu\n",
        getpid(),now,fb.width,fb.height,layers[0].consumer.w,layers[0].consumer.h,
        layers[0].previous.x,layers[0].previous.y,layers[0].ready,
        !enabled || map_hidden,layers[0].draws);
    if (count<=0 || count>=(int)sizeof status) return;
    fd=open(NATIVE_BRIDGE_STATUS_NEW_PATH,O_WRONLY|O_CREAT|O_TRUNC,0644);
    if (fd<0) return;
    if (write(fd,status,count)==count)
        rename(NATIVE_BRIDGE_STATUS_NEW_PATH,NATIVE_BRIDGE_STATUS_PATH);
    close(fd);
}
