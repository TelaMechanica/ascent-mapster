#define _POSIX_C_SOURCE 200809L
#include "ownship_config.h"
#include "ownship_core.h"
#include <stdlib.h>
#include <string.h>

/* Fixed schema, no paths or shell: the host writes this as an atomic owned file. */
int ownship_parse_config(const char *s, size_t n, ownship_config *out) {
    if (!s || !out || !n || n>512 || memchr(s,'\0',n)) return 0;
    char buf[513]; memcpy(buf,s,n); buf[n]='\0';
    ownship_config v={0}; unsigned found=0;
    char *save=NULL;
    for (char *line=strtok_r(buf,"\n",&save);line;line=strtok_r(NULL,"\n",&save)) {
        char *eq=strchr(line,'='); if (!eq || strchr(eq+1,'=')) return 0;
        *eq++='\0'; unsigned bit;
        if (!strcmp(line,"version")) { bit=1; if (strcmp(eq,"1")) return 0; }
        else if (!strcmp(line,"enabled")) { bit=2; if (strcmp(eq,"0") && strcmp(eq,"1")) return 0; v.enabled=*eq=='1'; }
        else if (!strcmp(line,"serial")) { bit=4; if (strlen(eq)>48) return 0; strcpy(v.serial,eq); }
        else if (!strcmp(line,"callsign")) { bit=8; if (strlen(eq)>48) return 0; strcpy(v.callsign,eq); }
        else if (!strcmp(line,"stale_seconds")) {
            bit=16; char *end; unsigned long x=strtoul(eq,&end,10);
            if (*eq<'0' || *eq>'9' || *end || x<1 || x>86400) return 0;
            v.stale_ms=(uint64_t)x*1000;
        }
        else if (!strcmp(line,"ring")) { bit=32; if (strcmp(eq,"tx") && strcmp(eq,"rx")) return 0; v.ring_rx=!strcmp(eq,"rx"); }
        else return 0;
        if (found&bit) return 0;
        found|=bit;
    }
    ownship_state verify;
    if (found!=63 || !ownship_init(&verify,v.serial,v.callsign,v.stale_ms,0)) return 0;
    *out=v; return 1;
}
