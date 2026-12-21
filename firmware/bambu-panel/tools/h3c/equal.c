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
static unsigned hd_active,hd_trace[56];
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
    assert(held && rgb==buf);
    width=w;height=h;return true;
}
#define hal_dcache_invalidate(p,n) ((void)(p),(void)(n))
#define AR_HOST
#include "convert.inc"
static bool baseline(bb_video_t *v,VideoPicture *pic)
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
    hal_dcache_invalidate((unsigned long)pic->pData0,bytes);
    hal_dcache_invalidate((unsigned long)pic->pData1,tiled?pitch*((rows/2+31)&~31u):bytes/2);
    /* Keep network, cache maintenance and Cedar work outside the UI lock.
     * If a busy UI misses a picture, keep its previous frame intact. */
    if (!ksdiy_lvgl_lock(120)) return true;
    uint16_t *rgb=bb_begin_video_frame(dw,dh,&(bool){false});
    if (!rgb) {
        ksdiy_lvgl_unlock();
        return false;
    }
    unsigned swap=pic->ePixelFormat==PIXEL_FORMAT_NV21;
    bool filter=(unsigned)w>=2*dw && (unsigned)h>=2*dh;
    /* The LVGL lock owns the scratch table during conversion. */
    static struct {uint16_t yi,ci,dx;} col[BB_RGB_W];
    if (tiled && filter) {
        for (unsigned x=0;x<dw;x++) {
            unsigned sx=l+(x*w+(w-dw)/2)/dw;
            unsigned offset=(sx>>5)*1024+(sx&31);
            col[x].yi=offset;col[x].ci=offset&~1u;
            col[x].dx=(sx&31)==31 ? 993:1;
        }
    }
    for (unsigned y=0;y<dh;y++) {
        unsigned sy=t+(y*h+(filter ? (h-dh)/2 : 0))/dh;
        if (filter && tiled) {
            const uint8_t *row=(const uint8_t *)pic->pData0+(sy>>5)*pitch*32+(sy&31)*32;
            const uint8_t *uvrow=(const uint8_t *)pic->pData1+(sy>>6)*pitch*32+((sy>>1)&31)*32;
            unsigned dy=(sy&31)==31 ? pitch*32-31*32 : 32;
            for(unsigned x=0;x<dw;x++) {
                unsigned dx=col[x].dx;
                const uint8_t *p=row+col[x].yi,*c=uvrow+col[x].ci;
                int Y=298*(((p[0]+p[dx]+p[dy]+p[dx+dy]+2)>>2)-16);
                int U=c[swap]-128,V=c[1-swap]-128;
                unsigned red=clip((Y+409*V+128)>>8),green=clip((Y-100*U-208*V+128)>>8),blue=clip((Y+516*U+128)>>8);
                rgb[y*dw+x]=((red&248)<<8)|((green&252)<<3)|(blue>>3);
            }
            continue;
        }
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
    ++v->converted;
    bool ok=v->publish(rgb,dw,dh,&(bool){false});
    ksdiy_lvgl_unlock();
    if (!ok) return false;
    ++v->published; ++bb_published;
    return true;
}

int main(void){
 assert(hd_spacing(0)==64000);
 static uint8_t planes[3200000]; static uint16_t check[800*480];
 unsigned seed=808;
 for (unsigned i=0;i<sizeof planes;i++){
   seed=1664525u*seed+1013904223u;
   planes[i]=seed>>24;
 }
 for(int bird=0;bird<=1;bird++){
  int w=bird?1632:1680,h=bird?1224:1080;
  int pitch=(w+31)&~31,rows=(h+31)&~31,y=pitch*rows;
  bb_width=w;bb_height=h;
  VideoPicture pic={.bOutputMB32Format=1,.nLineStride=pitch,.nWidth=w,.nHeight=rows,
       .nBufSize=y+pitch*((rows/2+31)&~31),.nRightOffset=w,.nBottomOffset=h,
       .ePixelFormat=PIXEL_FORMAT_YUV_MB32_420,.pData0=planes,.pData1=planes+y};
  bb_video_t v={.r8=true,.birdseye=true,.publish=publish};
  hd_active=1;
  assert(baseline(&v,&pic)); memcpy(check,buf,sizeof check);
  memset(buf,0,sizeof buf);hd_active=1;
  assert(present(&v,&pic));assert(width==(bird?640:746) && height==480);
  assert(!memcmp(buf,check,width*height*2));
  printf("PASS MB32 RGB565 identical %u x %u, %u pixels\n",width,height,width*height);
 }
}
