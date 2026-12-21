#include "ui_bambu_command.h"
#include "Job.h"
#include "JobModel.h"
#include "JobView.h"
#include "Print.h"

#include "bambu_camera.h"
#include "bambu_cloud.h"
#include "bambu_job_cover.h"
#include "bambu_preview.h"
#include "bambu_scroll.h"
#include "ui_screen.h"
#include "bambu_service.h"
#include "bambuddy.h"
#include "Remote.h"
#include "HAL_SD.h"
#include "ui_modal.h"
#include <time.h>
#include "i18n.h"
#include "ui_bambu.h"
#include "ui_dispatch.h"

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    JobView_t view;
    lv_timer_t *timer;
    char camera_message[96];
    bool direct_only;
    uint32_t opened_at;
    lv_obj_t *lens_btn;
    char lens_serial[32];
    bool switching, cloud_lens;
    int displayed_target;
    int requested_lens;
    uint32_t switch_tick,lens_poll;

    bambu_job_cover_t *job_cover;
} job_presenter_t;

static job_presenter_t s_job;
extern void r7_preview_draw(lv_event_t *);
extern void r7_preview_resume(void);
extern bool r7_touch_busy(void);

static void update_label(lv_obj_t *label, const char *text)
{
    if (label && strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static void set_enabled(lv_obj_t *button, bool enabled)
{
    if (!button || lv_obj_has_state(button, LV_STATE_DISABLED) != enabled) return;
    if (enabled) lv_obj_remove_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void on_switch_lens(lv_event_t *event)
{
    (void)event;
    int target=s_job.displayed_target;
    if(s_job.switching || !s_job.lens_serial[0] || target<0)return;
    const char *serial=ui_bambu_media_cloud_serial();
    bool birdseye=s_job.cloud_lens;
    esp_err_t rc=ESP_ERR_INVALID_STATE;
    if(birdseye){
        if(serial && !strcmp(serial,s_job.lens_serial))
            rc=bambu_cloud_switch_lens(serial,target);
    }else{
        bambu_lan_config_t cfg={0};
        if(ui_bambu_copy_media_config(serial,&cfg) && !strcmp(cfg.serial,s_job.lens_serial)){
            birdseye=bambu_model_supports_birdseye(cfg.model);
            rc=bambu_service_switch_view(s_job.lens_serial,target);
        }
        memset(&cfg,0,sizeof(cfg));
    }
    if(rc!=ESP_OK){
        ui_bambu_command_result(rc,"切换镜头");
        return;
    }
    if(birdseye){
        extern void bb_lens_switch_started(void) __attribute__((weak));
        if(bb_lens_switch_started)bb_lens_switch_started();
    }
    s_job.switching=true;
    s_job.requested_lens=target;
    s_job.switch_tick=lv_tick_get();
    set_enabled(s_job.lens_btn,false);
}

static void job_lens(const char *cloud_serial, const char *lan_serial)
{
    bool cloud=bambu_model_supports_birdseye(bambu_model_from_serial(cloud_serial));
    const char *serial=cloud ? cloud_serial : lan_serial;
    bb_liveview_t cam={0};
    if(!serial || strcmp(s_job.lens_serial,serial) || cloud!=s_job.cloud_lens)
        s_job.switching=false;
    else if(lv_tick_elaps(s_job.lens_poll)<300)return;
    s_job.lens_poll=lv_tick_get();
    s_job.cloud_lens=cloud;
    bool connected=serial && *serial && (cloud ? bambu_cloud_liveview(serial,&cam)
                                              : bambu_service_liveview(serial,&cam));
    int target=cloud ? bambu_cloud_lens_target(&cam) : bb_next_camera(&cam);
    s_job.displayed_target=target;
    if(s_job.switching){
        if(connected && cam.have_current && cam.current==s_job.requested_lens)
            s_job.switching=false;
        else if(!connected || lv_tick_elaps(s_job.switch_tick)>=8000){
            s_job.switching=false;
            ui_toast(tr("未确认镜头切换"),UI_TOAST_INFO);
        }
    }
    strlcpy(s_job.lens_serial,serial?serial:"",sizeof(s_job.lens_serial));
    bool show=connected && cam.count>=2;
    lv_obj_set_flag(s_job.lens_btn,LV_OBJ_FLAG_HIDDEN,!show);
    if(!show)return;
    bool usable=cam.ready!=BB_CAM_ABSENT && cam.ready!=BB_CAM_RELEASED;
    set_enabled(s_job.lens_btn,!s_job.switching && usable && target>=0);
    const char *label=s_job.switching?"切换中…":
        !cam.have_current?"切换镜头":cam.current==4?"主镜头 · 切换":
        cam.current==5?"副镜头 · 切换":"切换镜头";
    update_label(lv_obj_get_child(s_job.lens_btn,0),tr(label));
}

#define JOB_REMOTE_CAMERA_MS 1500

static uint32_t job_update_preview(void)
{
    bambu_lan_config_t cfg;
    const char *serial = ui_bambu_media_cloud_serial();
    char *message = s_job.camera_message;
    const size_t message_size = sizeof(s_job.camera_message);
    uint32_t interval = 600;
    bool configure = false;
    const char *lens_serial=NULL;
    /* Only route the preview. All commands stay bound to the cloud selection. */
    int target = -1;
    if (!s_job.direct_only && serial && *serial && ui_bambu_selected_matches(serial)) {
        target = bambuddy_camera_match(serial);
        if (target >= 0 && bambu_preview_stalled(s_job.view.img_cam,target) &&
            !ui_bambu_media_is_resolving() && ui_bambu_copy_media_config(serial,&cfg)) {
            /* Cancel the old subscription before allocating a local decoder. */
            s_job.direct_only = true;
            target = -1;
            printf("[R8] stalled preview, switching to LAN\n");
        }
    }
    if (target >= 0 || JobModel_IsRemote(serial)) {
        /* The stream worker replaces the pending frame while touch owns the UI. */
        bambu_cam_state_t state;
        bambu_preview_open_target(s_job.view.img_cam, JOB_REMOTE_CAMERA_MS, target);
        bool visible = bambu_preview_update(s_job.view.img_cam, &state, message, message_size);
        if (visible && !message[0]) strlcpy(message, "远程画面", message_size);   /* the title names Bambuddy */
        interval = visible ? 45 : 90;
    } else if (!s_job.direct_only && serial && *serial &&
               lv_tick_elaps(s_job.opened_at) < 25000 && bambuddy_camera_connecting()) {
        bambu_preview_close(s_job.view.img_cam);
        strlcpy(message, "正在连接 Bambuddy…", message_size);
        interval = 240;
    } else if (ui_bambu_media_is_resolving()) {
        bambu_preview_close(s_job.view.img_cam);
        strlcpy(message, "正在查找打印机…", message_size);
        interval = 240;
    } else if (ui_bambu_copy_media_config(serial, &cfg)) {
        bambu_cam_state_t state;
        lens_serial=cfg.serial;
        bambu_preview_open(s_job.view.img_cam, &cfg);
        bool visible = bambu_preview_update(s_job.view.img_cam, &state, message, message_size);
        configure = !visible && state == BAMBU_CAM_ERROR;
        if (configure && !s_job.direct_only && serial && *serial && bambuddy_camera_connecting()) {
            bambu_preview_close(s_job.view.img_cam);
            s_job.opened_at = lv_tick_get();
        }
        if (visible) interval = bambu_model_camera_rtsp(cfg.model) ? 25 : 400;
        else if (state == BAMBU_CAM_CONNECTING || state == BAMBU_CAM_STREAMING) interval = 120;
    } else {
        bambu_preview_close(s_job.view.img_cam);
        const char *status = serial ? "当前打印机暂无局域网画面" : "请先连接打印机";
        strlcpy(message, status, message_size);
        configure = true;
    }
    /* Cloud control does not require a LAN media address or an open stream. */
    job_lens(serial,lens_serial);
    lv_obj_set_flag(s_job.view.btn_connect, LV_OBJ_FLAG_HIDDEN,
                    !configure || s_job.view.fullscreen);
    memset(&cfg, 0, sizeof(cfg));
    update_label(s_job.view.lbl_cam_status, tr(message));
    return interval;
}

static void job_refresh(void)
{
    JobModel_t m;
    JobModel_GetSnapshot(&m, ui_bambu_media_cloud_serial());
    JobView_t *v = &s_job.view;

    update_label(v->lbl_state, tr(m.state_text));
    update_label(v->lbl_camera_name, m.mode_text[0] ? m.mode_text : tr("实时相机"));
    update_label(v->lbl_file, m.file_name);
    update_label(v->lbl_layer, m.layer_line);
    char time_line[48];
    snprintf(time_line, sizeof(time_line), "%s %s", tr("已用"), m.elapsed_text);
    update_label(v->lbl_elapsed, time_line);
    snprintf(time_line, sizeof(time_line), "%s %s", tr("剩余"), m.remaining_text);
    update_label(v->lbl_remaining, time_line);
    update_label(v->lbl_nozzle, m.nozzle_text);
    update_label(v->lbl_bed, m.bed_text);
    update_label(v->lbl_chamber, m.chamber_text);
    lv_obj_set_flag(v->tile_chamber, LV_OBJ_FLAG_HIDDEN, !m.show_chamber);

    if (lv_bar_get_value(v->bar_progress) != m.progress)
        lv_bar_set_value(v->bar_progress, m.progress, LV_ANIM_OFF);
    char pct[16] = "--";
    if (m.progress_known) snprintf(pct, sizeof(pct), "%d%%", m.progress);
    update_label(v->lbl_pct, pct);

    lv_color_t st_col = UI_COLOR_TEXT;
    if (m.printing) {
        st_col = UI_COLOR_PRIMARY;
    } else if (m.paused) {
        st_col = UI_COLOR_WARNING;
    }
    if (!lv_color_eq(lv_obj_get_style_text_color(v->lbl_state, 0), st_col))
        lv_obj_set_style_text_color(v->lbl_state, st_col, 0);

    if (v->btn_pause) {
        update_label(lv_obj_get_child(v->btn_pause, 0), tr(m.can_resume ? "继续" : "暂停"));
    }
    set_enabled(v->btn_pause, m.can_pause || m.can_resume);
    set_enabled(v->btn_cancel, m.can_cancel);
    set_enabled(v->btn_light, m.can_control);
    set_enabled(v->btn_record, m.can_control && !m.remote);   /* recording is a LAN command */
    if (v->btn_light && m.can_control)
        ui_bambu_action_btn_set_active(v->btn_light, m.chamber_light_on);

    const char *cover_serial = ui_bambu_media_cloud_serial();
    bambu_lan_config_t local = {0};
    bool cloud = cover_serial && *cover_serial;
    /* The initial refresh runs before the preview timer. Don't start a
     * download that the local video worker must immediately cancel. */
    bool fetch = m.job_active && !m.remote && !ui_bambu_media_is_resolving();
    if (fetch && ui_bambu_copy_media_config(cloud ? cover_serial : NULL, &local)) {
        if (!cloud) cover_serial = local.serial;
        if (bambu_model_reserves_video_heap(local.model)) fetch = false;
    }
    bambu_job_cover_maybe_fetch(s_job.job_cover, fetch,
                                m.file_name, m.gcode_file, m.plate_idx, cover_serial, cloud);
    memset(&local, 0, sizeof(local));
}

void job_ui_refresh(void)
{
    if (!s_job.view.root || !lv_obj_is_valid(s_job.view.root)) {
        return;
    }
    if (!bambu_scroll_is_active()) job_refresh();
}

static void on_pause(lv_event_t *e)
{ (void)e;JobModel_t m;JobModel_GetSnapshot(&m, ui_bambu_media_cloud_serial());
  if(m.remote){if(!(m.can_resume?bambuddy_resume():bambuddy_pause()))ui_toast(tr("Bambuddy 正忙，请稍后再试"),UI_TOAST_INFO);return;}
  ui_bambu_command_result(m.can_resume?bambu_service_resume():m.can_pause?bambu_service_pause():ESP_ERR_INVALID_STATE,m.can_resume?"继续打印":"暂停打印");job_refresh(); }

static void on_light(lv_event_t *e)
{ (void)e;JobModel_t m;JobModel_GetSnapshot(&m, ui_bambu_media_cloud_serial());
  if(m.remote){if(m.can_control)bambuddy_set_light(!m.chamber_light_on);return;}
  ui_bambu_command_result(m.can_control?bambu_service_set_chamber_light(!m.chamber_light_on):ESP_ERR_INVALID_STATE,"机箱灯"); }

static bool s_snapshot_busy;
typedef struct {uint8_t *jpeg;size_t bytes;uint32_t seq;} camera_shot_t;
static void shot_result_ui(void *arg)
{
    s_snapshot_busy=false;
    ui_toast(tr((uintptr_t)arg?"照片已保存到 TF 卡":"保存照片失败，请检查 TF 卡"),(uintptr_t)arg?UI_TOAST_SUCCESS:UI_TOAST_ERROR);
}
static void save_shot_task(void *arg)
{
    camera_shot_t *shot=arg;char path[100];
    snprintf(path,sizeof(path),"/sdcard/Bambu_%lu_%lu_%lu.jpg",(unsigned long)time(NULL),(unsigned long)shot->seq,(unsigned long)xTaskGetTickCount());
    bool ok=false;FILE *f=fopen(path,"wb");
    if(f){size_t n=fwrite(shot->jpeg,1,shot->bytes,f);ok=n==shot->bytes&&!ferror(f);if(fflush(f))ok=false;if(fclose(f))ok=false;if(!ok)remove(path);}
    free(shot->jpeg);
    free(shot);
    while (!ui_post(shot_result_ui, (void *)(uintptr_t)ok)) {
        TickType_t delay = pdMS_TO_TICKS(25);
        vTaskDelay(delay ? delay : 1);
    }
    vTaskDelete(NULL);
}
static void on_photo(lv_event_t *e)
{
    (void)e;
    if (s_snapshot_busy) {
        ui_toast(tr("正在保存照片…"), UI_TOAST_INFO);
        return;
    }
    if (!HAL_SD_IsMounted()) {
        ui_toast(tr("请先插入 TF 卡"), UI_TOAST_INFO);
        return;
    }
    camera_shot_t *shot = calloc(1, sizeof(*shot));
    if (!shot) {
        ui_toast(tr("内存不足，暂时无法保存照片"), UI_TOAST_ERROR);
        return;
    }
    esp_err_t result = bambu_preview_copy_displayed_jpeg(s_job.view.img_cam, &shot->jpeg,
                                                          &shot->bytes, &shot->seq);
    if (result != ESP_OK) {
        free(shot);
        if (result == ESP_ERR_NO_MEM)
            ui_toast(tr("内存不足，暂时无法保存照片"), UI_TOAST_ERROR);
        else ui_toast(tr("暂未收到相机画面"), UI_TOAST_INFO);
        return;
    }
    s_snapshot_busy = true;
    if (xTaskCreate(save_shot_task, "bambu_shot", 3072, shot, 2, NULL) != pdPASS) {
        s_snapshot_busy = false;
        free(shot->jpeg);
        free(shot);
        ui_toast(tr("保存照片失败，请重试"), UI_TOAST_ERROR);
    }
}

static void on_connect_camera(lv_event_t *event)
{
    (void)event;
    print_open_lan(ui_bambu_media_cloud_serial());
}
static void on_record_choice(lv_event_t *e)
{
    bool on=(bool)(uintptr_t)lv_event_get_user_data(e);
    JobModel_t model;
    JobModel_GetSnapshot(&model, ui_bambu_media_cloud_serial());
    esp_err_t rc = model.can_control ? bambu_studio_camera_record(on) : ESP_ERR_INVALID_STATE;ui_modal_close_top();
    ui_bambu_command_result(rc,on?"开始录制":"停止录制");
}
static void record_choices(lv_obj_t *card,void *arg)
{
    (void)arg;ui_create_section_title_bind(card,"打印机相机录制");
    ui_create_label_bind(card,"录制文件保存到打印机存储卡",UI_FONT_CAPTION,UI_COLOR_TEXT_SEC);
    lv_obj_t *row=ui_create_row(card);
    ui_create_btn_bind(row,"开始录制",0,40,UI_BTN_FILLED,on_record_choice,(void*)1);
    ui_create_btn_bind(row,"停止录制",0,40,UI_BTN_OUTLINE,on_record_choice,NULL);
}
static void on_record(lv_event_t *e)
{
    (void)e;
    JobModel_t model;
    JobModel_GetSnapshot(&model, ui_bambu_media_cloud_serial());
    if (model.remote) {
        ui_toast(tr("远程模式下不能录制，录像请在局域网内操作"), UI_TOAST_INFO);
        return;
    }
    if (!model.can_control) return;
    ui_modal_builder_t b={.build=record_choices,.width=ui_screen_is_landscape()?400:380,.close_on_outside=true};ui_modal_open(&b);
}
static void job_set_fullscreen(bool full)
{
    if (full) bambu_scroll_pause(s_job.view.root);
    pm_set_chrome_visible(!full);
    JobView_SetFullscreen(&s_job.view, full);
    if (!full && !ui_screen_is_landscape()) bambu_scroll_resume(s_job.view.root);
}

static void on_fullscreen(lv_event_t *event)
{
    (void)event;
    if (!s_job.view.fullscreen && lv_obj_has_flag(s_job.view.img_cam, LV_OBJ_FLAG_HIDDEN)) {
        ui_toast(tr("暂未收到相机画面"), UI_TOAST_INFO);
        return;
    }
    job_set_fullscreen(!s_job.view.fullscreen);
}

static bool job_on_back(void *user_data)
{
    (void)user_data;
    if (!s_job.view.fullscreen) return false;
    job_set_fullscreen(false);
    return true;
}

static void on_cancel(lv_event_t *event)
{
    (void)event;
    JobModel_t model;
    JobModel_GetSnapshot(&model, ui_bambu_media_cloud_serial());
    if (model.remote && model.can_cancel) remote_confirm_stop();
    else if (model.can_cancel) ui_bambu_confirm_stop_print();
    else ui_bambu_command_result(ESP_ERR_INVALID_STATE, "停止打印");
}

static void timer_cb(lv_timer_t *t)
{
    if (r7_touch_busy() || bambu_scroll_is_active()) return;
    /* Poll promptly for the first JPEG; keep conversion out of drag frames. */
    lv_timer_set_period(t, job_update_preview());
}

static lv_obj_t *job_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_job, 0, sizeof(s_job));
    JobView_Create(&s_job.view, parent, on_pause, on_cancel, on_light, on_photo,
                   on_fullscreen, on_record, on_connect_camera);
    lv_obj_t *viewport=lv_obj_get_parent(s_job.view.img_cam);
    s_job.lens_btn=ui_create_btn_bind(viewport,"切换镜头",
                                     LV_SIZE_CONTENT,40,UI_BTN_SUBTLE,on_switch_lens,NULL);
    lv_obj_align(s_job.lens_btn,LV_ALIGN_BOTTOM_RIGHT,-6,-6);
    lv_obj_add_flag(s_job.lens_btn,LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_job.view.img_cam,r7_preview_draw,LV_EVENT_DRAW_MAIN_END,NULL);
    s_job.job_cover = bambu_job_cover_create(s_job.view.img_cover, s_job.view.lbl_cover_ph);
    if (!ui_screen_is_landscape()) bambu_scroll_bind(s_job.view.content, UI_COLOR_BG);
    s_job.timer = lv_timer_create(timer_cb, 120, NULL);
    if (s_job.timer) lv_timer_pause(s_job.timer);
    job_refresh();
    return s_job.view.root;
}

static void job_destroy(void *user_data)
{
    if (s_job.view.fullscreen) job_set_fullscreen(false);
    (void)user_data;
    s_job.switching=false;
    s_job.lens_serial[0]=0;
    bambu_scroll_pause(s_job.view.root);
    if (s_job.timer) {
        lv_timer_delete(s_job.timer);
        s_job.timer = NULL;
    }
    bambu_preview_close(s_job.view.img_cam);
    memset(&s_job.view, 0, sizeof(s_job.view));
    bambu_job_cover_destroy(s_job.job_cover);
    s_job.job_cover = NULL;
}

static void job_on_pause(void *user_data)
{
    (void)user_data;
    s_job.switching=false;
    s_job.lens_serial[0]=0;
    bambu_scroll_pause(s_job.view.root);
    if (s_job.timer) {
        lv_timer_pause(s_job.timer);
    }
    bambu_job_cover_cancel(s_job.job_cover);
    if(s_job.view.fullscreen){JobView_SetFullscreen(&s_job.view,false);pm_set_chrome_visible(true);}
    bambu_preview_close(s_job.view.img_cam);
}

static void job_on_resume(void *user_data)
{
    (void)user_data;
    if (!ui_screen_is_landscape()) bambu_scroll_resume(s_job.view.root);
    if (s_job.timer) {
        s_job.opened_at = lv_tick_get();
        s_job.direct_only = false;
        r7_preview_resume();
        lv_timer_resume(s_job.timer);
        lv_timer_set_period(s_job.timer, 120);
    }
    job_refresh();
}

static void job_on_language(void *user_data)
{
    (void)user_data;
    job_refresh();
    update_label(s_job.view.lbl_cam_status, tr(s_job.camera_message));
    if (s_job.timer) lv_timer_ready(s_job.timer);
}

const page_t page_job = {
    .name = "相机", .transition = PM_TRANS_NONE,
    .create = job_create,
    .destroy = job_destroy,
    .on_pause = job_on_pause,
    .on_resume = job_on_resume,
    .on_language = job_on_language,
    .on_back = job_on_back,
    .cache = PM_CACHE_KEEP_ALIVE,
    .user_data = NULL,
};
