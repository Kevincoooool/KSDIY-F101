/* Exercise the SDK decoder's real allocation and handoff code without Cedar. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include "bambu_jpeg_pixels.h"
typedef int esp_err_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_NO_MEM=257, ESP_ERR_INVALID_STATE,
       ESP_ERR_INVALID_ARG, ESP_ERR_NOT_SUPPORTED };
typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
#define xSemaphoreCreateMutexStatic(p) (p)
#define taskENTER_CRITICAL()
#define taskEXIT_CRITICAL()
#define xSemaphoreTake(m,t) assert((*m)++ == 0)
#define xSemaphoreGive(m) assert(--(*m) == 0)
#define Dec_init() 0
#define Pic_Init() 0
#define Pic_Deinit()
#define Dec_Deinit()
#define hal_dcache_clean_invalidate(a,b)
#define hal_dcache_invalidate(a,b)
typedef struct {size_t xAvailableHeapSpaceInBytes,xSizeOfLargestFreeBlockInBytes;} HeapStats_t;
#define vPortGetHeapStats(p) memset(p,0,sizeof(*(p)))
typedef struct {
    uint8_t *jpegData;
    size_t jpegData_len,pic_width,pic_height,yuv_buf,y_buf,u_buf,v_buf,yuv_buf_size;
    int convert_format;
} JpegDecCdx;
static unsigned large,live;
static bool fail_input;
static void *hal_malloc_align(size_t n,int alignment)
{
    if (alignment==4096 && ++large>1) return NULL;
    if (alignment==1024 && fail_input) return NULL;
    void *p=NULL;
    assert(!posix_memalign(&p,alignment,n));
    live++;
    return p;
}
static void hal_free_align(void *p){assert(p && live);live--;free(p);}
static int Jpeg_Decode(JpegDecCdx *pic)
{
    assert(pic->yuv_buf_size<=3134464);
    memset((void *)pic->yuv_buf,128,pic->yuv_buf_size);
    return 0;
}
#include "decoder.inc"
static uint8_t frame[94104]={255,216,255,192,0,17,8,0,0,0,0,3,1,0x22,0,2,0x11,0,3,0x11,0};
static int decode(unsigned w,unsigned h)
{
    frame[7]=h>>8;frame[8]=h;frame[9]=w>>8;frame[10]=w;
    uint8_t *pixels=NULL;
    uint32_t width,height;
    int rc=app_jpeg_dec_process_to(frame,sizeof(frame),480,270,&pixels,&width,&height);
    if(rc==ESP_OK) {
        assert(s_yuv==s_camera_workspace && pixels && width<=480 && height<=270);
        assert(s_yuv_bytes==((w+31)&~31u)*(((h+31)&~31u)+((h+63)&~63u)/2)+1024);
    }
    return rc;
}
static bool decoder_ready;
static uint8_t *snapshot;
static size_t snapshot_capacity;
/* Simulate LVGL and the worker queue, using the actual page lifecycle. */
typedef int lv_obj_t;
typedef int lv_timer_t;
typedef struct {int model;} bambu_lan_config_t;
static struct {
    lv_obj_t *image;
    struct {void *data;} descriptor;
    unsigned remote_ms,token;
    bool explicit_config;
    bambu_lan_config_t config;
} preview;
static struct {bool start;} pending;
static bool standby_active,worker_handle;
static lv_timer_t fake_timer,*release_timer;
static unsigned watching;
#define bambuddy_camera_watch(ms) (watching=(ms))
#define lv_obj_add_flag(img,flag) (*(img)=0)
#define lv_image_set_src(img,src) assert(!*(img))
#define lv_image_cache_drop(d)
#define lv_image_header_cache_drop(d)
#define lv_timer_create(cb,ms,user) (&fake_timer)
#define lv_timer_delete(t) assert((t)==&fake_timer)
#define camera_config_equal(a,b) ((a)->model==(b)->model)
#define bambu_model_camera_rtsp(m) ((m)==1)
static unsigned queue_operation(bool start)
{
    if(start && preview.config.model==1) assert(!s_hw_ready && !snapshot);
    worker_handle=true;
    pending.start=start;
    return 1;
}
#include "pages.inc"
static void remote_switch(void)
{
    enum {CMD_SELECT, BAMBUDDY_CAM_IDLE, BAMBUDDY_CAM_LOADING};
    struct {int value;} cmd={2},*c=&cmd;
    struct {int printer_id;} cfg={1};
    struct {bool has_status;} view={true};
    struct {void *jpeg; size_t len; char message[64]; int state,interval_ms,seq;} cam={0};
    int queue_count=1,cam_done_at=100,cam_frame_at=100;
    bool held=false;
#define locked() do {assert(!held);held=true;} while(0)
#define unlocked() do {assert(held);held=false;} while(0)
#define save() assert(!held)
#define load_identity()
#define poll_status()
#define poll_queue()
    for(int i=0;i<100;i++){
        cam.jpeg=malloc(cam.len=94104);
        cam.interval_ms=i%2 ? 1500 : 0;
        cam.seq=i+1;
        strcpy(cam.message,"old");
        c->value=1+i%2;
        switch(CMD_SELECT) {
#include "select.inc"
        }
        assert(!held && !cam.jpeg && !cam.len && !cam.message[0]);
        assert(cam.seq==i+1 && !cam_done_at && !cam_frame_at);
        assert(cam.state==(i%2 ? BAMBUDDY_CAM_LOADING : BAMBUDDY_CAM_IDLE));
        assert(!view.has_status && !queue_count && cfg.printer_id==c->value);
    }
    puts("PASS 100 remote printer changes with active and idle watches");
}
int main(void)
{
    remote_switch();
    app_jpeg_dec_reserve_camera_workspace();
    assert(CAMERA_WORKSPACE_BYTES==3134464);
    assert(decode(1921,1080)==ESP_ERR_NOT_SUPPORTED);
    assert(decode(1920,1081)==ESP_ERR_NOT_SUPPORTED);
    fail_input=true;
    assert(decode(1920,1080)==ESP_ERR_NO_MEM);
    fail_input=false;
    lv_obj_t home=0,camera=0;
    const bambu_lan_config_t rtsp={1};
    for(unsigned i=0;i<100;i++) {
        bambu_preview_open_remote(&home,500);
        assert(watching==500 && !pending.start);
        decoder_ready=true;
        snapshot=malloc(snapshot_capacity=98304);
        assert(decode(1680,1080)==ESP_OK);
        assert(decode(1920,1080)==ESP_OK);
        assert(decode(1280,720)==ESP_OK);
        assert(decode(1920,1080)==ESP_OK);
        size_t cap=0;
        assert(!panel_claim_surface(&cap));
        preview.descriptor.data=s_output;
        home=1;
        if(i%2) {
            bambu_preview_close(&home);
            assert(release_timer && !watching);
        }
        bambu_preview_open(&camera,&rtsp);
        assert(!home && !release_timer && !watching && pending.start);
        assert(live==1 && !s_output && !snapshot && !snapshot_capacity && !s_hw_ready);
        assert(panel_claim_surface(&cap)==s_camera_workspace && cap==3134464);
        assert(!panel_claim_surface(&cap));
        assert(decode(1920,1080)==ESP_ERR_INVALID_STATE);
        panel_return_surface();
    }
    bambu_preview_open_remote(&camera,250);
    assert(!pending.start && watching==250);
    bambu_preview_set_standby(true);
    assert(!watching && !preview.image && !release_timer);
    assert(large==1 && s_ready==400 && s_errors==1);
    hal_free_align(s_camera_workspace);
    assert(!live);
    puts("PASS 100 handoffs, 400 JPEG frames, one DMA allocation, recovery after input OOM");
}
