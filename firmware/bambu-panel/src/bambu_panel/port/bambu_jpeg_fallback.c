/* The board LVGL build disables TJpgDec. Use its bundled BGR888 decoder
 * only in this translation unit, with no global image decoder registration. */
#include "lvgl.h"
#if LV_USE_TJPGD
#include "src/libs/tjpgd/tjpgd.h"
#else
#undef LV_USE_TJPGD
#define LV_USE_TJPGD 1
#include "src/libs/tjpgd/tjpgd.c"
#endif
#if JD_FORMAT != 0
#error Camera requires the bundled BGR888 output
#endif
typedef struct {
    const uint8_t *src;
    size_t left;
    uint16_t *dst;
    unsigned dw,dh;
} bb_jpg_t;

static size_t read_block(JDEC *jd,uint8_t *buf,size_t n)
{
    bb_jpg_t *s=jd->device;
    if(n>s->left)n=s->left;
    if(buf)memcpy(buf,s->src,n);
    s->src+=n;s->left-=n;
    return n;
}
static int render_block(JDEC *jd,void *pixels,JRECT *r)
{
    bb_jpg_t *s=jd->device;
    unsigned w=jd->width,h=jd->height,stride=r->right+1-r->left;
    unsigned x0=(r->left*s->dw+w-1)/w,x1=((r->right+1)*s->dw+w-1)/w;
    unsigned y0=(r->top*s->dh+h-1)/h,y1=((r->bottom+1)*s->dh+h-1)/h;
    if(x1>s->dw || y1>s->dh)return 0;
    for(unsigned y=y0;y<y1;++y){
        const uint8_t *row=(const uint8_t *)pixels+3*(y*h/s->dh-r->top)*stride;
        for(unsigned x=x0;x<x1;++x){
            const uint8_t *p=row+3*(x*w/s->dw-r->left);
            s->dst[y*s->dw+x]=((p[2]&248)<<8)|((p[1]&252)<<3)|(p[0]>>3);
        }
    }
    return 1;
}
bool bb_decode_subsampled(const uint8_t *data,size_t n,void *scratch,uint16_t *dst,
                          unsigned w,unsigned h,unsigned dw,unsigned dh)
{
    bb_jpg_t input={data,n,dst,dw,dh};
    JDEC *jd=scratch;
    _Static_assert(sizeof(JDEC)<=2048,"JPEG scratch");
    if(jd_prepare(jd,read_block,(uint8_t *)scratch+2048,12288,&input)!=JDR_OK ||
       jd->width!=w || jd->height!=h)return false;
    return jd_decomp(jd,render_block,0)==JDR_OK;
}
