/*

 * Bambu LAN camera — TCP/TLS JPEG stream (OpenBambuAPI video.md, port 6000).

 * P1/A1 use JPEG. X2D, P2S, H3C and P3C use RTSPS interleaved H.264 on port 322.

 */

#include "bambu_camera.h"
#include "bambu_job_cover.h"



#include "bambu_model.h"
#include "bambu_discovery.h"
#include <strings.h>
#include <stdio.h>
#include "app_jpeg_dec.h"
#include "bambu_rtsp.h"



#include "esp_heap_caps.h"

#include "esp_log.h"

#include "esp_tls.h"

#include "freertos/FreeRTOS.h"

#include "freertos/semphr.h"

#include "freertos/task.h"

#include "sdkconfig.h"



#include <string.h>



static const char *TAG = "bambu_cam";



#define CAM_TLS_TIMEOUT_MS    5000

/** 等 worker 自行结束 TLS（含 conn_new_sync 最长阻塞）；勿跨线程 esp_tls_conn_destroy */

#define CAM_STOP_WAIT_MS      (CAM_TLS_TIMEOUT_MS + 1500)



static StaticSemaphore_t s_lock_buf;

static SemaphoreHandle_t s_lock;

/* Start/stop may come from both the preview worker and ADB diagnostics. */
static StaticSemaphore_t s_control_buf;
static SemaphoreHandle_t s_control;
static volatile TaskHandle_t s_worker;

static volatile uint32_t s_gen;

static bambu_cam_state_t s_state;

static char s_msg[96];



#include "../../port/bb_rgb_slot.h"
static uint8_t *s_jpeg;
static size_t s_jpeg_capacity;
static bool s_a1_slot;

static uint8_t *s_jpeg_pub;

static size_t s_jpeg_len;

static uint32_t s_frame_seq;

typedef struct {

    char printer_ip[48];

    char access_code[64];
    char expected_serial[32];
    bool rediscovered;
    char tls_error[80];

    uint32_t gen;
    bool rtsp, r8, birdseye;
    const char *reason;

} cam_sess_t;

/** 单次仅一个 worker；在 xTaskCreate 前写入，worker 入口即复制 */
static cam_sess_t s_worker_sess;



static void status_locked(bambu_cam_state_t st,const char *msg)
{
    s_state=st;
    if (msg) {
        strncpy(s_msg,msg,sizeof(s_msg)-1);
        s_msg[sizeof(s_msg)-1]=0;
    }
}

static void set_status(bambu_cam_state_t st,const char *msg)
{
    if (s_lock) xSemaphoreTake(s_lock,portMAX_DELAY);
    status_locked(st,msg);
    if (s_lock) xSemaphoreGive(s_lock);
}

static void build_auth_packet(uint8_t out[80], const char *access_code)

{

    memset(out, 0, 80);

    const uint32_t payload = 0x40;

    const uint32_t type = 0x3000;

    memcpy(out + 0, &payload, 4);

    memcpy(out + 4, &type, 4);

    strncpy((char *)out + 16, "bblp", 31);

    if (access_code) {

        strncpy((char *)out + 48, access_code, 31);

    }

}



static int tls_read_all(esp_tls_t *tls, uint8_t *buf, size_t need, uint32_t gen)

{

    size_t got = 0;

    while (got < need) {

        if (gen != s_gen) {

            return -1;

        }

        ssize_t n = esp_tls_conn_read(tls, buf + got, need - got);

        if (n <= 0) {

            return -1;

        }

        got += (size_t)n;

    }

    return 0;

}



static bool publish_jpeg(uint8_t *frame, size_t len)
{
    if (len < 4 || frame[0] != 0xff || frame[1] != 0xd8 ||
        len > s_jpeg_capacity) return false;

    /* This buffer remains readable until the next payload arrives. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_jpeg_pub = frame;
    s_jpeg_len = len;
    s_frame_seq++;
    xSemaphoreGive(s_lock);
    return true;
}

static bool grow_frame_buffer(uint8_t **frame, size_t *capacity, size_t length)
{
    if (*capacity >= length) return true;
    const size_t step = 8192;
    size_t wanted = ((length + step - 1) / step) * step;
    if (wanted > CONFIG_BAMBU_CAMERA_FRAME_MAX) wanted = CONFIG_BAMBU_CAMERA_FRAME_MAX;

    /* The worker removes the slot from publication before resizing it. */
    heap_caps_free(*frame);
    *frame = heap_caps_malloc(wanted, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    *capacity = *frame ? wanted : 0;
    return *frame != NULL;
}

/* RGB5 has its own fixed capacity, independent of the JPEG wire limit.
 * LVGL is locked from before withdrawal through the publish callback. */
/* Both the generation change and these checks are under s_lock. An
 * invalid destination must remain an error even during cancellation. */
static bool frame_permitted(bool valid,bool *cancelled)
{
    *cancelled=valid && s_worker_sess.gen!=s_gen;
    return valid && !*cancelled;
}
uint16_t *bb_begin_video_frame(unsigned w,unsigned h,bool *cancelled)
{
    if (!w || !h || w>BB_RGB_W || h>BB_RGB_H) return NULL;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool ok=frame_permitted(s_jpeg && s_jpeg==bb_rgb_slot &&
                            8+2*w*h<=s_jpeg_capacity,cancelled);
    if (ok) {
        s_jpeg_pub=NULL;
        s_jpeg_len=0;
    }
    xSemaphoreGive(s_lock);
    if (!ok) return NULL;
    bb_rgb_prepare(w,h);
    return (uint16_t *)(bb_rgb_slot+8);
}
static bool publish_video(const uint16_t *pixels,unsigned w,unsigned h,bool *cancelled)
{
    size_t len=8+2*w*h;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    bool ok=frame_permitted(s_jpeg && s_jpeg==bb_rgb_slot && len<=s_jpeg_capacity &&
            pixels==(uint16_t *)(s_jpeg+8),cancelled);
    if (ok) {
        memcpy(s_jpeg,"RGB5",4);
        s_jpeg[4]=w; s_jpeg[5]=w>>8;
        s_jpeg[6]=h; s_jpeg[7]=h>>8;
        s_jpeg_pub=s_jpeg;
        s_jpeg_len=len;
        ++s_frame_seq;
    }
    if (ok) status_locked(BAMBU_CAM_STREAMING,"实时画面");
    xSemaphoreGive(s_lock);
    return ok;
}

bool bb_r8_cancelled(void)
{
    return s_worker_sess.gen != s_gen;
}

static bool camera_cancelled(void *context)
{
    const cam_sess_t *session = context;
    return session->gen != s_gen;
}

/* Keep TLS framing aligned without queuing or allocating skipped JPEGs.
 * Only the current camera worker uses this scratch, never the UI. */
static bool a1_receive(esp_tls_t *tls, uint32_t gen, uint32_t payload,
                       TickType_t *last, bool *have_frame, bool *skipped)
{
    static uint8_t discard[512];
    *skipped = false;
    TickType_t now = xTaskGetTickCount();
    if (*have_frame && (TickType_t)(now - *last) < pdMS_TO_TICKS(1000)) {
        *skipped = true;
        while (payload) {
            size_t count = payload > sizeof(discard) ? sizeof(discard) : payload;
            if (tls_read_all(tls, discard, count, gen)) return false;
            payload -= count;
        }
        return true;
    }
    if (!s_jpeg || payload > s_jpeg_capacity) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_jpeg_pub = NULL;
    s_jpeg_len = 0;
    xSemaphoreGive(s_lock);
    if (tls_read_all(tls, s_jpeg, payload, gen) || gen != s_gen) return false;
    if (publish_jpeg(s_jpeg, payload)) {
        *last = xTaskGetTickCount();
        *have_frame = true;
    }
    return true;
}

/* A discovery response is only a routing hint. The next session must
 * authenticate the original serial before sending any camera credentials. */
static void camera_relocate(cam_sess_t *s)
{
    if (!s->rtsp || s->rediscovered || !s->expected_serial[0] || camera_cancelled(s)) return;
    s->rediscovered = true;
    bambu_discovered_t found[BAMBU_DISCOVERY_MAX_DEVICES];
    size_t n = BAMBU_DISCOVERY_MAX_DEVICES;
    if (bambu_discovery_scan(1200, found, &n) != ESP_OK || camera_cancelled(s)) return;
    for (size_t i = 0; i < n; ++i) {
        if (strcasecmp(found[i].serial, s->expected_serial) || !found[i].ip[0] ||
            !strcmp(s->printer_ip, found[i].ip)) continue;
        strlcpy(s->printer_ip, found[i].ip, sizeof(s->printer_ip));
        s->reason = "已更新相机地址，正在重连";
        return;
    }
}

static const char *camera_tls_reason(cam_sess_t *s, int rc, uint32_t flags)
{
    if (s->expected_serial[0] && flags && flags != UINT32_MAX) {
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) return "相机身份不符，请核对IP和序列号";
        if (flags & MBEDTLS_X509_BADCERT_FUTURE) return "证书尚未生效，请核对时间";
        if (flags & MBEDTLS_X509_BADCERT_EXPIRED) return "证书已过期，请核对时间";
        if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) return "相机证书链不受信任";
        snprintf(s->tls_error, sizeof(s->tls_error), "相机证书错误 %08lX", (unsigned long)flags);
    } else {
        snprintf(s->tls_error, sizeof(s->tls_error), "相机TLS握手失败 %04X", 0u-(unsigned)rc);
    }
    return s->tls_error;
}

static void camera_retry_window(cam_sess_t *s, bool productive, unsigned *failures,
                                unsigned *delay_ms)
{
    /* A single missed multicast window after DHCP must not disable
     * rediscovery for the entire lifetime of the preview. */
    if (productive || ++*failures >= 5) {
        s->rediscovered = false;
        *failures = 0;
    }
    if (productive) *delay_ms = s->rtsp ? 500 : 2000;
}

static esp_err_t stream_session(cam_sess_t *sess)

{

    const uint32_t gen = sess->gen;
    sess->reason = sess->rtsp ? "请检查局域网实时预览和网络" : NULL;

    if (gen != s_gen || !sess->printer_ip[0]) {

        return ESP_ERR_INVALID_STATE;

    }



    esp_tls_cfg_t tls_cfg = { 0 };

#if CONFIG_BAMBU_LAN_TLS_INSECURE

    tls_cfg.skip_common_name = true;

#endif

    tls_cfg.timeout_ms = sess->r8 ? 3000 : CAM_TLS_TIMEOUT_MS;
    tls_cfg.cancelled = camera_cancelled;
    tls_cfg.cancel_arg = sess;
    if (sess->expected_serial[0]) tls_cfg.printer_serial = sess->expected_serial;



    esp_tls_t *tls = esp_tls_init();

    if (!tls) {
        sess->reason = "相机TLS内存不足";
        return ESP_ERR_NO_MEM;

    }



    int ret = esp_tls_conn_new_sync(sess->printer_ip, strlen(sess->printer_ip),

                                    sess->rtsp ? 322 : CONFIG_BAMBU_CAMERA_TCP_PORT, &tls_cfg, tls);

    if (gen != s_gen) {

        esp_tls_conn_destroy(tls);

        return ESP_ERR_INVALID_STATE;

    }

    if (ret != 1) {

        uint32_t flags = mbedtls_ssl_get_verify_result(&tls->ssl);
        bool relocate = false;
        if (tls->clock_invalid) sess->reason="请先同步设备时间";
        else if (!tls->tcp_connected && !tls->connect_attempted) {
            if (tls->connect_error)
                snprintf(sess->tls_error, sizeof(sess->tls_error), "相机网络初始化失败 %d", tls->connect_error);
            else snprintf(sess->tls_error, sizeof(sess->tls_error), "相机TLS初始化失败 %04X",
                     0u-(unsigned)tls->last_error);
            sess->reason = sess->tls_error;
        } else if (!tls->tcp_connected) {
            snprintf(sess->tls_error, sizeof(sess->tls_error), "%d 连接失败，请查IP和实况 (%d)",
                     sess->rtsp ? 322 : CONFIG_BAMBU_CAMERA_TCP_PORT, tls->connect_error);
            sess->reason = sess->tls_error;
            /* Resolve a stale LAN address only by the expected device serial.
             * The rediscovery gate bounds multicast even after a reset. */
            relocate = sess->rtsp && sess->expected_serial[0];
        } else {
            sess->reason = camera_tls_reason(sess, tls->last_error, flags);
            relocate = flags != UINT32_MAX && (flags & (MBEDTLS_X509_BADCERT_CN_MISMATCH |
                     MBEDTLS_X509_BADCERT_NOT_TRUSTED));
        }
        ESP_LOGE(TAG, "camera TLS failed rc=%d",tls->last_error);

        esp_tls_conn_destroy(tls);

        if (relocate) camera_relocate(sess);
        return ESP_FAIL;

    }



    if (sess->rtsp) {
        if (sess->r8) {
            int retries=80;
            while(gen==s_gen && retries-- > 0 && !bambuddy_background_idle())
                vTaskDelay(pdMS_TO_TICKS(25));
            if(gen!=s_gen || !bambuddy_background_idle()){
                esp_tls_conn_destroy(tls);
                return ESP_ERR_TIMEOUT;
            }
            sess->reason=bb_r8_run(tls,sess->printer_ip,sess->access_code,publish_video,sess->birdseye);
        } else sess->reason=bb_rtsp_run(tls,sess->printer_ip,sess->access_code,publish_video);
        esp_tls_conn_destroy(tls);
        return ESP_FAIL;
    }
    uint8_t auth[80];

    build_auth_packet(auth, sess->access_code);

    ssize_t w = esp_tls_conn_write(tls, auth, sizeof(auth));

    if (gen != s_gen || w != (ssize_t)sizeof(auth)) {

        esp_tls_conn_destroy(tls);

        return ESP_FAIL;

    }



    /* Read timeout is independent of the 5 s connect budget. The transport
     * polls cancellation every 150 ms, including a slow first frame. */
    f101_tls_read_timeout(tls,12000);
    set_status(BAMBU_CAM_CONNECTING, "正在接收相机首帧");
    unsigned invalid=0;



    uint8_t hdr[16];
    TickType_t last = 0;
    bool have_frame = false;

    while (gen == s_gen) {

        if (tls_read_all(tls, hdr, sizeof(hdr), gen) != 0) {
            sess->reason=have_frame?"相机画面中断":"相机未返回首帧";

            break;

        }

        uint32_t payload = 0;

        memcpy(&payload, hdr, 4);

        if (payload == 0 || payload > (s_a1_slot?s_jpeg_capacity:CONFIG_BAMBU_CAMERA_FRAME_MAX)) {
            sess->reason=payload?"相机帧过大，请降低分辨率":"相机返回空帧";

            ESP_LOGW(TAG, "bad payload size %lu", (unsigned long)payload);

            break;

        }

        if (s_a1_slot) {
            uint32_t before=s_frame_seq;
            bool skipped;
            if (!a1_receive(tls, gen, payload, &last, &have_frame, &skipped)) break;
            if (skipped) continue;
            if (s_frame_seq!=before) {
                invalid=0;
                set_status(BAMBU_CAM_STREAMING,"实时画面");
            } else if (++invalid>=8) {
                sess->reason="相机未返回有效 JPEG"; break;
            }
            continue;
        }

        /* Wait for any ongoing copy, then unpublish before mutating the slot.
         * The UI keeps showing its own RGB frame during the socket read. */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_jpeg_pub = NULL;
        s_jpeg_len = 0;
        xSemaphoreGive(s_lock);

        if (!grow_frame_buffer(&s_jpeg, &s_jpeg_capacity, payload)) {
            ESP_LOGW(TAG, "cannot allocate JPEG frame of %lu bytes", (unsigned long)payload);
            esp_tls_conn_destroy(tls);
            return ESP_ERR_NO_MEM;
        }

        if (tls_read_all(tls, s_jpeg, payload, gen) != 0) {
            break;
        }

        if(publish_jpeg(s_jpeg, payload)){
            invalid=0;have_frame=true;
            set_status(BAMBU_CAM_STREAMING,"实时画面");
        }else if(++invalid>=8){sess->reason="相机未返回有效 JPEG";break;}

    }



    esp_tls_conn_destroy(tls);

    return sess->reason ? ESP_FAIL : ESP_OK;

}



static void worker_task(void *arg)

{
    /* Start publishes the task handle before releasing this gate. */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    cam_sess_t sess = *(const cam_sess_t *)arg;

    unsigned backoff_ms = sess.rtsp?500:2000;
    unsigned failed_sessions = 0;

    /* Cover HTTPS/FTPS and Cedar cannot share the remaining heap. Drain on
     * this worker, never on the UI thread that releases the download slot.
     * Stop wakes the wait. Keep priority across retries and lens changes. */
    if (sess.r8) {
        set_status(BAMBU_CAM_CONNECTING, "正在连接摄像头…");
        while (sess.gen == s_gen && !bambu_job_cover_reserve_video())
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    }

    while (sess.gen == s_gen) {

        set_status(BAMBU_CAM_CONNECTING, "正在连接摄像头…");

        uint32_t prior=s_frame_seq;
        esp_err_t err = stream_session(&sess);
        /* Reset on any session that published a frame. Keep backing off
         * consecutive failures, including unproductive JPEG connections. */
        camera_retry_window(&sess, prior != s_frame_seq, &failed_sessions, &backoff_ms);

        if (sess.gen != s_gen) {

            break;

        }

        if (sess.r8 && prior!=s_frame_seq && sess.reason &&
            !strcmp(sess.reason,"相机断流，正在重连")) {
            set_status(BAMBU_CAM_CONNECTING,sess.reason);
            ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(150));
            continue;
        }
        if (err != ESP_OK) {
            set_status(BAMBU_CAM_ERROR, sess.reason ? sess.reason : "摄像头连接失败");

        } else {

            set_status(BAMBU_CAM_ERROR, "摄像头流中断");

        }

        /* Let the user leave/reopen the page or change settings after a rejection.
         * Do not repeatedly send rejected credentials. A stop notification wakes us. */
        bool denied=sess.rtsp && sess.reason && (strstr(sess.reason,"401-") || strstr(sess.reason,"403-") ||
                    !strcmp(sess.reason,"相机认证格式不兼容"));
        ulTaskNotifyTake(pdTRUE,denied ? portMAX_DELAY : pdMS_TO_TICKS(backoff_ms));

        if (backoff_ms < (sess.r8 ? 2500u : 8000u)) {

            backoff_ms += 1000;

        }

    }

    if (sess.r8) bambu_job_cover_release_video();
    taskENTER_CRITICAL();
    s_worker = NULL;
    taskEXIT_CRITICAL();
    vTaskDelete(NULL);

}



static void wait_worker_exit(void)

{

    const int loops = CAM_STOP_WAIT_MS / 50;

    for (int i = 0; i < loops && s_worker; i++) {

        vTaskDelay(pdMS_TO_TICKS(50));

    }

    if (s_worker) {

        ESP_LOGW(TAG, "worker still running after %dms", CAM_STOP_WAIT_MS);

    }

}



void bambu_camera_init(void)
{
    taskENTER_CRITICAL();
    if (!s_lock) {
        s_lock = xSemaphoreCreateMutexStatic(&s_lock_buf);
        s_control = xSemaphoreCreateMutexStatic(&s_control_buf);
        s_state = BAMBU_CAM_STOPPED;
    }
    taskEXIT_CRITICAL();
}

/* Serialize the lifecycle, without holding the frame lock while a worker exits.
 * An old worker must give up the receive buffer before another session starts. */
static bool stop_session_locked(void)
{
    xSemaphoreTake(s_lock,portMAX_DELAY);
    taskENTER_CRITICAL();
    ++s_gen;
    if (s_worker) xTaskNotifyGive(s_worker);
    taskEXIT_CRITICAL();
    xSemaphoreGive(s_lock);

    wait_worker_exit();
    if (s_worker) return false;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_jpeg_pub = NULL;
    s_jpeg_len = 0;
    xSemaphoreGive(s_lock);
    set_status(BAMBU_CAM_STOPPED, "未开启");
    return true;
}

static void free_frame_buffer(void)
{
    if (s_a1_slot) {
        bb_a1_release_rx();
        s_a1_slot = false;
    } else if (s_jpeg && s_jpeg==bb_rgb_slot) {
        bb_rgb_release();
    } else {
        heap_caps_free(s_jpeg);
    }
    s_jpeg = NULL;
    s_jpeg_capacity = 0;
}

static esp_err_t start_session_locked(const bambu_lan_config_t *cfg)
{
    if (!stop_session_locked()) return ESP_ERR_TIMEOUT;
    bool a1 = cfg->model == BAMBU_MODEL_A1 || cfg->model == BAMBU_MODEL_A1_MINI;
    bool rtsp = bambu_model_camera_rtsp(cfg->model);
    bool birdseye = bambu_model_supports_birdseye(cfg->model);
    bool r8 = bambu_model_reserves_video_heap(cfg->model);
    if (r8 && !cfg->serial[0]) {
        set_status(BAMBU_CAM_ERROR, "请检查打印机序列号");
        return ESP_ERR_INVALID_ARG;
    }
    if (s_a1_slot || a1 || rtsp || s_jpeg == bb_rgb_slot) free_frame_buffer();
    if (rtsp) {
        if (!bb_rgb_slot) {
            set_status(BAMBU_CAM_ERROR, "相机内存不足");
            return ESP_ERR_NO_MEM;
        }
        s_jpeg = bb_rgb_slot;
        s_jpeg_capacity = birdseye ? BB_RGB_BYTES : BB_BASE_BYTES;
    } else if (a1) {
        s_jpeg = bb_a1_claim_rx(bb_a1_frame_limit());
        if (!s_jpeg) {
            set_status(BAMBU_CAM_ERROR, "相机内存不足");
            return ESP_ERR_NO_MEM;
        }
        s_jpeg_capacity = bb_a1_frame_limit();
        s_a1_slot = true;
    }
    memset(&s_worker_sess, 0, sizeof(s_worker_sess));
    strlcpy(s_worker_sess.printer_ip, cfg->printer_ip, sizeof(s_worker_sess.printer_ip));
    strlcpy(s_worker_sess.access_code, cfg->access_code, sizeof(s_worker_sess.access_code));
    s_worker_sess.r8 = r8;
    s_worker_sess.birdseye = birdseye;
    if (cfg->verify_printer || r8)
        strlcpy(s_worker_sess.expected_serial, cfg->serial, sizeof(s_worker_sess.expected_serial));
    s_worker_sess.gen = s_gen;
    s_worker_sess.rtsp = bambu_model_camera_rtsp(cfg->model);

    TaskHandle_t worker = NULL;
    if (xTaskCreate(worker_task, "bambu_cam", s_worker_sess.rtsp ? 16384 : 8192, &s_worker_sess, 4, &worker) == pdPASS) {
        taskENTER_CRITICAL();
        s_worker = worker;
        taskEXIT_CRITICAL();
        xTaskNotifyGive(worker);
        return ESP_OK;
    }

    free_frame_buffer();
    memset(&s_worker_sess, 0, sizeof(s_worker_sess));
    set_status(BAMBU_CAM_ERROR, "相机内存不足");
    return ESP_ERR_NO_MEM;
}

esp_err_t bambu_camera_start(const bambu_lan_config_t *cfg)
{
    bambu_camera_init();
    if (!s_lock || !s_control) return ESP_ERR_INVALID_STATE;
    if (!cfg || !cfg->printer_ip[0] || !cfg->access_code[0]) return ESP_ERR_INVALID_ARG;

    xSemaphoreTake(s_control, portMAX_DELAY);
    esp_err_t result;
    if (bambu_model_camera_rtsp(cfg->model) || bambu_model_camera_tcp_jpeg(cfg->model)) {
        result = start_session_locked(cfg);
    } else if (stop_session_locked()) {
        free_frame_buffer();
        set_status(BAMBU_CAM_UNSUPPORTED, "该机型的 RTSP 摄像头暂未支持（P1/A1 可用 LAN 6000）");
        result = ESP_ERR_NOT_SUPPORTED;
    } else {
        result = ESP_ERR_TIMEOUT;
    }
    xSemaphoreGive(s_control);
    return result;
}

void bambu_camera_stop(void)
{
    if (!s_control) return;
    xSemaphoreTake(s_control, portMAX_DELAY);
    if (stop_session_locked()) {
        free_frame_buffer();
        memset(&s_worker_sess, 0, sizeof(s_worker_sess));
    }
    xSemaphoreGive(s_control);
}

void bambu_camera_get_status(bambu_cam_state_t *state, char *msg, size_t msg_len)

{

    bambu_camera_init();

    if (!s_lock) {

        if (state) {

            *state = BAMBU_CAM_STOPPED;

        }

        if (msg && msg_len > 0) {

            strncpy(msg, "相机未就绪", msg_len - 1);

            msg[msg_len - 1] = 0;

        }

        return;

    }

    xSemaphoreTake(s_lock, portMAX_DELAY);

    if (state) {

        *state = s_state;

    }

    if (msg && msg_len > 0) {

        strncpy(msg, s_msg, msg_len - 1);

        msg[msg_len - 1] = 0;

    }

    xSemaphoreGive(s_lock);

}



bool bambu_camera_read_frame(uint8_t *jpeg,size_t capacity,size_t *len,uint32_t *seq)
{
    if (!len || !seq) return false;
    *len = 0;
    if (!s_lock) return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool copied = false;
    if (s_jpeg_pub && s_jpeg_len && s_frame_seq != *seq) {
        *len = s_jpeg_len;
        if (jpeg && capacity >= s_jpeg_len) {
            if (jpeg != s_jpeg_pub) memcpy(jpeg, s_jpeg_pub, s_jpeg_len);
            *seq = s_frame_seq;
            copied = true;
        }
    }
    xSemaphoreGive(s_lock);
    return copied;
}

bool bambu_camera_rtsp_active(void)
{
    taskENTER_CRITICAL();
    bool active = s_worker && s_worker_sess.rtsp;
    taskEXIT_CRITICAL();
    return active;
}
