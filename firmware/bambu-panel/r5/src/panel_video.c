#include "panel_rtsp.h"
#include "esp_tls.h"
#include "esp_timer.h"
#include "FreeRTOS.h"
#include <stdio.h>
_Static_assert(RGB_BYTES <= AU_MAX, "conversion scratch must fit in AU buffer");
#include "vdecoder.h"
#include "memoryAdapter.h"
#include "sc_interface.h"
#include "osmo_h264_sps.h"
#include <stdlib.h>
#include <string.h>

#include "bambu_jpeg_pixels.h"
extern void *panel_claim_surface(size_t *);
extern void panel_return_surface(void);
static struct ScMemOpsS idr_ops;
static void *surface;
static size_t capacity;
unsigned panel_tile_capacity(const void *ops)
{
    return ops==&idr_ops && surface ? capacity : 0;
}
void *panel_tile_buffer(const void *ops,unsigned bytes)
{
    return ops==&idr_ops && bytes<=capacity ? surface : NULL;
}
extern void InvalidDcacheRegion(unsigned long,unsigned long);
typedef struct {
    VideoDecoder *dec;
    unsigned frames;
    void (*publish)(const void *);
    uint32_t last;
} video;

static bool start(video *v,const uint8_t *data,size_t len)
{
    VideoStreamInfo stream={0};
    unsigned refs=0;
    if(!osmo_h264_sps(data,len,&stream.nWidth,&stream.nHeight,&refs) ||
       stream.nWidth<=0 || stream.nHeight<=0 || stream.nWidth>1920 || stream.nHeight>1080)return false;
    stream.eCodecFormat=VIDEO_CODEC_FORMAT_H264;
    stream.nFrameRate=25;
    stream.bIsFramePackage=1;
    VConfig cfg={0};
    // Use the native tiled output; no second linear or scaled surface.
    cfg.bThumbnailMode=1;
    cfg.eOutputPixelFormat=PIXEL_FORMAT_NV12;
    cfg.nFrameBufferNum=2;
    // ReturnPicture always runs synchronously; no delayed or queued display surfaces.
    cfg.nDecodeSmoothFrameBufferNum=cfg.nDisplayHoldingFrameBufferNum=0;
    cfg.bNoBFrames=1;
    cfg.nVbvBufferSize=AU_MAX+4096;
    cfg.memops=MemAdapterGetOpsS();
    if(!cfg.memops)return false;
    surface=panel_claim_surface(&capacity);
    if(!surface){printf("[rtsp] DMA surface unavailable\n");return false;}
    idr_ops=*cfg.memops;
    cfg.memops=&idr_ops;
    printf("[rtsp] keyframes H264 %dx%d refs=%u free=%u\n",stream.nWidth,stream.nHeight,refs,
           (unsigned)xPortGetFreeHeapSize());
    v->dec=CreateVideoDecoder();
    return v->dec && InitializeVideoDecoder(v->dec,&stream,&cfg)==0;
}

/* Read the hardware tiles directly, while the frame is checked out. */
static bool convert(VideoPicture *pic,uint8_t *fb)
{
    int dw=RGB_W,dh=RGB_H;
    if(pic->nLeftOffset<0 || pic->nTopOffset<0 || pic->nWidth<=0 || pic->nHeight<=0 ||
       pic->nWidth>1920 || pic->nHeight>1088 || (pic->nLineStride&1))return false;
    int sw=pic->nRightOffset-pic->nLeftOffset;
    int sh=pic->nBottomOffset-pic->nTopOffset;
    if (sw<=0 || sw>pic->nWidth) sw=pic->nWidth;
    if (sh<=0 || sh>pic->nHeight) sh=pic->nHeight;
    if(pic->nLeftOffset+sw>pic->nWidth || pic->nTopOffset+sh>pic->nHeight || (pic->nHeight&1))return false;
    int32_t rw=dw,rh=(int32_t)((int64_t)sh*dw/sw);
    if(rh>dh){rh=dh;rw=(int32_t)((int64_t)sw*dh/sh);}
    if(!pic->bOutputMB32Format || (pic->nWidth&31) || (pic->nHeight&31) ||
       pic->nLineStride!=pic->nWidth || pic->pData0!=surface)return false;
    size_t ybytes=(size_t)pic->nWidth*pic->nHeight;
    size_t total=ybytes+(size_t)pic->nWidth*((pic->nHeight/2+31)&~31);
    if(pic->nBufSize<0 || total>(size_t)pic->nBufSize || total>capacity ||
       pic->pData1!=pic->pData0+ybytes)return false;
    InvalidDcacheRegion((unsigned long)surface,total);
    uint16_t *dst=(uint16_t *)fb;memset(dst,0,(size_t)dw*dh*2);
    int ox=(dw-rw)/2,oy=(dh-rh)/2;uint16_t xmap[RGB_W];
    for(int x=0;x<rw;x++){int sx=(int)((int64_t)x*sw/rw)+pic->nLeftOffset;xmap[x]=(uint16_t)sx;}
    for(int y=0;y<rh;y++){
        int sy=(int)((int64_t)y*sh/rh)+pic->nTopOffset;
        uint16_t *out=dst+(y+oy)*dw+ox;
        for(int x=0;x<rw;x++)
            out[x]=jpeg_mb32_pixel((const uint8_t*)pic->pData0,
                                    (const uint8_t*)pic->pData1,pic->nWidth,xmap[x],sy);
    }
    return true;
}
static uint32_t millis(void){return esp_timer_get_time()/1000;}
static int receive(void *t,void *p,size_t n){return esp_tls_conn_read(t,p,n);}
static int send_data(void *t,const void *p,size_t n){return esp_tls_conn_write(t,p,n);}

static bool decode(void *ctx,uint8_t *data,size_t len)
{
    video *v=ctx;
    if(!v->dec && !start(v,data,len)){
        printf("[rtsp] decoder init failed free=%u\n",(unsigned)xPortGetFreeHeapSize());
        return false;
    }
    if(v->frames)ResetVideoDecoder(v->dec);
    char *buf=NULL,*ring=NULL;
    int size=0,rest=0;
    if(RequestVideoStreamBuffer(v->dec,len,&buf,&size,&ring,&rest,0) ||
       !buf || size<0 || rest<0 || (size_t)size+rest<len)return false;
    size_t first=len<(size_t)size?len:(size_t)size;
    memcpy(buf,data,first);
    if(first<len){
        if(!ring)return false;
        memcpy(ring,data+first,len-first);
    }
    VideoStreamDataInfo info={0};
    info.pData=buf;info.nLength=len;
    info.bIsFirstPart=info.bIsLastPart=1;
    if(SubmitVideoStreamData(v->dec,&info,0))return false;
    for(int i=0;i<16;i++){
        int rc=DecodeVideoStream(v->dec,0,1,0,-1);
        if(rc<0 || rc==VDECODE_RESULT_UNSUPPORTED){
            printf("[rtsp] decoder rc=%d free=%u\n",rc,(unsigned)xPortGetFreeHeapSize());
            return false;
        }
        VideoPicture *pic;
        while((pic=RequestPicture(v->dec,0))){
            bool ok=true;
            if(!v->last || millis()-v->last>=100){
                // Compressed data is now in CedarX's own ring. Reuse the AU until return.
                ok=convert(pic,data);
                if(ok){
                    v->publish(data);
                    v->last=millis();
                    if(++v->frames==1 || v->frames%300==0)
                        printf("[rtsp] displayed=%u free=%u\n",v->frames,(unsigned)xPortGetFreeHeapSize());
                }
            }
            ReturnPicture(v->dec,pic);
            if(!ok){printf("[rtsp] unsupported decoder output\n");return false;}
        }
        if(rc==VDECODE_RESULT_NO_BITSTREAM)return true;
        if(rc==VDECODE_RESULT_NO_FRAME_BUFFER){
            printf("[rtsp] no frame buffer displayed=%u\n",v->frames);
            return false;
        }
    }
    return false;
}

int panel_play(void *tls,const char *ip,const char *code,void (*publish)(const void *))
{
    video v={.publish=publish};
    panel_io io={tls,receive,send_data,millis,&v,decode,true};
    int rc=panel_stream(&io,ip,code);
    if(v.dec)DestroyVideoDecoder(v.dec);
    if(surface){
        surface=NULL;
        capacity=0;
        panel_return_surface();
    }
    return rc;
}
