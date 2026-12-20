#include "framed.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static bb_framed_rx state;
static uint8_t au[AU_MAX], wire[36 + 8192];
static int receive(size_t n) { return bb_framed_receive(&state, au, wire, n); }

static size_t make(uint32_t no, unsigned i, unsigned count, unsigned size, unsigned trailer)
{
    uint8_t *s = wire + 16;
    memset(wire, 0, sizeof(wire));
    wire[0] = 12;
    wire[11] = 1;
    s[0] = 5;
    s[1] = i + 1 == count;
    s[4] = count;
    s[5] = count >> 8;
    unsigned field = s[1] ? trailer : i;
    s[6] = field;
    s[7] = field >> 8;
    s[8] = size;
    s[9] = size >> 8;
    for (unsigned j=0;j<4;++j) s[12+j] = no >> (8*j);
    assert(size <= sizeof(wire)-36);
    memset(s+20, 'a'+i%26, size);
    return 36 + size;
}

int main(void)
{
    size_t n = make(5,0,2,5,0);
    for (size_t i=0;i<n;++i) assert(receive(i)<0);
    assert(!state.count);
    assert(receive(n)==0 && receive(n)==0);
    wire[36]++;
    assert(receive(n)<0);
    assert(receive(make(5,1,2,4,0))==0); /* conflicting duplicate killed frame */
    assert(receive(make(6,0,3,1,0))==0);
    assert(receive(make(6,2,3,5,2))==0);
    assert(receive(make(7,1,2,4,1))==0);
    assert(receive(make(6,1,3,3,0))==0); /* missing slice arrives too late */
    assert(receive(make(7,0,2,2,0))==5 && !memcmp(au,"aabbb",5));
    assert(receive(make(7,0,2,2,0))==0);
    assert(receive(make(8,0,2,1,0))==0);
    assert(receive(make(8,1,3,1,0))<0);
    assert(receive(make(9,0,1,1,1))<0);
    assert(receive(make(10,0,513,1,0))<0);
    assert(receive(make(10,0,0,1,0))<0);
    assert(receive(make(10,2,2,1,0))<0);
    n=make(11,0,1,2,0);
    wire[16]=7; assert(receive(n)==0);
    wire[16]=4; assert(receive(n)==0);
    wire[16]=5;
    wire[11]=0; assert(receive(n)==0);
    wire[11]=1; wire[10]=1; wire[12]=1; assert(receive(n)==0);
    wire[12]=255; assert(receive(n)<0);
    for (unsigned i=0;i<32;i++) assert(receive(make(12,i,33,8192,0))==0);
    assert(receive(make(12,32,33,1,0))<0);
    for (unsigned i=0;i<31;i++) assert(receive(make(13,i,32,8192,0))==0);
    assert(receive(make(13,31,32,8192,0))==AU_MAX);
    memset(&state,0,sizeof(state)); /* new lens/session */
    assert(receive(make(UINT32_MAX,0,2,2,0))==0);
    assert(receive(make(0,1,2,2,0))==0);
    assert(receive(make(UINT32_MAX,1,2,2,0))==0);
    assert(receive(make(0,0,2,2,0))==4);
    assert(!memcmp(au,"aabb",4));
    assert(receive(make(1,0,2,3,0))==0);
    memset(&state,0,sizeof(state));
    assert(receive(make(1,1,2,5,1))==0);
    assert(receive(make(1,0,2,1,0))==5 && !memcmp(au,"abbbb",5));
    printf("PASS bounds, loss, duplicates, parity skip, rollover, reset. State %zu bytes\n",sizeof(state));
}
