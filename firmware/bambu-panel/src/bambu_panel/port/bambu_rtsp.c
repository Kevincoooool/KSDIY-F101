/* Single TLS connection, RTP interleaved over RTSP. Never follow redirects or log credentials. */
#include "bambu_rtsp.h"
#include "bambu_rtp.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "mbedtls/md5.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>

typedef struct {
    esp_tls_t *tls;
    bb_rtp_t rtp;
    char buf[8192],uri[128],track[320],session[128];
    char realm[128],nonce[160],opaque[128];
    unsigned cseq,nc,channel;
    bool basic,digest,qop,explicit_md5,stale;
    const char *code;
} link_t_bb;

static int receive(link_t_bb *s,void *dst,size_t n)
{
    uint8_t *p=dst;
    while (n) {
        ssize_t k=esp_tls_conn_read(s->tls,p,n);
        if (k<=0 || (size_t)k>n) return -1;
        p+=k;n-=k;
    }
    return 0;
}

static bool field(const char *text,const char *name,char *out,size_t cap)
{
    size_t n=strlen(name);
    for (const char *p=text;p && *p;) {
        const char *end=strchr(p,'\n');
        if (!strncasecmp(p,name,n) && p[n]==':') {
            p+=n+1;
            while (*p==' ' || *p=='\t') ++p;
            size_t k=strcspn(p,"\r\n");
            if (k>=cap) return false;
            memcpy(out,p,k);out[k]=0;
            return true;
        }
        p=end ? end+1 : NULL;
    }
    return false;
}

/* Parse complete challenge fields, never match e.g. nonce inside cnonce. */
static bool digest_fields(link_t_bb *s,const char *h)
{
    s->realm[0]=s->nonce[0]=s->opaque[0]=0;
    s->qop=s->stale=s->explicit_md5=false;
    s->nc=0;
    while (*h) {
        h+=strspn(h,", \t");
        if (!*h) break;
        size_t k=strcspn(h,"= \t,");
        const char *key=h;
        h+=k;
        h+=strspn(h," \t");
        if (!k || *h!='=') return false;
        h++;
        h+=strspn(h," \t");
        bool quoted=*h=='"';
        if (quoted) h++;
        size_t n=strcspn(h,quoted?"\"\r\n":", \t\r\n");
        const char *value=h;
        h+=n;
        if (quoted && *h!='"') return false;
        if (quoted) h++;
        h+=strspn(h," \t");
        if (*h && *h!=',') return false;
        if (memchr(value,'\\',n) || memchr(value,'"',n)) return false;
        char *dst=NULL;
        size_t cap=0;
        if (k==5 && !strncasecmp(key,"realm",5)) { dst=s->realm;cap=sizeof(s->realm); }
        if (k==5 && !strncasecmp(key,"nonce",5)) { dst=s->nonce;cap=sizeof(s->nonce); }
        if (k==6 && !strncasecmp(key,"opaque",6)) { dst=s->opaque;cap=sizeof(s->opaque); }
        if (dst) {
            if (n>=cap) return false;
            memcpy(dst,value,n);dst[n]=0;
        }
        if (k==9 && !strncasecmp(key,"algorithm",9)) {
            if (n!=3 || strncasecmp(value,"MD5",3)) return false;
            s->explicit_md5=true;
        }
        if (k==5 && !strncasecmp(key,"stale",5))
            s->stale=n==4 && !strncasecmp(value,"true",4);
        if (k==3 && !strncasecmp(key,"qop",3)) {
            const char *end=value+n;
            bool auth=false;
            while (value<end) {
                const char *comma=memchr(value,',',end-value);
                const char *last=comma?comma:end;
                while (value<last && (*value==' ' || *value=='\t')) value++;
                while (last>value && (last[-1]==' ' || last[-1]=='\t')) last--;
                if (last-value==4 && !strncasecmp(value,"auth",4)) auth=true;
                value=comma?comma+1:end;
            }
            if (!auth) return false;
            s->qop=true;
        }
    }
    return s->realm[0] && s->nonce[0];
}

static bool select_auth(link_t_bb *s)
{
    bool basic=false, digest=false;
    const char *p=strchr(s->buf,'\n');
    while (p && *++p) {
        const char *end=strchr(p,'\n');
        if (!strncasecmp(p,"WWW-Authenticate:",17)) {
            const char *v=p+17;
            v+=strspn(v," \t");
            if (!strncasecmp(v,"Basic",5) && strchr(" \t\r\n",v[5])) basic=true;
            if (!strncasecmp(v,"Digest",6) && (v[6]==' ' || v[6]=='\t')) {
                digest=true;
                char h[768];
                size_t n=strcspn(v+6,"\r\n");
                if (n<sizeof(h)) {
                    memcpy(h,v+6,n);h[n]=0;
                    if (digest_fields(s,h)) { s->digest=true;s->basic=false;return true; }
                }
            }
        }
        p=end;
    }
    s->basic=basic && !digest;
    s->digest=false;
    return s->basic;
}

static bool md5hex(const char *text,char hex[33])
{
    uint8_t sum[16];
    if (mbedtls_md5_ret((const unsigned char *)text,strlen(text),sum)) return false;
    for (int i=0;i<16;i++) snprintf(hex+2*i,3,"%02x",sum[i]);
    return true;
}

static bool authorization(link_t_bb *s,const char *method,const char *url,char auth[1024])
{
    char input[768],ha1[33],ha2[33],response[33],extra[256]="";
    auth[0]=0;
    if (s->basic) {
        unsigned char b64[160];
        size_t n=0;
        int k=snprintf(input,sizeof(input),"bblp:%s",s->code);
        if (k<0 || (size_t)k>=sizeof(input) || mbedtls_base64_encode(b64,sizeof(b64),&n,(uint8_t *)input,k)) return false;
        snprintf(auth,1024,"Authorization: Basic %s\r\n",b64);
    } else if (s->digest) {
        snprintf(input,sizeof(input),"bblp:%s:%s",s->realm,s->code);
        if (!md5hex(input,ha1)) return false;
        snprintf(input,sizeof(input),"%s:%s",method,url);
        if (!md5hex(input,ha2)) return false;
        if (s->qop) {
            char cnonce[33];
            snprintf(input,sizeof(input),"%s:%llu",ha1,(unsigned long long)esp_timer_get_time());
            if (!md5hex(input,cnonce)) return false;
            ++s->nc;
            snprintf(extra,sizeof(extra),", qop=auth, nc=%08x, cnonce=\"%s\"",s->nc,cnonce);
            snprintf(input,sizeof(input),"%s:%s:%08x:%s:auth:%s",ha1,s->nonce,s->nc,cnonce,ha2);
        } else snprintf(input,sizeof(input),"%s:%s:%s",ha1,s->nonce,ha2);
        if (!md5hex(input,response)) return false;
        if (*s->opaque) {
            size_t n=strlen(extra);
            snprintf(extra+n,sizeof(extra)-n,", opaque=\"%s\"",s->opaque);
        }
        int n=snprintf(auth,1024,"Authorization: Digest username=\"bblp\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"%s%s\r\n",
                       s->realm,s->nonce,url,response,s->explicit_md5?", algorithm=MD5":"",extra);
        if (n<=0 || n>=1024) return false;
    }
    return true;
}

static int send_request(link_t_bb *s,const char *method,const char *url,const char *extra)
{
    char auth[1024],req[2048];
    if (!authorization(s,method,url,auth)) return -1;
    int n=snprintf(req,sizeof(req),"%s %s RTSP/1.0\r\nCSeq: %u\r\nUser-Agent: KSDIY-F101\r\n%s%s%s%s%s\r\n",
            method,url,++s->cseq,auth,*s->session?"Session: ":"",s->session,*s->session?"\r\n":"",extra);
    return n>0 && (size_t)n<sizeof(req) && esp_tls_conn_write(s->tls,req,n)==n ? 0 : -1;
}

static int response(link_t_bb *s,size_t used,char **body)
{
    char *p=s->buf,cl[24];
    while (used<4 || memcmp(p+used-4,"\r\n\r\n",4)) {
        if (used>=sizeof(s->buf)-1 || receive(s,p+used,1) || !p[used]) return -1;
        ++used;
    }
    p[used]=0;
    int status=0;
    if (sscanf(p,"RTSP/1.0 %3d",&status)!=1) return -1;
    unsigned long len=field(p,"Content-Length",cl,sizeof(cl)) ? strtoul(cl,NULL,10) : 0;
    if (len>=sizeof(s->buf)-used || receive(s,p+used,len)) return -1;
    p[used-2]=0;
    p[used+len]=0;
    *body=p+used;
    return status;
}

static int transact(link_t_bb *s,const char *method,const char *url,const char *extra,char **body)
{
    for (int i=0;i<3;i++) {
        bool signed_request=s->basic || s->digest;
        if (send_request(s,method,url,extra)) return -1;
        /* A server may interleave RTCP or RTP before its PLAY response. Bound
           both work and storage, then resync at the next IDR. */
        if (!strcmp(method,"PLAY")) {
            unsigned skipped=0,bytes=0;
            for (;;) {
                if (receive(s,s->buf,1)) return -1;
                if (*s->buf!='$') break;
                uint8_t header[3];
                if (++skipped>32 || receive(s,header,3)) return -1;
                unsigned n=((unsigned)header[1]<<8)|header[2];
                bytes+=n;
                if (bytes>65536) return -1;
                while (n) {
                    size_t k=n<sizeof(s->buf)?n:sizeof(s->buf);
                    if (receive(s,s->buf,k)) return -1;
                    n-=k;
                }
            }
        }
        int status=response(s,!strcmp(method,"PLAY")?1:0,body);
        if (status!=401) return status;
        if (!signed_request) {
            if (!select_auth(s)) return -401;
            continue;
        }
        /* Only retry a signed request for an explicitly expired, replaced nonce. */
        if (!s->digest || i==2) return 401;
        char old[sizeof(s->nonce)];
        strcpy(old,s->nonce);
        if (!select_auth(s) || !s->digest || !s->stale || !strcmp(old,s->nonce)) return 401;
    }
    return 401;
}

static bool describe(link_t_bb *s,char *sdp)
{
    char *save=NULL,*control=NULL;
    bool video=false,found=false;
    for (char *p=strtok_r(sdp,"\r\n",&save);p;p=strtok_r(NULL,"\r\n",&save)) {
        if (!strncmp(p,"m=",2)) {
            if (found) break;
            video=!strncmp(p,"m=video ",8);
        }
        if (!video) continue;
        unsigned pt;
        char codec[24];
        if (sscanf(p,"a=rtpmap:%3u %23s",&pt,codec)==2 && pt<128 && !strncasecmp(codec,"H264/",5)) {
            s->rtp.payload=pt;found=true;
        }
        if (!strncmp(p,"a=control:",10)) control=p+10;
        char *v=strstr(p,"sprop-parameter-sets=");
        if (v) {
            v+=strlen("sprop-parameter-sets=");
            for (int i=0;i<2;i++) {
                size_t n=strcspn(v,",; "),k=0;
                uint8_t *dst=s->rtp.params[i];
                if (!mbedtls_base64_decode(dst,1024,&k,(unsigned char *)v,n) && k>1 && (dst[0]&31)==7+i)
                    s->rtp.lengths[i]=k;
                v+=n;
                if (*v!=',') break;
                v++;
            }
        }
    }
    if (!found || !control || !*control || strpbrk(control," \t\"")) return false;
    char base[192];
    if (!field(s->buf,"Content-Base",base,sizeof(base))) strcpy(base,s->uri);
    if (strpbrk(base," \r\n\t\"")) return false;
    int n;
    if (!strncmp(control,"rtsp://",7) || !strncmp(control,"rtsps://",8))
        n=snprintf(s->track,sizeof(s->track),"%s",control);
    else if (*control=='/') {
        const char *path=strchr(s->uri+8,'/');
        if (!path) return false;
        n=snprintf(s->track,sizeof(s->track),"%.*s%s",(int)(path-s->uri),s->uri,control);
    } else n=snprintf(s->track,sizeof(s->track),"%s%s%s",base,*base && base[strlen(base)-1]=='/'?"":"/",control);
    return n>0 && (size_t)n<sizeof(s->track);
}

volatile unsigned bb_units,bb_drop_count;
static const char *play(link_t_bb *s,bb_publish_fn publish,bool dual)
{
    char *body=NULL;
    int rc=transact(s,"DESCRIBE",s->uri,"Accept: application/sdp\r\n",&body);
    if (rc==-401) return "相机认证格式不兼容";
    if (rc==401) {
        if (s->basic) return "相机拒绝 401-B";
        return s->qop ? "相机拒绝 401-DQ" : "相机拒绝 401-D";
    }
    if (rc==403) return "相机拒绝 403-D";
    if (rc!=200) return rc<100?"相机网络响应异常":"相机预览请求失败";
    if (!describe(s,body)) return "摄像头未提供 H.264 视频";
    rc=transact(s,"SETUP",s->track,"Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n",&body);
    if (rc==403) return "相机拒绝 403-SETUP";
    if (rc==401 || rc==-401) return "相机拒绝 401-SETUP";
    if (rc!=200 || !field(s->buf,"Session",s->session,sizeof(s->session))) return "摄像头会话建立失败";
    s->session[strcspn(s->session,"; \t")]=0;
    if (!s->session[0]) return "无效的摄像头会话";
    char tr[320];
    if (field(s->buf,"Transport",tr,sizeof(tr))) {
        char *ch=strstr(tr,"interleaved=");
        if (ch) s->channel=strtoul(ch+12,NULL,10);
    }
    /* Live streams are not seekable. Only retry a range negotiation failure. */
    rc=transact(s,"PLAY",s->uri,"",&body);
    if (rc==457 || rc==400)
        rc=transact(s,"PLAY",s->uri,"Range: npt=now-\r\n",&body);
    if (rc==403) return "相机拒绝 403-PLAY";
    if (rc==401 || rc==-401) return "相机拒绝 401-PLAY";
    if (rc!=200) {
        if (rc<100 || rc>599) return "PLAY 响应异常";
        /* Single RTSP worker. set_status copies this before the next connection. */
        static char reason[32];
        snprintf(reason,sizeof(reason),"相机 PLAY %d",rc);
        return reason;
    }
    s->rtp.need_idr=true;
    /* The AU follows the final DMA surface and never aliases it. */
    extern void *bb_font_scratch(void);
    uint8_t *scratch=bb_font_scratch();
    _Static_assert(BB_MAX_AU+65536<=284084,"AU exceeds scratch tail");
    s->rtp.au=scratch?scratch+1433600:malloc(BB_MAX_AU);
    uint8_t *pkt=scratch?s->rtp.au+BB_MAX_AU:malloc(65536);
    bb_video_t *video=s->rtp.au && pkt ? bb_video_create(publish,dual) : NULL;
    const char *error=video?"摄像头连接中断":"相机内存不足";
    int64_t ping=esp_timer_get_time(),last=ping;
    while (video && !f101_tls_cancelled(s->tls)) {
        if (receive(s,pkt,1)) break;
        if (pkt[0]=='R') {
            s->buf[0]='R';
            int status=response(s,1,&body);
            if (status<0 || status==454 || status==401) break;
            continue;
        }
        if (pkt[0]!='$' || receive(s,pkt,3)) break;
        unsigned ch=pkt[0],n=(pkt[1]<<8)|pkt[2];
        if (receive(s,pkt,n)) break;
        int64_t now=esp_timer_get_time();
        if (ch==s->channel) {
            unsigned units=s->rtp.units;
            int result=bb_packet(&s->rtp,pkt,n,bb_video_input,video);
            bb_units+=s->rtp.units-units;bb_drop_count=s->rtp.drops;
            if (result<0) {
                extern volatile unsigned bb_width,bb_height,bb_refs,bb_error;
                static char desc[64];
                if(bb_error==1)error="相机 SPS 解析失败";
                else {
                    snprintf(desc,sizeof(desc),"H264 E%u %ux%u R%u",bb_error,bb_width,bb_height,bb_refs);
                    error=desc;
                }
                break;
            }
            if (s->rtp.units!=units) last=now;
        }
        if (now-last>15000000) {error="未收到完整画面，请检查实时预览";break;}
        if (now-ping>20000000) {
            if (send_request(s,"OPTIONS",s->uri,"")) break;
            ping=now;
        }
    }
    printf("[X2D] RTP=%u AU=%u dropped=%u\n",s->rtp.packets,s->rtp.units,s->rtp.drops);
    if (video) bb_video_destroy(video);
    if(!scratch) free(pkt);
    if(!scratch) free(s->rtp.au);
    return error;
}

const char *bb_rtsp_run(esp_tls_t *tls,const char *ip,const char *code,bb_publish_fn publish,bool dual)
{
    link_t_bb *s=calloc(1,sizeof(*s));
    if (!s) return "相机内存不足";
    s->tls=tls;s->code=code;
    snprintf(s->uri,sizeof(s->uri),"rtsps://%s:322/streaming/live/1",ip);
    const char *reason=play(s,publish,dual);
    free(s);
    return reason;
}
