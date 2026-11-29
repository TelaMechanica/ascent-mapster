/* test_objects.c — object store. Links the PRODUCTION module. */
#include "atest.h"
#include "../src/ascent_objects.h"

static a_objstore S;
static au32 live(void){ au32 n=0; for(au32 i=0;i<a_obj_count(&S);i++) if(a_obj_at(&S,i)) n++; return n; }
static au32 live_kind(int k){ au32 n=0; for(au32 i=0;i<a_obj_count(&S);i++){
    const a_object*o=a_obj_at(&S,i); if(o&&o->kind==k) n++; } return n; }
static const a_object *find_uid(const char *u){
    for(au32 i=0;i<a_obj_count(&S);i++){ const a_object*o=a_obj_at(&S,i);
      if(o&&o->kind==A_KIND_EXTERNAL&&strcmp(o->uid,u)==0) return o; } return 0; }
static const a_object *find_seq(au16 s){
    for(au32 i=0;i<a_obj_count(&S);i++){ const a_object*o=a_obj_at(&S,i);
      if(o&&o->kind==A_KIND_MISSION&&o->seq==s) return o; } return 0; }

int main(void)
{
    SUITE("Object store: identity and update");
    a_obj_init(&S);
    a_obj_ext_update(&S,"ALPHA",5,"a-f-G-U-C","ALPHA",38.01,128.51,0,1000);
    CHECK_EQI(live(),1,"one external object");
    a_obj_ext_update(&S,"ALPHA",5,"a-f-G-U-C","ALPHA",38.02,128.52,0,2000);
    CHECK_EQI(live(),1,"repeated update of the same identity does not duplicate");
    CHECK_EQI(S.ext_updated,1,"counted as an update");
    { const a_object*o=find_uid("ALPHA");
      CHECK_NEAR(o->lat,38.02,1e-9,"object moved to the new position");
      CHECK_NEAR(o->lon,128.52,1e-9,"longitude updated"); }
    for(int i=0;i<500;i++) a_obj_ext_update(&S,"ALPHA",5,"a-f-G","A",38.0+i*1e-5,128.5,0,3000+i);
    CHECK_EQI(live(),1,"500 updates of one identity remain one object");

    /* ---- long UID aliasing (red-team F-COT-2) -------------------------- */
    SUITE("Object store: long-UID identity (red-team F-COT-2)");
    a_obj_init(&S);
    {
        const char *red  = "ANDROID-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-RED";
        const char *blue = "ANDROID-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa-BLUE";
        a_obj_ext_update(&S,red ,strlen(red ),"a-h-G","RED" ,38.030,128.530,0,1000);
        a_obj_ext_update(&S,blue,strlen(blue),"a-f-G","BLUE",38.040,128.540,0,1000);
        CHECK_EQI(live(),2,"two UIDs sharing a 63-char prefix stay TWO objects");
        CHECK_EQI(S.uid_truncations,2,"both recorded as truncated for display");
        int hostile=0, friend=0;
        for(au32 i=0;i<a_obj_count(&S);i++){ const a_object*o=a_obj_at(&S,i);
          if(!o) continue;
          if(o->affil==A_AFF_HOSTILE) hostile++;
          if(o->affil==A_AFF_FRIEND)  friend++; }
        CHECK_EQI(hostile,1,"the hostile is still hostile");
        CHECK_EQI(friend,1,"the friendly is still friendly (no affiliation flip)");
        a_obj_ext_update(&S,red,strlen(red),"a-h-G","RED",38.031,128.531,0,2000);
        CHECK_EQI(live(),2,"updating the long RED uid does not create a third object");
        CHECK_EQI(S.ext_updated,1,"...and is counted as an update");
    }

    /* ---- partitioning (red-team F-WP-2) --------------------------------- */
    SUITE("Object store: source partitioning (red-team P1-3 / F-WP-2)");
    a_obj_init(&S);
    a_obj_ext_update(&S,"ALPHA-2",7,"a-h-G-U-C","ALPHA-2",38.030,128.530,0,1000);
    for(int i=0;i<11;i++)
        a_obj_mission_item(&S,(au16)i,16,3,38.040+i*0.001,128.540,0.f,1000);
    CHECK_EQI(live_kind(A_KIND_EXTERNAL),1,"the CoT object SURVIVED 11 mission items");
    CHECK_EQI(live_kind(A_KIND_MISSION),11,"all 11 mission items stored");
    { const a_object*o=find_uid("ALPHA-2");
      CHECK(o && o->affil==A_AFF_HOSTILE,"the hostile marker is intact and still hostile"); }
    { int all=1; for(int i=0;i<11;i++) if(!find_seq((au16)i)) { all=0; printf("    seq %d missing\n",i);} 
      CHECK(all,"no mission item was silently lost (pre-fix: seq 8 vanished)"); }

    /* ---- capacity ------------------------------------------------------- */
    SUITE("Object store: deterministic capacity");
    a_obj_init(&S);
    for(au32 i=0;i<A_MISSION_CAP+10;i++)
        a_obj_mission_item(&S,(au16)i,16,3,38.0+i*1e-4,128.5,0.f,1000);
    CHECK_EQI(live_kind(A_KIND_MISSION),A_MISSION_CAP,"mission table fills to capacity exactly");
    CHECK_EQI(S.mission_rejected_full,10,"overflow REJECTED and counted, never evicted");
    { int all=1; for(au32 i=0;i<A_MISSION_CAP;i++) if(!find_seq((au16)i)) all=0;
      CHECK(all,"the first %u items are all still present",A_MISSION_CAP); }

    a_obj_init(&S);
    { char u[32];
      for(au32 i=0;i<A_EXT_CAP;i++){ snprintf(u,sizeof u,"U%03u",i);
        a_obj_ext_update(&S,u,strlen(u),"a-f-G",u,38.0+i*1e-4,128.5,0,1000+i); }
      CHECK_EQI(live_kind(A_KIND_EXTERNAL),A_EXT_CAP,"external table fills to capacity");
      snprintf(u,sizeof u,"NEW");
      a_obj_ext_update(&S,u,3,"a-f-G","NEW",39.0,129.0,0,9999);
      CHECK_EQI(live_kind(A_KIND_EXTERNAL),A_EXT_CAP,"still at capacity after an insert");
      CHECK_EQI(S.ext_evicted_lru,1,"exactly one LRU eviction, counted");
      CHECK(find_uid("NEW")!=NULL,"the new object is present");
      CHECK(find_uid("U000")==NULL,"the least-recently-updated object (U000) was evicted");
      CHECK(find_uid("U001")!=NULL,"the next-oldest was NOT evicted"); }

    /* determinism: the identical sequence must evict the identical object */
    {
        a_objstore A, B; char u[32];
        a_obj_init(&A); a_obj_init(&B);
        for (int pass=0; pass<2; pass++){
            a_objstore *T = pass? &B : &A;
            for(au32 i=0;i<A_EXT_CAP;i++){ snprintf(u,sizeof u,"U%03u",i);
                a_obj_ext_update(T,u,strlen(u),"a-f-G",u,38.0+i*1e-4,128.5,0,1000+i); }
            a_obj_ext_update(T,"NEW",3,"a-f-G","NEW",39.0,129.0,0,9999);
        }
        CHECK(memcmp(A.ext,B.ext,sizeof A.ext)==0,"identical input yields identical table state");
    }

    /* ---- expiry ---------------------------------------------------------- */
    SUITE("Object store: stale expiry (red-team P1-2 / F-WP-1)");
    a_obj_init(&S);
    a_obj_ext_update(&S,"SHORT",5,"a-h-G","SHORT",38.0,128.0,5000,1000);   /* 5 s */
    a_obj_ext_update(&S,"LONG", 4,"a-f-G","LONG", 38.1,128.1,60000,1000);  /* 60 s */
    a_obj_mission_item(&S,0,16,3,38.2,128.2,0.f,1000);
    CHECK_EQI(live(),3,"three objects");
    CHECK_EQI(a_obj_expire(&S,3000),0,"nothing expires early");
    CHECK_EQI(a_obj_expire(&S,6001),1,"the 5 s object expires");
    CHECK(find_uid("SHORT")==NULL,"expired object removed");
    CHECK(find_uid("LONG")!=NULL,"the 60 s object survives");
    CHECK_EQI(live_kind(A_KIND_MISSION),1,"mission items never expire");
    CHECK_EQI(a_obj_expire(&S,61001),1,"the 60 s object expires later");
    CHECK_EQI(live_kind(A_KIND_EXTERNAL),0,"all externals gone");
    CHECK_EQI(S.ext_expired,2,"expiries counted");
    /* default TTL when the sender gives none */
    a_obj_init(&S);
    a_obj_ext_update(&S,"D",1,"a-f-G","D",38.0,128.0,0,0);
    CHECK_EQI(a_obj_expire(&S,A_EXT_DEFAULT_TTL_MS-1),0,"default TTL not yet reached");
    CHECK_EQI(a_obj_expire(&S,A_EXT_DEFAULT_TTL_MS+1),1,"default TTL applied");
    /* TTL clamping */
    a_obj_init(&S);
    a_obj_ext_update(&S,"H",1,"a-f-G","H",38.0,128.0,A_EXT_MAX_TTL_MS*10,0);
    CHECK_EQI(a_obj_expire(&S,A_EXT_MAX_TTL_MS+1),1,"absurd TTL clamped to the 24 h ceiling");
    /* an expired slot is reclaimed before an LRU eviction */
    a_obj_init(&S);
    { char u[32];
      for(au32 i=0;i<A_EXT_CAP;i++){ snprintf(u,sizeof u,"E%03u",i);
        a_obj_ext_update(&S,u,strlen(u),"a-f-G",u,38.0+i*1e-4,128.5,(i==7)?2000:600000,1000); }
      a_obj_ext_update(&S,"FRESH",5,"a-f-G","F",39.0,129.0,0,5000);
      CHECK_EQI(S.ext_reclaimed_expired,1,"the expired slot was reclaimed, not an LRU victim");
      CHECK_EQI(S.ext_evicted_lru,0,"no live object was evicted");
      CHECK(find_uid("E000")!=NULL,"the oldest LIVE object was preserved"); }

    /* ---- mission generations --------------------------------------------- */
    SUITE("Object store: mission replacement");
    a_obj_init(&S);
    for(au16 i=0;i<5;i++) a_obj_mission_item(&S,i,16,3,38.0+i*0.001,128.0,0.f,1000);
    CHECK_EQI(live_kind(A_KIND_MISSION),5,"five items committed immediately (no MISSION_COUNT)");
    au32 g0 = S.mission_generation;
    a_obj_mission_begin(&S,3,2000);
    CHECK_EQI(live_kind(A_KIND_MISSION),5,"old mission still displayed while staging");
    a_obj_mission_item(&S,0,16,3,39.0,129.0,0.f,2100);
    a_obj_mission_item(&S,1,16,3,39.1,129.1,0.f,2200);
    CHECK_EQI(live_kind(A_KIND_MISSION),5,"still the old mission at 2 of 3 items");
    a_obj_mission_item(&S,2,16,3,39.2,129.2,0.f,2300);
    a_obj_mission_tick(&S,2400);
    CHECK_EQI(live_kind(A_KIND_MISSION),3,"new mission swapped in atomically at the announced count");
    CHECK_EQI(S.mission_generation,g0+1,"generation advanced");
    { const a_object*o=find_seq(0); CHECK_NEAR(o->lat,39.0,1e-9,"item 0 is from the NEW mission"); }
    /* partial download commits on timeout rather than hanging forever */
    a_obj_mission_begin(&S,10,3000);
    a_obj_mission_item(&S,0,16,3,40.0,130.0,0.f,3100);
    a_obj_mission_tick(&S,3000+A_MISSION_STAGE_TIMEOUT_MS-1);
    CHECK_EQI(live_kind(A_KIND_MISSION),3,"no premature commit before the timeout");
    a_obj_mission_tick(&S,3000+A_MISSION_STAGE_TIMEOUT_MS+1);
    CHECK_EQI(live_kind(A_KIND_MISSION),1,"partial download commits at the timeout");
    /* clear */
    a_obj_mission_clear(&S);
    CHECK_EQI(live_kind(A_KIND_MISSION),0,"MISSION_CLEAR_ALL empties the mission");
    CHECK_EQI(S.mission_clears,1,"clear counted");

    /* ---- coexistence ------------------------------------------------------ */
    SUITE("Object store: source coexistence");
    a_obj_init(&S);
    for(au16 i=0;i<20;i++) a_obj_mission_item(&S,i,16,3,38.0+i*1e-3,128.0,0.f,1000);
    { char u[32]; for(int i=0;i<20;i++){ snprintf(u,sizeof u,"C%02d",i);
        a_obj_ext_update(&S,u,strlen(u),"a-h-G",u,39.0+i*1e-3,129.0,0,1000);} }
    CHECK_EQI(live_kind(A_KIND_MISSION),20,"20 mission items");
    CHECK_EQI(live_kind(A_KIND_EXTERNAL),20,"20 external objects");
    a_obj_mission_clear(&S);
    CHECK_EQI(live_kind(A_KIND_EXTERNAL),20,"clearing the mission leaves externals untouched");
    a_obj_expire(&S,A_EXT_DEFAULT_TTL_MS+2000);
    CHECK_EQI(live_kind(A_KIND_EXTERNAL),0,"expiring externals is independent of the mission");

    /* ---- labels ----------------------------------------------------------- */
    SUITE("Object store: labels");
    a_obj_init(&S);
    { char big[4096]; memset(big,'Z',sizeof big-1); big[sizeof big-1]=0;
      a_obj_ext_update(&S,"L1",2,"a-f-G",big,38.0,128.0,0,1000);
      const a_object*o=find_uid("L1");
      CHECK(o!=NULL,"object with a 4 KB callsign stored");
      CHECK(strlen(o->label)==A_LABEL_CAP-1,"label truncated to the cap (%zu)",strlen(o->label));
      CHECK(o->label[A_LABEL_CAP-1]==0,"label NUL-terminated"); }
    a_obj_ext_update(&S,"L2",2,"a-f-G","",38.0,128.0,0,1000);
    { const a_object*o=find_uid("L2");
      CHECK(strcmp(o->label,"L2")==0,"empty callsign falls back to the uid: '%s'",o->label); }
    a_obj_ext_update(&S,"L3",2,"a-f-G",NULL,38.0,128.0,0,1000);
    { const a_object*o=find_uid("L3");
      CHECK(strcmp(o->label,"L3")==0,"NULL callsign falls back to the uid"); }
    { char t[4096]; memset(t,'T',sizeof t-1); t[sizeof t-1]=0;
      a_obj_ext_update(&S,"L4",2,t,"x",38.0,128.0,0,1000);
      const a_object*o=find_uid("L4");
      CHECK(strlen(o->type)==A_TYPE_CAP-1,"oversized type truncated safely"); }

    /* ---- rejection -------------------------------------------------------- */
    SUITE("Object store: rejection");
    a_obj_init(&S);
    CHECK_EQI(a_obj_ext_update(&S,"",0,"a-f-G","x",38.0,128.0,0,1000),-1,"empty uid rejected");
    CHECK_EQI(a_obj_ext_update(&S,NULL,5,"a-f-G","x",38.0,128.0,0,1000),-1,"NULL uid rejected");
    CHECK_EQI(a_obj_ext_update(&S,"Z",1,"a-f-G","x",0.0,0.0,0,1000),-1,"0/0 rejected");
    CHECK_EQI(a_obj_ext_update(&S,"Z",1,"a-f-G","x",91.0,128.0,0,1000),-1,"out-of-range rejected");
    CHECK_EQI(a_obj_mission_item(&S,0,16,3,0.0,0.0,0.f,1000),-1,"0/0 mission item rejected");
    CHECK_EQI(live(),0,"nothing was stored");
    CHECK_EQI(a_obj_ext_remove(&S,"nope",4),-1,"removing an absent uid is a no-op");

    return atest_report();
}
