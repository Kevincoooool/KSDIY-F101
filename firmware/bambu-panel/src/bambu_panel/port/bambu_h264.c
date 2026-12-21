/* One camera task owns Cedar and RGB conversion. Return each picture
 * before asking the decoder for more work, including skipped pictures. */
#include "bambu_rtsp.h"
#include "bambu_camera.h"
#include "ksdiy_lvgl_port.h"
#include "../../app/Model/osmo_h264_sps.h"
#include "vdecoder.h"
#include "memoryAdapter.h"
#include "sc_interface.h"
#include "hal_cache.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

extern bool bb_claim_video(void);
extern void bb_release_video(void);
volatile unsigned bb_sessions,bb_decoded,bb_published,bb_width,bb_height,bb_keys;
/* The VE lease is exclusive. Match the actual decoder instance, not
 * normalized, mutable stream metadata inside the Cedar wrapper. */
static VideoDecoder *ippp_720;
volatile unsigned hd_scan[5],hd_blit[3];
volatile unsigned hd_enable=1,hd_period=64000,hd_trace[56];
unsigned hd_active;
#include "cedar_r9.inc"
int bb_native_camera_tiles(void) { return ippp_720!=NULL; }
int bb_720_sync_decoder(VideoDecoder *dec) { return dec && dec==ippp_720; }
#include "bb_rgb_slot.h"
struct bb_video {
    VideoDecoder *dec;
    bb_publish_fn publish;
    int64_t last;
    unsigned decoded,converted,published,empty;
    bool thumbnail, r8, birdseye, recovering;

};

bb_video_t *bb_video_create(bb_publish_fn publish)
{
    if (!bb_claim_video()) return NULL;
    bb_video_t *v=calloc(1,sizeof(*v));
    if (!v) {bb_release_video();return NULL;}
    v->publish=publish;
    return v;
}

static void close_decoder(bb_video_t *v)
{
    if (ippp_720==v->dec) ippp_720=NULL;
    if (v->dec) DestroyVideoDecoder(v->dec);
    if(v->r8)pool_detach();
    hd_active=0;
    v->dec=NULL;
    v->empty=0;
}

void bb_video_destroy(bb_video_t *v)
{
    close_decoder(v);
    printf("[X2D] pictures=%u converted=%u published=%u\n",v->decoded,v->converted,v->published);
    free(v);
    bb_release_video();
}

volatile unsigned bb_refs,bb_error;
static unsigned bb_init_stage;
unsigned bb_idr_alias_credit(void)
{
    unsigned frame=((bb_width+31u)&~31u)*((bb_height+31u)&~31u)*3u/2u;
    return frame*(bb_refs+1u);
}
/* The 1632x1224 stream needs 1248 MB32 rows after alignment.
 * Keep the extended height limited to the observed keyframe stream. */
static bool birdseye_geometry(const bb_video_t *v,unsigned w,unsigned h)
{
    return v->birdseye && w==1632 && h==1224;
}
static bool open_decoder(bb_video_t *v,const uint8_t *au,size_t len)
{
    VideoStreamInfo info={0};
    unsigned refs=0;
    bb_error=1;
    if (!osmo_h264_sps(au,len,&info.nWidth,&info.nHeight,&refs))return false;
    bool continuous=v->r8 && v->birdseye && ((info.nWidth==1680 && info.nHeight==1080) ||
        birdseye_geometry(v,info.nWidth,info.nHeight)) && refs==1 && __atomic_load_n(&hd_enable,__ATOMIC_RELAXED);
    /* A lens switch can change SPS in-band. Keep the worker and the first new IDR. */
    if(v->dec){
        if(bb_width==(unsigned)info.nWidth && bb_height==(unsigned)info.nHeight && bb_refs==refs && hd_active==continuous){
            bb_error=0;
            return true;
        }
        printf("[switch] SPS %ux%u -> %dx%d\n",bb_width,bb_height,info.nWidth,info.nHeight);
        close_decoder(v);
    }
    bb_width=info.nWidth;bb_height=info.nHeight;bb_refs=refs;
    bb_error=2;
    if(info.nWidth<16 || info.nWidth>1920 || info.nHeight<16 || (info.nHeight>1088 && !birdseye_geometry(v,info.nWidth,info.nHeight)))return false;
    info.eCodecFormat=VIDEO_CODEC_FORMAT_H264;
    info.nFrameRate=25;
    info.bIsFramePackage=1;
    /* Leave room for LVGL, Wi-Fi and TLS on the 16 MiB target. Avoid a
       full resolution multi-reference DPB for large streams. */
    v->thumbnail=v->thumbnail || info.nWidth>1280 || info.nHeight>720 || refs>2;
    hd_active=continuous;
    if (continuous) {
        v->thumbnail=false;
        hd_trace[0]++;
        hd_trace[32]=0;
    }
    bb_error=3;
    if(!bb_snapshot_layout(v->thumbnail || continuous,v->birdseye))return false;
    bb_error=4; bb_init_stage=1;
    VConfig cfg={0};
    cfg.memops=MemAdapterGetOpsS();
    if (!cfg.memops) {printf("[H3C] E4 memops\n");return false;}
    /* Both 260 KiB IDR streams need Cedar reserved tile accounting. */
    if(v->r8)pool_attach(&cfg);
    cfg.eOutputPixelFormat=PIXEL_FORMAT_NV12;
    cfg.bNoBFrames=1;
    cfg.bThumbnailMode=v->thumbnail;
    cfg.nFrameBufferNum=v->thumbnail?2:4;
    /* Three surfaces: return the current frame synchronously, allowing
     * two references, or one reference plus one display slot. */
    cfg.nDisplayHoldingFrameBufferNum=(v->thumbnail || refs>=2)?0:1;
    cfg.bScaleDownEn=0;
    cfg.nHorizonScaleDownRatio=cfg.nVerticalScaleDownRatio=cfg.bScaleDownEn;
    cfg.nVbvBufferSize=v->r8 ? 260*1024 : 224*1024;
    if (continuous) {
        cfg.bScaleDownEn=0;
        cfg.nHorizonScaleDownRatio=cfg.nVerticalScaleDownRatio=0;
        cfg.nLbcLossyComMod=0;
        cfg.bIsLossy=0;
        cfg.bRcEn=0;
        cfg.nFrameBufferNum=2;
        cfg.nDisplayHoldingFrameBufferNum=0;
        info.nFrameRate=30;
        hd_trace[1]=1;
    }
    bb_sessions++;bb_width=info.nWidth;bb_height=info.nHeight;bb_keys=v->thumbnail;
    bb_init_stage=2;
    v->dec=CreateVideoDecoder();
    printf("[X2D] H264 %dx%d refs=%u keyframes=%d\n",info.nWidth,info.nHeight,refs,v->thumbnail);
    if (v->thumbnail || (refs==2 && info.nWidth==1280 && info.nHeight==720)) ippp_720=v->dec;
    if (!v->dec) {printf("[H3C] E4 create\n");return false;}
    bb_init_stage=3;
    int rc=InitializeVideoDecoder(v->dec,&info,&cfg);
    if (continuous) hd_trace[1]=rc?90:2;
    if (rc) {
        extern volatile unsigned bb_miss,bb_peak;
        printf("[H3C] E4 init=%d miss=%u peak=%u\n",rc,bb_miss,bb_peak);
        return false;
    }
    bb_error=0;
    return true;
}

volatile unsigned hd_hist[2048];
#ifndef AR_HOST
/* Cumulative usec for decoding, data cache, lock wait, conversion, publish.
 * Read outside the sampling interval, deltas wrap modulo 2^32. */
/* 5: unique flushed images, 6: pictures returned, 7: return failures.
 * bb_decoded counts every successful RequestPicture, not just drawn frames. */
volatile unsigned hd_perf[8];
#define HD_BEGIN(t) unsigned t=(unsigned)esp_timer_get_time()
#define HD_MARK(t,i) do { unsigned tick_us=(unsigned)esp_timer_get_time(); hd_perf[i]+=tick_us-t; t=tick_us; } while(0)
#else
#define HD_BEGIN(t) ((void)0)
#define HD_MARK(t,i) ((void)0)
#endif
volatile unsigned hd_cancel[2];
/* Slow conversion progressively before the receive queue fills. A 1 ms
 * change in measured lag costs at most 250 us of additional spacing.
 * The single-reference stream still decodes intervening P pictures. */
static unsigned hd_spacing(unsigned lag)
{
    /* Absorb the first 100 ms of burst jitter without reducing the
     * conversion rate. Then approach the measured 82/126/190 ms tiers. */
    if (lag<=100) return 64000;
    if (lag<=200) return 64000+180*(lag-100);
    if (lag<=450) return 82000+176*(lag-200);
    if (lag<=706) return 126000+250*(lag-450);
    return 190000;
}

#ifndef AR_HOST
/* One producer (the LVGL flush task). Each entry records a unique new
 * camera image, even if borders or buttons were drawn several times. */
void bb_flush_done(unsigned stamp)
{
    extern volatile unsigned bb_drawn,bb_stride;
    static unsigned previous;
    unsigned drawn=__atomic_load_n(&bb_drawn,__ATOMIC_ACQUIRE);
    if (previous==drawn) return;
    previous=drawn;
    if (!hd_active) return;
    unsigned n=hd_perf[5];
    hd_hist[(n&1023)*2]=stamp;
    hd_hist[(n&1023)*2+1]=bb_stride/2+((hd_trace[29]&65535)<<16);
    __atomic_store_n(&hd_perf[5],n+1,__ATOMIC_RELEASE);
}
#endif

static unsigned clip(int n) {return n<0 ? 0 : n>255 ? 255 : (unsigned)n;}

/* Use the quantized channel itself as the clip-table index. For all 8-bit
 * YUV, including super-white and super-black, the signed indices lie in
 * R[-28,60], G[-41,108], B[-35,66]. The bias keeps every index positive. */
typedef struct { uint16_t yi,ci,dx; } mb_col;
static struct {
    uint16_t r[128],g[192];
    uint8_t b[128];
    bool ready;
} pack565;
static void init565(void)
{
    if (pack565.ready) return;
    for (int i=0;i<128;i++) {
        pack565.r[i]=(clip((i-32)*8)>>3)<<11;
        pack565.b[i]=clip((i-40)*8)>>3;
    }
    for (int i=0;i<192;i++) pack565.g[i]=(clip((i-48)*4)>>2)<<5;
    pack565.ready=true;
}

/* Work in short bands to reuse the same 32-byte tiles in cache. No
 * intermediate linear YUV image and no extra full-size RGB buffer. */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O3","no-tree-vectorize"),noinline))
#endif
static void hd_convert(uint16_t *restrict rgb,const uint8_t *luma,const uint8_t *uv,
                       const mb_col *col,unsigned dw,unsigned dh,unsigned pitch,
                       unsigned top,unsigned h,unsigned swap)
{
    struct { const uint8_t *y0,*y1,*c; } band[8];
    init565();
    for (unsigned y=0;y<dh;y+=8) {
        unsigned lines=dh-y<8?dh-y:8;
        for (unsigned j=0;j<lines;j++) {
            unsigned sy=top+((y+j)*h+(h-dh)/2)/dh;
            band[j].y0=luma+(sy>>5)*pitch*32+(sy&31)*32;
            band[j].y1=band[j].y0+((sy&31)==31?pitch*32-31*32:32);
            band[j].c=uv+(sy>>6)*pitch*32+((sy>>1)&31)*32;
        }
        for (unsigned left=0;left<dw;left+=32) {
            unsigned end=dw-left<32?dw:left+32;
            for (unsigned j=0;j<lines;j++) {
                const uint8_t *a=band[j].y0,*b=band[j].y1,*ch=band[j].c;
                uint16_t *dst=rgb+(y+j)*dw;
                for (unsigned x=left;x<end;x++) {
                    unsigned i=col[x].yi,k=i+col[x].dx;
                    const uint8_t *c=ch+col[x].ci;
                    int y8=(a[i]+a[k]+b[i]+b[k]+2)>>2;
                    int Y=298*(y8-16)+128;
                    int u=c[swap]-128,v=c[1-swap]-128;
                    dst[x]=pack565.r[32+((Y+409*v)>>11)] |
                           pack565.g[48+((Y-100*u-208*v)>>10)] |
                           pack565.b[40+((Y+516*u)>>11)];
                }
            }
        }
    }
}

static bool present(bb_video_t *v,VideoPicture *pic)
{
    const bool tiled=pic->bOutputMB32Format;
    unsigned pitch=pic->nLineStride;
    /* Native 4:2:0 MB32: both planes are independently rounded to tile rows. */
    unsigned rows=pic->nHeight;
    unsigned max_rows=birdseye_geometry(v,bb_width,bb_height) && pitch==1632 ? 1248 : 1088;
    if(tiled && v->r8 && tile && ((void *)pic->pData0!=tile || (unsigned)pic->nBufSize>tile_bytes))
        return false;
    if (tiled && (!pitch || pitch>1920 || pitch%32 || !rows || rows>max_rows || rows%32 ||
        pic->nBufSize<0 || (size_t)pic->nBufSize<(size_t)pitch*(rows+((rows/2+31)&~31u)) ||
        !pic->pData0 || pic->pData1!=pic->pData0+pitch*rows)) {
        printf("[X2D] unexpected tiles %ux%d size=%d\n",pitch,rows,pic->nBufSize);
        return false;
    }
    if (hd_active) {
        hd_trace[20]=pic->nWidth;hd_trace[21]=rows;hd_trace[22]=pitch;
        hd_trace[23]=pic->nRightOffset;hd_trace[24]=pic->nBottomOffset;
        hd_trace[25]=pic->ePixelFormat;hd_trace[26]=tiled;
        if (!tiled || pitch!=((bb_width+31)&~31u) || rows!=((bb_height+31)&~31u) ||
            pic->nLbcLossyComMod || pic->nLeftOffset || pic->nTopOffset ||
            (pic->nRightOffset && (unsigned)pic->nRightOffset!=bb_width && (unsigned)pic->nRightOffset!=pitch) ||
            (pic->nBottomOffset && (unsigned)pic->nBottomOffset!=bb_height && (unsigned)pic->nBottomOffset>rows)) return false;
    }
    int l=pic->nLeftOffset,t=pic->nTopOffset;
    int w=pic->nRightOffset-l,h=pic->nBottomOffset-t;
    if(hd_active){w=bb_width;h=bb_height;}
    if (w<=0) w=pic->nWidth;
    if (h<=0) h=pic->nHeight;
    if (l<0 || t<0 || w<2 || h<2 || pitch>4096 || (pitch&1) || l+w>(int)pitch ||
        t+h>pic->nHeight || rows>max_rows || !pic->pData0 || !pic->pData1 ||
        (pic->ePixelFormat!=PIXEL_FORMAT_NV12 && pic->ePixelFormat!=PIXEL_FORMAT_NV21 &&
         !(tiled && pic->ePixelFormat==PIXEL_FORMAT_YUV_MB32_420))) return false;
    unsigned dw=v->birdseye ? BB_RGB_W : BB_BASE_W;
    unsigned max_h=v->birdseye ? BB_RGB_H : BB_BASE_H;
    unsigned dh=dw*h/w;
    if (dh>max_h) {dh=max_h;dw=max_h*w/h;}
    if (!dw || !dh || (hd_active && (dw>746 || dh>480))) return false;
    size_t bytes=(size_t)pitch*pic->nHeight;
    HD_BEGIN(stage);
    hal_dcache_invalidate((unsigned long)pic->pData0,bytes);
    hal_dcache_invalidate((unsigned long)pic->pData1,tiled?pitch*((rows/2+31)&~31u):bytes/2);
    /* Keep network, cache maintenance and Cedar work outside the UI lock.
     * If a busy UI misses a picture, keep its previous frame intact. */
    HD_MARK(stage,1);
    if (!ksdiy_lvgl_lock(120)) return true;
    HD_MARK(stage,2);
    bool cancelled=false;
    uint16_t *rgb=bb_begin_video_frame(dw,dh,&cancelled);
    if (!rgb) {
        ksdiy_lvgl_unlock();
        if (cancelled) hd_cancel[0]++;
        return cancelled;
    }
    unsigned swap=pic->ePixelFormat==PIXEL_FORMAT_NV21;
    bool filter=(unsigned)w>=2*dw && (unsigned)h>=2*dh;
    /* The LVGL lock owns the scratch table during conversion. */
    static mb_col col[BB_RGB_W];
    if (tiled && filter) {
        for (unsigned x=0;x<dw;x++) {
            unsigned sx=l+(x*w+(w-dw)/2)/dw;
            unsigned offset=(sx>>5)*1024+(sx&31);
            col[x].yi=offset;col[x].ci=offset&~1u;
            col[x].dx=(sx&31)==31 ? 993:1;
        }
        hd_convert(rgb,(const uint8_t *)pic->pData0,(const uint8_t *)pic->pData1,
                   col,dw,dh,pitch,t,h,swap);
    } else for (unsigned y=0;y<dh;y++) {
        unsigned sy=t+(y*h+(filter ? (h-dh)/2 : 0))/dh;
        const uint8_t *yy=(uint8_t *)pic->pData0+sy*pitch;
        const uint8_t *uv=(uint8_t *)pic->pData1+(sy/2)*pitch;
        for (unsigned x=0;x<dw;x++) {
            unsigned sx=l+(x*w+(filter ? (w-dw)/2 : 0))/dw;
            unsigned yi=sx,ci=sx&~1u;
            if(tiled){
                /* Both planes consist of raster-ordered 32x32 byte tiles. */
                yy=(const uint8_t *)pic->pData0;
                uv=(const uint8_t *)pic->pData1;
                unsigned tile=(sx>>5)*1024;
                yi=(sy>>5)*pitch*32u+tile+(sy&31)*32+(sx&31);
                ci=(sy>>6)*pitch*32u+tile+((sy>>1)&31)*32+(sx&30);
            }
            int luma=yy[yi];
            if (filter) {
                /* Center a 2x2 box on each sample. Adjacent MB32 bytes
                 * can live in the next tile or the next tile row. */
                unsigned dx=1;
                unsigned dy=pitch;
                luma=(luma+yy[yi+dx]+yy[yi+dy]+yy[yi+dx+dy]+2)/4;
            }
            int Y=298*(luma-16),U=uv[ci+swap]-128,V=uv[ci+1-swap]-128;
            unsigned red=clip((Y+409*V+128)>>8),green=clip((Y-100*U-208*V+128)>>8),blue=clip((Y+516*U+128)>>8);
            rgb[y*dw+x]=((red&248)<<8)|((green&252)<<3)|(blue>>3);
        }
    }
    HD_MARK(stage,3);
    ++v->converted;
    bool ok=v->publish(rgb,dw,dh,&cancelled);
    HD_MARK(stage,4);
    ksdiy_lvgl_unlock();
    if (!ok) {
        if (cancelled) hd_cancel[1]++;
        return cancelled;
    }
    ++v->published; ++bb_published;
    return true;
}

int bb_video_input(void *ctx,const uint8_t *au,size_t n,bool idr)
{
    bb_video_t *v=ctx;
    if ((!v->dec || (v->birdseye && idr)) && (!idr || !open_decoder(v,au,n))) return -1;
    if (v->thumbnail && !idr) return 0;
    char *buf=NULL,*ring=NULL;
    int size=0,tail=0;
    if (RequestVideoStreamBuffer(v->dec,n,&buf,&size,&ring,&tail,0) || !buf ||
        size<0 || tail<0 || (size_t)size+tail<n) {bb_error=5;return -1;}
    size_t head=n<(size_t)size?n:(size_t)size;
    memcpy(buf,au,head);
    if (n>head) { if (!ring) {bb_error=5;return -1;} memcpy(ring,au+head,n-head); }
    VideoStreamDataInfo in={0};
    in.nPts=esp_timer_get_time();
    in.pData=buf;in.nLength=n;in.bIsFirstPart=in.bIsLastPart=1;
    if (SubmitVideoStreamData(v->dec,&in,0)) {bb_error=6;return -1;}
    ++v->empty;
    for (int i=0;i<16;i++) {
        HD_BEGIN(decode_start);
        hd_trace[11]=1; /* in Cedar */
        int rc=DecodeVideoStream(v->dec,0,v->thumbnail,0,-1);
        HD_MARK(decode_start,0);
        hd_trace[11]=2; /* check guards and drain */
        if (hd_active) {
            hd_trace[1]=3;hd_trace[27]=rc;
            if(!hd_intact()){hd_trace[2]=25;bb_error=7;return -1;}
        }
        if(v->r8 && !tile_intact()){
            printf("[guard] tile overwrite bytes=%u\n",tile_bytes);
            bb_error=7;
            return -1;
        }
        VideoPicture *pic;
        bool drained=false;
        while ((pic=RequestPicture(v->dec,0))) {
            ++v->decoded; ++bb_decoded;
            v->empty=0;drained=true;
            v->recovering=false;
            int64_t now=esp_timer_get_time();
            bool ok=true;
            /* Keep independent lens keyframes. Pace RGB conversion only on
             * continuous streams, without skipping reference decoding. */
            unsigned interval=100000;
            if (hd_active) {
                unsigned lag=hd_trace[29];
                /* Never stop all inter-frame updates on transient jitter.
                 * Pay back accumulated RTP time by spacing conversions,
                 * keeping the full reference chain in the decoder. */
                interval=__atomic_load_n(&hd_period,__ATOMIC_RELAXED);
                unsigned floor_us=hd_spacing(lag);
                if (interval<floor_us) interval=floor_us;
            }
            if (!v->published || v->thumbnail || now-v->last>=interval) {
                unsigned previous=v->published;
                hd_trace[11]=3; /* RGB conversion or UI lock */
                ok=present(v,pic);
                if (v->published!=previous) v->last=now;
            }
            hd_trace[11]=4; /* hand picture back */
            if (ReturnPicture(v->dec,pic)) {
                ++hd_perf[7];
                bb_error=7;
                return -1;
            }
            ++hd_perf[6];
            if (!ok) {bb_error=7;return -1;}
        }
        hd_trace[11]=0;
        if (rc<0 || rc==VDECODE_RESULT_RESOLUTION_CHANGE) {bb_error=8;return -1;}
        if (rc==VDECODE_RESULT_NO_FRAME_BUFFER && !drained) {
            /* No outstanding RGB lease, nothing to drain. Cedar checks
             * empty slots before advancing the engine, so queuing more
             * AUs (even an IDR) cannot release either of these slots. */
            if (hd_active && TotalPictureBufferNum(v->dec,0)==2 &&
                !EmptyPictureBufferNum(v->dec,0) && !ValidPictureNum(v->dec,0)) {
                printf("[HD] FBM stalled decoded=%u queued=%d decoder=%u render=%u retry=%d\n",
                       v->decoded,VideoStreamFrameNum(v->dec,0),hd_trace[8],hd_trace[9],v->recovering);
                if (v->recovering) {bb_error=9;return -1;}
                v->recovering=true;
                hd_trace[10]++;
                close_decoder(v);
                return 0;
            }
            if(v->empty==4)printf("[X2D] no FBM output decoded=%u empty=%d total=%d sync=%d\n",
                v->decoded,EmptyPictureBufferNum(v->dec,0),TotalPictureBufferNum(v->dec,0),bb_720_sync_decoder(v->dec));
            break;
        }
        if (rc==VDECODE_RESULT_NO_BITSTREAM) break;
    }
    bb_error=v->empty>(v->thumbnail?3u:45u)?9:0;
    return bb_error?-1:0;
}

#include "panel_rtsp.h"
static uint32_t r8_clock(void){return esp_timer_get_time()/1000;}
typedef struct {
    esp_tls_t *tls;
    bb_video_t *video;
    uint32_t last_rx;
    panel_io *io;
    uint32_t stamp, clock;
    bool timed,skip_gop;
} r9_stream_t;
static uint32_t lens_tick;
void bb_lens_switch_started(void)
{
    __atomic_store_n(&lens_tick,r8_clock(),__ATOMIC_RELAXED);
}
static int r8_rx(void *t,void *p,size_t n)
{
    r9_stream_t *stream=t;
    bb_video_t *v=stream->video;
    uint32_t start=v->published?(uint32_t)(v->last/1000):r8_clock();
    bool birdseye=v->published && v->birdseye;
    bool alive=birdseye && stream->io->probe_ok;
    unsigned limit=v->published?3000:8000;
    if(alive){
        /* Bound even a successful PLAY with no subsequent IDR. */
        unsigned before_ack=stream->io->probe_ack-start;
        limit=before_ack<2000?before_ack+2000:4000;
    }
    unsigned instant=0;
    for(;;){
        if(bb_r8_cancelled())return -1;
        uint32_t now=r8_clock(),age=now-start,silent=now-stream->last_rx;
        uint32_t tick=__atomic_load_n(&lens_tick,__ATOMIC_RELAXED);
        unsigned elapsed=now-tick;
        /* Only until the next published picture. Do not cut a keyframe
           in flight just because the previous picture was already old. */
        bool pending=birdseye && tick && elapsed<age;
        /* The old picture can be almost 3 s old when a switch starts.
           Finish receiving a returning burst, bounded from the last picture. */
        unsigned deadline=limit;
        if(birdseye && !alive && silent<900 && age>=2700)deadline=4000;
        if(age>=deadline || (alive && silent>=1200) || (!alive && ((pending && elapsed>=1200 && silent>=900) ||
                                    (birdseye && silent>=1500)))){
            printf("[rx] timeout frame=%u silent=%u switch=%u\n",age,silent,pending?elapsed:0);
            return -1;
        }
        if(birdseye && !alive && stream->io->allow_probe && silent>=600)
            return PANEL_IDLE;
        unsigned left=deadline-age;
        unsigned poll=v->published?300:3000;
        if(pending && elapsed<1200 && poll>1200-elapsed)poll=1200-elapsed;
        f101_tls_read_timeout(stream->tls,left>poll?poll:left);
        int r=esp_tls_conn_read(stream->tls,p,n);
        if(r>0)stream->last_rx=r8_clock();
        if(r!=MBEDTLS_ERR_SSL_WANT_READ)return r;
        if(r8_clock()==now){
            if(++instant>=4)return r;
        }else instant=0;
    }
}
static int r8_tx(void *t,const void *p,size_t n)
{
    return esp_tls_conn_write(((r9_stream_t *)t)->tls,p,n);
}
bb_video_t *bb_keyframe_open(bb_publish_fn publish, bool birdseye)
{
    if (!publish) return NULL;
    bb_video_t *v=bb_video_create(publish);
    if (!v) return NULL;
    v->r8=true;
    v->thumbnail=true;
    v->birdseye=birdseye;
    bb_error=bb_width=bb_height=bb_refs=0;
    return v;
}

/* RTP already joins parameter sets and IDR. A frame-oriented source can
 * submit the same format without an RTSP session or a second frame queue.
 * Never borrow the previous lens's SPS/PPS to fill an incomplete IDR. */
static int classify_annexb(const uint8_t *au, size_t n)
{
    if (!au || n<5 || n>AU_MAX) return -1;
    bool sps=false, pps=false;
    unsigned zeros=0;
    bool started=false;
    for (size_t i=0; i<n; ++i) {
        if (!au[i]) { ++zeros; continue; }
        if (zeros>=2 && au[i]==1) {
            if (n-i<3 || (au[i+1]&0x80)) return -1;
            unsigned type=au[++i]&31;
            if (!type || type>23) return -1;
            started=true;
            if (type==7) { sps=true; pps=false; }
            if (type==8 && sps) pps=true;
            if (type==5) return sps && pps ? 1 : 0;
            if (type>=1 && type<=4) return 0;
        } else if (!started) return -1;
        zeros=0;
    }
    return started ? 0 : -1;
}

int bb_keyframe_push(bb_video_t *v, const uint8_t *au, size_t n)
{
    if (!v || !v->r8 || bb_r8_cancelled()) return -1;
    int kind=classify_annexb(au,n);
    if (kind<=0) return kind;
    return bb_video_input(v,au,n,true)==0 ? 1 : -1;
}

static bool r8_frame(void *ctx,uint8_t *au,size_t n)
{
    r9_stream_t *stream=ctx;
    bb_video_t *v=stream->video;
    if (!n || bb_r8_cancelled()) return false;
    /* panel_stream submits only complete, synced RTP access units.
     * Only IDRs have SPS/PPS prefixes in this path. */
    bool pframe=n>4 && (au[4]&31)==1;
    uint32_t stamp=stream->io->media_stamp,now=r8_clock();
    int64_t lag=(int64_t)(uint32_t)(now-stream->clock)-(int32_t)(stamp-stream->stamp)/90;
    if (!stream->timed || lag<0 || lag>3000 || !hd_active ||
        (!pframe && (uint32_t)(now-stream->clock)>60000 && lag<60)) {
        stream->timed=true;stream->stamp=stamp;stream->clock=now;lag=0;
    }
    hd_trace[29]=lag;
    if ((unsigned)lag>hd_trace[30])hd_trace[30]=lag;
    /* Never skip a required reference to save conversion time. If an
     * entire GOP is late, resume decoding at the next complete IDR. */
    if (!pframe) stream->skip_gop=false;
    if (pframe) {
        /* A transient IDR burst must not discard the next second of
         * pictures. */
        if (lag>1200) stream->skip_gop=true;
        if (stream->skip_gop) {hd_trace[31]++;return true;}
        if (!hd_active || !v->dec || v->thumbnail) return false;
        hd_trace[28]++;
        if (bb_video_input(v,au,n,false)) return false;
        /* A stalled decoder was closed. Keep RTSP alive and only let a
         * complete SPS/PPS + IDR reopen the stream, as at startup. */
        stream->io->keyframes_only=!hd_active;
        return true;
    }
    if (bb_keyframe_push(v,au,n)!=1) return false;
    stream->io->keyframes_only=!hd_active;
    return true;
}

const char *bb_r8_run(esp_tls_t *tls,const char *ip,const char *code,bb_publish_fn publish,bool birdseye)
{
    bb_video_t *v=bb_keyframe_open(publish,birdseye);
    if(!v)return "相机内存不足";
    extern void *bb_font_scratch(void);
    uint8_t *bank=bb_font_scratch();
    _Static_assert(AU_MAX<=284084, "RTSP staging overflow");
    r9_stream_t stream={.tls=tls,.video=v,.last_rx=r8_clock()};
    panel_io io={
        .conn=&stream, .read=r8_rx, .write=r8_tx, .millis=r8_clock,
        .decoder=&stream, .decode=r8_frame, .keyframes_only=true,
        .staging=bank?bank+1433600:NULL
    };
    stream.io=&io;
    int rc=panel_stream(&io,ip,code);
    bool interrupted=v->published && (rc==-5 || rc==-9);
    if(rc==-7)printf("[R9] RTP/decoder E%u %ux%u R%u\n",bb_error,bb_width,bb_height,bb_refs);
    bb_video_destroy(v);
    if(rc==401)return "相机认证失败 401-R8";
    if(rc==403)return "相机拒绝 403-R8";
    if(rc==-8)return "相机内存不足";
    if(interrupted)return "相机断流，正在重连";
    if(rc==-7) {
        switch(bb_error) {
        case 1:return "相机 SPS 解析失败 E1";
        case 2:return "视频尺寸超限 E2";
        case 3:return "解码缓冲区不可用 E3";
        case 4:return bb_init_stage==1?"解码内存接口失败 E4A":
                      bb_init_stage==2?"解码器创建失败 E4B":"解码器初始化失败 E4C";
        case 5:return "视频码流缓冲不足 E5";
        case 6:return "视频帧提交失败 E6";
        case 7:return "视频画面转换失败 E7";
        case 8:return "视频解码异常 E8";
        case 9:return "解码器无画面 E9";
        default:return "相机 RTP 数据异常";
        }
    }
    if(rc==-9)return "相机画面超时，正在重连";
    if(rc==-2)return "相机视频格式不支持";
    if(rc==-3 || rc==-4)return "相机会话建立失败";
    return "相机流中断";
}
