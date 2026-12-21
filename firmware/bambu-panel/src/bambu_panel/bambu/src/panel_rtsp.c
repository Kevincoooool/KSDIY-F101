#include "panel_rtsp.h"
#include "mbedtls/md5.h"
#include "mbedtls/base64.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    panel_io *io;
    bool playing;
    int last_io, status;
    unsigned received_seq;
    const char *failure;
    uint8_t input[2048], pkt[16384], sps[512], pps[512], *au;
    size_t pos, end, ns, np, len;
    unsigned seq, next, pt, fu, packets, gaps, overflow, idrs, maxpkt;
    uint32_t stamp, last_frame;
    bool synced, damaged, idr, slice, have_seq;
    char uri[256], track[256], base[256], session[128], realm[128], nonce[256];
    char text[4096], auth[1024], ha1[33];
} client;

static int take(client *c,void *dst,size_t n)
{
    uint8_t *p=dst;
    while(n){
        if(c->pos==c->end){
            int r=c->io->read(c->io->conn,c->input,sizeof c->input);
            if(r==PANEL_IDLE && c->io->allow_probe)return PANEL_IDLE;
            if(r<=0){c->failure="read";c->last_io=r;return -1;}
            c->pos=0;c->end=r;
        }
        size_t k=c->end-c->pos;
        if(k>n)k=n;
        memcpy(p,c->input+c->pos,k);
        p+=k;c->pos+=k;n-=k;
    }
    return 0;
}

static bool safe(const char *s)
{
    if(!*s)return false;
    for(;*s;s++)if((unsigned char)*s<32 || *s=='"' || *s=='\\')return false;
    return true;
}

static bool hash(char out[33],const char *s,int n)
{
    unsigned char d[16];
    if(n<0 || n>=4096 || mbedtls_md5_ret((const unsigned char *)s,n,d))return false;
    for(int i=0;i<16;i++)snprintf(out+2*i,3,"%02x",d[i]);
    return true;
}

static int request(client *c,const char *method,const char *uri,const char *extra)
{
    if(!safe(uri))return -1;
    char *b=c->text;
    c->auth[0]=0;
    if(c->ha1[0]){
        char h[33],resp[33];
        if(!hash(h,b,snprintf(b,4096,"%s:%s",method,uri)) ||
           !hash(resp,b,snprintf(b,4096,"%s:%s:%s",c->ha1,c->nonce,h)))return -1;
        int n=snprintf(c->auth,sizeof c->auth,
            "Authorization: Digest username=\"bblp\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"\r\n",
            c->realm,c->nonce,uri,resp);
        if(n<0 || (size_t)n>=sizeof c->auth)return -1;
    }
    int n=snprintf(b,4096,"%s %s RTSP/1.0\r\nCSeq: %u\r\n%s%s%s%s%s\r\n",
        method,uri,++c->seq,c->auth,c->session[0]?"Session: ":"",c->session,
        c->session[0]?"\r\n":"",extra);
    if(n<0 || n>=4096)return -1;
    while(n){
        int k=c->io->write(c->io->conn,b,n);
        if(k<=0){c->failure="write";c->last_io=k;return -1;}
        b+=k;n-=k;
    }
    return 0;
}

static bool quoted(char *s,const char *key,char *out,size_t cap)
{
    char *p=strstr(s,key);
    if(!p)return false;
    p+=strlen(key);
    char *q=strchr(p,'"');
    if(!q || (size_t)(q-p)>=cap)return false;
    memcpy(out,p,q-p);out[q-p]=0;
    return safe(out);
}

/* first byte already consumed by the interleaved demultiplexer */
static int reply(client *c,uint8_t first)
{
    char *b=c->text;
    c->failure="headers";
    b[0]=first;
    size_t i=1;
    while(i<4 || memcmp(b+i-4,"\r\n\r\n",4)){
        if(i>=4095 || take(c,b+i,1))return -1;
        i++;
    }
    b[i]=0;
    int status=0;
    unsigned seq=0;
    long size=0;
    if(sscanf(b,"RTSP/1.0 %d",&status)!=1)return -1;
    c->status=status;
    char *p=strstr(b,"\r\n");
    while(p && p[2]!='\r'){
        char *line=p+2;
        p=strstr(line,"\r\n");
        if(!p)return -1;
        *p=0;
        char *v=strchr(line,':');
        if(!v)continue;
        *v++=0;
        v+=strspn(v," \t");
        if(!strcasecmp(line,"CSeq"))seq=strtoul(v,NULL,10);
        if(!strcasecmp(line,"Content-Length"))size=strtol(v,NULL,10);
        if(!strcasecmp(line,"Session")){
            v[strcspn(v,"; \t")]=0;
            if(!safe(v)||strlen(v)>=sizeof c->session)return -1;
            strcpy(c->session,v);
        }
        if(!strcasecmp(line,"Content-Base")){
            if(!safe(v)||strlen(v)>=sizeof c->base)return -1;
            strcpy(c->base,v);
        }
        if(!strcasecmp(line,"WWW-Authenticate") && !strncasecmp(v,"Digest ",7)){
            if(strstr(v,"qop=") || !quoted(v,"realm=\"",c->realm,sizeof c->realm) ||
               !quoted(v,"nonce=\"",c->nonce,sizeof c->nonce))return -1;
        }
    }
    c->received_seq=seq;
    if(seq!=c->seq){c->failure="cseq";return -1;}
    if(size<0 || size>=4096){c->failure="length";return -1;}
    if(take(c,b,size))return -1;
    c->failure=status==200?"ok":"status";
    b[size]=0;
    return status;
}

static int exchange(client *c,const char *method,const char *url,const char *hdr)
{
    uint8_t first;
    if(request(c,method,url,hdr)||take(c,&first,1))return -1;
    return reply(c,first);
}

static bool parameters(client *c,char *p)
{
    p[strcspn(p,"; \t")]=0;
    char *comma=strchr(p,',');
    if(!comma)return false;
    *comma++=0;
    return !mbedtls_base64_decode(c->sps,sizeof c->sps,&c->ns,(uint8_t*)p,strlen(p)) &&
           !mbedtls_base64_decode(c->pps,sizeof c->pps,&c->np,(uint8_t*)comma,strlen(comma)) &&
           c->ns && c->np && (c->sps[0]&31)==7 && (c->pps[0]&31)==8;
}

static bool sdp(client *c)
{
    bool video=false,h264=false;
    char *save=NULL;
    for(char *s=strtok_r(c->text,"\r\n",&save);s;s=strtok_r(NULL,"\r\n",&save)){
        if(!strncmp(s,"m=",2)){
            if(video)break;
            video=!strncmp(s,"m=video ",8);
        }
        if(!video)continue;
        if(!strncmp(s,"a=rtpmap:",9)){
            char *end;
            unsigned pt=strtoul(s+9,&end,10);
            if(pt<128 && !strncasecmp(end," H264/",6)){c->pt=pt;h264=true;}
        }
        if(!strncmp(s,"a=control:",10)){
            const char *base=*c->base?c->base:c->uri;
            s+=10;
            if(!safe(s))return false;
            int n=strstr(s,"://")?snprintf(c->track,256,"%s",s):
                snprintf(c->track,256,"%s%s%s",base,base[strlen(base)-1]=='/'?"":"/",s);
            if(n<=0 || n>=256)return false;
        }
        char *p=strstr(s,"sprop-parameter-sets=");
        if(p && !parameters(c,p+strlen("sprop-parameter-sets=")))return false;
    }
    return h264 && *c->track;
}

static bool append(client *c,const uint8_t *p,size_t n,bool prefix)
{
    if(n+(prefix?4:0)>AU_MAX-c->len){c->overflow++;return false;}
    if(prefix){memcpy(c->au+c->len,"\0\0\0\1",4);c->len+=4;}
    memcpy(c->au+c->len,p,n);c->len+=n;
    return true;
}

static bool nal(client *c,uint8_t *p,size_t n)
{
    if(!n)return false;
    unsigned type=*p&31;
    if(type==7 || type==8){
        if(n>sizeof c->sps)return false;
        if(type==7){memcpy(c->sps,p,n);c->ns=n;}
        else{memcpy(c->pps,p,n);c->np=n;}
        return true;
    }
    // Cache SPS/PPS from early packets, but only submit video after PLAY succeeds.
    if(!c->playing || (type!=5 && type!=1))return true;
    if(c->io->keyframes_only && type==1)return true;
    if(type==5 && !c->idr){
        c->idrs++;
        if(!c->ns || !c->np || !append(c,c->sps,c->ns,true) ||
           !append(c,c->pps,c->np,true))return false;
        c->idr=true;
    }
    c->slice=true;
    return append(c,p,n,true);
}

static bool payload(client *c,uint8_t *p,size_t n)
{
    if(!n)return false;
    unsigned t=p[0]&31;
    if(t==28){
        if(!c->playing)return true;
        if(n<3)return false;
        unsigned type=p[1]&31;
        if(c->io->keyframes_only && type==1)return !c->fu;
        if(type!=1 && type!=5)return !c->fu && type==6;
        if(p[1]&128){
            if(c->fu || (p[1]&64))return false;
            c->fu=type;
            p[1]=(p[0]&0xe0)|type;
            return nal(c,p+1,n-1);
        }
        if(c->fu!=type)return false;
        if(p[1]&64)c->fu=0;
        return append(c,p+2,n-2,false);
    }
    if(c->fu)return false;
    if(t==24){
        p++;n--;
        while(n>=2){
            unsigned k=p[0]*256+p[1];p+=2;n-=2;
            if(k>n || !nal(c,p,k))return false;
            p+=k;n-=k;
        }
        return n==0;
    }
    return t>0 && t<24 && nal(c,p,n);
}

static int rtp(client *c,uint8_t *p,size_t n)
{
    if(n<12 || (p[0]>>6)!=2 || (p[1]&127)!=c->pt)return 0;
    c->packets++;
    unsigned seq=p[2]*256+p[3];
    uint32_t stamp;
    memcpy(&stamp,p+4,4);
    if(c->stamp!=stamp){
        /* An orphan fragment can damage an AU before any bytes are
         * appended. Without its marker, this is the only discard point. */
        if(c->len || c->damaged || c->fu)c->synced=false;
        c->stamp=stamp;c->len=c->fu=0;
        c->damaged=c->idr=c->slice=false;
    }
    if(c->have_seq && seq!=c->next){c->gaps++;c->damaged=true;}
    c->have_seq=true;c->next=(seq+1)&65535;
    size_t off=12+4*(p[0]&15);
    if(p[0]&32){
        if(!p[n-1] || p[n-1]>=n)return -1;
        n-=p[n-1];
    }
    if(p[0]&16){
        if(off+4>n)return -1;
        off+=4+4*(p[off+2]*256+p[off+3]);
    }
    if(off>=n || !payload(c,p+off,n-off))c->damaged=true;
    if(!(p[1]&128))return 0;
    if(c->damaged || c->fu)c->synced=false;
    else if(c->slice && (c->idr || (c->synced && !c->io->keyframes_only))){
        c->io->media_stamp=((uint32_t)p[4]<<24)|((uint32_t)p[5]<<16)|((uint32_t)p[6]<<8)|p[7];
        if(!c->io->decode(c->io->decoder,c->au,c->len))return -1;
        c->synced=true;
        c->last_frame=c->io->millis();
    }
    c->len=c->fu=0;c->damaged=c->idr=c->slice=false;
    return 0;
}

static int play(client *c,const char *url,const char *headers)
{
    unsigned early=0;
    int result=-1;
    c->failure="request";
    c->status=c->received_seq=c->last_io=0;
    uint32_t start=c->io->millis();
    if(request(c,"PLAY",url,headers))goto done;
    for(;;){
        uint8_t first;
        if(early>256 || c->io->millis()-start>8000){c->failure="limit";break;}
        if(take(c,&first,1))break;
        if(first=='\r'||first=='\n'){early++;continue;}
        if(first!='$'){
            result=reply(c,first);
            break;
        }
        uint8_t h[3];
        if(take(c,h,3))break;
        size_t n=h[1]*256u+h[2];
        if(n>sizeof c->pkt){c->failure="packet-size";break;}
        if(take(c,c->pkt,n))break;
        if(h[0]==0 && rtp(c,c->pkt,n)){c->failure="early-rtp";break;}
        early++;
    }
done:
    // Never print headers, credentials, response body or camera URLs.
    printf("[rtsp] PLAY status=%d seq=%u/%u result=%s io=%d early=%u ms=%u\n",
           c->status,c->received_seq,c->seq,c->failure,c->last_io,early,
           (unsigned)(c->io->millis()-start));
    return result;
}

static int run(client *c,const char *ip,const char *code)
{
    if(!*ip || strlen(ip)>48 || ip[strspn(ip,"0123456789.")] || !*code)return -1;
    snprintf(c->uri,256,"rtsps://%s:322/streaming/live/1",ip);
    const char *accept="Accept: application/sdp\r\n";
    int status=exchange(c,"DESCRIBE",c->uri,accept);
    if(status==401 && c->nonce[0]){
        if(!hash(c->ha1,c->text,snprintf(c->text,4096,"bblp:%s:%s",c->realm,code)))return -1;
        status=exchange(c,"DESCRIBE",c->uri,accept);
    }
    if(status!=200)return status;
    if(!sdp(c))return -2;
    status=exchange(c,"SETUP",c->track,"Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n");
    if(status==401 || status==403)return status;
    if(status!=200 || !c->session[0])return -3;
    const char *aggregate=*c->base?c->base:c->uri;
    status=play(c,aggregate,"Range: npt=0.000-\r\n");
    if(status==457 || status==400 || status==551)status=play(c,aggregate,"");
    if(status==459){
        aggregate=c->track;
        status=play(c,aggregate,"");
    }
    if(status==401 || status==403)return status;
    if(status!=200)return -4;
    c->playing=true;
    c->have_seq=false;
    uint32_t last=c->io->millis();
    c->last_frame=last;
    bool outstanding=false, probing=false;
    uint32_t probe_frame=0;
    for(;;){
        uint8_t hdr[4];
        /* Never interrupt a partial header, RTP payload or RTSP response. */
        c->io->allow_probe=!outstanding && !c->io->probe_ok;
        int head=take(c,hdr,1);
        c->io->allow_probe=false;
        if(head==PANEL_IDLE){
            /* A live RTSP control connection can stop delivering video.
               Resume once per stall without resetting TLS or seeking. */
            if(request(c,"PLAY",aggregate,""))return -6;
            last=c->io->millis();
            probe_frame=c->last_frame;
            probing=outstanding=true;
            continue;
        }
        if(head)return -5;
        if(*hdr!='$'){
            status=reply(c,*hdr);
            if(status==401 || status==403)return status;
            if(status!=200)return -6;
            if(probing && probe_frame==c->last_frame){
                /* A new PLAY can restart RTP numbering. Discard any partial
                   access unit from before the pause and wait for the IDR. */
                c->have_seq=c->synced=c->damaged=c->idr=c->slice=false;
                c->len=c->fu=0;
                c->io->probe_ok=true;
                c->io->probe_ack=c->io->millis();
                printf("[live] PLAY ok rtt=%u age=%u\n",
                    (unsigned)(c->io->millis()-last),(unsigned)(last-probe_frame));
            }
            probing=outstanding=false;
            continue;
        }
        if(take(c,hdr+1,3))return -5;
        size_t n=hdr[2]*256+hdr[3];
        if(n>c->maxpkt)c->maxpkt=n;
        if(n>sizeof c->pkt || take(c,c->pkt,n))return -5;
        uint32_t previous=c->last_frame;
        if(!hdr[1] && rtp(c,c->pkt,n))return -7;
        if(previous!=c->last_frame){
            if(c->io->probe_ok)printf("[live] resumed gap=%u\n",(unsigned)(c->last_frame-previous));
            c->io->probe_ok=false;
        }
        uint32_t now=c->io->millis();
        if(now-c->last_frame>15000)return -9;
        if(outstanding && now-last>=7000)return -6;
        if(!outstanding && now-last>=7000){
            outstanding=true;
            if(request(c,"OPTIONS",c->uri,""))return -6;
            last=now;
        }
    }
}

int panel_stream(panel_io *io,const char *ip,const char *code)
{
    client *c=calloc(1,sizeof *c);
    if(!c)return -8;
    c->io=io;
    c->au=io->staging ? io->staging : malloc(AU_MAX);
    int result=c->au?run(c,ip,code):-8;
    if(c->playing)printf("[stream] rc=%d io=%d packets=%u gaps=%u idrs=%u overflow=%u maxpkt=%u partial=%u idle=%u\n",
        result,c->last_io,c->packets,c->gaps,c->idrs,c->overflow,c->maxpkt,(unsigned)c->len,(unsigned)(io->millis()-c->last_frame));
    if (!io->staging) free(c->au);
    free(c);
    return result;
}
