#include <assert.h>
#include <stdbool.h>
#include "panel_rtsp.h"
static unsigned lens_tick;
typedef struct {unsigned published;int64_t last;bool birdseye;} bb_video_t;
typedef struct {struct {int fd;} net;} tls_t;
typedef struct {tls_t *tls;bb_video_t *video;unsigned last_rx;panel_io *io;} r9_stream_t;
#define MBEDTLS_ERR_SSL_WANT_READ -26880
static unsigned calls,now,timeout,cancel;
static int res;
static unsigned r8_clock(void){return now;}
static int bb_r8_cancelled(void){return cancel;}
static void f101_tls_read_timeout(tls_t*t,unsigned ms){assert(t);timeout=ms;}
static int esp_tls_conn_read(tls_t*t,void*p,size_t n){
 (void)p;assert(t && n==4);calls++;if(res==1 && calls==2)return 4;
 if(res==2)return 0;
 if(res==3)return -80;
 now+=timeout;return MBEDTLS_ERR_SSL_WANT_READ;
}
#include <stdio.h>

#include "receive.inc"
int main(void){
 bb_video_t v={0};tls_t tls={0};r9_stream_t s={.tls=&tls,.video=&v};
 assert(r8_rx(&s,0,4)==-1 && now==8000 && calls==3);
 calls=0;res=1;assert(r8_rx(&s,0,4)==4 && calls==2);
 calls=0;res=2;assert(r8_rx(&s,0,4)==0 && calls==1);
 calls=0;res=3;assert(r8_rx(&s,0,4)==-80 && calls==1);
 now=10;v.last=((int64_t)UINT32_MAX-9)*1000;v.published=1;calls=0;res=0;
 assert(r8_rx(&s,0,4)==-1 && now==2990 && calls==10);
 panel_io io={0};s.io=&io;v.birdseye=true;
 now=10000;v.last=9500000;lens_tick=10000;s.last_rx=9900;
 assert(r8_rx(&s,0,4)==-1 && now==11200);
 now=11180;s.last_rx=11100;calls=0;res=1;
 assert(r8_rx(&s,0,4)==4 && now==11200 && s.last_rx==11200);
 v.last=11200000;res=0;v.birdseye=false;
 assert(r8_rx(&s,0,4)==-1 && now==14200);
 v.birdseye=true;io.allow_probe=true;
 now=20000;v.last=20000000;s.last_rx=now;
 assert(r8_rx(&s,0,4)==PANEL_IDLE && now==20600);
 io.allow_probe=false;
 assert(r8_rx(&s,0,4)==-1 && now==21500);
 now=20620;io.probe_ok=true;io.probe_ack=now;s.last_rx=now;
 res=1;calls=0;assert(r8_rx(&s,0,4)==4 && now==20920);
 res=0;assert(r8_rx(&s,0,4)==-1 && now==22120);
 now=26000;v.last=24000000;io.probe_ack=now;s.last_rx=now;assert(r8_rx(&s,0,4)==-1 && now==27200);
 now=30000;lens_tick=30000;v.last=29500000;s.last_rx=29900;
 io.probe_ok=false;
 assert(r8_rx(&s,0,4)==-1 && now==31200);
 now=43010;v.last=40000000;s.last_rx=42985;lens_tick=42827;res=1;calls=0;
 assert(r8_rx(&s,0,4)==4 && now==43310);
 now=44000;s.last_rx=43999;assert(r8_rx(&s,0,4)==-1);
 calls=0;cancel=1;assert(r8_rx(&s,0,4)==-1 && calls==0);
 puts("PASS startup, transient read, EOF, reset, wrap, cancellation");
}
