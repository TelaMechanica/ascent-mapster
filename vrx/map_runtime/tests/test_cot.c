/* test_cot.c — CoT XML scanner. Links the PRODUCTION module. */
#include "atest.h"
#include "../src/ascent_cot.h"

typedef struct {
    int objects, removes;
    char uid[512]; ausize uid_len;
    char type[128], cs[128];
    double lat, lon; au64 ttl;
} rec;
static rec R;
static void on_obj(void *u, const char *uid, ausize ul, const char *type,
                   const char *cs, double lat, double lon, au64 ttl)
{
    rec *r = u; r->objects++;
    ausize c = ul < sizeof(r->uid)-1 ? ul : sizeof(r->uid)-1;
    memcpy(r->uid, uid, c); r->uid[c]=0; r->uid_len=ul;
    snprintf(r->type,sizeof r->type,"%s",type);
    snprintf(r->cs,sizeof r->cs,"%s",cs);
    r->lat=lat; r->lon=lon; r->ttl=ttl;
}
static void on_rm(void *u, const char *uid, ausize ul)
{ rec *r=u; r->removes++; ausize c=ul<sizeof(r->uid)-1?ul:sizeof(r->uid)-1;
  memcpy(r->uid,uid,c); r->uid[c]=0; r->uid_len=ul; }
static a_cot_sink SINK = { .object=on_obj, .remove=on_rm, .user=&R };
static a_cot_stats ST;
static void go(const char *x){ memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
                               a_cot_parse(x, strlen(x), &SINK, &ST); }

int main(void)
{
    SUITE("CoT XML scanner");

    go("<event version=\"2.0\" uid=\"ALPHA-2\" type=\"a-f-G-U-C\" "
       "time=\"2026-09-15T10:00:00Z\" start=\"2026-09-15T10:00:00Z\" "
       "stale=\"2026-09-15T10:05:00Z\" how=\"m-g\">"
       "<point lat=\"38.0330\" lon=\"128.5400\" hae=\"0\" ce=\"10\" le=\"10\"/>"
       "<detail><contact callsign=\"ALPHA-2\"/></detail></event>");
    CHECK_EQI(R.objects, 1, "well-formed ATAK event accepted");
    CHECK(strcmp(R.uid,"ALPHA-2")==0, "uid = %s", R.uid);
    CHECK(strcmp(R.type,"a-f-G-U-C")==0, "type = %s", R.type);
    CHECK(strcmp(R.cs,"ALPHA-2")==0, "callsign = %s", R.cs);
    CHECK_NEAR(R.lat, 38.0330, 1e-9, "latitude");
    CHECK_NEAR(R.lon, 128.5400, 1e-9, "longitude");
    CHECK_EQI(R.ttl, 300000, "TTL from (stale - time) in ms");

    /* ---- THE F-COT-1 HIJACK (proven defect in the pre-fix parser) ----- */
    SUITE("CoT attribute-hijack (red-team F-COT-1)");
    go("<event version=\"2.0\" uid='lat=\"9.9999\" lon=\"9.9999\" X' type=\"a-h-G\">"
       "<point lat=\"38.0340\" lon=\"128.5390\"/></event>");
    CHECK_EQI(R.objects, 1, "event accepted");
    CHECK_NEAR(R.lat, 38.0340, 1e-9, "lat comes from <point>, NOT from the uid value");
    CHECK_NEAR(R.lon, 128.5390, 1e-9, "lon comes from <point>, NOT from the uid value");
    CHECK(strstr(R.uid,"9.9999")!=NULL, "the hostile uid is preserved verbatim as identity");

    go("<event uid=\"X1\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>"
       "<detail><remarks>callsign=\"SPOOFED\" lat=\"1.0\"</remarks>"
       "<contact callsign=\"REAL\"/></detail></event>");
    CHECK(strcmp(R.cs,"REAL")==0, "remarks text cannot supply the callsign (got %s)", R.cs);
    CHECK_NEAR(R.lat, 38.03, 1e-9, "remarks text cannot supply the latitude");

    go("<event uid=\"X2\" type=\"a-f-G\">"
       "<detail><![CDATA[ <point lat=\"1.0\" lon=\"2.0\"/> ]]></detail>"
       "<point lat=\"38.03\" lon=\"128.53\"/></event>");
    CHECK_NEAR(R.lat, 38.03, 1e-9, "CDATA content is not parsed as markup");

    go("<event uid=\"X3\" type=\"a-f-G\">"
       "<!-- <point lat=\"5.0\" lon=\"6.0\"/> -->"
       "<point lat=\"38.03\" lon=\"128.53\"/></event>");
    CHECK_NEAR(R.lat, 38.03, 1e-9, "comment content is not parsed as markup");

    /* ---- numbers ------------------------------------------------------ */
    SUITE("CoT numeric validation (red-team F-COT-4)");
    go("<event uid=\"BAD\" type=\"a-u-G\"><point lat=\"not-a-number\" lon=\"128.539\"/></event>");
    CHECK_EQI(R.objects, 0, "non-numeric latitude rejected");
    CHECK_EQI(ST.rejected_bad_number, 1, "counted as a bad number, not plotted at lat 0");
    go("<event uid=\"B2\" type=\"a-u-G\"><point lat=\"38.03abc\" lon=\"128.5\"/></event>");
    CHECK_EQI(R.objects, 0, "trailing garbage after a number rejected");
    go("<event uid=\"B3\" type=\"a-u-G\"><point lat=\"\" lon=\"128.5\"/></event>");
    CHECK_EQI(R.objects, 0, "empty latitude rejected");
    go("<event uid=\"B4\" type=\"a-u-G\"><point lat=\"1e\" lon=\"128.5\"/></event>");
    CHECK_EQI(R.objects, 0, "incomplete exponent rejected");
    go("<event uid=\"B5\" type=\"a-u-G\"><point lat=\"91.0\" lon=\"128.5\"/></event>");
    CHECK_EQI(R.objects, 0, "out-of-range latitude rejected");
    CHECK_EQI(ST.rejected_range, 1, "range rejection counted");
    go("<event uid=\"B6\" type=\"a-u-G\"><point lat=\"0\" lon=\"0\"/></event>");
    CHECK_EQI(R.objects, 0, "0/0 rejected");
    go("<event uid=\"G1\" type=\"a-u-G\"><point lat=\"-33.86\" lon=\"-58.37\"/></event>");
    CHECK_EQI(R.objects, 1, "negative coordinates accepted");
    CHECK_NEAR(R.lat, -33.86, 1e-9, "negative latitude");
    go("<event uid=\"G2\" type=\"a-u-G\"><point lat=\"3.803400e1\" lon=\"1.285390e2\"/></event>");
    CHECK_EQI(R.objects, 1, "scientific notation accepted");
    CHECK_NEAR(R.lat, 38.034, 1e-9, "scientific-notation latitude");
    go("<event uid=\"G3\" type=\"a-u-G\"><point lat=\" 38.034 \" lon=\"128.539\"/></event>");
    CHECK_EQI(R.objects, 1, "surrounding whitespace tolerated");

    /* ---- multiple events (F-COT-5) ------------------------------------ */
    SUITE("CoT multiple events per datagram (red-team F-COT-5)");
    memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
    { const char *x =
      "<event uid=\"A\" type=\"a-f-G\"><point lat=\"38.01\" lon=\"128.51\"/></event>"
      "<event uid=\"B\" type=\"a-h-G\"><point lat=\"38.02\" lon=\"128.52\"/></event>"
      "<event uid=\"C\" type=\"a-n-G\"><point lat=\"38.03\" lon=\"128.53\"/></event>";
      a_cot_parse(x, strlen(x), &SINK, &ST); }
    CHECK_EQI(R.objects, 3, "all three events in one datagram emitted");
    CHECK(strcmp(R.uid,"C")==0, "last event is C");

    /* ---- delete -------------------------------------------------------- */
    SUITE("CoT delete semantics");
    go("<event uid=\"DEL1\" type=\"t-x-d-d\"><point lat=\"38.0\" lon=\"128.0\"/>"
       "<detail><link uid=\"TARGET-7\" type=\"a-h-G\" relation=\"none\"/></detail></event>");
    CHECK_EQI(R.removes, 1, "t-x-d-d issues a remove");
    CHECK(strcmp(R.uid,"TARGET-7")==0, "remove targets the <link uid>, got %s", R.uid);
    CHECK_EQI(R.objects, 0, "a delete does not also create an object");
    go("<event uid=\"SELF\" type=\"t-x-d-d\"><point lat=\"38.0\" lon=\"128.0\"/></event>");
    CHECK(strcmp(R.uid,"SELF")==0, "delete falls back to the event uid");

    /* ---- entities ------------------------------------------------------ */
    SUITE("CoT entity handling");
    go("<event uid=\"E1\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>"
       "<detail><contact callsign=\"A&amp;B &lt;1&gt; &#65;&#x42;\"/></detail></event>");
    CHECK(strcmp(R.cs,"A&B <1> AB")==0, "entities decoded: '%s'", R.cs);
    {
        char out[64];
        ausize n = a_cot_unescape("&amp;&lt;&gt;&quot;&apos;", 25, out, sizeof out);
        CHECK(n==5 && strcmp(out,"&<>\"'")==0, "all five predefined entities: '%s'", out);
        n = a_cot_unescape("&nosuch;&#999999;&#xZZ;", 23, out, sizeof out);
        CHECK(strcmp(out,"?&#xZZ;")==0 || out[0]=='?', "unknown entities become '?': '%s'", out);
        (void)n;
    }
    /* billion laughs must be inert: no expansion, bounded output */
    {
        char big[8192]; int t=0;
        t += snprintf(big+t,sizeof big-t,
            "<!DOCTYPE lolz [<!ENTITY lol \"lol\"><!ENTITY lol2 \"&lol;&lol;&lol;\">]>"
            "<event uid=\"LOL\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>"
            "<detail><contact callsign=\"");
        for (int i=0;i<200 && t < (int)sizeof(big)-40;i++) t += snprintf(big+t,sizeof big-t,"&lol2;");
        snprintf(big+t,sizeof big-t,"\"/></detail></event>");
        memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
        a_cot_parse(big, strlen(big), &SINK, &ST);
        CHECK_EQI(R.objects, 1, "DOCTYPE/entity-declaration document still parses");
        CHECK(strlen(R.cs) < A_COT_ATTR_CAP, "callsign bounded at %zu bytes, no expansion",
              strlen(R.cs));
    }

    /* ---- malformed / truncated ----------------------------------------- */
    SUITE("CoT malformed input");
    go("<event uid=\"T\" type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/>");
    CHECK_EQI(R.objects, 0, "missing </event> fails closed");
    CHECK_EQI(ST.malformed, 1, "malformed counted");
    go("<event uid=\"U\" type=\"a-f-G\"><point lat=\"38.03");
    CHECK_EQI(R.objects, 0, "unterminated attribute value fails closed");
    go("<event uid=\"V\"");
    CHECK_EQI(R.objects, 0, "unterminated tag fails closed");
    go("<event uid=\"W\" type=\"a-f-G\"></event>");
    CHECK_EQI(R.objects, 0, "event with no <point> rejected");
    CHECK_EQI(ST.rejected_no_point, 1, "no-point rejection counted");
    go("<event type=\"a-f-G\"><point lat=\"38.03\" lon=\"128.53\"/></event>");
    CHECK_EQI(R.objects, 0, "event with no uid rejected");
    go("");
    CHECK_EQI(R.objects, 0, "empty input safe");
    go("<<<<>>>><><");
    CHECK_EQI(R.objects, 0, "angle-bracket soup safe");
    go("<event uid=\"Z\" type=\"a-f-G\" garbage <point lat=\"1\" lon=\"2\"/></event>");
    CHECK_EQI(R.objects, 0, "attribute without '=' fails closed");

    /* nested/self-closing event */
    go("<event uid=\"SC\" type=\"a-f-G\"/>");
    CHECK_EQI(R.objects, 0, "self-closing event has no point, rejected");
    /* two events where the first is unterminated */
    memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
    { const char *x = "<event uid=\"P\" type=\"a-f-G\"><point lat=\"38.01\" lon=\"128.51\"/>"
                      "<event uid=\"Q\" type=\"a-f-G\"><point lat=\"38.02\" lon=\"128.52\"/></event>";
      a_cot_parse(x, strlen(x), &SINK, &ST); }
    CHECK(R.objects >= 1, "a nested/unterminated event does not lose the valid one (%d)", R.objects);

    /* ---- oversize ------------------------------------------------------- */
    SUITE("CoT size limits");
    {
        static char big[A_COT_MAX_DOC + 8192];
        int t = snprintf(big, sizeof big, "<event uid=\"BIG\" type=\"a-f-G\">"
                                          "<point lat=\"38.03\" lon=\"128.53\"/><detail><remarks>");
        while (t < (int)sizeof(big) - 32) big[t++] = 'x';
        t += snprintf(big+t, sizeof big-t, "</remarks></detail></event>");
        memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
        a_cot_parse(big, (ausize)t, &SINK, &ST);
        CHECK_EQI(ST.oversize, 1, "oversize document flagged");
        CHECK(R.objects == 0 || R.objects == 1, "oversize handled without crashing");
    }
    /* a 4095-byte document - the exact size the pre-fix parser dropped */
    {
        static char doc[4096];
        int head = snprintf(doc, sizeof doc, "<event uid=\"SZ\" type=\"a-f-G\">"
                                             "<point lat=\"38.03\" lon=\"128.53\"/><detail><remarks>");
        const char *tail = "</remarks></detail></event>";
        int tl = (int)strlen(tail);
        int pad = 4095 - head - tl;
        for (int i=0;i<pad;i++) doc[head+i]='y';
        memcpy(doc+head+pad, tail, (size_t)tl);
        memset(&R,0,sizeof R); memset(&ST,0,sizeof ST);
        a_cot_parse(doc, 4095, &SINK, &ST);
        CHECK_EQI(R.objects, 1, "4095-byte document accepted (pre-fix: silently dropped)");
    }

    /* ---- long uid, long callsign ---------------------------------------- */
    SUITE("CoT long identities");
    {
        char x[1024];
        snprintf(x,sizeof x,"<event uid=\"%s\" type=\"a-h-G\">"
                 "<point lat=\"38.03\" lon=\"128.53\"/></event>",
                 "ANDROID-0123456789abcdef0123456789abcdef0123456789abcdef-SUFFIX-A");
        go(x);
        CHECK_EQI(R.objects, 1, "64+ char uid accepted");
        CHECK(R.uid_len > 60, "full uid length passed to the sink = %zu", R.uid_len);
    }

    /* ---- ISO8601 --------------------------------------------------------- */
    SUITE("ISO-8601 parsing");
    {
        as64 e = 0;
        CHECK(a_cot_parse_iso8601("1970-01-01T00:00:00Z", 20, &e) && e == 0, "epoch zero = %lld", (long long)e);
        CHECK(a_cot_parse_iso8601("2026-09-15T10:00:00Z", 20, &e) && e == 1789466400LL, "2026-09-15T10:00:00Z = %lld", (long long)e);
        CHECK(a_cot_parse_iso8601("2026-09-15T10:00:00.123Z", 24, &e), "fractional seconds accepted");
        CHECK(a_cot_parse_iso8601("2026-09-15T10:00:00+02:00", 25, &e) && e == 1789466400LL-7200, "positive UTC offset applied");
        CHECK(!a_cot_parse_iso8601("2026-13-15T10:00:00Z", 20, &e), "month 13 rejected");
        CHECK(!a_cot_parse_iso8601("2026-09-15T25:00:00Z", 20, &e), "hour 25 rejected");
        CHECK(!a_cot_parse_iso8601("garbage", 7, &e), "garbage rejected");
        CHECK(!a_cot_parse_iso8601("2026-09-15T10:00:00Zxx", 22, &e), "trailing garbage rejected");
    }
    /* stale <= time must not produce a TTL */
    go("<event uid=\"TT\" type=\"a-f-G\" time=\"2026-09-15T10:05:00Z\" "
       "stale=\"2026-09-15T10:00:00Z\"><point lat=\"38.03\" lon=\"128.53\"/></event>");
    CHECK_EQI(R.ttl, 0, "stale before time yields no TTL (store applies its default)");

    return atest_report();
}
