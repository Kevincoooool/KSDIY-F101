/* F101 Cedar JPEG hardware decode -> direct MB32 RGB565 preview sampling.
 * Avoid a full-resolution RGB surface and a large G2D command array on 16MB S3. */
#include "app_jpeg_dec.h"
#include "bb_rgb_slot.h"
#include "PicDecoder.h"
#include "bambu_jpeg_pixels.h"
#include "hal_mem.h"
#include "hal_cache.h"
#include "FreeRTOS.h"
#include "semphr.h"
#include "lvgl.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
size_t rgb_width,rgb_height;
static StaticSemaphore_t s_mutex_storage;
static SemaphoreHandle_t s_mutex;
static bool s_hw_ready,s_video_active;
static bool s_a1_rx, s_a1_pinned, s_remote_pinned;
static uint8_t *s_yuv, *s_input;
static uint8_t *s_camera_workspace;
uint8_t *bb_rgb_slot;
static bool native_rgb;
extern unsigned hd_active;

/* Cedar writes MB32 luma and 64-line-aligned chroma. Keep a 720p DMA
 * surface contiguous across page cache, Wi-Fi, TLS and font allocations. */
enum {
    CAMERA_WORKSPACE_BYTES = 2 * 1433600,
    /* F101 Cedar, 1280x720 progressive: 230 KiB per colocated motion
     * buffer. Round each slot to a page so reconnects cannot fragment it. */
    MV_BYTES = 235520,
    MV_STRIDE = (MV_BYTES+4095)&~4095,
    MV_COUNT = 3,
    /* These two DMA blocks must remain contiguous even after switching
     * between JPEG/TLS and RTSPS many times. Cedar asks for 0x20800
     * in H264MallocFrmBuffer on F101, in addition to the input VBV. */
    AUX_OFFSET = CAMERA_WORKSPACE_BYTES + MV_COUNT * MV_STRIDE,
    AUX_BYTES = 0x20800,
    VBV_OFFSET = AUX_OFFSET + ((AUX_BYTES+4095)&~4095),
    VBV_BYTES = 224 * 1024,
    /* One 720p Cedar allocation frequently fails after JPEG handoff. */
    EXTRA_OFFSET = VBV_OFFSET + VBV_BYTES,
    EXTRA_BYTES = 49152,
    VIDEO_RESERVE = 2*3084288 + 266240 + 135168 + 28672 + 16384,

    /* Alternative layout under the exclusive JPEG lease. The A1 preview
     * may be larger than the two 720p H.264 surfaces combined. Reuse the
     * idle MV/AUX/VBV region too. Do not grow the boot allocation. */
    JPEG_MAX_INPUT = 384 * 1024,
    JPEG_YUV_MAX = 1920 * 1088 * 3 / 2 + 1024,
    JPEG_RGB_BYTES = 480 * 270 * 2,
    JPEG_RGB_OFFSET = (JPEG_YUV_MAX + 4095) & ~4095,
    JPEG_INPUT_OFFSET = (JPEG_RGB_OFFSET + JPEG_RGB_BYTES + 4095) & ~4095,
    /* A1 shares the VE input with the displayed JPEG. The TLS worker
     * owns a second, disjoint slot. Larger remote JPEGs can borrow its
     * space only after the A1 worker has stopped and the UI detached. */
    A1_FRAME_BYTES = 256 * 1024,
    A1_RX_OFFSET = (JPEG_INPUT_OFFSET + A1_FRAME_BYTES + 1024 + 4095) & ~4095,
};
_Static_assert(A1_RX_OFFSET + A1_FRAME_BYTES <= VIDEO_RESERVE &&
               JPEG_INPUT_OFFSET + JPEG_MAX_INPUT + 1024 <= VIDEO_RESERVE,
               "JPEG camera layout exceeds VE reserve");

static uint8_t *jpeg_input_slot(void)
{
    return s_camera_workspace ? s_camera_workspace + JPEG_INPUT_OFFSET : NULL;
}
static uint16_t *jpeg_rgb_slot(void)
{
    return s_camera_workspace ? (uint16_t *)(s_camera_workspace + JPEG_RGB_OFFSET) : NULL;
}

void app_jpeg_dec_reserve_camera_workspace(void)
{
    if (s_camera_workspace) return;
    extern uint8_t __hd_assets[];
    s_camera_workspace=hal_malloc_align(VIDEO_RESERVE,4096);
    if (s_camera_workspace) bb_rgb_slot=__hd_assets;
    printf("[bambu jpeg] camera DMA reserve=%lu bytes\n",
           s_camera_workspace ? (unsigned long)VIDEO_RESERVE : 0UL);
}
static uint16_t *s_output;
static uint32_t s_width,s_height;
static size_t s_yuv_bytes,s_input_bytes,s_output_bytes;
static unsigned s_attempts,s_decoded,s_ready,s_errors;
static unsigned s_smaller_output;
/* Confirmed on this F101S3 board: convert_format=0 returns MB32.
 * The generic SDK output-format register comment alone is not a layout
 * contract; YV12 sampling scrambled motion and MB32 restored the picture. */
static volatile int s_layout=0;
void app_jpeg_dec_layout(int layout){if(layout>=0&&layout<=3)s_layout=layout;}
static bool jpeg_size(const uint8_t *b, size_t n, uint32_t *w, uint32_t *h, bool *software)
{
    if (!b || n < 4 || b[0] != 255 || b[1] != 216) return false;
    size_t pos = 2;
    while (pos + 3 < n) {
        if (b[pos++] != 255) return false;
        while (pos < n && b[pos] == 255) ++pos;
        if (pos >= n) return false;
        unsigned marker = b[pos++];
        if (marker == 0xda || marker == 0xd9) return false;
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) continue;
        if (pos + 2 > n) return false;
        size_t length = ((unsigned)b[pos] << 8) | b[pos + 1];
        if (length < 2 || length > n - pos) return false;
        if (marker == 0xc2) return false;
        if (marker == 0xc0) {
            if (length < 17 || b[pos+2]!=8 || b[pos+7]!=3 || (b[pos+9]!=0x22 && b[pos+9]!=0x21 && b[pos+9]!=0x11) || b[pos+12]!=0x11 || b[pos+15]!=0x11) return false;
            *software = b[pos+9]!=0x22;
            *h = ((unsigned)b[pos + 3] << 8) | b[pos + 4];
            *w = ((unsigned)b[pos + 5] << 8) | b[pos + 6];
            return *w && *h && *w <= 1920 && *h <= 1080;
        }
        pos += length;
    }
    return false;
}

static void drop_jpeg_dma(void)
{
    if (s_yuv && s_yuv != s_camera_workspace) hal_free_align(s_yuv);
    if (s_input && s_input != jpeg_input_slot()) hal_free_align(s_input);
    s_yuv = s_input = NULL;
    s_width = s_height = s_yuv_bytes = s_input_bytes = 0;
}

static void drop_decode_buffers(void)
{
    drop_jpeg_dma();
    if (s_output && s_output != jpeg_rgb_slot()) free(s_output);
    s_output = NULL;
    s_output_bytes = 0;
}
esp_err_t app_jpeg_dec_init(void)
{
    taskENTER_CRITICAL();
    if(!s_mutex)s_mutex=xSemaphoreCreateMutexStatic(&s_mutex_storage);
    taskEXIT_CRITICAL();
    return s_mutex?ESP_OK:ESP_ERR_NO_MEM;
}
/* Under the exclusive A1 lease the H264 reference bank is idle.
 * Fall back to the original disjoint 256 KiB slots on RAM-backed fonts. */
extern void *bb_font_scratch(void);
size_t bb_a1_frame_limit(void)
{
    return bb_font_scratch() ? JPEG_MAX_INPUT : A1_FRAME_BYTES;
}
uint8_t *bb_a1_claim_rx(size_t limit)
{
    if ((limit > A1_FRAME_BYTES && limit != bb_a1_frame_limit()) || !s_camera_workspace || app_jpeg_dec_init()!=ESP_OK)
        return NULL;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    uint8_t *rx = NULL;
    if (!s_video_active && !s_a1_rx && !s_remote_pinned) {
        s_a1_rx = true;
        rx = limit > A1_FRAME_BYTES ? bb_font_scratch() : s_camera_workspace + A1_RX_OFFSET;
    }
    xSemaphoreGive(s_mutex);
    return rx;
}

void bb_a1_release_rx(void)
{
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    s_a1_rx = false;
    xSemaphoreGive(s_mutex);
}

uint8_t *bb_a1_pin_snapshot(size_t limit)
{
    if ((limit > A1_FRAME_BYTES && limit != bb_a1_frame_limit()) || !s_mutex) return NULL;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    uint8_t *slot = NULL;
    if (s_a1_rx && !s_a1_pinned && !s_video_active) {
        s_a1_pinned = true;
        slot = jpeg_input_slot();
    }
    xSemaphoreGive(s_mutex);
    return slot;
}

/* Bambuddy publishes a complete JPEG under its own lock. Copy it
 * directly into the idle decoder input, never a second heap block. */
uint8_t *bb_remote_pin_snapshot(size_t limit)
{
    if (limit > JPEG_MAX_INPUT || !s_camera_workspace || app_jpeg_dec_init()!=ESP_OK)
        return NULL;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    uint8_t *slot = NULL;
    if (!s_video_active && !s_a1_rx && !s_a1_pinned && !s_remote_pinned) {
        s_remote_pinned = true;
        slot = jpeg_input_slot();
    }
    xSemaphoreGive(s_mutex);
    return slot;
}

void bb_remote_unpin_snapshot(void)
{
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    s_remote_pinned = false;
    xSemaphoreGive(s_mutex);
}

void bb_a1_unpin_snapshot(void)
{
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    s_a1_pinned = false;
    xSemaphoreGive(s_mutex);
}

/* A user-initiated photo needs an owned copy for the asynchronous writer. */
int bb_a1_can_save(size_t length)
{
    HeapStats_t heap;
    vPortGetHeapStats(&heap);
    return length <= A1_FRAME_BYTES &&
           heap.xAvailableHeapSpaceInBytes >= length + 128 * 1024 &&
           heap.xSizeOfLargestFreeBlockInBytes >= length + 1024;
}

esp_err_t app_jpeg_dec_deinit(void)
{
    if(!s_mutex)return ESP_OK;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    if(s_hw_ready){Pic_Deinit();Dec_Deinit();s_hw_ready=false;}
    drop_decode_buffers();xSemaphoreGive(s_mutex);return ESP_OK;
}
/* JPEG and H.264 share the same video engine. Never block LVGL on a whole stream. */
/* Borrow only from this decoder's task during its exclusive VE lease.
 * The first two 720p surfaces also serve as the normal JPEG workspace.
 * The last surface and access unit occupy separate ranges of font scratch. */
#include "task.h"
extern void *bb_font_scratch(void);
static TaskHandle_t video_owner;
static unsigned surface_mask,mv_mask,aux_mask;
static size_t surface_bytes;

static bool owns_camera(void)
{
    return video_owner && video_owner==xTaskGetCurrentTaskHandle();
}
/* Alternate layout for IDR snapshots. The first bank can fit a 1080p
 * reference. The second stops before the live AU and RTP input. */
static bool snapshot_mode;
/* R9: keep a page-aligned contiguous colMV slot in the existing IDR
 * bank. No extra static RAM, no live AU overlap, no aliasing two slots. */
enum { R9_MV_RESERVE = 512u * 1024u };
static struct { void *p; unsigned bytes; } blocks[24];
volatile unsigned bb_miss,bb_peak;
static unsigned live_blocks;
bool bb_snapshot_layout(bool enabled, bool native)
{
    if(!owns_camera() || surface_mask || aux_mask || mv_mask || live_blocks ||
       !s_camera_workspace || !bb_font_scratch()) return false;
    if (native && !enabled) return false;
    /* The previous picture can remain visible across an RTSP reconnect.
     * Keep the extended RGB range pinned until camera stop withdraws it. */
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    native_rgb=native;
    xSemaphoreGive(s_mutex);
    snapshot_mode=enabled;
    bb_miss=bb_peak=0;
    return true;
}
void bb_rgb_release(void)
{
    if (!s_mutex) return;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    native_rgb=false;
    xSemaphoreGive(s_mutex);
}

int bb_idr_only(void){return snapshot_mode && owns_camera();}
static void *snapshot_get(unsigned size)
{
    if(!size || size>VIDEO_RESERVE){bb_miss=size;return NULL;}
    unsigned need=(size+4095)&~4095u;
    unsigned slot=0;
    while(slot<24 && blocks[slot].p)++slot;
    if(slot==24)return NULL;
    for(int i=0;i<3;i++){
        /* Keep room for two 522240-byte motion buffers in font scratch;
         * VBV + 1080p MB32 + the third motion buffer fit in the main bank. */
        bool small=(need<=1433600 && size!=VBV_BYTES && size!=260*1024) != (i!=0);
        /* Place ordinary small allocations after the reserved first slot.
         * Try unreserved space first, then fall back to the full bank only
         * if this stream cannot use the fixed layout. */
        const bool table=hd_active && need==49152;
        if (hd_active) {
            /* Only the two MV slots share the tail of the font bank with the AU. */
            if (i) break;
            small=table || need==458752 || need==512000;
        } else if(i==2) small=true;
        uintptr_t begin=(uintptr_t)(small?bb_font_scratch():s_camera_workspace);
        uintptr_t end=begin+(small?1433600:VIDEO_RESERVE);
        if(!begin) continue;
        uintptr_t pos=(begin+4095)&~(uintptr_t)4095;
        /* Dual camera IDRs use two MV buffers. Pack them with the small
         * blocks in font scratch and keep the first DMA pages for RGB. */
        if (native_rgb) {
            /* HD uses at most 746x480 RGB565, even on the main lens.
             * 360448 + 356352 > 8 + 746*480*2. Keep the spare table
             * wholly below the motion vectors, outside every active frame. */
            if (table) {pos+=356352;end=pos+49152;}
            else if (small) pos+=409600;
        } else if (small && i!=2 && need<R9_MV_RESERVE) pos+=R9_MV_RESERVE;
        while(pos<=end && end-pos>=need){
            unsigned j;
            for(j=0;j<24;j++){
                uintptr_t addr=(uintptr_t)blocks[j].p;
                if(addr && pos<addr+blocks[j].bytes && pos+need>addr){
                    pos=addr+blocks[j].bytes;
                    break;
                }
            }
            if(j==24){
                blocks[slot].p=(void*)pos;blocks[slot].bytes=need;
                live_blocks+=need;
                if(live_blocks>bb_peak)bb_peak=live_blocks;
                return (void*)pos;
            }
        }
    }
    bb_miss=size;
    return NULL;
}
unsigned bb_reserved_video_bytes(void)
{
    if(!owns_camera() || surface_mask || !s_camera_workspace || !bb_font_scratch())return 0;
    return VIDEO_RESERVE+1433600-(native_rgb ? 409600 : 0);
}
void *bb_surface_get(unsigned size,int align)
{
    if(!owns_camera() || !s_camera_workspace || align!=4096)return NULL;
    if(snapshot_mode)return snapshot_get(size);
    if (size == EXTRA_BYTES) {
        if (aux_mask & 4u) return NULL;
        aux_mask |= 4u;
        return s_camera_workspace + EXTRA_OFFSET;
    }
    if(size==AUX_BYTES || size==VBV_BYTES){
        unsigned bit=size==AUX_BYTES?1u:2u;
        if(aux_mask&bit)return NULL;
        aux_mask|=bit;
        return s_camera_workspace+(bit==1?AUX_OFFSET:VBV_OFFSET);
    }
    if(size==MV_BYTES){
        for(unsigned i=0;i<MV_COUNT;i++){
            if(mv_mask&(1u<<i))continue;
            mv_mask|=1u<<i;
            return s_camera_workspace+CAMERA_WORKSPACE_BYTES+i*MV_STRIDE;
        }
        return NULL;
    }
    if(size!=1433600 && size!=368640)return NULL;
    if(!surface_mask)surface_bytes=size;
    if(size!=surface_bytes)return NULL;
    unsigned count=CAMERA_WORKSPACE_BYTES/size;
    for(unsigned i=0;i<=count;i++){
        if(surface_mask&(1u<<i))continue;
        void *area=i==count?bb_font_scratch():s_camera_workspace+i*size;
        if(!area)break;
        surface_mask|=1u<<i;
        return area;
    }
    return NULL;
}
int bb_surface_put(void *ptr)
{
    if(!ptr || !s_camera_workspace)return 0;
    if(snapshot_mode){
        if(!owns_camera())return 0;
        for(unsigned j=0;j<24;j++)if(blocks[j].p==ptr){
            live_blocks-=blocks[j].bytes;
            blocks[j].p=NULL;
            return 1;
        }
        return 0;
    }
    if (ptr == s_camera_workspace + EXTRA_OFFSET) {
        if (!(aux_mask & 4u)) return 0;
        aux_mask &= ~4u;
        return 1;
    }
    if(ptr==s_camera_workspace+AUX_OFFSET || ptr==s_camera_workspace+VBV_OFFSET){
        aux_mask &= ~(ptr==s_camera_workspace+AUX_OFFSET?1u:2u);
        return 1;
    }
    for(unsigned i=0;i<MV_COUNT;i++){
        if(ptr==s_camera_workspace+CAMERA_WORKSPACE_BYTES+i*MV_STRIDE){
            mv_mask&=~(1u<<i);
            return 1;
        }
    }
    if(!surface_bytes)return 0;
    unsigned count=CAMERA_WORKSPACE_BYTES/surface_bytes;
    for(unsigned i=0;i<=count;i++){
        if(ptr==(i==count?bb_font_scratch():s_camera_workspace+i*surface_bytes)){
            surface_mask&=~(1u<<i);
            return 1;
        }
    }
    return 0;
}

bool bb_claim_video(void)
{
    if (app_jpeg_dec_init()!=ESP_OK) return false;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    /* LVGL must detach the last preview and deinit JPEG before its RGB
     * slot can be reused as H.264 scratch, even for an implicit profile. */
    if (s_video_active || s_a1_rx || s_a1_pinned || s_remote_pinned || (s_output && s_output == jpeg_rgb_slot())) {
        xSemaphoreGive(s_mutex);
        return false;
    }
    s_video_active=true;
    if (s_hw_ready) {Pic_Deinit(); Dec_Deinit();s_hw_ready=false;}
    drop_jpeg_dma();
    video_owner=xTaskGetCurrentTaskHandle();
    /* s_output can still be owned by a previous LVGL image. */
    xSemaphoreGive(s_mutex);
    return true;
}
void bb_release_video(void)
{
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    if(surface_mask || mv_mask || aux_mask)printf("[X2D] outstanding buffers %u/%u/%u\n",surface_mask,mv_mask,aux_mask);
    if(!live_blocks)snapshot_mode=false;
    video_owner=NULL;
    s_video_active=false;
    xSemaphoreGive(s_mutex);
}
void app_jpeg_dec_debug_status(void)
{
    printf("[bambu jpeg] attempts=%u decoded=%u ready=%u errors=%u source=%lux%lu output=%lux%lu workspace=%lu hardware=%u layout=%d smaller=%u\n",
        s_attempts,s_decoded,s_ready,s_errors,(unsigned long)s_width,(unsigned long)s_height,
        (unsigned long)rgb_width,(unsigned long)rgb_height,
        (unsigned long)(s_yuv_bytes+s_input_bytes+s_output_bytes),s_hw_ready,s_layout,s_smaller_output);
}
static bool ensure_rgb_output(size_t needed)
{
    if (needed <= s_output_bytes) return true;
    if (!s_output && s_camera_workspace && needed <= JPEG_RGB_BYTES) {
        s_output = jpeg_rgb_slot();
        s_output_bytes = JPEG_RGB_BYTES;
        return true;
    }
    /* Larger consumers (e.g. the boot animation) may need a heap surface. */
    uint16_t *next = realloc(s_output == jpeg_rgb_slot() ? NULL : s_output, needed);
    if (!next) return false;
    s_output = next;
    s_output_bytes = needed;
    return true;
}

#if defined(CONFIG_APP_BAMBU_PANEL)
extern bool bb_decode_subsampled(const uint8_t *,size_t,void *,uint16_t *,
                                  unsigned,unsigned,unsigned,unsigned);
#endif
esp_err_t app_jpeg_dec_process_to(const uint8_t *input,size_t len,uint32_t max_w,uint32_t max_h,
                                  uint8_t **out,uint32_t *out_w,uint32_t *out_h)
{
    if(!out||!out_w||!out_h||!max_w||!max_h||len>JPEG_MAX_INPUT)return ESP_ERR_INVALID_ARG;
    *out=NULL;uint32_t w,h;bool software=false;if(!jpeg_size(input,len,&w,&h,&software))return ESP_ERR_NOT_SUPPORTED;
    if(app_jpeg_dec_init()!=ESP_OK)return ESP_ERR_NO_MEM;
    xSemaphoreTake(s_mutex,portMAX_DELAY);
    if (s_video_active || native_rgb || (s_a1_rx && len > bb_a1_frame_limit()) ||
        (s_remote_pinned && input != jpeg_input_slot()) ||
        (s_a1_pinned && (!s_a1_rx || input != jpeg_input_slot()))) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_attempts++;
    esp_err_t error=ESP_FAIL;
    const char *stage = "engine";
    if (software) {
        error=ESP_ERR_NOT_SUPPORTED;
#if defined(CONFIG_APP_BAMBU_PANEL)
        /* RGB staging in idle YUV storage, never publish a partial decode. */
        if(!s_camera_workspace || max_w>480 || max_h>270) goto done;
        uint32_t dw=w,dh=h;
        if(dw>max_w){dh=(uint64_t)dh*max_w/dw;dw=max_w;}
        if(dh>max_h){dw=(uint64_t)dw*max_h/dh;dh=max_h;}
        if(!dw || !dh) goto done;
        stage="JPEG sampling";
        uint16_t *tmp=(uint16_t *)(s_camera_workspace+16384);
        if(!bb_decode_subsampled(input,len,s_camera_workspace,tmp,w,h,dw,dh)) goto done;
        if(!ensure_rgb_output(dw*dh*2)){error=ESP_ERR_NO_MEM;goto done;}
        memcpy(s_output,tmp,dw*dh*2);
        *out=(uint8_t*)s_output;*out_w=dw;*out_h=dh;rgb_width=dw;rgb_height=dh;
        s_decoded++;s_ready++;error=ESP_OK;
#endif
        goto done;
    }
    if(!s_hw_ready){
        if(Dec_init()!=0){Dec_Deinit();error=ESP_ERR_NO_MEM;goto done;}
        if(Pic_Init()!=0){Pic_Deinit();Dec_Deinit();goto done;}
        s_hw_ready=true;
    }
    uint32_t aw=(w+31)&~31u,ah=(h+31)&~31u;
    size_t ysize=(size_t)aw*ah;
    /* Chroma tiles are 32 rows high, i.e. 64 source luma rows. */
    size_t bytes=ysize+(size_t)aw*((h+63)&~63u)/2+1024;
    if (aw != s_width || ah != s_height) {
        stage = "YUV";
        if (s_yuv && s_yuv != s_camera_workspace) hal_free_align(s_yuv);
        s_yuv = s_camera_workspace && bytes <= JPEG_RGB_OFFSET ?
                s_camera_workspace : hal_malloc_align(bytes, 4096);
        s_yuv_bytes = 0;
        s_width = s_height = 0;
        if (!s_yuv) {
            error = ESP_ERR_NO_MEM;
            goto done;
        }
        s_yuv_bytes = bytes;
        s_width = aw;
        s_height = ah;
    }
    stage = "input";
    size_t vbv=(len+2047)&~1023u;
    if(vbv>s_input_bytes){
        if (s_input && s_input != jpeg_input_slot()) hal_free_align(s_input);
        s_input = s_camera_workspace ? jpeg_input_slot() : hal_malloc_align(vbv, 1024);
        s_input_bytes = 0;
        if (!s_input) {error=ESP_ERR_NO_MEM;goto done;}
        s_input_bytes = s_camera_workspace ? JPEG_MAX_INPUT + 1024 : vbv;
    }
    if (s_input != input) memcpy(s_input,input,len);
    memset(s_input+len,0,vbv-len);
    /* Eliminate dirty CPU cache lines before VE owns the output surface. */
    hal_dcache_clean_invalidate((unsigned long)s_yuv,s_yuv_bytes);
    JpegDecCdx info={.jpegData=s_input,.jpegData_len=len,.pic_width=w,.pic_height=h,
        .yuv_buf=(unsigned long)s_yuv,.y_buf=(unsigned long)s_yuv,
        .u_buf=(unsigned long)s_yuv+ysize,.v_buf=(unsigned long)s_yuv+ysize+ysize/4,
        .yuv_buf_size=bytes,.convert_format=0};
    stage = "decode";
    if(Jpeg_Decode(&info)!=0)goto done;
    s_decoded++;hal_dcache_invalidate((unsigned long)s_yuv,s_yuv_bytes);
    uint32_t dw=w,dh=h;
    if(dw>max_w){dh=(uint64_t)dh*max_w/dw;dw=max_w;}
    if(dh>max_h){dw=(uint64_t)dw*max_h/dh;dh=max_h;}
    if(!dw)dw=1;
    if(!dh)dh=1;
    stage = "RGB565";
    if (!ensure_rgb_output((size_t)dw * dh * 2)) {
        /* Preserve the camera feed if FTP or the current page is using the heap. */
        if (dw < 4 || dh < 4) { error = ESP_ERR_NO_MEM; goto done; }
        dw = dw * 3 / 4;
        dh = dh * 3 / 4;
        if (!ensure_rgb_output((size_t)dw * dh * 2)) {
            error = ESP_ERR_NO_MEM;
            goto done;
        }
        ++s_smaller_output;
    }
    jpeg_preview_scale(s_output,dw,dh,s_yuv,aw,ah,w,h,s_layout);
    *out=(uint8_t*)s_output;*out_w=dw;*out_h=dh;rgb_width=dw;rgb_height=dh;
    s_ready++;error=ESP_OK;
    if(s_ready==1)printf("[bambu jpeg] hardware initialized, first frame %lux%lu -> %lux%lu, workspace=%lu\n",
        (unsigned long)w,(unsigned long)h,(unsigned long)dw,(unsigned long)dh,
        (unsigned long)(s_yuv_bytes+s_input_bytes+s_output_bytes));
done:
    if (error != ESP_OK) {
        ++s_errors;
        if (s_errors == 1 || s_errors % 32 == 0) {
            HeapStats_t heap;
            vPortGetHeapStats(&heap);
            printf("[bambu jpeg] frame failed at %s rc=%d input=%lux%lu len=%lu errors=%u heap=%lu largest=%lu\n",
                   stage, error, (unsigned long)w, (unsigned long)h, (unsigned long)len, s_errors,
                   (unsigned long)heap.xAvailableHeapSpaceInBytes,
                   (unsigned long)heap.xSizeOfLargestFreeBlockInBytes);
        }
    }
    xSemaphoreGive(s_mutex);return error;
}
esp_err_t app_jpeg_dec_process(const uint8_t *input,size_t len,uint8_t **out)
{
    uint32_t w,h;lv_display_t *d=lv_display_get_default();
    return app_jpeg_dec_process_to(input,len,d?lv_display_get_horizontal_resolution(d):800,
                                    d?lv_display_get_vertical_resolution(d):480,out,&w,&h);
}

int bb_pool_contains(void *p)
{
    return (uintptr_t)p-(uintptr_t)s_camera_workspace<VIDEO_RESERVE ||
           (uintptr_t)p-(uintptr_t)bb_font_scratch()<1433600;
}
