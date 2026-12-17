/* RFC 6184 packetization mode 0/1. No packet storage after the callback. */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#define BB_MAX_AU (208u*1024u)
typedef int (*bb_input_fn)(void *,const uint8_t *,size_t,bool);
typedef struct {
    uint8_t *au;
    size_t used;
    uint8_t params[2][1024];
    size_t lengths[2];
    uint32_t timestamp;
    uint16_t seq;
    unsigned payload,fragment;
    bool seen,bad,idr,vcl,need_idr;
    unsigned packets,units,drops;
} bb_rtp_t;

static void bb_new_unit(bb_rtp_t *r)
{
    r->used=0;
    r->fragment=0;
    r->vcl=false;
    r->idr=false;
    r->bad=false;
}

static void bb_lost(bb_rtp_t *r)
{
    r->bad=r->need_idr=true;
    r->drops++;
}

static bool bb_append(bb_rtp_t *r,const uint8_t *p,size_t n,bool prefix)
{
    if (!n || n+(prefix?4:0)>BB_MAX_AU-r->used) return false;
    if (prefix) {
        memcpy(r->au+r->used,"\0\0\0\1",4);
        r->used+=4;
    }
    memcpy(r->au+r->used,p,n);
    r->used+=n;
    return true;
}

static bool bb_nal(bb_rtp_t *r,const uint8_t *p,size_t n)
{
    if (!n || (*p&128)) return false;
    unsigned type=*p&31;
    if (type==7 || type==8) {
        if (n>sizeof(r->params[0]) || n<2) return false;
        memcpy(r->params[type-7],p,n);
        r->lengths[type-7]=n;
        return true;
    }
    if (type!=1 && type!=5) return type>0 && type<24;
    if (!r->vcl && type==5) {
        r->idr=true;
        for (unsigned i=0;i<2;i++)
            if (!bb_append(r,r->params[i],r->lengths[i],true)) return false;
    }
    r->vcl=true;
    return bb_append(r,p,n,true);
}

static bool bb_payload(bb_rtp_t *r,const uint8_t *p,size_t n)
{
    if (n<1 || (*p&128)) return false;
    unsigned type=*p&31;
    if (type!=28 && r->fragment) return false;
    if (type==24) {
        p++; n--;
        while (n>=2) {
            size_t k=(p[0]<<8)|p[1];
            if (!k || k>n-2 || !bb_nal(r,p+2,k)) return false;
            p+=k+2; n-=k+2;
        }
        return !n;
    }
    if (type!=28) return bb_nal(r,p,n);
    if (n<3 || (p[1]&32)) return false;
    unsigned part=p[1]&31;
    if (!part || part>=24) return false;
    bool start=p[1]&128, end=p[1]&64;
    if (start) {
        if (end || r->fragment) return false;
        uint8_t head=(*p&0xe0)|part;
        if (!bb_nal(r,&head,1)) return false;
        r->fragment=part;
    } else if (r->fragment!=part) return false;
    if (end) r->fragment=0;
    return (part!=1 && part!=5) || bb_append(r,p+2,n-2,false);
}

static int bb_packet(bb_rtp_t *r,const uint8_t *p,size_t n,bb_input_fn input,void *ctx)
{
    if (n<12 || (p[0]>>6)!=2 || (p[1]&127)!=r->payload) return 0;
    ++r->packets;
    uint16_t seq=(p[2]<<8)|p[3];
    uint32_t stamp;
    memcpy(&stamp,p+4,4);
    if (!r->seen || stamp!=r->timestamp) {
        if (r->seen && (r->fragment || r->vcl)) bb_lost(r);
        bb_new_unit(r);
        r->timestamp=stamp;
    }
    if (r->seen && (uint16_t)(r->seq+1)!=seq) bb_lost(r);
    r->seen=true;
    r->seq=seq;
    size_t off=12+4*(p[0]&15);
    if (p[0]&16) {
        if (off+4>n) {bb_lost(r);return 0;}
        off+=4+4*((p[off+2]<<8)|p[off+3]);
    }
    if (p[0]&32) {
        if (!p[n-1] || p[n-1]>=n) {bb_lost(r);return 0;}
        n-=p[n-1];
    }
    if (!r->bad && (off>=n || !bb_payload(r,p+off,n-off))) bb_lost(r);
    if (!(p[1]&128)) return 0;
    if (r->fragment) bb_lost(r);
    int rc=0;
    if (!r->bad && r->vcl && (r->idr || !r->need_idr)) {
        ++r->units;
        rc=input(ctx,r->au,r->used,r->idr);
        r->need_idr=rc!=0;
    }
    bb_new_unit(r);
    return rc;
}
