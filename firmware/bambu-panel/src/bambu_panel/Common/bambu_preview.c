#include "bambu_preview.h"

#include "app_jpeg_dec.h"
#include "bambu_cloud.h"
#include "bambu_profile.h"
#include "bambuddy.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    lv_obj_t *image;
    lv_image_dsc_t descriptor;
    bambu_lan_config_t config;
    uint32_t sequence;
    size_t jpeg_length;
    bool explicit_config;
    uint32_t token;
    const char *waiting_camera;
    uint32_t camera_poll, attempt;
    int lens;
    bool out_of_memory;
    uint32_t last_live_tick;
    int target;
    uint32_t last_render;
    bool received;
    unsigned remote_ms;     /* nonzero: frames come from Bambuddy snapshots at this pace */
} preview_t;

typedef struct {
    uint32_t generation;
    int lens;
    bambu_lan_config_t config;
    bool start;
    bool explicit_config;
} preview_request_t;

static preview_t preview;
static TaskHandle_t worker_handle;
static uint32_t submitted, drawn_sequence;
static volatile uint32_t drawn, last_decode_ms, presses, max_gap_ms;
static uint32_t last_poll;
static bool was_pressed;

/* Count only new frames that reached the Job image draw callback. */
void r7_preview_draw(lv_event_t *e)
{
    if (preview.image == lv_event_get_target(e) && preview.descriptor.data &&
        submitted != drawn_sequence) {
        drawn_sequence=submitted;
        drawn++;
    }
}

bool r7_touch_busy(void)
{
    uint32_t now=lv_tick_get();
    uint32_t elapsed=now-last_poll;
    if (last_poll && elapsed>max_gap_ms) max_gap_ms=elapsed;
    last_poll=now;
    bool pressed=false;
    for (lv_indev_t *d=lv_indev_get_next(NULL); d; d=lv_indev_get_next(d))
        if (lv_indev_get_type(d)==LV_INDEV_TYPE_POINTER &&
            lv_indev_get_state(d)==LV_INDEV_STATE_PRESSED) pressed=true;
    if (pressed && !was_pressed) presses++;
    was_pressed=pressed;
    return pressed;
}

void r7_preview_resume(void)
{
    last_poll=max_gap_ms=0;
    was_pressed=false;
}

void r7_preview_stats(void)
{
    printf("[R7] drawn=%u decode_ms=%u presses=%u poll_max_ms=%u\n",
           (unsigned)drawn,(unsigned)last_decode_ms,(unsigned)presses,(unsigned)max_gap_ms);
}
static TaskHandle_t worker_handle;
static preview_request_t pending;
static uint32_t completed;
static bool stream_started;
#include "../port/bb_rgb_slot.h"

void bb_rgb_prepare(unsigned w, unsigned h)
{
    lv_image_dsc_t *d=&preview.descriptor;
    if (d->data != bb_rgb_slot+8 || (d->header.w==w && d->header.h==h)) return;
    /* The next UI tick binds the new stride. A redraw in between must
     * never interpret the new rows with the previous lens geometry. */
    lv_image_set_src(preview.image,NULL);
    lv_image_cache_drop(d);
    lv_image_header_cache_drop(d);
    d->data=NULL;
}

static bool stream_rtsp;
static bool stream_a1;
static bool snapshot_pinned;
static bool decoder_ready;
static bool standby_active;
static uint8_t *snapshot;
static size_t snapshot_capacity;
static lv_timer_t *release_timer;

enum { PREVIEW_HANDOFF_MS = 2200 };

static bool camera_config_equal(const bambu_lan_config_t *a, const bambu_lan_config_t *b)
{
    return a->model == b->model && a->verify_printer == b->verify_printer &&
           !strcmp(a->printer_ip, b->printer_ip) && !strcmp(a->serial, b->serial) &&
           !strcmp(a->access_code, b->access_code);
}

static void preview_worker(void *arg)
{
    (void)arg;
    bambu_lan_config_t active = {0};
    bool have_active = false;
    int active_lens=-1;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        taskENTER_CRITICAL();
        preview_request_t request = pending;
        const bool handled = completed == request.generation;
        memset(&pending.config, 0, sizeof(pending.config));
        taskEXIT_CRITICAL();
        if (handled) continue;

        bool started = false;
        if (request.start) {
            bambu_lan_config_t *cfg = &request.config;
            if (!request.explicit_config && !bambu_cloud_copy_media(cfg)) {
                bambu_profile_load(cfg);
            }
            if (cfg->printer_ip[0] && cfg->access_code[0] &&
                (bambu_model_camera_rtsp(cfg->model) || bambu_model_camera_tcp_jpeg(cfg->model))) {
                bambu_cam_state_t state = BAMBU_CAM_STOPPED;
                if (have_active && active_lens==request.lens && camera_config_equal(&active, cfg))
                    bambu_camera_get_status(&state, NULL, 0);
                started = state != BAMBU_CAM_STOPPED || bambu_camera_start(cfg) == ESP_OK;
                if (started) { active = *cfg; active_lens=request.lens; }
            } else {
                bambu_camera_stop();
                /* Populate the existing unsupported/error status for the new page. */
                (void)bambu_camera_start(cfg);
            }
        } else {
            bambu_camera_stop();
        }
        bool a1 = started && (active.model == BAMBU_MODEL_A1 || active.model == BAMBU_MODEL_A1_MINI);
        have_active = started;
        if (!have_active) memset(&active, 0, sizeof(active));
        memset(&request.config, 0, sizeof(request.config));
        taskENTER_CRITICAL();
        completed = request.generation;
        stream_started = started;
        stream_a1 = a1;
        stream_rtsp = started && bambu_model_camera_rtsp(active.model);
        taskEXIT_CRITICAL();
    }
}

static uint32_t queue_operation(bool start)
{
    if (!worker_handle &&
        xTaskCreate(preview_worker, "bambu_preview", 6144, NULL, 3,
                    &worker_handle) != pdPASS) return 0;

    taskENTER_CRITICAL();
    /* Zero represents a request that could not be started. */
    if (++pending.generation == 0) ++pending.generation;
    uint32_t token = pending.generation;
    pending.start = start;
    pending.lens = preview.lens;
    pending.explicit_config = start && preview.explicit_config;
    pending.config = preview.config;
    taskEXIT_CRITICAL();

    xTaskNotifyGive(worker_handle);
    return token;
}

/* Count distinct LVGL image draws and intervening pan returns, not
 * unrelated UI refreshes. These counters do not measure LCD scan-out. */
extern uint32_t sunxifb_mihome_pan_count(void);
volatile unsigned bb_bound,bb_drawn,bb_flips,bb_sample,bb_lit,bb_pixel,bb_stride;
static void preview_drawn(lv_event_t *e)
{
    static unsigned previous,prior_pan;
    if(lv_event_get_target_obj(e)!=preview.image || previous==bb_bound)return;
    unsigned pan=sunxifb_mihome_pan_count();
    if(bb_drawn && pan!=prior_pan)bb_flips++;
    /* Sparse content samples distinguish drawn black or frozen frames
     * from changing pixels without retaining pictures or writing NOR. */
    unsigned hash=2166136261u,lit=0;
    const uint8_t *data=preview.descriptor.data;
    if(data)for(unsigned i=0;i+1<preview.descriptor.data_size;i+=226){
        unsigned rgb=data[i] | (data[i+1]<<8);
        hash=(hash^rgb)*16777619u;
        if(rgb&0xe71c)lit++;
    }
    if(data){
        const lv_image_header_t *hdr=&preview.descriptor.header;
        unsigned off=(hdr->h/4)*hdr->stride+(hdr->w/4)*2;
        if(off+1<preview.descriptor.data_size)bb_pixel=data[off]|(data[off+1]<<8);
        bb_stride=hdr->stride;
    }
    bb_sample=hash;bb_lit=lit;
    previous=bb_bound;prior_pan=pan;__atomic_add_fetch(&bb_drawn,1,__ATOMIC_RELEASE);
}
static void release_image(void)
{
    if (!preview.image) return;

    lv_obj_remove_event_cb(preview.image,preview_drawn);
    if (preview.remote_ms) bambuddy_camera_watch(0);
    lv_obj_add_flag(preview.image, LV_OBJ_FLAG_HIDDEN);
    if (preview.descriptor.data) {
        lv_image_set_src(preview.image, NULL);
        lv_image_cache_drop(&preview.descriptor);
        lv_image_header_cache_drop(&preview.descriptor);
    }
    /* Unbind LVGL before returning to heap-backed JPEG snapshots. */
    if (snapshot == bb_rgb_slot) {
        snapshot = NULL;
        snapshot_capacity = 0;
    }
    if (snapshot_pinned) {
        snapshot = NULL;
        snapshot_capacity = 0;
        snapshot_pinned = false;
        if (preview.remote_ms) bb_remote_unpin_snapshot();
        else bb_a1_unpin_snapshot();
    }
    memset(&preview, 0, sizeof(preview));
}

static void release_buffers(lv_timer_t *timer)
{
    if (timer) lv_timer_delete(timer);
    release_timer = NULL;
    queue_operation(false);

    if (decoder_ready) app_jpeg_dec_deinit();
    decoder_ready = false;
    free(snapshot);
    snapshot = NULL;
    snapshot_capacity = 0;
}

void bambu_preview_set_standby(bool standby)
{
    if (standby_active == standby) return;
    standby_active = standby;
    if (standby && (preview.image || release_timer)) {
        release_image();
        release_buffers(release_timer);
    }
}

static bool same_config(const bambu_lan_config_t *config)
{
    if (!config) return !preview.explicit_config;
    return preview.explicit_config && camera_config_equal(&preview.config, config);
}

bool bambu_preview_holds_p2s(lv_obj_t *image)
{
    if (!image || image != preview.image || !preview.explicit_config ||
        preview.config.model != BAMBU_MODEL_P2S || !preview.descriptor.data) return false;
    bambu_cam_state_t state = BAMBU_CAM_STOPPED;
    bambu_camera_get_status(&state, NULL, 0);
    if (state == BAMBU_CAM_STREAMING) {
        preview.last_live_tick = lv_tick_get();
        return true;
    }
    /* A transient error is retried by the existing worker. Scheduling a delayed
     * close here would also kill its newly recovered connection. Bound retries
     * while the detail view is hidden, without extending the window on errors. */
    return (state == BAMBU_CAM_CONNECTING || state == BAMBU_CAM_ERROR) &&
           lv_tick_elaps(preview.last_live_tick) < 10000;
}

bool bambu_preview_matches(lv_obj_t *image, const bambu_lan_config_t *config)
{
    return image && image == preview.image && config && same_config(config);
}

void bambu_preview_open(lv_obj_t *image, const bambu_lan_config_t *config)
{
    if(standby_active || !image)return;
    bool same=preview.image==image && !preview.remote_ms && same_config(config);
    if(same && lv_tick_elaps(preview.camera_poll)<300)return;
    bb_liveview_t cam={0};
    if(config){
        bool local=bambu_service_liveview(config->serial,&cam);
        if(!local || (!cam.count && !cam.ready && !cam.have_current))
            bambu_cloud_liveview(config->serial,&cam);
    }
    const char *wait=bb_camera_wait(&cam);
    int lens=cam.have_current && cam.count>=2?cam.current:-1;
    /* MQTT lens confirmation can race the in-band SPS change. */
    if(same && config && bambu_model_supports_birdseye(config->model) && !wait && !preview.waiting_camera)
        preview.lens=lens;
    if(same && preview.lens==lens && !!preview.waiting_camera==!!wait){
        preview.camera_poll=lv_tick_get();
        preview.waiting_camera=wait;
        /* Allocation or task creation failed before a retry worker existed. */
        if(!wait && lv_tick_elaps(preview.attempt)>=6000){
            taskENTER_CRITICAL();
            bool retry=!preview.token || (completed==preview.token && !stream_started);
            taskEXIT_CRITICAL();
            if(retry){
                preview.attempt=lv_tick_get();
                preview.token=queue_operation(true);
            }
        }
        return;
    }

    if (release_timer) {
        lv_timer_delete(release_timer);
        release_timer = NULL;
    }
    release_image();
    preview.image = image;
    lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(image,preview_drawn,LV_EVENT_DRAW_MAIN_END,NULL);
    /* A switch unbinds the image before releasing JPEG's display buffer.
     * The stream worker will drain the old socket before claiming the VE. */
    if((!config || bambu_model_camera_rtsp(config->model)) && decoder_ready){
        app_jpeg_dec_deinit();
        decoder_ready=false;
    }
    /* Do not keep a previous X2D/remote heap copy while opening A1 TLS. */
    if (config && (config->model == BAMBU_MODEL_A1 || config->model == BAMBU_MODEL_A1_MINI)) {
        free(snapshot);
        snapshot = NULL;
        snapshot_capacity = 0;
    }
    preview.explicit_config = config != NULL;
    if (config) preview.config = *config;
    preview.camera_poll=preview.attempt=lv_tick_get();
    preview.lens=lens;
    preview.waiting_camera=wait;
    if(wait){
        if(worker_handle)queue_operation(false);
    }else preview.token=queue_operation(true);
}

void bambu_preview_open_remote(lv_obj_t *image, unsigned interval_ms)
{
    bambu_preview_open_target(image,interval_ms,-1);
}

bool bambu_preview_stalled(lv_obj_t *image, int target)
{
    return preview.image == image && preview.remote_ms && preview.target == target &&
           lv_tick_elaps(preview.last_render) > (preview.received ? 6500u : 10000u);
}

void bambu_preview_open_target(lv_obj_t *image, unsigned interval_ms, int target)
{
    if (standby_active || !image || !interval_ms) return;
    if (preview.image == image && preview.remote_ms && preview.target == target) {
        preview.remote_ms = interval_ms;
        return;
    }
    if (release_timer) {
        lv_timer_delete(release_timer);
        release_timer = NULL;
    }
    release_image();
    preview.image = image;
    lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    preview.received = false;
    preview.target = target;
    preview.last_render = lv_tick_get();
    preview.remote_ms = interval_ms;
    /* A LAN stream left over from the previous page has no printer to talk to now. */
    /* Supersede even a pending LAN start before borrowing VE memory. */
    if (worker_handle) queue_operation(false);
    free(snapshot);
    snapshot = NULL;
    snapshot_capacity = 0;
    bambuddy_camera_target(interval_ms,target);
}

void bambu_preview_release_idle(void)
{
    if (!preview.image && release_timer) release_buffers(release_timer);
}

void bambu_preview_close(lv_obj_t *image)
{
    if (!image || image != preview.image) return;

    release_image();
    /* Keep TLS and buffers across a quick switch between camera and Home. */
    release_timer = lv_timer_create(release_buffers, PREVIEW_HANDOFF_MS, NULL);
    if (!release_timer) release_buffers(NULL);
}

typedef bool (*frame_reader_t)(uint8_t *jpeg, size_t capacity, size_t *len, uint32_t *seq);

static void read_frame(frame_reader_t reader, size_t limit)
{
    size_t length = 0;
    if (!reader(snapshot, snapshot_capacity, &length, &preview.sequence)) {
        if (length <= snapshot_capacity || length > limit || snapshot_pinned || snapshot == bb_rgb_slot) return;

        const size_t step = 8192;
        size_t wanted = ((length + step - 1) / step) * step;
        if (wanted > limit) wanted = limit;
        /* A live RGB5 descriptor points into snapshot. Do not move it on
         * a failed second read. Detach it on a successful replacement. */
        bool bound = snapshot && preview.descriptor.data == snapshot + 8;
        uint8_t *larger = realloc(bound ? NULL : snapshot, wanted);
        /* A previous printer's snapshot can block growth in a fragmented
         * heap. Only discard it when it is not bound as a live RGB5 frame. */
        if (!larger && snapshot && !bound) {
            preview.jpeg_length = 0;
            free(snapshot);
            snapshot = NULL;
            snapshot_capacity = 0;
            larger = malloc(wanted);
        }
        if (!larger) {
            if (!preview.out_of_memory)
                printf("[bambu jpeg] snapshot allocation failed bytes=%lu\n", (unsigned long)wanted);
            preview.out_of_memory = true;
            return;
        }
        if (bound) {
            if (!reader(larger, wanted, &length, &preview.sequence)) {
                free(larger);
                return;
            }
            lv_image_set_src(preview.image, NULL);
            lv_image_cache_drop(&preview.descriptor);
            lv_image_header_cache_drop(&preview.descriptor);
            preview.descriptor.data = NULL;
            free(snapshot);
        }
        snapshot = larger;
        snapshot_capacity = wanted;
        if (!bound && !reader(snapshot, snapshot_capacity, &length, &preview.sequence)) return;
    }
    preview.jpeg_length = 0;
    if (reader==bambu_camera_read_frame && length>=8 && !memcmp(snapshot,"RGB5",4)) {
        unsigned w=snapshot[4]+256u*snapshot[5],h=snapshot[6]+256u*snapshot[7];
        if (!w || !h || w>BB_RGB_W || h>BB_RGB_H || length!=8+2*w*h) return;
        lv_image_dsc_t *d=&preview.descriptor;
        lv_image_cache_drop(d);
        lv_image_header_cache_drop(d);
        d->header.magic=LV_IMAGE_HEADER_MAGIC;
        d->header.cf=LV_COLOR_FORMAT_RGB565;
        d->header.w=w; d->header.h=h; d->header.stride=w*2;
        preview.out_of_memory=false;
        d->data=snapshot+8;
        ++bb_bound;
        d->data_size=length-8;
        if(snapshot==bb_rgb_slot && bambu_model_supports_birdseye(preview.config.model)){
            /* Both rotated pages must pick up the complete new camera canvas. */
            extern void sunxifb_canvas_changed(const lv_area_t *) __attribute__((weak));
            if(sunxifb_canvas_changed)sunxifb_canvas_changed(NULL);
        }
        lv_image_set_src(preview.image,d);
        lv_obj_invalidate(preview.image);
        return;
    }
    if (!decoder_ready) {
        if (app_jpeg_dec_init() != ESP_OK) return;
        decoder_ready = true;
    }

    uint8_t *rgb = NULL;
    uint32_t width = 0;
    uint32_t height = 0;
    bool remote = reader == bambuddy_camera_read_frame;
    esp_err_t result = app_jpeg_dec_process_to(snapshot, length, remote ? 320 : 480, remote ? 180 : 270, &rgb,
                                              &width, &height);
    preview.out_of_memory = result == ESP_ERR_NO_MEM;
    if (result != ESP_OK || !rgb) return;

    lv_image_dsc_t *d = &preview.descriptor;
    lv_image_cache_drop(d);
    lv_image_header_cache_drop(d);
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_RGB565;
    d->header.w = (uint16_t)width;
    d->header.h = (uint16_t)height;
    d->header.stride = width * 2;
    d->data = rgb;
    d->data_size = width * height * 2;
    ++bb_bound;
    preview.jpeg_length = length;
    lv_image_set_src(preview.image, d);
    lv_obj_invalidate(preview.image);
}

esp_err_t bambu_preview_copy_displayed_jpeg(lv_obj_t *image, uint8_t **jpeg,
                                            size_t *length, uint32_t *sequence)
{
    if (!jpeg || !length || !sequence) return ESP_ERR_INVALID_ARG;
    *jpeg = NULL;
    *length = 0;
    *sequence = 0;
    if (!image || image != preview.image || lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN) ||
        !preview.jpeg_length) return ESP_ERR_INVALID_STATE;

    if (snapshot_pinned && !bb_a1_can_save(preview.jpeg_length)) return ESP_ERR_NO_MEM;
    uint8_t *copy = malloc(preview.jpeg_length);
    if (!copy) return ESP_ERR_NO_MEM;
    memcpy(copy, snapshot, preview.jpeg_length);
    *jpeg = copy;
    *length = preview.jpeg_length;
    *sequence = preview.sequence;
    return ESP_OK;
}

/* Bambuddy snapshots: a stale frame stays up after a failed refresh, with the reason. */
static bool update_remote(lv_obj_t *image, bambu_cam_state_t *state,
                          char *message, size_t message_size)
{
    bambuddy_camera_target(preview.remote_ms,preview.target);   /* renews the lease */
    char why[64];
    const bambuddy_cam_t remote = bambuddy_camera_status(why, sizeof(why));
    if (remote == BAMBUDDY_CAM_LIVE) {
        if (!snapshot && !preview.descriptor.data) {
            snapshot = bb_remote_pin_snapshot(BAMBUDDY_CAMERA_MAX);
            snapshot_pinned = snapshot != NULL;
            snapshot_capacity = snapshot ? BAMBUDDY_CAMERA_MAX : 0;
        }
        unsigned previous=bb_bound;
        uint32_t started=lv_tick_get();
        read_frame(bambuddy_camera_read_frame, BAMBUDDY_CAMERA_MAX);
        if (previous != bb_bound) {
            last_decode_ms=lv_tick_elaps(started);
            preview.received=true;
            preview.last_render=lv_tick_get();
            submitted++;
        }
    }
    const bool visible = remote == BAMBUDDY_CAM_LIVE && preview.descriptor.data;
    *state = visible ? BAMBU_CAM_STREAMING :
             remote == BAMBUDDY_CAM_ERROR ? BAMBU_CAM_ERROR : BAMBU_CAM_CONNECTING;
    strlcpy(message, why[0] ? why : visible ? "" :
                     preview.out_of_memory ? "相机内存不足" : "正在获取远程画面…", message_size);
    if (visible != !lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(image, LV_OBJ_FLAG_HIDDEN, !visible);
    }
    return visible;
}

bool bambu_preview_update(lv_obj_t *image, bambu_cam_state_t *state,
                          char *message, size_t message_size)
{
    *state = BAMBU_CAM_STOPPED;
    strlcpy(message, "未开启", message_size);
    if (!image || image != preview.image) return false;
    if (preview.remote_ms) return update_remote(image, state, message, message_size);
    if(preview.waiting_camera){
        *state=BAMBU_CAM_CONNECTING;
        strlcpy(message,preview.waiting_camera,message_size);
        return false;
    }

    taskENTER_CRITICAL();
    const bool waiting = preview.token && completed != preview.token;
    const bool started = preview.token && stream_started;
    const bool a1 = stream_a1;
    const bool rtsp = stream_rtsp;
    taskEXIT_CRITICAL();
    if (waiting) {
        *state = BAMBU_CAM_CONNECTING;
        strlcpy(message, "正在连接摄像头…", message_size);
        return false;
    }

    bambu_camera_get_status(state, message, message_size);
    if (!started && *state != BAMBU_CAM_UNSUPPORTED && *state != BAMBU_CAM_ERROR) {
        *state = BAMBU_CAM_ERROR;
        strlcpy(message, "摄像头连接失败", message_size);
    }
    if (started && *state == BAMBU_CAM_STREAMING) {
        if (rtsp && snapshot != bb_rgb_slot) {
            if (snapshot_pinned || preview.descriptor.data) return false;
            free(snapshot);
            snapshot = bb_rgb_slot;
            snapshot_capacity = BB_RGB_BYTES;
        }
        if (a1 && !snapshot_pinned) {
            free(snapshot);
            snapshot = bb_a1_pin_snapshot(bb_a1_frame_limit());
            snapshot_pinned = snapshot != NULL;
            snapshot_capacity = snapshot_pinned ? bb_a1_frame_limit() : 0;
            preview.out_of_memory = !snapshot_pinned;
        }
        if (!a1 || snapshot_pinned)
            read_frame(bambu_camera_read_frame, a1?bb_a1_frame_limit():CONFIG_BAMBU_CAMERA_FRAME_MAX);
    }

    bool visible = *state == BAMBU_CAM_STREAMING && preview.descriptor.data;
    if (visible) preview.last_live_tick = lv_tick_get();
    /* The LVGL snapshot outlives the decoder, but never a profile change. */
    if(started && preview.descriptor.data &&
       (*state==BAMBU_CAM_CONNECTING || *state==BAMBU_CAM_ERROR)){
        visible=true;
        if(*state==BAMBU_CAM_CONNECTING || !message[0])
            strlcpy(message,"画面已暂停，正在重连…",message_size);
        else if(strstr(message,"401") || strstr(message,"403") || strstr(message,"认证")){
            /* No automatic retries for refused credentials. */
            visible=false;
        }
    }
    if (!visible && *state == BAMBU_CAM_STREAMING) {
        strlcpy(message, preview.out_of_memory ? "相机内存不足" : (preview.sequence ? "JPEG 解码失败，请检查格式" : "等待相机画面"),
                message_size);
    }
    if (visible != !lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_set_flag(image, LV_OBJ_FLAG_HIDDEN, !visible);
    }
    return visible;
}
