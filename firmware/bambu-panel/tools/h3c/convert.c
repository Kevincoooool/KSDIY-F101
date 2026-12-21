#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include "bb_rgb_slot.h"
enum { PIXEL_FORMAT_NV12, PIXEL_FORMAT_NV21, PIXEL_FORMAT_YUV_MB32_420 };
typedef struct {
    int nLbcLossyComMod,bOutputMB32Format,nLineStride,nHeight,nWidth,nBufSize;
    int nLeftOffset,nTopOffset,nRightOffset,nBottomOffset,ePixelFormat;
    uint8_t *pData0,*pData1;
} VideoPicture;
typedef struct {
    bool r8,birdseye,thumbnail,catchup;
    int64_t last;
    unsigned converted,published;
    bool (*publish)(const uint16_t *,unsigned,unsigned,bool *);
} bb_video_t;
static unsigned hd_active,hd_trace[56],hd_period=100000;
static unsigned bb_width,bb_height,bb_published,tile_bytes;
static void *tile;
static uint16_t buf[BB_RGB_W*BB_RGB_H];
static unsigned width,height;
static bool held,busy;
static bool ksdiy_lvgl_lock(int timeout){
    assert(!held && timeout>0);
    held=!busy;
    return held;
}
static void ksdiy_lvgl_unlock(void){assert(held);held=false;}
static uint16_t *bb_begin_video_frame(unsigned w,unsigned h,bool *cancelled) {
    *cancelled=false;
    assert(held && w<=BB_RGB_W && h<=BB_RGB_H);
    return buf;
}
static bool publish(const uint16_t *rgb,unsigned w,unsigned h,bool *cancelled){
    *cancelled=false;
    assert(held && rgb==buf && rgb[0]==0xffff && rgb[w*h-1]==0xffff);
    width=w;height=h;return true;
}
#define hal_dcache_invalidate(p,n) ((void)(p),(void)(n))
#define AR_HOST
#include "convert.inc"
static void verify(bool dual,int w,int h,unsigned dw,unsigned dh){
    static uint8_t planes[3200000];
    unsigned pitch=(w+31)&~31,rows=(h+31)&~31;
    unsigned y=pitch*rows,c=pitch*((rows/2+31)&~31);
    assert(y+c<=sizeof planes);
    memset(planes,235,y);memset(planes+y,128,c);
    bb_width=w; bb_height=h; tile=planes;tile_bytes=y+c;
    VideoPicture pic={.bOutputMB32Format=1,.nLineStride=pitch,.nWidth=w,.nHeight=rows,
        .nBufSize=y+c,.nRightOffset=w,.nBottomOffset=h,.ePixelFormat=PIXEL_FORMAT_YUV_MB32_420,
        .pData0=planes,.pData1=planes+y};
    bb_video_t v={.r8=true,.birdseye=dual,.publish=publish};
    assert(present(&v,&pic));
    printf("%dx%d -> %ux%u\n",w,h,width,height);
    assert(width==dw && height==dh);
    assert(!held);
    if (!hd_active) {
        /* A 2x2 sample crossing both MB32 boundaries must fetch four
         * separate tiles. Make only the lower right sample white. */
        for(unsigned ty=0;ty<rows;ty+=32)
            for(unsigned tx=0;tx<pitch;tx+=32) {
                unsigned base=ty*pitch+tx*32;
                memset(planes+base,16,1024);
                planes[base]=235;
            }
        /* Keep the two white endpoint assertions independent of the pattern. */
        memset(planes,235,1024);
        memset(planes+y-pitch*32,235,pitch*32);
        assert(present(&v,&pic));
        unsigned crossings=0;
        for(unsigned j=0;j<dh;j++){
            unsigned sy=(j*h+(h-dh)/2)/dh;
            if ((sy&31)!=31 || sy+32>=rows-32) continue;
            for(unsigned i=0;i<dw;i++){
                unsigned sx=(i*w+(w-dw)/2)/dw;
                if ((sx&31)==31 && sx>31) {
                    assert(buf[j*dw+i]==0x4208);
                    crossings++;
                }
            }
        }
        assert(crossings);
    }
    unsigned before=v.published;
    busy=true;
    assert(present(&v,&pic) && v.published==before && !held);
    busy=false;
    --pic.nBufSize;
    assert(!present(&v,&pic));
}
/* Exercise the decode loop's actual conversion gate at 25 decoded fps. */
static void cadence(bool keyframes,unsigned expected){
    uint8_t planes[16*16*3/2];
    memset(planes,235,256);
    memset(planes+256,128,128);
    VideoPicture frame={.nLineStride=16,.nWidth=16,.nHeight=16,.ePixelFormat=PIXEL_FORMAT_NV12,
        .pData0=planes,.pData1=planes+256};
    VideoPicture *pic=&frame;
    bb_video_t video={.thumbnail=keyframes,.publish=publish},*v=&video;
    if (hd_active) {
        enum { Y=1696*1088, C=1696*544 };
        static uint8_t mb[Y+C];
        memset(mb,235,Y);
        memset(mb+Y,128,C);
        tile=mb;tile_bytes=sizeof(mb);
        bb_width=1680;bb_height=1080;
        frame=(VideoPicture){.bOutputMB32Format=1,.nLineStride=1696,.nWidth=1696,
            .nHeight=1088,.nRightOffset=1680,.nBottomOffset=1080,.nBufSize=sizeof(mb),
            .ePixelFormat=PIXEL_FORMAT_YUV_MB32_420,.pData0=mb,.pData1=mb+Y};
        video.birdseye=video.r8=true;
    }
    for(int64_t now=0;now<1000000;now+=40000){
        bool ok=true;
#include "pace.inc"
        assert(ok);
    }
    assert(video.published==expected && video.converted==expected);
}
int main(void){
    setbuf(stdout,NULL);
    verify(true,1920,1080,800,450);
    verify(true,1680,1080,746,480);
    verify(true,1632,1224,640,480);
    verify(false,1920,1080,512,288);
    assert(bb_published==8);
    hd_active=1;
    verify(true,1680,1080,746,480);
    verify(true,1632,1224,640,480);
    puts("PASS HD-only geometry for both continuous streams");
    /* At 25 input fps a 64 ms minimum selects every other picture.
     * At 218 ms accumulated delay, inter-frame updates must continue. */
    assert(hd_spacing(0)==64000 && hd_spacing(UINT32_MAX)==190000);
    assert(hd_spacing(100)==64000 && hd_spacing(200)==82000);
    assert(hd_spacing(450)==126000 && hd_spacing(706)==190000);
    for (unsigned n=1;n<3001;n++) {
        assert(hd_spacing(n)>=hd_spacing(n-1));
        assert(hd_spacing(n)-hd_spacing(n-1)<=250);
    }
    puts("PASS monotone pacing through delay spikes, bounded conversion spacing");
    hd_period=64000;
    hd_trace[29]=0;cadence(false,13);
    hd_trace[29]=218;cadence(false,9);
    hd_trace[29]=450;cadence(false,7);
    hd_trace[29]=700;cadence(false,5);
    hd_trace[29]=0;
    puts("PASS HD pacing under RTP lag at 0/218/450/700 ms");
    hd_period=50000;
    hd_active=0;
    cadence(false,9);
    cadence(true,25);
    puts("PASS continuous conversion pacing and keyframe retention");
    puts("PASS HD RGB565, both lenses, 1080p, truncated MB32");
}
