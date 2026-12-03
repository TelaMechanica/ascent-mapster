/* ascent_map_engine.c — Ascent Pro/MAX split map engine.
 *
 * Separate AArch64 process. Reads the ATAK/OSMdroid SQLite tile store, decodes
 * JPEG tiles with the VRX's own QtGui, consumes telemetry, and publishes
 * 600x340 RGBA frames for the GlassesUI blit shim.
 *
 * The split-engine architecture is retained unchanged: this process does the
 * database, decode, geospatial and parsing work so that a fault here cannot
 * reach GlassesUI.
 *
 * CAPABILITY SURFACE, deliberately minimal and checkable in the ELF:
 * the engine binds three UDP ports and READS them. It has no sendto, no
 * connect, no ioctl and no tcsetattr, so it cannot originate network traffic,
 * cannot reach the AR8030 RPC, and cannot configure a serial port. BUILD.md
 * documents the check that enforces this.
 *
 * Red-team fixes carried here:
 *   P0-1 / F-FRAME-1  frames are published by rename, never O_TRUNC.
 *   P1-1 / F-TAP-2    live CRSF arrives over a fixed-size ring, not a capped file.
 *   P1-2 / F-WP-1     objects expire.
 *   P1-3 / F-WP-2     mission and external objects are separately partitioned.
 *   P1-4 / F-COT-3    one classifier drives both shape and colour.
 *   P1-5 / F-MAV-1    MAVLink CRC is validated.
 *   P0-3 / F-MAV-2    MAVLink v2 payloads are zero-extended.
 *   P1-6 / F-MAP-1    PARTIAL: the tile window is still fixed, but leaving it
 *                     now draws an explicit NO MAP DATA legend instead of a
 *                     silent dark field. Tile paging is NOT implemented.
 *   F-DOS-1           per-socket receive drains are bounded.
 *   F-SQL-*           the tile reader validates every offset; decoded tile
 *                     dimensions are checked before the row copy.
 *   F-PROJ-1          the heading arrow is built in map-pixel space.
 */
#include "ascent_types.h"
#include "ascent_sys.h"
#include "ascent_geo.h"
#include "ascent_crsf.h"
#include "ascent_aircraft_rc.h"
#include "ascent_map_rc_control.h"
#include "ascent_mavlink.h"
#include "ascent_msp.h"
#include "ascent_cot.h"
#include "ascent_objects.h"
#include "ascent_cot_clear.h"
#include "ascent_cot_network_os.h"
#ifdef ASCENT_LEGACY_COT_PACKET
#include "ascent_cot_packet_os.h"
#endif
#include "ascent_symbols.h"
#include "ascent_render.h"
#include "ascent_sqlite.h"
#include "ascent_ring.h"
#include "ascent_frame.h"
#include "ascent_tiles.h"
#include "ascent_imghdr.h"
#include "ascent_overlay.h"   /* a_cadence */
#include "ascent_mapoverlay.h" /* KMZ vector overlay layer */

/* ---- configuration ---------------------------------------------------- */
/* Overridable so the shipped build can point at persistent storage. /tmp is
 * tmpfs: a map written there is gone on the next power cycle, which is the
 * whole reason this had to be re-pushed by hand after every reboot. */
#ifndef DB_PATH
#define DB_PATH      "/tmp/map.sqlite"
#endif
#define LOG_PATH     "/tmp/ascent_map_engine.log"
/* The aircraft marker with no position: neutral grey, so it reads as absent
 * rather than as a second status colour competing with the freshness dot. */
#define A_NOFIX_GREY 0xFF909090u

/* THESE MUST NOT COLLIDE WITH THE VENDOR GROUND APPLICATION.
 *
 * 14550 and 14551 were the obvious choices - the MAVLink and CRSF defaults -
 * and they were wrong, because ar_ldy_gnd uses exactly those: 14550 appears at
 * four sites in the binary and 14551 at two. The Ground starts first at boot
 * but binds them LATER, when it enables telemetry, by which time this engine
 * owns them. Its bind then fails, net_enable_crsf_thread never starts, and the
 * unit silently loses CRSF telemetry to the radio while control keeps working,
 * because control is parsed on the UART and needs no socket.
 *
 * That was a real regression on a live aircraft: telemetry that had worked
 * before stopped the moment the map widget was installed, and the thread list
 * showed no CRSF thread at all. A port-ownership check does not catch it -
 * at any instant the map engine simply owns the port - so it has to be checked
 * against the VENDOR BINARY, not against the running socket table.
 *
 * 15550/15551/4242 appear nowhere in ar_ldy_gnd. Verify any future change the
 * same way before shipping it. */
#define MAV_PORT     15550
#define CRSF_PORT    15551
#define COT_PORT     4242
/* MSP_RAW_GPS fallback source over UDP. DISABLED by default (0): unlike
 * 15550/15551/4242 this port has NOT been checked against ar_ldy_gnd for a
 * collision, and the vendor-binary check (not a running-socket check) is the
 * only safe way to clear one -- see the collision note above. The real
 * on-device MSP source is the shared /dev/ttyS2 mirror ring, which is active
 * by default; set ASCENT_MSP_PORT to a vendor-verified free port to also take
 * MSP over UDP on the bench. */
#define MSP_PORT     0
/* The real ATAK mesh. 4242 above is this project's own forward from the PC. */
#define A_COT_MESH_PORT   6969
_Static_assert(A_COT_MESH_PORT == A_CNET_PORT, "mesh port contract");
#define A_COT_MESH_GROUP  "239.2.3.1"
/* The one-shot CoT request path and atomic claim consumer are defined in
 * ascent_cot_clear.h. A missing pending file alone is not an outcome proof. */
#define TICK_MS      50            /* 20 Hz */
#define DRAIN_MAX    64            /* datagrams per socket per tick (F-DOS-1) */
#define RING_MAX     32768         /* bytes drained from the ring per tick   */
#define STALE_MS     1000

/* PHASE 2: the fixed 6x4 tile mosaic is GONE.
 *
 * It pinned the map to a ~2.9 x 2.4 km window (red-team P1-6 / F-MAP-1) with
 * four hardcoded corner constants. Tiles are now paged on demand from whatever
 * the database holds, at whatever zoom levels it holds, so the aircraft can
 * range over the full extent of the tileset. ascent_tiles.c owns all of it;
 * this file owns only the render. The EPSG:4326 geodetic math those constants
 * encoded is preserved exactly and is asserted against them in test_tiles.c. */
#ifndef A_MAP_RC_CONFIG_PATH
#define A_MAP_RC_CONFIG_PATH "/usrdata/ascent/runtime/map_rc_zoom.conf"
#endif
#define ZOOMCTL_PATH "/tmp/ascent_map_zoom"
#define ZOOMCTL_POLL_MS 250

/* How see-through the map is, 0..255 in the alpha byte of every published
 * pixel. 255 is the historical behaviour and is the default, so a unit that
 * never hears about opacity behaves exactly as before.
 *
 * ITS OWN GUARD, DELIBERATELY. A_COT_CLEAR_PATH was once defined inside
 * #ifndef ZOOM_PATH and silently disappeared when the tests built with
 * -DZOOM_PATH. One control path, one guard. */
#ifndef A_OPACITY_PATH
#define A_OPACITY_PATH "/tmp/ascent_map_opacity"
#endif
#ifndef A_OPACITY_POLL_MS
#define A_OPACITY_POLL_MS 250
#endif

/* KMZ vector overlay control file, written by the host (ascent_control import),
 * polled here. Same read-only, act-on-change discipline as the zoom/opacity
 * controls. One guard per path (the A_COT_CLEAR lesson). */
#ifndef A_OVERLAY_PATH
#define A_OVERLAY_PATH "/tmp/ascent_map_overlay"
#endif
#ifndef A_OVERLAY_POLL_MS
#define A_OVERLAY_POLL_MS 300
#endif

#define QIMAGE_FORMAT_ARGB32 5



/* ---- logging ----------------------------------------------------------- */
static void logs(const char *s)
{
    int fd = open(LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    ausize n = a_strnlen(s, 512);
    if (write(fd, s, n) < 0) { /* logging must never affect control flow */ }
    if (write(fd, "\n", 1) < 0) { }
    close(fd);
}
static void logf2(const char *a, au64 v)
{
    char b[256]; ausize n = a_strlcpy(b, a, sizeof b);
    (void)n; ausize l = a_strnlen(b, sizeof b);
    char t[24]; int k = 0;
    if (v == 0) t[k++] = '0';
    while (v && k < 20) { t[k++] = (char)('0' + v % 10); v /= 10; }
    while (k && l + 1 < sizeof b) b[l++] = t[--k];
    b[l] = 0;
    logs(b);
}

/* ---- vehicle state ----------------------------------------------------- */
typedef struct {
    double lat, lon;
    au16   course_cd;
    au8    satellites, fix;
    au64   last_ms;
    int    valid;
    int    source;            /* 1 = MAVLink, 2 = CRSF, 3 = MSP (fallback) */
} vehicle;
static vehicle VS;
static a_objstore OBJ;
static a_crsf_parser CRSF;
static a_mav_parser  MAV;
static a_msp_parser  MSP;
static a_ring_reader RING;
static a_ring_reader RC_RING;
static a_aircraft_rc AIR_RC;
static au64 rc_ring_attach_at;
static a_sqlite      DB;
static a_tile_pager  TILES;
static a_cadence     RENDER_CAD;
static au64 NOW;
static int  DB_FD = -1;
static au64 next_zoomctl;
static char zoomctl_last[24];
static au64 next_opacity;
static char opacity_last[24];
static a_ovl_store OVL;           /* KMZ vector overlay layer                 */
static au64 next_overlay;
static au64 overlay_sig;          /* FNV-1a of the last accepted overlay file */
static au32 overlay_len_last;
static au32 Opacity255 = 255;   /* fully opaque = what shipped */
/* render-path instrumentation, reported in the STAT block */
static au64 st_frames_published, st_render_us_max, st_prepare_us_max;
/* Tile-header gate counters. tile_hdr_unknown climbing means the store holds a
 * container we do not recognise - report its first 16 bytes; tile_hdr_reject
 * means the dimensions are outside what a tile cell can hold. */
static au64 st_tile_hdr_unknown, st_tile_hdr_reject, st_tile_decode_reject;
static au64 st_render_us_tot, st_prepare_us_tot, st_render_n;
static int mav_fd = -1, crsf_fd = -1, cot_fd = -1, msp_fd = -1;
/* The ATAK mesh socket, separate from cot_fd: 6969 multicast is the real
 * network, 4242 unicast is this project's forward from a PC. Both feed the
 * same parser, so a receiver works with a PC, without one, or with both. */
static int mesh_fd = -1;
static a_cnet CNET;
#ifdef ASCENT_LEGACY_COT_PACKET
static a_cotp_net COT_PACKET;
#endif
static au64 st_cot_mesh_datagrams, st_cot_forward_datagrams, st_cot_mesh_last_ms, st_cot_forward_last_ms;
static au64 st_cot_contacts_in_frame;
static au64 ring_idle_since;
static au64 st_cot_datagrams, st_mav_datagrams, st_crsf_datagrams, st_ring_bytes;
static au64 st_msp_datagrams;

static void set_pos(double lat, double lon, au16 course, int have_course, int src)
{
    if (!a_sane_ll(lat, lon)) return;
    VS.lat = lat; VS.lon = lon;
    if (have_course) VS.course_cd = (au16)(course % 36000u);
    VS.last_ms = NOW; VS.valid = 1; VS.source = src;
}

/* ---- telemetry sinks ---------------------------------------------------- */
static void mav_position(void *u, double lat, double lon, au16 c, int cv,
                         au8 sats, au8 fix, au32 msgid)
{ (void)u; (void)msgid; VS.satellites = sats; VS.fix = fix; set_pos(lat, lon, c, cv, 1); }
static void mav_mcount(void *u, au16 n, au8 mt)
{ (void)u; if (mt == A_MISSION_TYPE_MISSION) a_obj_mission_begin(&OBJ, n, NOW); }
static void mav_mclear(void *u, au8 mt)
{ (void)u; if (mt == A_MISSION_TYPE_MISSION) a_obj_mission_clear(&OBJ); }
static void mav_mitem(void *u, au16 seq, au16 cmd, au8 fr, au8 mt,
                      double lat, double lon, float alt)
{ (void)u; (void)mt; a_obj_mission_item(&OBJ, seq, cmd, fr, lat, lon, alt, NOW); }

/* ---- flight state, published for the overlay shim ------------------------
 * The shim decides whether the map may be hidden, and it must not hide it while
 * the aircraft is flying. The shim cannot know that by itself: it lives inside
 * GlassesUI and sees widgets, not telemetry. This engine sees the telemetry and
 * not the widgets. So the one fact crosses between them.
 *
 * A FILE, matching the already-proven zoom control rather than inventing a
 * second IPC style. Two integers: armed, and the monotonic millisecond the
 * reading was taken. The timestamp is what makes the reading refusable -- the
 * shim treats anything older than two heartbeats as UNKNOWN and falls back to
 * its heuristic, which is why a disconnected link cannot leave the map pinned
 * on by a stale "armed".
 *
 * Written on every heartbeat, armed or not, because freshness is half the
 * message. Best effort throughout: a failure here must never disturb the
 * telemetry path, and the shim already treats a missing file as unknown. */
#define FLIGHT_STATE_PATH "/tmp/ascent_flight_state"
static int  FlightArmed = -1;          /* -1 = nothing published yet */
static au64 FlightWrites, FlightWriteFails;

/* Decimal, by hand. This translation unit is built -ffreestanding with no
 * stdio, which is deliberate and documented in BUILD_ALL.sh -- the shipped
 * binaries must not depend on the cross toolchain's libc version matching the
 * VRX's. Returns the number of characters written. */
static int put_u64(char *b, int at, au64 v)
{
    char tmp[24];
    int n = 0;
    if (!v) { b[at] = '0'; return 1; }
    while (v && n < (int)sizeof tmp) { tmp[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (int i = 0; i < n; i++) b[at + i] = tmp[n - 1 - i];
    return n;
}

static void publish_flight_state(int armed)
{
    char b[40];
    int n = 0, fd;
    /* O_TRUNC, and the record is tiny, so a reader can never see the tail of a
     * previous longer one. A reader that catches a partial write parses fewer
     * than two integers and treats the state as unknown, which is the safe
     * side: unknown falls back to the menu heuristic, it never means armed. */
    fd = open(FLIGHT_STATE_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { FlightWriteFails++; return; }
    b[n++] = armed ? '1' : '0';
    b[n++] = ' ';
    n += put_u64(b, n, a_now_ms());
    b[n++] = '\n';
    if (write(fd, b, (ausize)n) == n) FlightWrites++;
    else FlightWriteFails++;
    close(fd);
}

static void mav_armed(void *u, int armed)
{
    (void)u;
    FlightArmed = armed ? 1 : 0;
    publish_flight_state(FlightArmed);
}
static const a_mav_sink MAVSINK = { .position = mav_position,
                                    .mission_count = mav_mcount,
                                    .mission_clear = mav_mclear,
                                    .mission_item = mav_mitem,
                                    .armed = mav_armed,
                                    .user = 0 };

static void cot_object(void *u, const char *uid, ausize ul, const char *type,
                       const char *cs, double lat, double lon, au64 ttl)
{ (void)u; a_obj_ext_update(&OBJ, uid, ul, type, cs, lat, lon, ttl, NOW); }
/* The TAK path. Carries the team, which is what decides whether this contact
 * draws as a team-coloured circle or as a 2525 symbol. */
static void cot_object_ex(void *u, const char *uid, ausize ul, const char *type,
                          const char *cs, const char *team,
                          double lat, double lon, au64 ttl)
{ (void)u; a_obj_ext_update_team(&OBJ, uid, ul, type, cs, team,
                                 lat, lon, ttl, NOW); }
static void cot_remove(void *u, const char *uid, ausize ul)
{ (void)u; a_obj_ext_remove(&OBJ, uid, ul); }
static const a_cot_sink COTSINK = { .object    = cot_object,
                                    .remove    = cot_remove,
                                    .object_ex = cot_object_ex,
                                    .user      = 0 };
static a_cot_stats COTST;
#ifdef ASCENT_LEGACY_COT_PACKET
static void cot_packet_sink(void *user,const au8 *data,ausize n)
{
    (void)user;
    st_cot_datagrams++;st_cot_mesh_datagrams++;st_cot_mesh_last_ms=NOW;
    a_cot_parse((const char*)data,n,&COTSINK,&COTST);
}
#endif

static void ring_sink(void *u, const au8 *p, ausize n)
{ (void)u; st_ring_bytes += n; a_crsf_feed(&CRSF, p, n);
  /* Same bytes to the MSP parser: if DisplayPort/MSP is multiplexed onto ttyS2
   * alongside CRSF, those frames are already here. Both protocols are framed and
   * self-synchronising, so each ignores the other's frames. If no MSP rides this
   * port the parser simply never fires -- zero cost, no effect on CRSF. */
  a_msp_feed(&MSP, p, n); }

static void aircraft_rc_sink(void *u, const au8 *p, ausize n)
{ (void)u; a_aircraft_rc_feed(&AIR_RC, p, n, NOW); }

/* ---- sockets ------------------------------------------------------------ */
static int udp_bind(int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    /* SO_REUSEADDR before bind: a multicast group is shared, and a vendor
     * process already holding the same port must not make this a hard
     * failure. It is set unconditionally so the unicast and multicast paths
     * behave the same way. */
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct a_cnet_sockaddr a;
    a_memset(&a, 0, sizeof a);
    a.family = AF_INET;
    a.port = (au16)(((port & 0xFF) << 8) | ((port >> 8) & 0xFF));
    a.addr = 0;
    if (bind(fd, (const void *)&a, sizeof a) != 0) { close(fd); return -1; }
    return fd;
}

/* A port may be overridden, or disabled outright with 0, without a rebuild -
 * so a future vendor collision can be worked around on the unit. */
static int port_from_env(const char *name, int dflt)
{
    const char *e = getenv(name);
    int v = 0;
    if (!e || !e[0]) return dflt;
    while (*e >= '0' && *e <= '9') { v = v * 10 + (*e - '0'); e++; }
    if (v < 0 || v > 65535) return dflt;
    return v;
}

static void telemetry_init(void)
{
#ifdef ASCENT_LEGACY_COT_PACKET
    a_cotp_net_init(&COT_PACKET);
#endif
    a_crsf_init(&CRSF);
    AIR_RC.epoch = a_now_ms();
    a_aircraft_rc_reset(&AIR_RC);
    a_ring_reader_init(&RC_RING, A_RING_PATH_RX);
    { const char *e = getenv("ASCENT_CRSF_ADDR_ANY");
      if (e && e[0] == '1') {
          a_crsf_set_addr_policy(&CRSF, A_CRSF_ADDR_ANY);
          logs("ENGINE CRSF address filter DISABLED by ASCENT_CRSF_ADDR_ANY=1");
      } }
    a_mav_init(&MAV);
    a_msp_init(&MSP);
    a_obj_init(&OBJ);
    a_ovl_reset(&OVL);              /* overlay layer starts empty but VISIBLE */
    /* F-ENG-1: the mirror direction is a parameter, not a hardcoded path.
     * The tap writes TX and RX to SEPARATE rings so the two byte streams are
     * never interleaved; the operator selects which one carries the CRSF
     * telemetry on this airframe. Default TX, which is the direction the
     * bench observed. */
    { const char *sel = getenv("ASCENT_CRSF_RING");
      const char *path = A_RING_PATH_TX;
      int is_rx = 0;
      if (sel && (sel[0]=='r' || sel[0]=='R')) { path = A_RING_PATH_RX; is_rx = 1; }
      else if (sel && sel[0]=='/')             { path = sel; }
      a_ring_reader_init(&RING, path);
      logs(is_rx ? "ENGINE CRSF ring: RX" : "ENGINE CRSF ring: TX");
      if (a_ring_reader_attach(&RING)) logs("ENGINE CRSF ttyS2 ring attached");
      else                             logs("ENGINE CRSF ttyS2 ring not present yet"); }
    { int mp = port_from_env("ASCENT_MAV_PORT",  MAV_PORT);
      int cp = port_from_env("ASCENT_CRSF_PORT", CRSF_PORT);
      int tp = port_from_env("ASCENT_COT_PORT",  COT_PORT);
      /* 0 means DO NOT BIND. udp_bind(0) would take an ephemeral port, which
       * is not the same thing and would leave the listener silently useless. */
      mav_fd  = mp ? udp_bind(mp) : -1;
      crsf_fd = cp ? udp_bind(cp) : -1;
      cot_fd  = tp ? udp_bind(tp) : -1;
      /* MSP fallback over UDP: opt-in only (default port 0 == do not bind), see
       * the MSP_PORT note. The ring-share path above is the default MSP source. */
      { int sp = port_from_env("ASCENT_MSP_PORT", MSP_PORT);
        msp_fd = sp ? udp_bind(sp) : -1;
        if (sp && msp_fd >= 0) logf2("ENGINE MSP fallback UDP bound port=", (au64)sp);
        else if (sp)           logs("ENGINE WARN MSP bind failed"); }
      /* Report the port actually bound. Hardcoded numbers in these lines
       * would now be a lie, and a log that misstates which port is held is
       * exactly what made the collision with ar_ldy_gnd hard to see. */
      if (mav_fd  >= 0) logf2("ENGINE MAVLink UDP bound port=", (au64)mp);
      else              logs("ENGINE WARN MAVLink bind failed");
      if (crsf_fd >= 0) logf2("ENGINE CRSF bench UDP bound port=", (au64)cp);
      else              logs("ENGINE WARN CRSF bind failed");
      if (cot_fd  >= 0) logf2("ENGINE CoT UDP bound port=", (au64)tp);
      else              logs("ENGINE WARN CoT bind failed");

      /* The PC forward remains unicast-only on 4242. Receiver-owned mesh
       * membership is explicit per interface and reconciled as APs come up. */
      a_cnet_init(&CNET, getenv("ASCENT_COT_GROUP"), getenv("ASCENT_COT_GROUP_IF"));
      a_cnet_poll_os(&CNET, NOW); mesh_fd = CNET.fd;
      logs(!CNET.config_valid ? "ENGINE CoT mesh configuration invalid" :
           CNET.enabled ? "ENGINE CoT mesh automatic interface reconciliation enabled" :
                          "ENGINE CoT mesh explicitly disabled"); }

}

static au8 RXBUF[A_COT_MAX_DOC];

static void telemetry_poll(void)
{
    a_cnet_poll_os(&CNET, NOW); mesh_fd = CNET.fd;
#ifdef ASCENT_LEGACY_COT_PACKET
    a_cotp_sync(&COT_PACKET,&CNET,a_cnet_kernel_mc_errno,NOW);
#endif
    /* Controller bytes travel into Ground: read the existing RX mirror,
     * independently of the position parser's configurable TX/RX selection.
     * Never open a UART or merge different byte streams into one parser. */
    if (!RC_RING.ok) {
        if (NOW - rc_ring_attach_at >= 1000u) {
            rc_ring_attach_at = NOW;
            a_aircraft_rc_reset(&AIR_RC);
            a_ring_reader_attach(&RC_RING);
        }
    } else {
        int restart = 0;
        ausize count = a_ring_read(&RC_RING, RING_MAX, &restart, aircraft_rc_sink, 0);
        if (restart) a_aircraft_rc_reset(&AIR_RC);
        if (count) rc_ring_attach_at = NOW;
        if (NOW - rc_ring_attach_at > 5000u) {
            a_ring_reader_detach(&RC_RING);
            a_aircraft_rc_reset(&AIR_RC);
        }
    }
    /* live CRSF from the non-consuming UART mirror */
    if (!RING.ok) {
        /* permanent recovery: the ring may appear, or be recreated, at any time */
        if (NOW - ring_idle_since > 1000) { ring_idle_since = NOW; a_ring_reader_attach(&RING); }
    } else {
        int restarted = 0;
        ausize got = a_ring_read(&RING, RING_MAX, &restarted, ring_sink, 0);
        if (restarted) { a_crsf_resync(&CRSF); a_msp_resync(&MSP); logs("ENGINE CRSF stream resync"); }
        if (got) ring_idle_since = NOW;
        else if (NOW - ring_idle_since > 5000) {
            /* The writer may have been replaced along with the backing file.
             * Re-attaching by path is how we follow that. */
            ring_idle_since = NOW;
            a_ring_reader_detach(&RING);
            a_ring_reader_attach(&RING);
            a_crsf_resync(&CRSF);
            a_msp_resync(&MSP);
        }
    }

    /* bounded drains (F-DOS-1): a flood costs at most DRAIN_MAX per tick.
     * Pass 3 is the ATAK mesh, drained on the same budget as the rest -- a
     * busy mesh must not be able to starve telemetry. */
    for (int pass = 0; pass < 4; pass++) {
        int fd = pass == 0 ? mav_fd : (pass == 1 ? crsf_fd
                                     : (pass == 2 ? cot_fd : mesh_fd));
        if (fd < 0) continue;
        for (int k = 0; k < DRAIN_MAX; k++) {
            assize n = recvfrom(fd, RXBUF, sizeof RXBUF, MSG_DONTWAIT, 0, 0);
            if (n <= 0) break;
            if (pass == 0)      { st_mav_datagrams++;  a_mav_feed(&MAV, RXBUF, (ausize)n, &MAVSINK); }
            else if (pass == 1) { st_crsf_datagrams++; a_crsf_feed(&CRSF, RXBUF, (ausize)n); }
            else                {
                st_cot_datagrams++;
                if (pass == 2) { st_cot_forward_datagrams++; st_cot_forward_last_ms = NOW; }
                else { st_cot_mesh_datagrams++; st_cot_mesh_last_ms = NOW; }
                a_cot_parse((const char*)RXBUF, (ausize)n, &COTSINK, &COTST);
            }
            /* passes 2 and 3 are both CoT and share one parser and one stats
             * block: an operator asking "is the map seeing players" does not
             * care which socket carried them. */
        }
    }

#ifdef ASCENT_LEGACY_COT_PACKET
    a_cotp_drain(&COT_PACKET,NOW,RXBUF,sizeof RXBUF,DRAIN_MAX,cot_packet_sink,0);
#endif
    /* MSP fallback over UDP (opt-in; -1 == not bound), same bounded drain. */
    if (msp_fd >= 0) {
        for (int k = 0; k < DRAIN_MAX; k++) {
            assize n = recvfrom(msp_fd, RXBUF, sizeof RXBUF, MSG_DONTWAIT, 0, 0);
            if (n <= 0) break;
            st_msp_datagrams++; a_msp_feed(&MSP, RXBUF, (ausize)n);
        }
    }

    /* CRSF parser owns the freshest position */
    static au64 last_crsf_update;
    if (CRSF.gps_updates != last_crsf_update) {
        last_crsf_update = CRSF.gps_updates;
        VS.satellites = CRSF.gps.satellites;
        /* Prefer the flight controller's true yaw (ATTITUDE 0x1E) for the arrow when
         * present; fall back to GPS course-over-ground. Yaw is where the airframe points,
         * course is where it moves -- the arrow wants the former. att_updates == 0 keeps
         * the exact prior GPS-course behaviour, so this cannot regress a working map. */
        au16 heading = CRSF.att_updates ? CRSF.att.yaw_cd : CRSF.gps.course_cd;
        set_pos(CRSF.gps.lat, CRSF.gps.lon, heading, 1, 2);
    }

    /* MSP_RAW_GPS is a FALLBACK own-ship source: it fills the position ONLY when
     * neither MAVLink nor CRSF has a fresh fix, so it can never clobber a live
     * primary source. Runs after the CRSF poll so that within one tick a primary
     * fix always wins; the freshness guard is the real enforcement. */
    static au64 last_msp_update;
    if (MSP.gps_updates != last_msp_update) {
        last_msp_update = MSP.gps_updates;
        int primary_fresh = VS.valid && (VS.source == 1 || VS.source == 2)
                            && (NOW - VS.last_ms) < STALE_MS;
        if (!primary_fresh) {
            VS.satellites = MSP.gps.satellites;
            VS.fix        = MSP.gps.fix;
            set_pos(MSP.gps.lat, MSP.gps.lon, MSP.gps.course_cd, 1, 3);
        }
    }

    /* A CLEAR REQUESTED FROM OUTSIDE.
     *
     * A dropped TAK point carries whatever `stale` its sender chose, and a
     * route marker's is long on purpose. Flight 1's five route points are
     * flight 2's clutter, and with A_EXT_CAP at 64 they are also capacity.
     * Waiting out the 24 h ceiling is not an answer and neither is a power
     * cycle in the middle of a sortie. */
    {
        au32 gone = 0;
        int consumed = a_cot_clear_consume(&OBJ, &gone);
        if (consumed > 0) logf2("ENGINE CoT cleared n=", (au64)gone);
        else if (consumed < 0) logf2("ENGINE CoT clear request invalid n=", 0);
    }

    a_obj_mission_tick(&OBJ, NOW);
    a_obj_expire(&OBJ, NOW);
}

/* ---- Qt image decode ---------------------------------------------------- */
#ifndef ASCENT_PORTABLE_TILES
/* EXACTLY the five symbols the hardware-proven POC used, and no others.
 *
 * All five are NON-const (_ZN6QImage...). The three const-qualified accessors
 * Phase 1 added for F-SQL-3 - _ZNK6QImage5widthEv, _ZNK6QImage6heightEv,
 * _ZNK6QImage13bytesPerLineEv - do not exist in this device's
 * libQt5Gui.so.5.15.10 and are GONE. Their job is done by ascent_imghdr.c,
 * which reads the tile's own header before the decode instead of asking Qt
 * after it. See ascent_imghdr.h for the full reasoning.
 *
 * DO NOT add a Qt symbol here without bench evidence that it resolves on the
 * target. BUILD_ALL.sh fails the build if a forbidden one reappears. */
typedef void  (*fn_ctor0)(void*);
typedef void  (*fn_dtor)(void*);
typedef au8  *(*fn_bits)(void*);
typedef au8   (*fn_load)(void*, const au8*, int, const char*);
typedef au8   (*fn_conv)(void*, int, au32);
static fn_ctor0 q_ctor0; static fn_dtor q_dtor; static fn_bits q_bits;
static fn_load q_load;   static fn_conv q_conv;

static int qt_init(void)
{
    void *core = dlopen("/usr/lib/libQt5Core.so.5", RTLD_NOW | RTLD_GLOBAL);
    void *gui  = dlopen("/usr/lib/libQt5Gui.so.5",  RTLD_NOW | RTLD_GLOBAL);
    if (!core || !gui) { logs("ENGINE FAIL dlopen Qt"); return 0; }
    q_ctor0 = (fn_ctor0)dlsym(gui, "_ZN6QImageC1Ev");
    q_dtor  = (fn_dtor) dlsym(gui, "_ZN6QImageD1Ev");
    q_bits  = (fn_bits) dlsym(gui, "_ZN6QImage4bitsEv");
    q_load  = (fn_load) dlsym(gui, "_ZN6QImage12loadFromDataEPKhiPKc");
    q_conv  = (fn_conv) dlsym(gui, "_ZN6QImage23convertToFormat_inplaceENS_6FormatE6QFlagsIN2Qt19ImageConversionFlagEE");
    /* Five symbols, exactly the hardware-proven set. Each is named
     * individually in the failure log so a future ABI problem says WHICH one
     * rather than just "Qt symbols". */
    if (!q_ctor0) { logs("ENGINE FAIL Qt symbol QImage::QImage()"); return 0; }
    if (!q_dtor)  { logs("ENGINE FAIL Qt symbol QImage::~QImage()"); return 0; }
    if (!q_bits)  { logs("ENGINE FAIL Qt symbol QImage::bits()"); return 0; }
    if (!q_load)  { logs("ENGINE FAIL Qt symbol QImage::loadFromData()"); return 0; }
    if (!q_conv)  { logs("ENGINE FAIL Qt symbol QImage::convertToFormat_inplace()"); return 0; }
    logs("ENGINE Qt image symbols resolved (5, proven set)");
    return 1;
}

/* Qt-backed tile decoder. This is the ONLY place the engine decodes an image,
 * and it is the hardware-proven path: the device's own QtGui does the work.
 *
 * STRIDE CONTRACT (ascent_tiles.h): rows are written at A_TILE_PX stride into
 * the top-left of the destination, not at the image's own width.
 *
 * F-SQL-3 is preserved and tightened: the pre-fix loader assumed every decoded
 * tile was exactly 256x256 and copied 256 rows of 1024 bytes regardless, which
 * over-reads a smaller tile's buffer. Nothing is copied that the decoder did
 * not report, and a tile larger than A_TILE_PX is refused outright rather than
 * cropped, because a tileset whose tiles are bigger than the grid assumes a
 * different layout and quietly cropping it would misplace the map. */
static int qt_decode(void *user, const au8 *blob, au32 blen,
                     au32 *dst, au32 dst_cap_px, au32 *w, au32 *h)
{
    (void)user;
    if (!blob || blen == 0 || !dst) return 0;

    /* 1. Learn the geometry from the tile's OWN header, BEFORE decoding.
     *
     *    This is what replaced QImage::width/height/bytesPerLine, which do not
     *    resolve on the target (see ascent_imghdr.h). It closes F-SQL-3 more
     *    tightly than they did: an oversize or absurd tile is refused here,
     *    before a decode buffer is ever allocated for it. */
    a_img_hdr ih;
    if (!a_img_hdr_parse(blob, blen, &ih)) { st_tile_hdr_unknown++; return 0; }
    if (!a_img_hdr_ok(&ih, A_TILE_PX))     { st_tile_hdr_reject++; return 0; }
    if ((au64)ih.h * A_TILE_PX > (au64)dst_cap_px) { st_tile_hdr_reject++; return 0; }

    /* 2. Decode with the proven five, and with the proven CALL SHAPE: the
     *    format string is passed explicitly, exactly as the POC passed
     *    "JPEG". We know the container because we just parsed it, so this is
     *    not a guess and it is not the auto-sniff Phase 2 briefly used. */
    void *im = malloc(4096);
    if (!im) return 0;
    q_ctor0(im);
    int ok = 0;
    if (q_load(im, blob, (int)blen, ih.qt_format) &&
        q_conv(im, QIMAGE_FORMAT_ARGB32, 0)) {
        au8 *bits = q_bits(im);
        if (bits) {
            /* 3. Stride is width*4. For Qt's 32-bit formats that is exact:
             *    QImageData::create computes ((w*32+31)>>5)<<2 == w*4, with no
             *    padding possible. And it is memory-safe regardless - copying
             *    h rows at w*4 touches h*w*4 bytes of a buffer Qt sized at
             *    bytes_per_line*h >= w*4*h, so a padded build could only shear
             *    the image, never over-read it. */
            ausize src_stride = (ausize)ih.w * 4u;
            for (au32 y = 0; y < ih.h; y++)
                a_memcpy(dst + (ausize)y * A_TILE_PX,
                         bits + (ausize)y * src_stride, src_stride);
            *w = ih.w; *h = ih.h;
            ok = 1;
        }
    }
    q_dtor(im); free(im);
    if (!ok) st_tile_decode_reject++;
    return ok;
}

#else
#include "ascent_portable_decode.h"
static int qt_init(void)
{
    logs("ENGINE bounded portable JPEG/PNG decoder (display unqualified)");
    return 1;
}
static int qt_decode(void *user, const au8 *blob, au32 blen,
                     au32 *dst, au32 cap, au32 *w, au32 *h)
{
    int ok = a_portable_decode(user, blob, blen, dst, cap, w, h);
    if (!ok) st_tile_decode_reject++;
    return ok;
}
#endif

/* Phase2E: the published frame geometry is a runtime value. It is chosen
 * ONCE at startup and never changes for the life of the producer, because a
 * consumer follows a geometry change by re-attaching to a new producer
 * instance - the instance_id mechanism the transport already has. Changing
 * it in place would mean resizing a live mapping under a reader. */
static au32 FrameW = A_FRAME_W, FrameH = A_FRAME_H;

/* Phase2F: live resize. The engine owns the producer lifecycle, so a size
 * change is handled here rather than by having the transport restart the
 * process. It is delivered exactly the way Phase2E proved a resize travels -
 * as a NEW PRODUCER INSTANCE - so the consumer follows it through the
 * instance_id path that already exists. Nothing resizes a live mapping under
 * a reader. */
/* ---- dataset activation (hot swap) --------------------------------------
 * A deploy writes this file; the engine notices and switches dataset without
 * anyone restarting anything. The ENGINE DOES NOT PARSE THE PACKAGE: its
 * SQLite reader is a minimal b-tree walker that fetches tiles by integer
 * rowid, and ATAK_metadata is a TEXT table it cannot read. The deploy layer
 * has real SQLite, reads the package's declared metadata there, and states it
 * here. That is the contract: package -> deploy layer -> engine.
 *
 * Activation is all-or-nothing. The new database is opened and its tile cache
 * built BEFORE anything touches the live one, so a bad package leaves the
 * current map on screen instead of blanking the display. */
/* The control file naming the active dataset. It must live wherever the
 * dataset does: if the map survives a reboot but the file saying which map to
 * load does not, the engine comes back idle with a perfectly good map on disk. */
#ifndef DATASET_PATH
#define DATASET_PATH     "/tmp/ascent_map_dataset"
#endif
#define DATASET_POLL_MS  1000u
#define DATASET_MAX      1024
static au64 next_dsctl;
static char dsctl_last[DATASET_MAX];
static au64 st_dataset_gen, st_dataset_swaps, st_dataset_fail;
static char ds_name[64]  = "fixture";
static char ds_path[192] = DB_PATH;
static char ds_proj[16]  = "EPSG:4326";
static au32 ds_tilecount;
static char ds_error[112];
static double ds_clat, ds_clon;
static int ds_have_centre;

#define SIZECTL_PATH     "/tmp/ascent_map_size"
#define SIZECTL_POLL_MS  500u
static au64 next_sizectl;
static char sizectl_last[24];
static au64 st_resizes, st_resize_rejects;

/* Minimal signed decimal parser. No strtod: this build links no libm and the
 * only input is an operator-set environment variable. Returns 0 on anything
 * it does not fully understand, so a typo leaves the default in place rather
 * than silently centring the map on 0,0. */
static int parse_double(const char *s, double *out)
{
    if (!s || !*s) return 0;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') { s++; }
    if (!*s) return 0;
    double whole = 0.0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') { whole = whole * 10.0 + (*s - '0'); s++; digits++; }
    if (*s == '.') {
        s++;
        double scale = 0.1;
        while (*s >= '0' && *s <= '9') { whole += (*s - '0') * scale; scale *= 0.1; s++; digits++; }
    }
    if (!digits || *s) return 0;          /* trailing junk is a typo, not a value */
    *out = neg ? -whole : whole;
    return 1;
}

static au32 env_u32(const char *name, au32 dflt, au32 lo, au32 hi)
{
    const char *e = getenv(name);
    if (!e || !e[0]) return dflt;
    au64 v = 0; int any = 0;
    for (const char *t = e; *t; t++) {
        if (*t < '0' || *t > '9') { any = 0; break; }
        any = 1; v = v * 10u + (au64)(*t - '0');
        if (v > 0xFFFFFFFFull) { any = 0; break; }
    }
    if (!any) return dflt;
    if ((au32)v < lo) return lo;
    if ((au32)v > hi) return hi;
    return (au32)v;
}

/* The wire contract. Ascent Control never sees this enum; it sends a string.
 * An unrecognised value is refused by the caller, never defaulted -- drawing a
 * package in the wrong projection puts the aircraft in the wrong place. */
static void dataset_seed_from_control(void);   /* defined with the poll below */

static int projection_known(const char *p)
{
    return a_streq(p, "EPSG:4326") || a_streq(p, "EPSG:3857");
}

static a_tile_scheme scheme_for(const char *p)
{
    return a_streq(p, "EPSG:3857") ? A_TS_MERCATOR : A_TS_GEODETIC;
}

static int open_fail_logged;
/* The control file names a map and that file is not there. Its OWN flag, not
 * ds_error: wait_for_map() treats any ds_error as a refusal, so reporting this
 * as an error would make the very deploy that restores the file fail at once.
 * Measured on a MAX HF 2026-10-11: the dataset file still named map_a.sqlite,
 * /opt/ascent/maps was empty, and the engine sat in its idle loop saying
 * nothing while the glasses showed MAP ENGINE NOT RUNNING. */
static int ds_file_missing;

static int tiles_open(void)
{
    dataset_seed_from_control();
    DB_FD = open(ds_path, O_RDONLY);
    if (DB_FD < 0) {
        ds_file_missing = ds_path[0] != 0;
        /* Logged ONCE per dry spell. The idle wait below retries at 20 Hz, and
         * logging each miss filled 44 KB of a tmpfs in under a minute. */
        if (!open_fail_logged) { logs("ENGINE FAIL open map.sqlite"); open_fail_logged = 1; }
        return 0;
    }
    open_fail_logged = 0;
    ds_file_missing = 0;
    if (!a_sql_open(&DB, DB_FD)) {
        logs("ENGINE FAIL sqlite header/tiles root");
        close(DB_FD); DB_FD = -1; return 0;
    }
    au32 slots = env_u32("ASCENT_TILE_SLOTS", A_TILE_SLOTS_DEF,
                         A_TILE_SLOTS_MIN, A_TILE_SLOTS_MAX);
    /* Which tile grid the package uses. The ATAK/OSMdroid store this engine was
     * proven against is EPSG:4326 geodetic; every ordinary slippy-map source
     * (Bing, Google, USGS, and the rest of the bundled set) is EPSG:3857 Web
     * Mercator. The two disagree about the grid shape AND the latitude mapping,
     * so a Mercator package read as geodetic finds no tiles at all -- which is
     * exactly what a freshly built package did on the bench: file intact,
     * decodefail 0, every lookup absent.
     *
     * The tiles module deliberately infers nothing, so the scheme is told to it.
     * Default stays GEODETIC so every package proven to date keeps working. */
    /* From the dataset's DECLARED projection. ASCENT_TILE_SCHEME remains only
     * as a bench override for a package that declares nothing. */
    a_tile_scheme scheme = scheme_for(ds_proj);
    { const char *ts = getenv("ASCENT_TILE_SCHEME");
      if (ts && (ts[0]=='m' || ts[0]=='M')) scheme = A_TS_MERCATOR; }
    logs(scheme == A_TS_MERCATOR ? "ENGINE tile scheme=mercator (EPSG:3857)"
                                 : "ENGINE tile scheme=geodetic (EPSG:4326)");
    if (!a_tiles_init(&TILES, &DB, scheme, qt_decode, ASCENT_NULL,
                      slots, A_TILE_NEG_DEF)) {
        logs("ENGINE FAIL tile cache alloc"); return 0;
    }
    TILES.loads_per_tick = env_u32("ASCENT_TILE_LOADS", A_TILE_LOADS_DEF, 1, 64);
    TILES.prefetch       = env_u32("ASCENT_TILE_PREFETCH", 1, 0, 1) ? 1 : 0;

    au32 n = a_tiles_discover(&TILES);
    if (n == 0) {
        /* Not fatal. An empty or unreadable tileset must show NO MAP DATA, not
         * refuse to start: the overlay still carries telemetry and objects. */
        logs("ENGINE WARN no tile zoom levels found - map will show NO MAP DATA");
        st_dataset_gen++;
        return 1;
    }
    logf2("ENGINE tile zoom levels found: ", (au64)n);
    logf2("ENGINE min_zoom=", (au64)TILES.zmin);
    logf2("ENGINE max_zoom=", (au64)TILES.zmax);
    logf2("ENGINE tile cache slots=", (au64)TILES.nslots);
    logf2("ENGINE tile cache KiB=", (au64)TILES.nslots * 256u);
    /* A cache smaller than the viewport plus its prefetch border thrashes: it
     * can never hold a whole frame's worth of tiles, so the map stays
     * permanently incomplete. Say so rather than letting the bench guess. */
    {
        au32 across = (FrameW + A_TILE_PX - 1u) / A_TILE_PX + 1u;
        au32 down   = (FrameH + A_TILE_PX - 1u) / A_TILE_PX + 1u;
        au32 need   = across * down;
        au32 want   = (across + 2u) * (down + 2u);     /* with the border */
        if (TILES.nslots < need)
            logf2("ENGINE WARN tile cache CANNOT hold one viewport; tiles needed=", (au64)need);
        else if (TILES.nslots < want)
            logf2("ENGINE NOTE tile cache below the prefetch working set=", (au64)want);
    }

    /* Optional start level, still clamped to what the database holds. */
    { const char *e = getenv("ASCENT_MAP_ZOOM");
      if (e && e[0] >= '0' && e[0] <= '9') {
          a_tiles_request_zoom(&TILES, (int)env_u32("ASCENT_MAP_ZOOM", (au32)TILES.zmax, 0, 22));
          TILES.zoom = TILES.req_zoom;
          logf2("ENGINE start zoom (clamped)=", (au64)TILES.zoom);
      } }

    /* A dataset opened is a dataset activated, whichever path opened it.
     *
     * The hot-swap path bumped this and the startup/seed path did not, so the
     * FIRST deploy onto an idle engine left the generation at 0. wait_for_map
     * requires it to ADVANCE -- that check is what tells a new map from the old
     * one still drawing -- so it correctly refused a map that was in fact on
     * screen, ACTIVE, with 663 frames published. Observed on the bench
     * 2026-10-04. Counting here, at the one place every successful open passes
     * through, is what keeps the two paths from drifting again. */
    st_dataset_gen++;
    logf2("ENGINE dataset generation=", st_dataset_gen);
    return 1;
}

/* ---- zoom control -------------------------------------------------------
 * Deliberately NOT tied to any one input source. The engine consumes a
 * DESIRED ZOOM STATE from a small local file; an RC adapter, a button
 * handler, a GUI control or a script all express themselves the same way by
 * writing an absolute level or a band name. Relative stepping lives in the
 * C API (a_tiles_zoom_in/out) for whichever adapter owns that state.
 *
 * The engine never writes this file, so it acts on CHANGE of content rather
 * than consuming a command. That keeps it idempotent and keeps the engine's
 * filesystem surface read-only. See RC_ZOOM_DESIGN.md. */
static a_mrc_config MRC_CONFIG;
static a_mrc_control MRC;
static au64 mrc_next;
static int mrc_config_valid;
static void aircraft_zoom_poll(void)
{
    if (NOW < mrc_next) return;
    mrc_next = NOW + 100u;
    /* Atomic receiver configuration, one owner, no host heartbeat required. */
    char b[512];
    int fd = open(A_MAP_RC_CONFIG_PATH, O_RDONLY);
    assize n = fd < 0 ? -1 : read(fd,b,sizeof b-1);
    if(fd >= 0) close(fd);
    if(n <= 0 || n == (assize)sizeof b-1) { mrc_config_valid=0; MRC.state=n<0?0:8; return; }
    b[n]=0;
    a_mrc_config c;
    if(!a_mrc_parse(&c,b)) { mrc_config_valid=0; MRC.state=8; return; }
    MRC_CONFIG=c; mrc_config_valid=1;
    int state=0, raw=-1,value=-1;
    if(c.v[3]==1) {
        if(!AIR_RC.crsf_seen) state=1;
        else if(NOW<AIR_RC.crsf_at || NOW-AIR_RC.crsf_at>STALE_MS) state=2;
        else raw=value=(int)AIR_RC.crsf.rc.ch[c.v[4]-1];
    } else {
        if(!AIR_RC.mav_seen) state=1;
        else if(NOW<AIR_RC.mav_at || NOW-AIR_RC.mav_at>STALE_MS) state=2;
        else if(AIR_RC.mav.rc_sysid!=c.v[5] || AIR_RC.mav.rc_compid!=c.v[6] || AIR_RC.mav.rc_port!=c.v[7]) state=4;
        else if(c.v[4]>AIR_RC.mav.rc_count) state=3;
        else {
            raw=(int)AIR_RC.mav.rc[c.v[4]-1];
            if(raw==0 || raw==65535 || raw<750 || raw>2250) state=3;
            else { int us=raw<1000?1000:raw>2000?2000:raw; value=172+((us-1000)*1639+500)/1000; }
        }
    }
    int z=a_mrc_step(&MRC,&c,AIR_RC.epoch,NOW,state,raw,value,TILES.zmin>=0 && TILES.zmask!=0);
    if(z>=0) { a_tiles_request_zoom(&TILES,z); a_mrc_commit(&MRC,z,NOW); }
}

static void zoom_control_poll(void)
{
    if (NOW < next_zoomctl) return;
    next_zoomctl = NOW + ZOOMCTL_POLL_MS;
    if (TILES.zmin < 0) return;

    int fd = open(ZOOMCTL_PATH, O_RDONLY);
    if (fd < 0) return;
    char buf[24];
    a_memset(buf, 0, sizeof buf);
    assize n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;

    /* trim trailing whitespace so a trailing newline is not a change */
    for (assize i = n - 1; i >= 0; i--) {
        if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ' || buf[i] == '\t') buf[i] = 0;
        else break;
    }
    if (a_memcmp(buf, zoomctl_last, sizeof buf) == 0) return;   /* unchanged */
    a_memcpy(zoomctl_last, buf, sizeof buf);
    if (mrc_config_valid && MRC_CONFIG.v[2]) return; /* Observe/discard manual input while aircraft control owns zoom. */

    if (buf[0] >= '0' && buf[0] <= '9') {
        au32 v = 0; int ok = 1;
        for (const char *t = buf; *t; t++) {
            if (*t < '0' || *t > '9') { ok = 0; break; }
            v = v * 10u + (au32)(*t - '0');
            if (v > 64u) { ok = 0; break; }
        }
        if (ok) { a_tiles_request_zoom(&TILES, (int)v); logf2("ENGINE zoom request level=", (au64)v); }
        return;
    }
    for (int b = 0; b < A_ZOOM_BANDS; b++) {
        const char *nm = a_tiles_band_name(b);
        ausize l = a_strnlen(nm, 16);
        if (a_strnlen(buf, sizeof buf) == l && a_memcmp(buf, nm, l) == 0) {
            int z = a_tiles_band_zoom(&TILES, b);
            a_tiles_request_zoom(&TILES, z);
            logf2("ENGINE zoom request band -> level=", (au64)z);
            return;
        }
    }
}

/* ---- opacity -------------------------------------------------------------
 *
 * WHAT THIS DOES AND WHAT IT CANNOT DO. The engine owns every pixel it
 * publishes and nothing else. Writing alpha < 255 is the whole of what is in
 * this file's power; whether that reads as "the video shows through the map"
 * depends on two things downstream that are NOT settled here:
 *
 *   1. The shim must declare the QImage ARGB32, or Qt does a straight copy
 *      and the alpha byte is never looked at. ASCENT_OVERLAY_FMT=argb32.
 *   2. What the blend lands on. Qt composites source-over against its own
 *      backing store, and on this unit the FPV video is not in that backing
 *      store -- Qt draws to /dev/fb0 (rockchipdrmfb) and the video is a
 *      separate display-controller plane. So the blend may well produce
 *      "see through the map to GlassesUI's background", not "to the video",
 *      unless the fb's own per-pixel alpha is honoured when the controller
 *      composites the UI plane over the video plane.
 *
 * (2) is a hardware question and this comment does not answer it. The engine
 * side is correct either way, and the bench settles which of the two it is.
 *
 * The control file is read, never written, like the zoom control: the engine
 * acts on a CHANGE of content, which keeps it idempotent. */
static void opacity_control_poll(void)
{
    if (NOW < next_opacity) return;
    next_opacity = NOW + A_OPACITY_POLL_MS;

    int fd = open(A_OPACITY_PATH, O_RDONLY);
    if (fd < 0) return;
    char buf[24];
    a_memset(buf, 0, sizeof buf);
    assize n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;

    for (assize i = n - 1; i >= 0; i--) {
        if (buf[i] == '\n' || buf[i] == '\r' || buf[i] == ' ' || buf[i] == '\t') buf[i] = 0;
        else break;
    }
    if (a_memcmp(buf, opacity_last, sizeof buf) == 0) return;   /* unchanged */
    a_memcpy(opacity_last, buf, sizeof buf);

    /* 0..255, decimal, nothing else. A malformed value leaves the current
     * opacity alone rather than defaulting to something -- an operator who
     * mistypes should not have the map vanish. */
    au32 v = 0;
    int any = 0;
    for (const char *t = buf; *t; t++) {
        if (*t < '0' || *t > '9') { logs("ENGINE opacity ignored: not a number"); return; }
        v = v * 10u + (au32)(*t - '0');
        any = 1;
        if (v > 255u) { logs("ENGINE opacity ignored: out of range 0..255"); return; }
    }
    if (!any) return;
    Opacity255 = v;
    logf2("ENGINE opacity alpha=", (au64)v);
}

/* ---- KMZ vector overlay --------------------------------------------------
 *
 * Read-only, act-on-CHANGE, exactly like the zoom and opacity controls. The
 * host writes an already-vector control file (the zip/XML/hostile-archive work
 * is host-side); this reads it, hashes it, and re-parses only when the bytes
 * change. The parse is bounded in ascent_mapoverlay.c and cannot overrun or
 * stall. A missing file clears the layer once. */
static void overlay_control_poll(void)
{
    if (NOW < next_overlay) return;
    next_overlay = NOW + A_OVERLAY_POLL_MS;

    int fd = open(A_OVERLAY_PATH, O_RDONLY);
    if (fd < 0) {
        if (OVL.nfeat || overlay_len_last) {
            a_ovl_reset(&OVL); OVL.generation++;
            overlay_sig = 0; overlay_len_last = 0;
            logs("ENGINE overlay cleared");
        }
        return;
    }

    static char buf[A_OVL_MAX_FILE];
    ausize total = 0;
    for (;;) {
        if (total >= sizeof buf) break;
        assize n = read(fd, buf + total, sizeof buf - total);
        if (n <= 0) break;
        total += (ausize)n;
    }
    close(fd);

    au64 sig = 1469598103934665603UL;                 /* FNV-1a */
    for (ausize i = 0; i < total; i++) { sig ^= (au8)buf[i]; sig *= 1099511628211UL; }
    if (total == overlay_len_last && sig == overlay_sig) return;   /* unchanged */
    overlay_sig = sig; overlay_len_last = (au32)total;

    au32 nf = a_ovl_parse(&OVL, buf, total);
    OVL.generation++;
    logf2("ENGINE overlay features=", (au64)nf);
}

/* Stamp the alpha byte across the finished frame.
 *
 * Costs nothing on the default path: at 255 the frame is already opaque by
 * construction (every colour constant in the render path carries 0xFF alpha)
 * so there is nothing to do and we return before touching the buffer. */
static void apply_opacity(au32 *buf)
{
    if (Opacity255 >= 255u || !buf) return;
    au32 a = (Opacity255 & 0xFFu) << 24;
    ausize n = (ausize)FrameW * (ausize)FrameH;
    for (ausize i = 0; i < n; i++) buf[i] = (buf[i] & 0x00FFFFFFu) | a;
}

/* ---- projection ---------------------------------------------------------
 * All of it now lives in ascent_tiles.c, which projects against the CURRENT
 * zoom rather than four compile-time corner constants. */
/* Where the map looks when there is NO position fix. This was hardcoded to a
 * single point (38.0340, 128.5390), which meant a deployed package could only
 * ever be seen if it happened to cover that one spot -- deploy a package for
 * anywhere else and the display reads NO MAP DATA HERE with nothing wrong.
 * Overridable so a package can be inspected on the bench without telemetry. */
static double rlat = 38.0340, rlon = 128.5390;
static int rinit;
static double dabs(double v){ return v < 0 ? -v : v; }

/* ---- render -------------------------------------------------------------- */
static void wp_label(char *out, ausize cap, const a_object *o)
{
    if (cap < 2) { if (cap) out[0] = 0; return; }
    if (o->kind == A_KIND_MISSION) {
        ausize n = 0;
        out[n++] = 'W'; if (n < cap-1) out[n++] = 'P'; if (n < cap-1) out[n++] = ' ';
        au32 v = o->seq; char t[8]; int k = 0;
        do { t[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < 6);
        while (k && n < cap-1) out[n++] = t[--k];
        out[n] = 0;
    } else {
        a_strlcpy(out, o->label[0] ? o->label : o->uid, cap);
    }
}

/* Draw a scale bar: a round ground distance with end ticks and its label.
 * A raw "Z14" is also shown, but only as a debugging aid beside a real
 * distance - never as the only scale the operator gets. */
static void draw_scale(a_canvas *cv, double lat)
{
    au32 barpx = 0; char lab[24];
    int x0 = 12, y0 = (int)FrameH - 18;
    if (a_tiles_scale_bar(&TILES, lat, 150, &barpx, lab, sizeof lab)) {
        a_rect(cv, x0 - 3, y0 - 11, (int)barpx + 44, 17, 0xA0000000);
        a_line(cv, x0, y0, x0 + (int)barpx, y0, 2, 0xFFFFFFFF);
        a_line(cv, x0, y0 - 4, x0, y0 + 4, 2, 0xFFFFFFFF);
        a_line(cv, x0 + (int)barpx, y0 - 4, x0 + (int)barpx, y0 + 4, 2, 0xFFFFFFFF);
        a_text(cv, x0 + (int)barpx + 6, y0 - 7, lab, 10, 2, 0xFFFFFFFF, 0xFF000000);
    }
    /* zoom band + raw level, top right, for the bench */
    if (TILES.zmin >= 0) {
        char zl[24]; ausize k = 0;
        const char *bn = a_tiles_band_name(a_tiles_zoom_band(&TILES));
        k = a_strlcpy(zl, bn, sizeof zl);
        k = a_strnlen(zl, sizeof zl);
        if (k + 4 < sizeof zl) {
            zl[k++] = ' '; zl[k++] = 'Z';
            int z = TILES.zoom;
            if (z >= 10) { zl[k++] = (char)('0' + z / 10); }
            zl[k++] = (char)('0' + z % 10);
            zl[k] = 0;
        }
        int w = a_text_advance(2) * (int)a_strnlen(zl, sizeof zl);
        a_rect(cv, (int)FrameW - w - 14, 6, w + 10, 18, 0xA0000000);
        a_text(cv, (int)FrameW - w - 9, 8, zl, 22, 2, 0xFF9ADFFF, 0xFF000000);
    }
}

/* Ease the displayed centre toward the newest fix, exactly as the
 * hardware-proven build did.
 *
 * P2-A (found in the Phase 2 self-review): this USED to live inside render(),
 * while a_tiles_prepare() was called with the RAW telemetry position. The two
 * therefore disagreed during movement - the pager warmed tiles around where
 * the aircraft is, and the renderer composed around where the display had
 * eased to - so the trailing edge of the viewport showed NO DATA until the
 * ease caught up. It is now a separate step, called ONCE per rendered frame
 * before prepare(), and both consumers read the same rlat/rlon. */
static void ease_position(void)
{
    double tlat = VS.valid ? VS.lat : rlat, tlon = VS.valid ? VS.lon : rlon;
    if (!rinit) { rlat = tlat; rlon = tlon; rinit = 1; }
    double dl = tlat - rlat, dn = tlon - rlon;
    if (dabs(dl) < 0.00000002) rlat = tlat; else rlat += dl * 0.35;
    if (dabs(dn) < 0.00000002) rlon = tlon; else rlon += dn * 0.35;
}

static void render(au32 *out)
{
    a_canvas cv = { out, FrameW, FrameH };

    /* 1. terrain. prepare() did the I/O; this only composes what is cached,
     *    so the frame is assembled from complete tiles or explicit absence -
     *    never a half-loaded grid. */
    a_tile_compose tc;
    a_tiles_compose_view(&TILES, rlat, rlon, out, FrameW, FrameH, &tc);

    /* 1b. KMZ vector overlays: above the raster, below the live objects and the
     *     aircraft (KMZ_OVERLAY_DESIGN.md sec.4). Static mission geometry sits
     *     under the things that move. */
    a_ovl_draw(&OVL, &cv, &TILES, rlat, rlon, FrameW, FrameH);

    /* 2. world-fixed objects, reprojected at the CURRENT zoom. */
    st_cot_contacts_in_frame = 0;
    for (au32 i = 0; i < a_obj_count(&OBJ); i++) {
        const a_object *o = a_obj_at(&OBJ, i);
        if (!o) continue;
        int x, y;
        if (!a_tiles_world_to_screen(&TILES, rlat, rlon, o->lat, o->lon,
                                     FrameW, FrameH, &x, &y)) continue;
        if (x < -140 || x > (int)FrameW + 40 || y < -40 || y > (int)FrameH + 40) continue;

        if (o->kind != A_KIND_MISSION) st_cot_contacts_in_frame++;
        au32 col;
        au32 team_col = 0;
        if (o->kind == A_KIND_MISSION) {
            col = 0xFFFFFF00;
            a_circle(&cv, x, y, 10, 3, col);
        } else if (o->team[0] && a_sym_team_color(o->team, &team_col)) {
            /* A TAK TEAM MEMBER, DRAWN AS ATAK DRAWS ONE: a filled disc in the
             * team colour, not a 2525 affiliation frame. The frame describes
             * the CoT TYPE; the team is a separate fact from
             * Detail.group.name, and when a sender gives us one it is the
             * thing the operator is actually reading on the map.
             *
             * A dark outline underneath, because a team colour is chosen to be
             * distinguishable from other TEAMS, not from terrain -- white on
             * snow and dark blue on water both vanish without it. */
            col = team_col;
            a_circle(&cv, x, y, 8, 8, 0xFF000000);   /* filled: t >= r */
            a_circle(&cv, x, y, 7, 7, col);
        } else {
            col = a_sym_style_for(o->affil).color;
            a_draw_symbol(&cv, x, y, o->affil, o->dim);
        }
        char lab[A_LABEL_CAP + 8];
        wp_label(lab, sizeof lab, o);
        int ly = y - 8; if (ly < 2) ly = y + 14;
        a_text(&cv, x + 18, ly, lab, 22, 2, col, 0xFF000000);
    }

    /* 3. aircraft: always centred, arrow built in map-pixel space (F-PROJ-1) */
    int cx = (int)FrameW / 2, cy = (int)FrameH / 2;
    int vx, vy;
    /* One third the former 48 px, filled rather than outlined, and in the SAME
     * blue the symbol layer uses for A_AFF_FRIEND (0xFF40A8FF) rather than a
     * second hand-picked blue -- so own-ship and a friendly CoT track cannot
     * drift apart in colour. */
    a_heading_vector(VS.course_cd, rlat, 16, &vx, &vy);
    /* Base half-width doubled 2026-10-10 from vy/3 to 2*vy/3, asked for from
     * the bench: at 1/3 the arrow read as a thin sliver against terrain. The
     * LENGTH is unchanged -- only the base widens, so the marker gets bolder
     * without covering more map or moving its tip off the aircraft position. */
    int px = -vy * 2 / 3, py = vx * 2 / 3;
    int bx = cx - vx / 2, by = cy - vy / 2;
    /* A 1 px dark edge first, then the fill inside it. At this size a bare blue
     * triangle disappears into dark terrain and washes out on snow; the outline
     * costs three thin lines and keeps it readable on both. */
    a_line(&cv, cx + vx, cy + vy, bx + px, by + py, 1, 0xFF101010);
    a_line(&cv, cx + vx, cy + vy, bx - px, by - py, 1, 0xFF101010);
    a_line(&cv, bx + px, by + py, bx - px, by - py, 1, 0xFF101010);
    /* Blue with a position, neutral grey without. The fix state is carried by
     * the marker itself rather than by a word printed over the terrain. */
    a_tri_fill(&cv, cx + vx, cy + vy, bx + px, by + py, bx - px, by - py,
               VS.valid ? a_sym_style_for(A_AFF_FRIEND).color : A_NOFIX_GREY);
    if (!VS.valid) {
        /* The universal "no" sign around the arrow: ring plus one diagonal.
         * Same dark-edge-then-fill treatment as the arrow, for the same
         * reason - a thin grey line alone vanishes on dark terrain. */
        const int r = 22, d = 16;   /* d ~ r * sin(45 deg) */
        a_circle(&cv, cx, cy, r, 3, 0xFF101010);
        a_circle(&cv, cx, cy, r, 1, A_NOFIX_GREY);
        a_line(&cv, cx - d, cy + d, cx + d, cy - d, 3, 0xFF101010);
        a_line(&cv, cx - d, cy + d, cx + d, cy - d, 1, A_NOFIX_GREY);
    }
    /* No ring around the aircraft. It was a fixed 54 px radius regardless of the
     * widget size, so it dominated a small map and carried nothing: not an
     * accuracy circle, not tied to fix state, not scaled to anything. The arrow
     * is the marker. Restoring it is one a_circle() call if a reason appears. */

    /* 4. freshness dot. The CONSUMER also has its own staleness indicator;
     *    this one reports telemetry age, not frame age. */
    au64 age = VS.valid ? (NOW - VS.last_ms) : 999999;
    a_circle(&cv, 20, 20, 9, 9, (VS.valid && age < STALE_MS) ? 0xFF20FF40 : 0xFFFFA020);

    /* 5. scale, and the honest no-data legend. */
    draw_scale(&cv, rlat);
    if (!tc.any_coverage)
        a_text(&cv, 150, 160, "NO MAP DATA HERE", 22, 3, 0xFFFF6060, 0xFF000000);
    else if (!tc.complete)
        a_text(&cv, 8, 30, "PARTIAL MAP COVERAGE", 22, 2, 0xFFFFA020, 0xFF000000);
}

/* ---- main ---------------------------------------------------------------- */
/* ---- dataset activation -------------------------------------------------
 * Build the whole new world first, commit only if every step succeeded, and
 * on any failure leave the live dataset exactly as it was. The renderer must
 * never be left blank by a bad package. */
static void ds_set_err(const char *why)
{
    a_strlcpy(ds_error, why, sizeof ds_error);
    st_dataset_fail++;
    logs("ENGINE dataset activation FAILED, keeping the current map");
    logs(why);
}

/* Forget the active dataset. Not a failure -- an instruction.
 *
 * An empty `path` in the control file used to set a dataset ERROR, which is
 * wrong twice over: clearing is deliberate, and a non-empty last_dataset_error
 * is what wait_for_map() treats as a hard refusal, so a clear would have
 * poisoned the next deploy.
 *
 * The engine keeps running and keeps publishing. With no zoom levels the
 * renderer draws NO MAP DATA, which is the same path an empty package already
 * takes, so nothing new has to be safe here.
 */
static void dataset_clear(void)
{
    if (!ds_path[0] && TILES.zmax < TILES.zmin) return;   /* already clear */
    a_tiles_free(&TILES);
    if (DB_FD >= 0) { close(DB_FD); DB_FD = -1; }
    a_memset(&TILES, 0, sizeof TILES);
    TILES.zmin = 1; TILES.zmax = 0;      /* zmax < zmin == "no levels" */
    TILES.db = &DB;
    ds_path[0] = 0; ds_proj[0] = 0;
    a_strlcpy(ds_name, "(none)", sizeof ds_name);
    ds_tilecount = 0;
    ds_error[0] = 0;                     /* cleared ON PURPOSE is not an error */
    st_dataset_gen++;
    logs("ENGINE dataset cleared");
}


static int dataset_activate(const char *path, const char *proj, const char *name,
                            au32 tiles_declared)
{
    if (!projection_known(proj)) { ds_set_err("unsupported projection"); return 0; }

    int nfd = open(path, O_RDONLY);
    if (nfd < 0) { ds_set_err("cannot open the package"); return 0; }

    a_sqlite ndb;
    if (!a_sql_open(&ndb, nfd)) {
        close(nfd); ds_set_err("not a readable sqlite tile store"); return 0;
    }

    a_tile_pager npg;
    au32 slots = env_u32("ASCENT_TILE_SLOTS", A_TILE_SLOTS_DEF,
                         A_TILE_SLOTS_MIN, A_TILE_SLOTS_MAX);
    if (!a_tiles_init(&npg, &ndb, scheme_for(proj), qt_decode, ASCENT_NULL,
                      slots, A_TILE_NEG_DEF)) {
        close(nfd); ds_set_err("tile cache allocation failed"); return 0;
    }
    npg.loads_per_tick = env_u32("ASCENT_TILE_LOADS", A_TILE_LOADS_DEF, 1, 64);
    npg.prefetch       = env_u32("ASCENT_TILE_PREFETCH", 1, 0, 1) ? 1 : 0;

    /* Probe BEFORE committing. A package with no usable zoom level would draw
     * nothing, and swapping to it would replace a working map with an empty
     * one -- refuse instead and say why. */
    if (a_tiles_discover(&npg) == 0) {
        a_tiles_free(&npg); close(nfd);
        ds_set_err("the package contains no readable zoom levels"); return 0;
    }

    /* Commit. Single-threaded engine, and this runs between frames, so there
     * is no window where the renderer sees a half-swapped pager. */
    a_tiles_free(&TILES);
    if (DB_FD >= 0) close(DB_FD);
    TILES = npg; DB = ndb; DB_FD = nfd;
    /* The pager holds a pointer to its database; it must follow the copy. */
    TILES.db = &DB;

    a_strlcpy(ds_path, path, sizeof ds_path);
    a_strlcpy(ds_proj, proj, sizeof ds_proj);
    a_strlcpy(ds_name, name && *name ? name : "(unnamed)", sizeof ds_name);
    ds_tilecount = tiles_declared;
    ds_error[0] = 0;
    st_dataset_gen++; st_dataset_swaps++;

    logs("ENGINE dataset activated");
    logs(ds_name); logs(ds_proj);
    logf2("ENGINE dataset generation=", st_dataset_gen);
    logf2("ENGINE dataset min_zoom=",   (au64)TILES.zmin);
    logf2("ENGINE dataset max_zoom=",   (au64)TILES.zmax);
    a_tiles_request_zoom(&TILES, (int)TILES.zmax);
    return 1;
}

/* ---- runtime status -----------------------------------------------------
 * What dataset is actually live, for the deploy layer to read back. Deploy
 * must be able to distinguish "the upload finished" from "the map is drawing",
 * and only this file can answer the second. */
#ifndef MAPSTATUS_PATH
#define MAPSTATUS_PATH "/tmp/ascent_map_status"
#endif
static au64 next_mapstatus;

static ausize kvs_(char *b, ausize o, ausize cap, const char *k, const char *v)
{
    ausize l = a_strnlen(k, 48), m = a_strnlen(v, 180);
    if (o + l + m + 3 >= cap) return o;
    for (ausize i = 0; i < l; i++) b[o++] = k[i];
    b[o++] = '=';
    for (ausize i = 0; i < m; i++) b[o++] = v[i];
    b[o++] = '\n';
    return o;
}

static ausize kvu_(char *b, ausize o, ausize cap, const char *k, au64 v)
{
    char t[24]; int n = 0;
    if (v == 0) t[n++] = '0';
    while (v && n < 20) { t[n++] = (char)('0' + v % 10); v /= 10; }
    char num[24]; int m = 0;
    while (n) num[m++] = t[--n];
    num[m] = 0;
    return kvs_(b, o, cap, k, num);
}

/* Degrees with seven decimals, built from integers so the engine keeps its
 * no-printf, no-libm property. 1e-7 deg is about 11 mm -- far finer than any
 * fix, and the point is to never silently round a position the operator is
 * about to navigate by. */
static ausize kvdeg_(char *b, ausize o, ausize cap, const char *k, double deg)
{
    long long scaled = (long long)(deg * 10000000.0 + (deg < 0 ? -0.5 : 0.5));
    int neg = scaled < 0;
    unsigned long long u = (unsigned long long)(neg ? -scaled : scaled);
    char t[32]; int n = 0;
    for (int i = 0; i < 7; i++) { t[n++] = (char)('0' + (int)(u % 10)); u /= 10; }
    t[n++] = '.';
    if (u == 0) t[n++] = '0';
    while (u && n < 28) { t[n++] = (char)('0' + (int)(u % 10)); u /= 10; }
    if (neg) t[n++] = '-';
    char num[32]; int m = 0;
    while (n) num[m++] = t[--n];
    num[m] = 0;
    return kvs_(b, o, cap, k, num);
}

static void map_status_publish(void)
{
    if (NOW < next_mapstatus) return;
    next_mapstatus = NOW + 200u;
    char b[4096]; ausize o = 0;
    o = kvu_(b, o, sizeof b, "status_version",     1);
    o = kvs_(b, o, sizeof b, "active_map_name",    ds_name);
    o = kvs_(b, o, sizeof b, "active_map_path",    ds_path);
    o = kvs_(b, o, sizeof b, "active_projection",  ds_proj);
    o = kvu_(b, o, sizeof b, "min_zoom",           (au64)TILES.zmin);
    o = kvu_(b, o, sizeof b, "max_zoom",           (au64)TILES.zmax);
    o = kvu_(b, o, sizeof b, "tile_count",         (au64)ds_tilecount);
    o = kvu_(b, o, sizeof b, "dataset_generation", st_dataset_gen);
    o = kvu_(b, o, sizeof b, "dataset_failures",   st_dataset_fail);
    o = kvu_(b, o, sizeof b, "frames_published",   st_frames_published);
    /* Read-only execution evidence, distinct from the host's control-file ACK. */
    o = kvu_(b,o,sizeof b,"map_rc_schema",1);
    o = kvu_(b,o,sizeof b,"map_rc_revision",mrc_config_valid?MRC_CONFIG.v[1]:0);
    o = kvu_(b,o,sizeof b,"map_rc_state",MRC.state);
    /* +1 encodes absent (-1) as 0, preserving an unsigned status format. */
    o = kvu_(b,o,sizeof b,"map_rc_raw",(au64)(MRC.raw+1));
    o = kvu_(b,o,sizeof b,"map_rc_value",(au64)(MRC.value+1));
    o = kvu_(b,o,sizeof b,"map_rc_decision",(au64)(MRC.decision+1));
    o = kvu_(b,o,sizeof b,"map_rc_last_request",(au64)(MRC.last_zoom+1));
    o = kvu_(b,o,sizeof b,"map_rc_bound_epoch",MRC.epoch);
    au64 rc_at = MRC_CONFIG.v[3]==1 ? AIR_RC.crsf_at : AIR_RC.mav_at;
    o = kvu_(b,o,sizeof b,"map_rc_age_ms",NOW>=rc_at?NOW-rc_at:0);

    o = kvu_(b, o, sizeof b, "zoom_requested", (au64)TILES.req_zoom);
    o = kvu_(b, o, sizeof b, "zoom_current", (au64)TILES.zoom);
    o = kvu_(b, o, sizeof b, "zoom_commits", TILES.zoom_commits);
    o = kvu_(b, o, sizeof b, "zoom_clamps", TILES.zoom_clamps);
    o = kvu_(b, o, sizeof b, "tile_decodefail",    TILES.decode_fail);
    o = kvs_(b, o, sizeof b, "last_dataset_error", ds_error[0] ? ds_error : "");
    o = kvu_(b, o, sizeof b, "map_file_missing",   (au64)(ds_file_missing ? 1 : 0));
    /* Renderer health is a claim the deploy layer should not have to infer:
     * a dataset can open cleanly and still draw nothing. */
    o = kvs_(b, o, sizeof b, "renderer",
             (TILES.zmax >= TILES.zmin && st_frames_published > 0) ? "ACTIVE" : "IDLE");

    /* Aircraft position, so the host can offer "centre on the aircraft" when the
     * operator is choosing what area to build a package for. It is published with
     * its age and freshness beside it rather than withheld when stale: a stale
     * position is still an orientation, and suppressing it leaves the operator
     * with nothing at all. Freshness is the reader's decision, not ours. */
    o = kvu_(b, o, sizeof b, "aircraft_valid", (au64)(VS.valid ? 1 : 0));
    if (VS.valid) {
        au64 vage = NOW - VS.last_ms;
        o = kvdeg_(b, o, sizeof b, "aircraft_lat",        VS.lat);
        o = kvdeg_(b, o, sizeof b, "aircraft_lon",        VS.lon);
        o = kvu_(b, o, sizeof b, "aircraft_course_cd",    (au64)VS.course_cd);
        o = kvu_(b, o, sizeof b, "aircraft_satellites",   (au64)VS.satellites);
        o = kvu_(b, o, sizeof b, "aircraft_fix",          (au64)VS.fix);
        o = kvu_(b, o, sizeof b, "aircraft_age_ms",       vage);
        o = kvs_(b, o, sizeof b, "aircraft_fresh",        vage < STALE_MS ? "1" : "0");
        o = kvs_(b, o, sizeof b, "aircraft_source",
                 VS.source == 1 ? "MAVLINK" : (VS.source == 2 ? "CRSF"
                 : (VS.source == 3 ? "MSP" : "UNKNOWN")));
    }
    o = kvu_(b,o,sizeof b,"cot_schema",1);
    o = kvu_(b,o,sizeof b,"cot_mesh_enabled",CNET.enabled);
    o = kvu_(b,o,sizeof b,"cot_config_valid",CNET.config_valid);
    o = kvu_(b,o,sizeof b,"cot_mesh_socket",CNET.fd>=0);
    o = kvu_(b,o,sizeof b,"cot_inventory_ok",CNET.enumeration_ok);
    o = kvu_(b,o,sizeof b,"cot_eligible_interfaces",CNET.n);
    o = kvu_(b,o,sizeof b,"cot_joined_interfaces",CNET.joined_n);
    o = kvu_(b,o,sizeof b,"cot_network_polls",CNET.polls);
    o = kvu_(b,o,sizeof b,"cot_inventory_errors",CNET.enumeration_errors);
    o = kvu_(b,o,sizeof b,"cot_bind_errors",CNET.bind_errors);
    o = kvu_(b,o,sizeof b,"cot_join_errors",CNET.join_errors);
#ifdef ASCENT_LEGACY_COT_PACKET
    o = kvs_(b,o,sizeof b,"cot_receiver_provider",COT_PACKET.enabled?"LEGACY_PACKET":"UDP");
    o = kvu_(b,o,sizeof b,"cot_multicast_join_errno",(au64)a_cnet_kernel_mc_errno);
    o = kvu_(b,o,sizeof b,"cot_packet_enabled",(au64)COT_PACKET.enabled);
    o = kvu_(b,o,sizeof b,"cot_packet_sockets",a_cotp_sockets(&COT_PACKET));
    o = kvu_(b,o,sizeof b,"cot_packet_errno",(au64)COT_PACKET.last_errno);
    o = kvu_(b,o,sizeof b,"cot_packet_frames",COT_PACKET.received);
    o = kvu_(b,o,sizeof b,"cot_packet_datagrams",COT_PACKET.parser.accepted);
    o = kvu_(b,o,sizeof b,"cot_packet_rejected",COT_PACKET.parser.rejected);
    o = kvu_(b,o,sizeof b,"cot_packet_fragments",COT_PACKET.parser.fragment_frames);
    o = kvu_(b,o,sizeof b,"cot_packet_overlaps",COT_PACKET.parser.overlaps);
    o = kvu_(b,o,sizeof b,"cot_packet_open_errors",COT_PACKET.open_errors);
    o = kvu_(b,o,sizeof b,"cot_packet_metadata_rejected",COT_PACKET.rejected_direction);
    o = kvu_(b,o,sizeof b,"cot_packet_address_bytes",COT_PACKET.last_address_length);
    o = kvu_(b,o,sizeof b,"cot_packet_last_type",COT_PACKET.last_packet_type);
#endif
    o = kvu_(b,o,sizeof b,"cot_socket_generations",CNET.generations);
    o = kvu_(b,o,sizeof b,"cot_mesh_datagrams",st_cot_mesh_datagrams);
    o = kvu_(b,o,sizeof b,"cot_forward_datagrams",st_cot_forward_datagrams);
    o = kvu_(b,o,sizeof b,"cot_mesh_last_ms",st_cot_mesh_last_ms);
    o = kvu_(b,o,sizeof b,"cot_forward_last_ms",st_cot_forward_last_ms);
    o = kvu_(b,o,sizeof b,"cot_accepted",COTST.accepted);
    o = kvu_(b,o,sizeof b,"cot_rejected",COTST.malformed+COTST.oversize+COTST.rejected_no_point+COTST.rejected_bad_number+COTST.rejected_range+COTST.rejected_no_uid);
    o = kvu_(b,o,sizeof b,"cot_contacts",OBJ.ext_n);
    o = kvu_(b,o,sizeof b,"cot_contacts_in_frame",st_cot_contacts_in_frame);
    o = kvu_(b, o, sizeof b, "published_ms", NOW);
    o = kvu_(b, o, sizeof b, "publisher_pid", (au64)getpid());
    o = kvu_(b, o, sizeof b, "rc_epoch", AIR_RC.epoch);
    o = kvu_(b, o, sizeof b, "rc_crsf_seen", AIR_RC.crsf_seen);
    o = kvu_(b, o, sizeof b, "rc_crsf_at", AIR_RC.crsf_at);
    o = kvu_(b, o, sizeof b, "rc_mav_seen", AIR_RC.mav_seen);
    o = kvu_(b, o, sizeof b, "rc_mav_at", AIR_RC.mav_at);
    o = kvu_(b, o, sizeof b, "rc_mav_count", AIR_RC.mav.rc_count);
    o = kvu_(b, o, sizeof b, "rc_mav_system", AIR_RC.mav.rc_sysid);
    o = kvu_(b, o, sizeof b, "rc_mav_component", AIR_RC.mav.rc_compid);
    o = kvu_(b, o, sizeof b, "rc_mav_port", AIR_RC.mav.rc_port);
    o = kvu_(b, o, sizeof b, "rc_mav_message", AIR_RC.mav.rc_msgid);
    for (unsigned j = 0; j < 18; j++) {
        char key[24];
        a_memcpy(key, "rc_mav_ch", 10); ausize k = 9;
        k += put_u64(key, k, j + 1); key[k] = 0;
        o = kvu_(b, o, sizeof b, key, AIR_RC.mav.rc[j]);
        if (j < 16) {
            a_memcpy(key, "rc_crsf_ch", 11); k = 10;
            k += put_u64(key, k, j + 1); key[k] = 0;
            o = kvu_(b, o, sizeof b, key, AIR_RC.crsf.rc.ch[j]);
        }
    }
    /* A single immutable generation: readers never observe O_TRUNC halves. */
    int fd = open(MAPSTATUS_PATH ".new", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return;
    ausize w = 0;
    while (w < o) { assize r = write(fd, b + w, o - w); if (r <= 0) break; w += (ausize)r; }
    close(fd);
    if (w == o) rename(MAPSTATUS_PATH ".new", MAPSTATUS_PATH);
}

/* Seed the active dataset from the control file BEFORE the first open.
 * Without this the engine insisted on DB_PATH existing even when the control
 * file named a different package -- observed after a reboot cleared /tmp:
 * the dataset file and its packages were staged, and the engine still exited
 * with "FAIL open map.sqlite" because it had not looked. */
static void dataset_seed_from_control(void)
{
    int fd = open(DATASET_PATH, O_RDONLY);
    if (fd < 0) return;
    char buf[DATASET_MAX];
    a_memset(buf, 0, sizeof buf);
    assize n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    /* The idle loop re-seeds at 20 Hz while the named file is absent. Logging
     * every pass wrote three lines each time -- an unbounded stream into the
     * tmpfs log on exactly the unit that is already broken. Log a change. */
    static int seeded_once;
    int same = seeded_once && a_streq(dsctl_last, buf);
    seeded_once = 1;
    a_memcpy(dsctl_last, buf, sizeof buf);           /* so the poll sees no change */
    for (char *ln = buf; ln && *ln; ) {
        char *nl = ln;
        while (*nl && *nl != '\n') nl++;
        int last = (*nl == 0);
        *nl = 0;
        char *eq = ln;
        while (*eq && *eq != '=') eq++;
        if (*eq == '=') {
            *eq = 0;
            const char *k = ln, *v = eq + 1;
            if      (a_streq(k, "path"))       a_strlcpy(ds_path, v, sizeof ds_path);
            else if (a_streq(k, "projection")) a_strlcpy(ds_proj, v, sizeof ds_proj);
            else if (a_streq(k, "name"))       a_strlcpy(ds_name, v, sizeof ds_name);
            else if (a_streq(k, "tile_count")) {
                au32 t = 0;
                for (const char *d = v; *d >= '0' && *d <= '9'; d++) t = t*10u + (au32)(*d - '0');
                ds_tilecount = t;
            }
            /* A package knows where it is. With no position fix the map must
             * look somewhere inside the active dataset, or a correct swap
             * renders NO MAP DATA and looks like a failure. */
            else if (a_streq(k, "centre_lat")) { double d; if (parse_double(v,&d) && d>=-90.0  && d<=90.0)  { ds_clat = d; ds_have_centre = 1; } }
            else if (a_streq(k, "centre_lon")) { double d; if (parse_double(v,&d) && d>=-180.0 && d<=180.0) { ds_clon = d; } }
        }
        ln = last ? ASCENT_NULL : nl + 1;
    }
    if (!projection_known(ds_proj)) {
        logs("ENGINE dataset file declares an unsupported projection; using geodetic");
        a_strlcpy(ds_proj, "EPSG:4326", sizeof ds_proj);
    }
    if (ds_have_centre) { rlat = ds_clat; rlon = ds_clon; }
    if (!same) {
        logs("ENGINE dataset seeded from control file");
        logs(ds_path); logs(ds_proj);
    }
}

/* Poll the control file. Returns 1 if the active dataset changed. */
static int dataset_control_poll(void)
{
    if (NOW < next_dsctl) return 0;
    next_dsctl = NOW + DATASET_POLL_MS;

    int fd = open(DATASET_PATH, O_RDONLY);
    if (fd < 0) return 0;
    char buf[DATASET_MAX];
    a_memset(buf, 0, sizeof buf);
    assize n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    if (a_memcmp(buf, dsctl_last, sizeof buf) == 0) return 0;  /* unchanged */
    a_memcpy(dsctl_last, buf, sizeof buf);

    /* key=value per line. Unknown keys are ignored so the control file can
     * grow without needing both sides deployed together. */
    char path[192] = {0}, proj[16] = {0}, name[64] = {0};
    au32 tiles_declared = 0;
    double nclat = 0.0, nclon = 0.0; int have_c = 0;
    for (char *ln = buf; ln && *ln; ) {
        char *nl = ln;
        while (*nl && *nl != '\n') nl++;
        int last = (*nl == 0);
        *nl = 0;
        char *eq = ln;
        while (*eq && *eq != '=') eq++;
        if (*eq == '=') {
            *eq = 0;
            const char *k = ln, *v = eq + 1;
            if      (a_streq(k, "path"))       a_strlcpy(path, v, sizeof path);
            else if (a_streq(k, "projection")) a_strlcpy(proj, v, sizeof proj);
            else if (a_streq(k, "name"))       a_strlcpy(name, v, sizeof name);
            else if (a_streq(k, "tile_count")) {
                au32 t = 0;
                for (const char *d = v; *d >= '0' && *d <= '9'; d++) t = t * 10u + (au32)(*d - '0');
                tiles_declared = t;
            }
            else if (a_streq(k, "centre_lat")) { double d; if (parse_double(v,&d) && d>=-90.0  && d<=90.0)  { nclat = d; have_c = 1; } }
            else if (a_streq(k, "centre_lon")) { double d; if (parse_double(v,&d) && d>=-180.0 && d<=180.0) { nclon = d; } }
        }
        ln = last ? ASCENT_NULL : nl + 1;
    }

    /* An empty path is "forget the map", not a malformed file. Only a file
     * that names one without the other is malformed. */
    if (!path[0] && !proj[0]) { dataset_clear(); return 1; }
    if (!path[0] || !proj[0]) {
        ds_set_err("the dataset file must state both path and projection");
        return 0;
    }
    /* Already active: a rewritten but identical file is not a swap. */
    if (a_streq(path, ds_path) && a_streq(proj, ds_proj)) return 0;

    if (!dataset_activate(path, proj, name, tiles_declared)) return 0;
    /* Re-centre only when there is nothing better. Live telemetry always wins;
     * this is the no-fix bench case. */
    if (have_c && !VS.valid) { rlat = nclat; rlon = nclon; rinit = 1; }
    return 1;
}

/* Returns 1 if the producer was reopened at a new geometry. */
static int size_control_poll(a_frame_producer *P)
{
    if (NOW < next_sizectl) return 0;
    next_sizectl = NOW + SIZECTL_POLL_MS;

    int fd = open(SIZECTL_PATH, O_RDONLY);
    if (fd < 0) return 0;
    char buf[24];
    a_memset(buf, 0, sizeof buf);
    assize n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return 0;
    for (assize i = n - 1; i >= 0; i--) {
        if (buf[i]=='\n'||buf[i]=='\r'||buf[i]==' '||buf[i]=='\t') buf[i]=0; else break;
    }
    if (a_memcmp(buf, sizectl_last, sizeof buf) == 0) return 0;   /* unchanged */
    a_memcpy(sizectl_last, buf, sizeof buf);

    /* "<w> <h>" */
    au32 v[2] = {0,0}; int got = 0, i = 0;
    while (got < 2) {
        while (buf[i]==' '||buf[i]=='\t') i++;
        if (buf[i] < '0' || buf[i] > '9') break;
        au32 x = 0;
        while (buf[i] >= '0' && buf[i] <= '9') {
            x = x*10u + (au32)(buf[i]-'0');
            if (x > 65535u) { x = 65535u; }
            i++;
        }
        v[got++] = x;
    }
    if (got != 2) { st_resize_rejects++; logs("ENGINE resize rejected: unparsable"); return 0; }
    if (v[0] < A_FRAME_MIN_W || v[0] > A_FRAME_MAX_W ||
        v[1] < A_FRAME_MIN_H || v[1] > A_FRAME_MAX_H) {
        st_resize_rejects++; logs("ENGINE resize rejected: out of bounds"); return 0;
    }
    if (v[0] == FrameW && v[1] == FrameH) return 0;               /* already there */

    /* Open the NEW producer BEFORE closing the old one. open_sz builds a
     * private temp file and renames it into place, so it does not need the old
     * producer gone first - and if it fails we still hold a working producer
     * rather than an engine with nowhere to draw. */
    a_frame_producer np;
    if (!a_frame_producer_open_sz(&np, A_FRAME_PATH, 0, v[0], v[1])) {
        st_resize_rejects++;
        logs("ENGINE resize FAILED to open new producer; keeping current size");
        return 0;
    }
    a_frame_producer_close(P);
    *P = np;
    FrameW = v[0]; FrameH = v[1];
    st_resizes++;
    logf2("ENGINE resized width=",  (au64)FrameW);
    logf2("ENGINE resized height=", (au64)FrameH);
    return 1;
}

int main(void)
{
    logs("ENGINE start (phase2 build)");
    NOW = a_now_ms();
    if (!qt_init())   return 2;

    /* Telemetry comes up BEFORE the dataset wait, not after.
     *
     * The aircraft position is an orientation aid for choosing what area to
     * package -- which the operator does precisely when no map is deployed
     * yet. Initialising telemetry after the wait would leave aircraft_valid=0
     * for exactly as long as the position is most useful. */
    a_mrc_reset(&MRC,0);
    telemetry_init();

    /* No dataset yet is NOT a startup failure.
     *
     * /tmp is tmpfs, so a freshly booted unit has no map at all -- and exiting
     * here made deployment impossible on exactly the unit that most needs it:
     * the deploy path waits for THIS process to report the map drawing, so a
     * dead engine turns every post-reboot deploy into an activation timeout
     * with nothing to point at. Wait for the control file instead, publishing
     * status throughout so the host can see the engine is alive and idle, and
     * pumping telemetry so the aircraft position is available meanwhile.
     *
     * last_dataset_error is deliberately left empty. "Nothing deployed yet" is
     * not a rejected dataset, and wait_for_map() treats a non-empty error as a
     * hard refusal -- setting one here would fail every first deploy. */
    if (!tiles_open()) {
        logs("ENGINE idle: no dataset, waiting for one");
        while (!tiles_open()) {
            NOW = a_now_ms();
            telemetry_poll();
            aircraft_zoom_poll();
            map_status_publish();
            a_sleep_ms(50);
        }
        logs("ENGINE dataset arrived");
    }

    /* The render/publish cadence is INDEPENDENT of the telemetry rate.
     * Inputs update state as fast as they arrive; the renderer samples that
     * state on its own clock. A burst of CRSF frames cannot become a burst of
     * published frames, and therefore cannot become a burst of repaints in
     * GlassesUI. Default 10 Hz: it is the rate the hardware-proven build ran
     * at, and at z15 a 300 km/h aircraft moves under half a pixel per frame,
     * so a faster map buys nothing an operator can see. */
    a_cadence_set(&RENDER_CAD, env_u32("ASCENT_MAP_HZ", 10, 1, 1000));
    logf2("ENGINE render cadence Hz=", (au64)RENDER_CAD.hz);

    /* Bounds are enforced by env_u32 here AND independently by
     * a_frame_producer_open_sz, which refuses rather than clamps. Two checks
     * because this one picks a usable value and that one defends the
     * transport's own arithmetic. */
    { const char *hl = getenv("ASCENT_HOME_LAT"), *hn = getenv("ASCENT_HOME_LON");
      double v;
      if (hl && parse_double(hl, &v) && v >= -90.0  && v <= 90.0)  rlat = v;
      if (hn && parse_double(hn, &v) && v >= -180.0 && v <= 180.0) rlon = v;
      logf2("ENGINE home lat milli=", (au64)(as64)(rlat * 1000.0));
      logf2("ENGINE home lon milli=", (au64)(as64)(rlon * 1000.0)); }
    FrameW = env_u32("ASCENT_MAP_W", A_FRAME_W, A_FRAME_MIN_W, A_FRAME_MAX_W);
    FrameH = env_u32("ASCENT_MAP_H", A_FRAME_H, A_FRAME_MIN_H, A_FRAME_MAX_H);
    logf2("ENGINE frame width=",  (au64)FrameW);
    logf2("ENGINE frame height=", (au64)FrameH);

    a_frame_producer P;
    if (!a_frame_producer_open_sz(&P, A_FRAME_PATH, 0, FrameW, FrameH)) {
        logs("ENGINE FAIL frame publish"); return 4; }
    logs("ENGINE frame published by rename");

    au64 next_stats = 0;
    for (;;) {
        NOW = a_now_ms();
        telemetry_poll();
        aircraft_zoom_poll();
        zoom_control_poll();
        opacity_control_poll();
        size_control_poll(&P);
        dataset_control_poll();
        overlay_control_poll();
        map_status_publish();

        if (a_cadence_due(&RENDER_CAD, NOW)) {
            /* One position, used by BOTH the pager and the renderer (P2-A). */
            ease_position();
            au64 t0 = a_now_us();
            a_tiles_prepare(&TILES, rlat, rlon, FrameW, FrameH);
            au64 t1 = a_now_us();

            au32 *buf = a_frame_producer_begin(&P);
            if (!buf) { logs("ENGINE FAIL frame buffer"); return 5; }
            render(buf);
            apply_opacity(buf);
            a_frame_producer_publish(&P, a_now_ms());
            au64 t2 = a_now_us();

            st_frames_published++;
            au64 pu = t1 - t0, ru = t2 - t1;
            if (pu > st_prepare_us_max) st_prepare_us_max = pu;
            if (ru > st_render_us_max)  st_render_us_max  = ru;
            st_prepare_us_tot += pu; st_render_us_tot += ru; st_render_n++;
        }

        if (NOW >= next_stats) {
            next_stats = NOW + 30000;
            logf2("STAT dataset_generation=", st_dataset_gen);
            logf2("STAT dataset_swaps=",      st_dataset_swaps);
            logf2("STAT dataset_failures=",   st_dataset_fail);
            logf2("STAT resizes=",        st_resizes);
            logf2("STAT resize_rejects=", st_resize_rejects);
            logf2("STAT frame_w=",        (au64)FrameW);
            logf2("STAT frame_h=",        (au64)FrameH);
            logf2("STAT crsf_gps=",   CRSF.gps_updates);
            logf2("STAT crsf_crcerr=",CRSF.frames_crc_fail);
            logf2("STAT crsf_addrrej=",CRSF.addr_rejected);
            logf2("STAT crsf_addrlast=",(au64)CRSF.addr_reject_last);
            logf2("STAT ring_bytes=",  st_ring_bytes);
            logf2("STAT ring_laps=",   RING.laps);
            logf2("STAT mav_crcok=",   MAV.crc_ok);
            logf2("STAT mav_crcfail=", MAV.crc_fail);
            logf2("STAT mav_unknown=", MAV.unknown_msg);
            logf2("STAT cot_accepted=",COTST.accepted);
            logf2("STAT cot_malformed=",COTST.malformed);
            logf2("STAT obj_mission=", (au64)OBJ.mission_n);
            logf2("STAT obj_ext=",     (au64)OBJ.ext_n);
            logf2("STAT obj_expired=", OBJ.ext_expired);
            logf2("STAT obj_evicted=", OBJ.ext_evicted_lru);
            logf2("STAT sql_malformed=",DB.malformed);
            /* Phase 2 render-path instrumentation. Enabled by default but
             * emitted only every 30 s, so it cannot flood the log at the
             * bench; ASCENT_MAP_STATS=0 silences the tile block entirely. */
            if (env_u32("ASCENT_MAP_STATS", 1, 0, 1)) {
                logf2("STAT map_zoom=",       (au64)(TILES.zoom < 0 ? 0 : TILES.zoom));
                logf2("STAT map_zmin=",       (au64)(TILES.zmin < 0 ? 0 : TILES.zmin));
                logf2("STAT map_zmax=",       (au64)(TILES.zmax < 0 ? 0 : TILES.zmax));
                logf2("STAT map_frames=",     st_frames_published);
                logf2("STAT tile_hits=",      TILES.hits);
                logf2("STAT tile_misses=",    TILES.misses);
                logf2("STAT tile_loads=",     TILES.loads);
                logf2("STAT tile_evictions=", TILES.evictions);
                logf2("STAT tile_absent_hit=",TILES.absent_hits);
                logf2("STAT tile_sql_absent=",TILES.sql_absent);
                logf2("STAT tile_decodefail=",TILES.decode_fail);
                logf2("STAT tile_hdr_unknown=",st_tile_hdr_unknown);
                logf2("STAT tile_hdr_reject=", st_tile_hdr_reject);
                logf2("STAT tile_dec_reject=", st_tile_decode_reject);
                logf2("STAT tile_zoomcommit=",TILES.zoom_commits);
                logf2("STAT tile_zoomclamp=", TILES.zoom_clamps);
                logf2("STAT sql_pagereads=",  DB.page_reads);
                logf2("STAT us_prepare_max=", st_prepare_us_max);
                logf2("STAT us_render_max=",  st_render_us_max);
                logf2("STAT us_prepare_avg=", st_render_n ? st_prepare_us_tot / st_render_n : 0);
                logf2("STAT us_render_avg=",  st_render_n ? st_render_us_tot  / st_render_n : 0);
            }
        }
        a_sleep_ms(TICK_MS);
    }
    return 0;
}

void _start(void) { int r = main(); _exit(r); }
