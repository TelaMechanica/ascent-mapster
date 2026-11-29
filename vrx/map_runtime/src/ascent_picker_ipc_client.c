/* Fixed loopback-only transport for the existing single Picker owner.
 * Carries one validated STATUS or SELECT BBID line, never reconnects/retries
 * an operation. No RF state machine, file writes or external destination.
 * Built against the receiver's exact libc; no shell/bash/timeout dependency.
 */
#define _POSIX_C_SOURCE 200809L
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <poll.h>
#include <time.h>
#include <errno.h>
#include <string.h>
#ifndef PICKER_PORT
#define PICKER_PORT 50126
#endif
#ifndef PICKER_STATUS_MS
#define PICKER_STATUS_MS 3000
#endif
#ifndef PICKER_SELECT_MS
#define PICKER_SELECT_MS 45000
#endif
static long long now_ms(void) {
    struct timespec t;
    if(clock_gettime(CLOCK_MONOTONIC,&t))return -1;
    return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}
static int ready(int fd,short events,long long deadline) {
    for(;;){
        long long now=now_ms(),left=deadline-now;
        if(now<0 || left<=0)return 0;
        struct pollfd p={fd,events,0};
        int result=poll(&p,1,(int)left);
        if(result>0)return !!(p.revents&(events|POLLERR|POLLHUP));
        if(result<0 && errno==EINTR)continue;
        return 0;
    }
}
static int hex_upper(char c){return (c>='0'&&c<='9')||(c>='A'&&c<='F');}
static int request_valid(const char *s,unsigned n) {
    if(n==7 && !memcmp(s,"STATUS\n",7))return 1;
    if(n==8 && !memcmp(s,"QUIESCE\n",8))return 1;
    if(n!=24 || memcmp(s,"SELECT BBID ",12) || s[23]!='\n')return 0;
    for(unsigned i=12;i<23;++i){
        if(i==14 || i==17 || i==20){if(s[i]!=':')return 0;}
        else if(!hex_upper(s[i]))return 0;
    }
    return memcmp(s+12,"00:" "00:" "00:00",11) && memcmp(s+12,"FF:" "FF:" "FF:FF",11);
}
static int run(void) {
    char request[64];unsigned size=0;
    /* Caller sends one short line through a pipe; input itself is bounded too. */
    long long start=now_ms();if(start<0)return 10;
    while(size<sizeof request){
        if(!ready(0,POLLIN,start+PICKER_STATUS_MS))return 11;
        ssize_t n=read(0,request+size,sizeof request-size);
        if(n<0 && errno==EINTR)continue;
        if(n<=0)break;
        size+=(unsigned)n;
        if(memchr(request,'\n',size))break;
    }
    if(!request_valid(request,size))return 12;
    long long deadline=now_ms()+(size==24?PICKER_SELECT_MS:PICKER_STATUS_MS);
    int fd=socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if(fd<0)return 13;
    struct sockaddr_in target={.sin_family=AF_INET,.sin_port=htons(PICKER_PORT),
        .sin_addr={.s_addr=htonl(INADDR_LOOPBACK)}};
    int rc=connect(fd,(struct sockaddr*)&target,sizeof target);
    if(rc && errno!=EINPROGRESS){close(fd);return 14;}
    if(!ready(fd,POLLOUT,deadline)){close(fd);return 15;}
    int error=0;socklen_t bytes=sizeof error;
    if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&bytes) || error){close(fd);return 16;}
    unsigned sent=0;
    while(sent<size){
        if(!ready(fd,POLLOUT,deadline)){close(fd);return 17;}
        ssize_t n=send(fd,request+sent,size-sent,MSG_NOSIGNAL);
        if(n<0 && (errno==EINTR || errno==EAGAIN))continue;
        if(n<=0){close(fd);return 18;}sent+=(unsigned)n;
    }
    char reply[4096];unsigned received=0;
    while(received<sizeof reply){
        if(!ready(fd,POLLIN,deadline)){close(fd);return 19;}
        ssize_t n=recv(fd,reply+received,sizeof reply-received,0);
        if(n<0 && (errno==EINTR || errno==EAGAIN))continue;
        if(n<=0){close(fd);return 20;}received+=(unsigned)n;
        if(memchr(reply,'\n',received)){
            close(fd);
            /* Reject extra records; Python still validates the full schema. */
            if(reply[received-1]!='\n' || memchr(reply,'\n',received-1))return 21;
            unsigned done=0;
            while(done<received){ssize_t w=write(1,reply+done,received-done);if(w<0&&errno==EINTR)continue;if(w<=0)return 22;done+=(unsigned)w;}
            return 0;
        }
    }
    close(fd);return 23;
}
#ifdef ASCENT_HOSTED
int main(void){return run();}
#else
void _start(void){_exit(run());}
#endif
