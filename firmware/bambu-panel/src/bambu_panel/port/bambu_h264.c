/* X2D camera. The stream worker owns the VE and returns every picture before
 * the next decode. Only packed RGB565 copies cross into the UI. */
#include "bambu_rtsp.h"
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
int bb_native_camera_tiles(void) { return ippp_720!=NULL; }
int bb_720_sync_decoder(VideoDecoder *dec) { return dec && dec==ippp_720; }
#include "bb_rgb_slot.h"
struct bb_video {
    VideoDecoder *dec;
    bb_publish_fn publish;
    int64_t last;
    unsigned decoded,converted,published,empty;
    bool thumbnail, r8;

};

bb_video_t *bb_video_create(bb_publish_fn publish)
{
    if (!bb_claim_video()) return NULL;
    bb_video_t *v=calloc(1,sizeof(*v));
    if (!v) {bb_release_video();return NULL;}
    v->publish=publish;
    return v;
}

void bb_video_destroy(bb_video_t *v)
{
    if (ippp_720==v->dec) ippp_720=NULL;
    if (v->dec) DestroyVideoDecoder(v->dec);
    printf("[X2D] pictures=%u converted=%u published=%u\n",v->decoded,v->converted,v->published);
    free(v);
    bb_release_video();
}

volatile unsigned bb_refs,bb_error;
unsigned bb_idr_alias_credit(void)
{
    unsigned frame=((bb_width+31u)&~31u)*((bb_height+31u)&~31u)*3u/2u;
    return frame*(bb_refs+1u);
}
static bool open_decoder(bb_video_t *v,const uint8_t *au,size_t len)
{
    VideoStreamInfo info={0};
    unsigned refs=0;
    bb_error=1;
    if (!osmo_h264_sps(au,len,&info.nWidth,&info.nHeight,&refs))return false;
    bb_width=info.nWidth;bb_height=info.nHeight;bb_refs=refs;
    bb_error=2;
    if(info.nWidth<16 || info.nWidth>1920 || info.nHeight<16 || info.nHeight>1088)return false;
    info.eCodecFormat=VIDEO_CODEC_FORMAT_H264;
    info.nFrameRate=25;
    info.bIsFramePackage=1;
    /* Leave room for LVGL, Wi-Fi and TLS on the 16 MiB target. Avoid a
       full resolution multi-reference DPB for large streams. */
    v->thumbnail=v->thumbnail || info.nWidth>1280 || info.nHeight>720 || refs>2;
    extern bool bb_snapshot_layout(bool);
    bb_error=3;
    if(!bb_snapshot_layout(v->thumbnail))return false;
    bb_error=4;
    VConfig cfg={0};
    cfg.memops=MemAdapterGetOpsS();
    if (!cfg.memops) return false;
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
    bb_sessions++;bb_width=info.nWidth;bb_height=info.nHeight;bb_keys=v->thumbnail;
    v->dec=CreateVideoDecoder();
    printf("[X2D] H264 %dx%d refs=%u keyframes=%d\n",info.nWidth,info.nHeight,refs,v->thumbnail);
    if (v->thumbnail || (refs==2 && info.nWidth==1280 && info.nHeight==720)) ippp_720=v->dec;
    if (!v->dec || InitializeVideoDecoder(v->dec,&info,&cfg)) return false;
    bb_error=0;
    return true;
}

static unsigned clip(int n) {return n<0 ? 0 : n>255 ? 255 : (unsigned)n;}

static bool present(bb_video_t *v,VideoPicture *pic)
{
    const bool tiled=pic->bOutputMB32Format;
    unsigned pitch=pic->nLineStride;
    /* Native 4:2:0 MB32: both planes are independently rounded to tile rows. */
    unsigned rows=pic->nHeight;
    if (tiled && (!pitch || pitch>1920 || pitch%32 || !rows || rows>1088 || rows%32 ||
        pic->nBufSize<0 || (size_t)pic->nBufSize<(size_t)pitch*(rows+((rows/2+31)&~31u)) ||
        !pic->pData0 || pic->pData1!=pic->pData0+pitch*rows)) {
        printf("[X2D] unexpected tiles %ux%d size=%d\n",pitch,rows,pic->nBufSize);
        return false;
    }
    int l=pic->nLeftOffset,t=pic->nTopOffset;
    int w=pic->nRightOffset-l,h=pic->nBottomOffset-t;
    if (w<=0) w=pic->nWidth;
    if (h<=0) h=pic->nHeight;
    if (l<0 || t<0 || w<2 || h<2 || pitch>4096 || (pitch&1) || l+w>(int)pitch ||
        t+h>pic->nHeight || pic->nHeight>1088 || !pic->pData0 || !pic->pData1 ||
        (pic->ePixelFormat!=PIXEL_FORMAT_NV12 && pic->ePixelFormat!=PIXEL_FORMAT_NV21 &&
         !(tiled && pic->ePixelFormat==PIXEL_FORMAT_YUV_MB32_420))) return false;
    unsigned dw=BB_RGB_W,dh=BB_RGB_W*h/w;
    if (dh>BB_RGB_H) {dh=BB_RGB_H;dw=BB_RGB_H*w/h;}
    if (!dw || !dh) return false;
    uint16_t *rgb=bb_begin_video_frame(dw,dh);
    if(!rgb)return false;
    size_t bytes=(size_t)pitch*pic->nHeight;
    hal_dcache_invalidate((unsigned long)pic->pData0,bytes);
    hal_dcache_invalidate((unsigned long)pic->pData1,tiled?pitch*((rows/2+31)&~31u):bytes/2);
    unsigned swap=pic->ePixelFormat==PIXEL_FORMAT_NV21;
    for (unsigned y=0;y<dh;y++) {
        unsigned sy=t+y*h/dh;
        const uint8_t *yy=(uint8_t *)pic->pData0+sy*pitch;
        const uint8_t *uv=(uint8_t *)pic->pData1+(sy/2)*pitch;
        for (unsigned x=0;x<dw;x++) {
            unsigned sx=l+x*w/dw;
            unsigned yi=sx,ci=sx&~1u;
            if(tiled){
                /* Both planes consist of raster-ordered 32x32 byte tiles. */
                yy=(const uint8_t *)pic->pData0;
                uv=(const uint8_t *)pic->pData1;
                unsigned tile=(sx>>5)*1024;
                yi=(sy>>5)*pitch*32u+tile+(sy&31)*32+(sx&31);
                ci=(sy>>6)*pitch*32u+tile+((sy>>1)&31)*32+(sx&30);
            }
            int Y=298*(yy[yi]-16),U=uv[ci+swap]-128,V=uv[ci+1-swap]-128;
            unsigned red=clip((Y+409*V+128)>>8),green=clip((Y-100*U-208*V+128)>>8),blue=clip((Y+516*U+128)>>8);
            rgb[y*dw+x]=((red&248)<<8)|((green&252)<<3)|(blue>>3);
        }
    }
    ++v->converted;
    if (!v->publish(rgb,dw,dh)) return false;
    ++v->published; ++bb_published;
    return true;
}

int bb_video_input(void *ctx,const uint8_t *au,size_t n,bool idr)
{
    bb_video_t *v=ctx;
    if (!v->dec && (!idr || !open_decoder(v,au,n))) return -1;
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
        int rc=DecodeVideoStream(v->dec,0,v->thumbnail,0,-1);
        VideoPicture *pic;
        bool drained=false;
        while ((pic=RequestPicture(v->dec,0))) {
            ++v->decoded; ++bb_decoded;
            v->empty=0;drained=true;
            int64_t now=esp_timer_get_time();
            bool ok=true;
            if (!v->published || now-v->last>=26000) {
                ok=present(v,pic);v->last=now;
            }
            ReturnPicture(v->dec,pic);
            if (!ok) {bb_error=7;return -1;}
        }
        if (rc<0 || rc==VDECODE_RESULT_RESOLUTION_CHANGE) {bb_error=8;return -1;}
        if (rc==VDECODE_RESULT_NO_FRAME_BUFFER && !drained) {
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
} r9_stream_t;
static int r8_rx(void *t,void *p,size_t n)
{
    r9_stream_t *stream=t;
    bb_video_t *v=stream->video;
    if(v->published) {
        /* RTCP and keepalives are not video. Count from the last published
         * preview, including the time already spent in partial reads. */
        uint32_t age=r8_clock()-(uint32_t)(v->last/1000);
        if(age>=3000) return -1;
        f101_tls_read_timeout(stream->tls,3000-age);
    }
    return esp_tls_conn_read(stream->tls,p,n);
}
static int r8_tx(void *t,const void *p,size_t n)
{
    return esp_tls_conn_write(((r9_stream_t *)t)->tls,p,n);
}
static bool r8_idr(void *v,uint8_t *au,size_t n){return bb_video_input(v,au,n,true)==0;}
const char *bb_r8_run(esp_tls_t *tls,const char *ip,const char *code,bb_publish_fn publish)
{
    bb_video_t *v=bb_video_create(publish);
    if(!v)return "相机内存不足";
    v->r8=true; v->thumbnail=true;
    extern void *bb_font_scratch(void);
    uint8_t *bank=bb_font_scratch();
    _Static_assert(AU_MAX<=284084, "RTSP staging overflow");
    r9_stream_t stream={tls,v};
    bb_error=bb_width=bb_height=bb_refs=0;
    panel_io io={&stream,r8_rx,r8_tx,r8_clock,v,r8_idr,true,bank?bank+1433600:NULL};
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
        case 4:return "解码器初始化失败 E4";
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
