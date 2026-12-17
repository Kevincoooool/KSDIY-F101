#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "panel_rtsp.h"
#include "bambu_jpeg_pixels.h"
typedef struct {
    int nWidth,nHeight,nLineStride,nLeftOffset,nTopOffset,nRightOffset,nBottomOffset;
    int nBufSize,bOutputMB32Format;
    char *pData0,*pData1;
} VideoPicture;
static void *surface;
static size_t capacity;
static void InvalidDcacheRegion(unsigned long p,unsigned long n)
{assert(p==(unsigned long)surface && n<=capacity);}
#include "convert.inc"
static void test(int w)
{
    int stride=(w+31)&~31;
    capacity=stride*(1088+544);
    uint8_t *src=surface=malloc(capacity);
    uint16_t *dst=malloc(RGB_BYTES);
    assert(src && dst);
    VideoPicture pic={stride,1088,stride,0,0,w,1080,(int)capacity,1,(char*)src,(char*)src+stride*1088};
    for(int i=0;i<2;i++){
        uint8_t *row=i?(uint8_t*)pic.pData1:src;
        for(int r=0;r<(i?544:1088);r+=32)
            for(int c=0;c<stride;c+=32)
                for(int y=r;y<r+32;y++)
                    for(int x=c;x<c+32;x++)
                        *row++=i?((x&1)?(y%256):(x%256)):((x+y)%256);
    }
    assert(convert(&pic,(uint8_t*)dst));
    int rw=w*RGB_H/1080,offset=(RGB_W-rw)/2;
    for(int y=0;y<RGB_H;y++)for(int x=0;x<RGB_W;x++){
        int sx=(x-offset)*w/rw,sy=y*1080/RGB_H;
        uint16_t expected=(x<offset || x>=offset+rw)?0:jpeg_rgb565((sx+sy)%256,(sx&~1)%256,(sy/2)%256);
        assert(dst[y*RGB_W+x]==expected);
    }
    pic.nBufSize--;assert(!convert(&pic,(uint8_t*)dst));pic.nBufSize++;
    pic.pData1++;assert(!convert(&pic,(uint8_t*)dst));pic.pData1--;
    pic.bOutputMB32Format=0;assert(!convert(&pic,(uint8_t*)dst));
    free(src);free(dst);printf("PASS %dx1080 tiled RGB565 and bounds\n",w);
}
int main(void){test(1920);test(1680);}
