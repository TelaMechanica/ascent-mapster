/* make_corpus.c — writes the synthetic half of test_corpus/.
 * Everything it produces is SYNTHETIC and is labelled as such in
 * test_corpus/README.md. It invents nothing and labels nothing as captured. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "frames.h"
#include "../src/ascent_cot.h"
#include "../src/ascent_frame.h"

static void put(const char *name, const void *p, size_t n)
{
    char path[256]; snprintf(path,sizeof path,"test_corpus/%s",name);
    FILE *f = fopen(path,"wb");
    if (!f) { perror(path); exit(1); }
    fwrite(p,1,n,f); fclose(f);
    printf("  %-44s %zu bytes\n", name, n);
}
static void puts_(const char *name, const char *s){ put(name,s,strlen(s)); }

int main(void)
{
    au8 f[4096], pl[64]; int n, t;
    printf("writing synthetic corpus:\n");

    /* ---- CRSF ---- */
    n = mk_crsf_gps(f,0xC8,380340000,1285390000,250,9000,1100,11);
    put("crsf_gps_valid.bin", f, (size_t)n);
    n = mk_crsf_gps(f,0xC8,-338600000,-583700000,0,27000,1000,9);
    put("crsf_gps_negative_latlon.bin", f, (size_t)n);
    n = mk_crsf_gps(f,0xC8,0,0,0,0,1000,0);
    put("crsf_gps_zero_zero.bin", f, (size_t)n);
    n = mk_crsf_gps(f,0xC8,380340000,1285390000,0,0,1000,11); f[n-1]^=0xFF;
    put("crsf_gps_bad_crc.bin", f, (size_t)n);
    n = mk_crsf_gps(f,0x5A,380340000,1285390000,0,0,1000,11);
    put("crsf_gps_illegal_address.bin", f, (size_t)n);
    { au8 b[8]={0xC8,0x00,0x02,0x00,0xC8,0xFF,0x02,0x00}; put("crsf_invalid_lengths.bin",b,8); }
    n = mk_crsf_gps(f,0xC8,380340000,1285390000,0,0,1000,11);
    put("crsf_gps_truncated.bin", f, (size_t)n-1);
    t = 0;
    for (int i=0;i<4;i++) t += mk_crsf_gps(f+t,0xC8,380340000+i*1000,1285390000,0,(au16)(i*9000),1100,11);
    put("crsf_multi_frame.bin", f, (size_t)t);
    { au8 b[512]; int k=0; for(;k<37;k++) b[k]=(au8)(k*7+3);
      k += mk_crsf_gps(b+k,0xC8,380340000,1285390000,0,0,1000,11);
      put("crsf_junk_then_valid.bin", b, (size_t)k); }

    /* ---- MAVLink ---- */
    mk_gps_raw_int(pl,380340000,1285390000,9000,3,11);
    n = mk_mav_v1(f,1,1,1,A_MSG_GPS_RAW_INT,pl,30);
    put("mav_v1_gps_raw_int.bin", f, (size_t)n);
    n = mk_mav_v2(f,1,1,1,A_MSG_GPS_RAW_INT,pl,52,0);
    put("mav_v2_gps_raw_int_full.bin", f, (size_t)n);
    n = mk_mav_v2(f,1,1,1,A_MSG_GPS_RAW_INT,pl,mav_trim(pl,52),0);
    put("mav_v2_gps_raw_int_trimmed.bin", f, (size_t)n);
    mk_mission_item_int(pl,7,16,3,380400000,1285400000,100.f,0,0,0);
    n = mk_mav_v2(f,1,1,1,A_MSG_MISSION_ITEM_INT,pl,38,0);
    put("mav_v2_mission_item_int_full.bin", f, (size_t)n);
    n = mk_mav_v2(f,1,1,1,A_MSG_MISSION_ITEM_INT,pl,mav_trim(pl,38),0);
    put("mav_v2_mission_item_int_trimmed.bin", f, (size_t)n);
    mk_mission_item_int(pl,3,16,0,380410000,1285410000,50.f,0,0,0);
    n = mk_mav_v2(f,1,1,1,A_MSG_MISSION_ITEM_INT,pl,mav_trim(pl,38),0);
    put("mav_v2_mission_item_int_frame0_trimmed.bin", f, (size_t)n);
    mk_mission_item(pl,2,16,3,38.04f,128.54f,75.f,0,1,0);
    n = mk_mav_v1(f,1,1,1,A_MSG_MISSION_ITEM,pl,37);
    put("mav_v1_mission_item.bin", f, (size_t)n);
    mk_mission_item_int(pl,4,16,3,380400000,1285400000,0.f,0,1,0);
    n = mk_mav_v2(f,1,1,1,A_MSG_MISSION_ITEM_INT,pl,38,0); f[n-1]^=0xFF;
    put("mav_v2_bad_crc.bin", f, (size_t)n);
    mk_gps_raw_int(pl,380340000,1285390000,9000,3,11);   /* reset: this is a GPS frame */
    n = mk_mav_v2(f,1,1,1,A_MSG_GPS_RAW_INT,pl,52,1);
    put("mav_v2_signed.bin", f, (size_t)n);
    { au8 p2[20]; memset(p2,0x5A,sizeof p2);
      n = mk_mav_v2(f,1,1,1,30,p2,20,0); put("mav_v2_unsupported_msg.bin", f, (size_t)n); }
    mk_gps_raw_int(pl,380340000,1285390000,9000,3,11);
    n = mk_mav_v2(f,1,1,1,A_MSG_GPS_RAW_INT,pl,52,0);
    put("mav_v2_truncated.bin", f, (size_t)n-3);
    /* a full GCS-shaped mission download */
    t = 0;
    { au8 hb[9]={0}; hb[4]=2; hb[5]=3; hb[7]=4; hb[8]=3;
      t += mk_mav_v2(f+t,0,1,1,A_MSG_HEARTBEAT,hb,mav_trim(hb,9),0);
      au8 mc[5]={0}; mc[0]=5; mc[2]=255;
      t += mk_mav_v2(f+t,1,1,1,A_MSG_MISSION_COUNT,mc,mav_trim(mc,5),0);
      for (int i=0;i<5;i++){
        au16 cmd = (i==0)?22:(i==4?21:16);
        mk_mission_item_int(pl,(au16)i,cmd,3,380340000+i*2000,1285390000+i*1500,
                            (float)(50+i*10),(au8)(i==0),(au8)(i==4?0:1),0);
        t += mk_mav_v2(f+t,(au8)(2+i),1,1,A_MSG_MISSION_ITEM_INT,pl,mav_trim(pl,38),0); } }
    put("mav_v2_mission_download_sequence.bin", f, (size_t)t);

    /* ---- CoT ---- */
    puts_("cot_atak_pli.xml",
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
      "<event version=\"2.0\" uid=\"ANDROID-352xxxxxxxxxxxx\" type=\"a-f-G-U-C\" "
      "how=\"m-g\" time=\"2026-09-15T10:00:00.000Z\" start=\"2026-09-15T10:00:00.000Z\" "
      "stale=\"2026-09-15T10:02:00.000Z\">"
      "<point lat=\"38.0341200\" lon=\"128.5390400\" hae=\"142.3\" ce=\"9.5\" le=\"9999999.0\"/>"
      "<detail><__group name=\"Cyan\" role=\"Team Member\"/>"
      "<status battery=\"78\"/><takv device=\"PIXEL\" platform=\"ATAK-CIV\" os=\"33\" version=\"4.10\"/>"
      "<track course=\"172.4\" speed=\"3.1\"/><contact callsign=\"ALPHA-2\" endpoint=\"*:-1:stcp\"/>"
      "<precisionlocation geopointsrc=\"GPS\" altsrc=\"GPS\"/></detail></event>");
    puts_("cot_hostile.xml",
      "<event version=\"2.0\" uid=\"HOSTILE-1\" type=\"a-h-G-U-C-I\" "
      "time=\"2026-09-15T10:00:00Z\" stale=\"2026-09-15T10:00:30Z\">"
      "<point lat=\"38.0400\" lon=\"128.5450\" hae=\"0\" ce=\"50\" le=\"50\"/>"
      "<detail><contact callsign=\"BANDIT\"/></detail></event>");
    puts_("cot_poi_marker.xml",
      "<event version=\"2.0\" uid=\"POI-7\" type=\"b-m-p-s-p-i\" "
      "time=\"2026-09-15T10:00:00Z\" stale=\"2026-09-15T11:00:00Z\">"
      "<point lat=\"38.0300\" lon=\"128.5300\"/><detail>"
      "<contact callsign=\"OBJ RALLY\"/><remarks>marker</remarks></detail></event>");
    puts_("cot_delete.xml",
      "<event version=\"2.0\" uid=\"DEL-1\" type=\"t-x-d-d\" "
      "time=\"2026-09-15T10:00:00Z\" stale=\"2026-09-15T10:00:10Z\">"
      "<point lat=\"0\" lon=\"0\"/><detail><link uid=\"HOSTILE-1\" relation=\"none\"/></detail></event>");
    puts_("cot_attr_hijack.xml",
      "<event version=\"2.0\" uid='lat=\"9.9999\" lon=\"9.9999\" X' type=\"a-h-G\">"
      "<point lat=\"38.0340\" lon=\"128.5390\"/></event>");
    puts_("cot_multi_event.xml",
      "<event uid=\"A\" type=\"a-f-G\"><point lat=\"38.01\" lon=\"128.51\"/></event>"
      "<event uid=\"B\" type=\"a-h-G\"><point lat=\"38.02\" lon=\"128.52\"/></event>"
      "<event uid=\"C\" type=\"a-n-G\"><point lat=\"38.03\" lon=\"128.53\"/></event>");
    puts_("cot_bad_number.xml",
      "<event uid=\"BAD\" type=\"a-u-G\"><point lat=\"not-a-number\" lon=\"128.539\"/></event>");
    puts_("cot_truncated.xml",
      "<event uid=\"T\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>");
    puts_("cot_entities.xml",
      "<event uid=\"E1\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>"
      "<detail><contact callsign=\"A&amp;B &lt;1&gt; &#65;&#x42;\"/></detail></event>");
    { char b[1024]; snprintf(b,sizeof b,
        "<event uid=\"%s\" type=\"a-h-G\"><point lat=\"38.03\" lon=\"128.53\"/></event>",
        "ANDROID-0123456789abcdef0123456789abcdef0123456789abcdef-SUFFIX-LONG");
      puts_("cot_long_uid.xml", b); }

    /* ---- frame fixtures ---- */
    { a_frame_hdr h; memset(&h,0,sizeof h);
      h.magic=A_FRAME_MAGIC; h.version=A_FRAME_VERSION; h.hdr_bytes=(au32)A_FRAME_HDR_BYTES;
      h.width=A_FRAME_W; h.height=A_FRAME_H; h.stride=A_FRAME_W*4;
      h.buffers=A_FRAME_BUFFERS; h.buf_bytes=A_FRAME_BUF_BYTES;
      h.file_bytes=A_FRAME_FILE_BYTES; h.instance_id=0xABCDEF; h.seq=1; h.active=0;
      put("frame_header_valid.bin",&h,sizeof h);
      h.magic=0xDEADBEEF; put("frame_header_bad_magic.bin",&h,sizeof h);
      h.magic=A_FRAME_MAGIC; h.width=1280; h.height=720;
      put("frame_header_wrong_dims.bin",&h,sizeof h);
      h.width=A_FRAME_W; h.height=A_FRAME_H; h.version=99;
      put("frame_header_wrong_version.bin",&h,sizeof h);
      /* Phase2E: a CONSISTENT non-default geometry must now be ACCEPTED.
       * This is the central property of the versioned contract, and before
       * Phase2E there was no fixture for it because no such header was legal. */
      h.version=A_FRAME_VERSION;
      h.width=320; h.height=180;
      h.stride=(au32)A_FRAME_STRIDE_OF(320);
      h.buf_bytes=A_FRAME_BUF_BYTES_OF(320,180);
      h.file_bytes=A_FRAME_FILE_BYTES_OF(320,180);
      put("frame_header_alt_geometry.bin",&h,sizeof h);
      /* Out of bounds: width above A_FRAME_MAX_W, everything else consistent.
       * Must be refused on bounds, before any size arithmetic is trusted. */
      h.width=4096; h.height=180;
      h.stride=(au32)A_FRAME_STRIDE_OF(4096);
      h.buf_bytes=A_FRAME_BUF_BYTES_OF(4096,180);
      h.file_bytes=A_FRAME_FILE_BYTES_OF(4096,180);
      put("frame_header_oversize.bin",&h,sizeof h); }
    printf("done.\n");
    return 0;
}
