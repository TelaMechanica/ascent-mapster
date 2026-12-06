#include "ownship_fanout.h"
#include <assert.h>
#include <string.h>

static int emit(void *ctx, unsigned index, uint32_t addr, const void *p, size_t n) {
    unsigned *seen=ctx; (void)addr; assert(n==3 && memcmp(p,"cot",3)==0);
    *seen |= 1u<<index; return index==2 ? -1 : 0;
}
int main(void) {
    ownship_interface list[]={{1,1,1,1,0},{1,1,1,1,0},{2,2,1,1,0},
                              {3,3,0,1,0},{4,4,1,0,0},{5,5,1,1,1}};
    unsigned seen=0;
    ownship_fanout_result r=ownship_fanout(list,6,"cot",3,emit,&seen);
    assert(r.eligible==2 && r.sent==1 && r.failed==1 && seen==((1u<<1)|(1u<<2)));
    r=ownship_fanout(list,6,"cot",4097,emit,&seen); assert(!r.eligible);
    return 0;
}
