/* Prototype receiver daemon. Never opens a UART; consumes the shared tap ring. */
#define _GNU_SOURCE
#include "ownship_config.h"
#include "ownship_core.h"
#include "ownship_network.h"
#include "ownship_telemetry.h"
#include "ownship_live_ring.h"
#include "ascent_ring.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CONFIG_PATH "/usrdata/ascent/ownship/config"
#define STATUS_PATH "/tmp/ascent_ownship_status"
#define LOCK_PATH "/tmp/ascent_ownship.lock"
static volatile sig_atomic_t running=1;
static void stopped(int signum) { (void)signum; running=0; }
static uint64_t clock_ms(void) {
    struct timespec t; if(clock_gettime(CLOCK_MONOTONIC,&t)) return 0;
    return (uint64_t)t.tv_sec*1000+(uint64_t)t.tv_nsec/1000000;
}
static int read_bounded(const char *path,char *buffer,size_t cap,time_t *mtime) {
    int fd=open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW); struct stat st;
    if(fd<0) return -1;
    /* Direct syscall avoids depending on the build host's newer fstat symbol. */
    if(syscall(SYS_fstat,fd,&st)||!S_ISREG(st.st_mode)||st.st_size<1||(uint64_t)st.st_size>=cap) { close(fd); return -1; }
    ssize_t n=read(fd,buffer,cap-1); close(fd);
    if(n!=st.st_size) return -1;
    buffer[n]='\0'; if(mtime) *mtime=st.st_mtime;
    return (int)n;
}
static void status_write(const char *state, const ownship_fanout_result *last) {
    char path[96], data[256];
    int a=snprintf(path,sizeof path,"%s.%ld.new",STATUS_PATH,(long)getpid());
    int n=snprintf(data,sizeof data,"version=1\nstate=%s\neligible=%u\nsent=%u\nfailed=%u\n",
                   state,last->eligible,last->sent,last->failed);
    if(a<0 || (size_t)a>=sizeof path || n<0 || (size_t)n>=sizeof data) return;
    int fd=open(path,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0644);
    if(fd<0) return;
    int ok=write(fd,data,(size_t)n)==n;
    close(fd);
    if(ok) (void)rename(path,STATUS_PATH); else (void)unlink(path);
}
int main(void) {
    int lock=open(LOCK_PATH,O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
    if(lock<0 || flock(lock,LOCK_EX|LOCK_NB)) { if(lock>=0) close(lock); return 3; }
    char data[513]; ownship_config config;
    int len=read_bounded(CONFIG_PATH,data,sizeof data,NULL);
    if(len<0 || !ownship_parse_config(data,(size_t)len,&config)) return 2;
    ownship_state state; uint64_t now=clock_ms();
    if(!now || !ownship_init(&state,config.serial,config.callsign,config.stale_ms,now)) return 2;
    ownship_telemetry telemetry; ownship_telemetry_init(&telemetry,&state);
    ownship_live_ring ring; ownship_live_ring_init(&ring,config.ring_rx?A_RING_PATH_RX:A_RING_PATH_TX);
    signal(SIGTERM,stopped); signal(SIGINT,stopped); signal(SIGALRM,SIG_DFL);
    uint64_t next_send=0, next_config=0, next_status=0;
    ownship_fanout_result report={0,0,0}; const char *reported="starting";
    while(running) {
        now=clock_ms(); if(!now) break;
        if(now>=next_config) {
            ownship_config updated; int n=read_bounded(CONFIG_PATH,data,sizeof data,NULL);
            if(n<0 || !ownship_parse_config(data,(size_t)n,&updated)) {
                /* Invalid or absent configuration withdraws output, not an old setting. */
                ownship_selection(&state,0,NULL); ownship_telemetry_reset(&telemetry);
                ownship_live_ring_detach(&ring);
                if(now>=next_status) { status_write("config-unavailable",&report); next_status=now+1000; }
                struct timespec nap={.tv_sec=0,.tv_nsec=100000000}; nanosleep(&nap,NULL);
                continue;
            }
            if(strcmp(config.serial,updated.serial) || (!config.enabled && updated.enabled)) {
                if(!ownship_init(&state,updated.serial,updated.callsign,updated.stale_ms,now)) break;
                ownship_telemetry_reset(&telemetry); ownship_live_ring_detach(&ring);
            } else {
                state.stale_ms=updated.stale_ms;
                snprintf(state.callsign,sizeof state.callsign,"%s",updated.callsign[0]?updated.callsign:updated.serial);
                if(config.ring_rx!=updated.ring_rx) {
                    ownship_selection(&state,0,NULL); ownship_telemetry_reset(&telemetry);
                    ownship_live_ring_detach(&ring);
                    ownship_live_ring_init(&ring,updated.ring_rx?A_RING_PATH_RX:A_RING_PATH_TX);
                }
            }
            config=updated; next_config=now+1000;
        }
        if(!config.enabled) {
            ownship_selection(&state,0,NULL); ownship_telemetry_reset(&telemetry);
            ownship_live_ring_detach(&ring);
            if(now>=next_status) { status_write("disabled",&report); next_status=now+1000; }
            struct timespec nap={.tv_sec=0,.tv_nsec=100000000}; nanosleep(&nap,NULL);
            continue;
        }
        if(!state.selection_ready) ownship_selection_at(&state,1,"active-stream",now);
        ownship_live_ring_poll(&ring,&telemetry,now);
        reported=state.has_fix?"active":(ring.reader.ok?"waiting-telemetry":"tap-unavailable");
        if(now>=next_send) {
            char event[2048]; time_t utc=time(NULL);
            int n=ownship_cot(&state,now,utc,event,sizeof event);
            if(n>0) {
                if(ownship_network_send(event,(size_t)n,&report) || !report.eligible || !report.sent)
                    reported="network-unavailable";
                else if(report.failed) reported="partial-network";
                else reported=state.has_fix?"active":(ring.reader.ok?"waiting-telemetry":"tap-unavailable");
            } else if(n==0) reported=ownship_clock_plausible(utc)?"stale":"clock-unset";
            next_send=now+1000;
        }
        if(now>=next_status) { status_write(reported,&report); next_status=now+1000; }
        struct timespec nap={.tv_sec=0,.tv_nsec=100000000}; nanosleep(&nap,NULL);
    }
    ownship_live_ring_detach(&ring);
    close(lock);
    return 0;
}
#ifdef ASCENT_EMBEDDED
void _start(void) { _exit(main()); }
#endif
