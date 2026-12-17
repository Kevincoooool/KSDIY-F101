#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "bambu_jpeg_pixels.h"
typedef unsigned TickType_t;
typedef struct { unsigned generation,frames,last; } stream_job_t;
static struct {
    uint8_t *jpeg;
    size_t len,capacity;
    unsigned seq,state,failures;
    bool running;
    char message[64];
} cam;
static unsigned cam_frame_at;
static int lock=1,depth;
enum { BAMBUDDY_CAM_LIVE=1, portTICK_PERIOD_MS=1 };
#define locked() assert(!depth++)
#define unlocked() assert(--depth==0)
#define xTaskGetTickCount() 1
#define stream_current_locked(job) ((job)->generation==1)
#define xPortGetFreeHeapSize() 0
#include "exchange.inc"
static void pixels(unsigned width,unsigned height) {
    size_t stride=(width+31)&~31u, ah=(height+31)&~31u;
    size_t len=stride*(ah+((height+63)&~63u)/2);
    uint8_t *p=malloc(len);
    for(size_t i=0;i<len;i++)p[i]=rand();
    unsigned dw=width/4,dh=height/4;
    uint16_t *out=malloc(dw*dh*2);
    jpeg_mb32_scale(out,dw,dh,p,p+stride*ah,stride,width,height);
    for(unsigned y=0;y<dh;y++)for(unsigned x=0;x<dw;x++)
        assert(out[y*dw+x]==jpeg_mb32_pixel(p,p+stride*ah,stride,x*4,y*4));
    free(out);free(p);
}
/* Exercise the real Job timer with a simulated LVGL pointer. */
typedef unsigned lv_indev_t, lv_timer_t;
enum { LV_INDEV_TYPE_POINTER=1, LV_INDEV_STATE_PRESSED=1 };
static unsigned pointer, presses, last_poll, max_gap_ms, updates;
static bool was_pressed, scrolling;
static unsigned lv_tick_get(void) { return last_poll+45; }
static lv_indev_t *lv_indev_get_next(lv_indev_t *d) { return d ? NULL : &pointer; }
static unsigned lv_indev_get_type(lv_indev_t *d) { assert(d==&pointer); return LV_INDEV_TYPE_POINTER; }
static unsigned lv_indev_get_state(lv_indev_t *d) { return *d; }
static bool bambu_scroll_is_active(void) { return scrolling; }
static unsigned job_update_preview(void) { updates++; return 45; }
static void lv_timer_set_period(lv_timer_t *t,unsigned period) { *t=period; }
#include "touch.inc"
static unsigned failures;
static void *test_alloc(size_t n) {
    if (!failures) return malloc(n);
    failures--;
    return NULL;
}
enum {URL_LIMIT=512, ESP_ERR_NO_MEM=257};
static bool mjpeg_take(size_t *read_bytes, char *buf, size_t n) {
    assert(n<=URL_LIMIT);
    memset(buf,0,n);
    *read_bytes+=n;
    return true;
}
static void pressure(unsigned fail_count,unsigned dropped,int expected) {
    size_t reader=0,capacity=0,limit=384*1024;
    unsigned misses=0;
    uint8_t *jpeg=NULL;
    char buf[URL_LIMIT];
    int result=-1;
    failures=fail_count;
    for(unsigned i=0;i<3;i++) {
        size_t len=172123;
#define malloc test_alloc
#include "reserve.inc"
#undef malloc
        assert(jpeg && capacity>=len && capacity<=limit && !misses);
        assert(i==dropped);
        result=0;
        break;
    }
done:
    assert(result==expected && reader==dropped*172123u);
    free(jpeg);
}
static void dma(size_t width, size_t len, bool tail) {
    uint8_t *s_camera_workspace=calloc(1,4*1024*1024), *s_yuv=s_camera_workspace;
    uint8_t *s_input=NULL,*input=malloc(len);
    memset(input,0xa5,len);
    size_t s_input_bytes=0, bytes=width*(1088+544)+1024;
    int error=0;
#define hal_free_align free
#define hal_malloc_align(n,a) malloc(n)
#include "dma.inc"
#undef hal_malloc_align
#undef hal_free_align
    assert(bytes==JPEG_DMA_BYTES(width,1088));
    assert(tail==(s_input==NULL));
    if(tail) {
        assert(bitstream>=s_yuv+bytes && bitstream+vbv<=s_yuv+CAMERA_WORKSPACE_BYTES);
        assert((bitstream-s_yuv)%4096==0);
    } else assert(bitstream==s_input && s_input_bytes>=vbv);
    assert(!memcmp(input,bitstream,len) && !bitstream[vbv-1]);
done:
    assert(!error);
    free(s_input);free(input);free(s_camera_workspace);
}
int main(void) {
    dma(1696,180000,true);
    dma(1696,384*1024,false);
    dma(1920,122000,false);
    puts("PASS DMA tail, oversize and full-width fallback");
    pressure(1,0,0);
    pressure(2,1,0);
    pressure(4,2,0);
    pressure(6,2,ESP_ERR_NO_MEM);
    puts("PASS exact allocation, transient frame drain and bounded failures");
    lv_timer_t period=90;
    pointer=LV_INDEV_STATE_PRESSED;
    timer_cb(&period);
    timer_cb(&period);
    pointer=0;
    scrolling=true;
    timer_cb(&period);
    assert(!updates && presses==1 && period==90);
    scrolling=false;
    timer_cb(&period);
    assert(updates==1 && period==45);
    puts("PASS simulated touch, scrolling and preview resume");
    pixels(1920,1080);pixels(1680,1080);pixels(1280,720);
    stream_job_t job={.generation=1};
    cam.running=true;
    uint8_t *input=NULL,*ui=NULL;
    size_t cap=0,ui_cap=0,length=0;
    uint32_t seq=0;
    for(unsigned i=1;i<=1000;i++){
        size_t n=100000+(i*7361)%100000;
        if(cap<n){free(input);input=malloc(n);cap=n;}
        assert(input!=ui && input!=cam.jpeg);
        memset(input,i,n);
        stream_publish(&job,&input,&cap,n);
        if(i%4==0)continue;
        assert(bambuddy_camera_take(&ui,&ui_cap,&length,&seq));
        assert(seq==i && length==n && ui_cap>=n && ui[0]==(uint8_t)i && ui[n-1]==(uint8_t)i);
        assert(!bambuddy_camera_take(&ui,&ui_cap,&length,&seq));
    }
    job.generation++;
    stream_publish(&job,&input,&cap,cap);
    assert(cam.seq==1000 && !depth);
    free(input);free(ui);free(cam.jpeg);
    puts("PASS pixel equivalence, 1000 buffer handoffs, drops and cancellation");
}
