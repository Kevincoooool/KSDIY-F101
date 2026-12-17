#include "ui_bambu_command.h"
#include "Device.h"

#include "bambu_service.h"
#include "bambu_studio_api.h"
#include "bambu_status.h"
#include "i18n.h"
#include "ui_bambu.h"
#include "ui_common.h"
#include "ui_screen.h"
#include "ui_theme.h"
#include "ui_keyboard.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    lv_obj_t *lbl_fw;
    lv_obj_t *lbl_wifi;
    lv_obj_t *lbl_fans;
    lv_obj_t *lbl_hms;
    lv_obj_t *lbl_ams;
    lv_obj_t *ta_nozzle;
    lv_obj_t *ta_bed;
    lv_obj_t *btn_calibrate;
    lv_obj_t *btn_ams_reset;
    lv_obj_t *btn_timelapse_on;
    lv_obj_t *btn_timelapse_off;
    lv_obj_t *sw_chamber;
    lv_obj_t *sw_work;
    uint32_t light_touched;   /* tick of the last toggle; the printer echoes state a moment later */
    lv_timer_t *timer;
} device_ui_t;

static device_ui_t s_dev;

static bool device_idle(const bambu_svc_snapshot_t *snapshot)
{
    bambu_print_state_t state = snapshot->printer.state;
    return snapshot->connected && snapshot->printer.has_data &&
           (state == BAMBU_PRINT_IDLE || state == BAMBU_PRINT_FINISHED ||
            state == BAMBU_PRINT_FAILED);
}

static void set_control_enabled(lv_obj_t *button, bool enabled)
{
    if (enabled) lv_obj_remove_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void refresh_ui(void)
{
    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    const bambu_status_t *p = &snap.printer;
    bool idle = device_idle(&snap);
    set_control_enabled(s_dev.btn_calibrate, idle);
    set_control_enabled(s_dev.btn_ams_reset, idle && p->ams_installed);
    bool ready = snap.connected && p->has_data;
    set_control_enabled(s_dev.btn_timelapse_on, ready);
    set_control_enabled(s_dev.btn_timelapse_off, ready);

    if (lv_tick_elaps(s_dev.light_touched) > 4000) {
        const struct { lv_obj_t *sw; bool on; } lights[] = {
            { s_dev.sw_chamber, p->chamber_light_on }, { s_dev.sw_work, p->work_light_on },
        };
        for (unsigned i = 0; i < 2; ++i) {
            if (!lights[i].sw) continue;
            set_control_enabled(lights[i].sw, ready);
            if (lights[i].on != lv_obj_has_state(lights[i].sw, LV_STATE_CHECKED)) {
                if (lights[i].on) lv_obj_add_state(lights[i].sw, LV_STATE_CHECKED);
                else lv_obj_remove_state(lights[i].sw, LV_STATE_CHECKED);
            }
        }
    }

    if (p->fw_version[0] || p->fw_machine[0]) {
        char fw[80];
        snprintf(fw, sizeof(fw), "%s %s", p->fw_machine, p->fw_version);
        ui_bambu_update_label(s_dev.lbl_fw, fw);
    } else {
        ui_bambu_update_label(s_dev.lbl_fw, tr("—"));
    }

    if (p->wifi_signal != 0) {
        char w[32];
        snprintf(w, sizeof(w), "%d dBm", p->wifi_signal);
        ui_bambu_update_label(s_dev.lbl_wifi, w);
    } else {
        ui_bambu_update_label(s_dev.lbl_wifi, tr("—"));
    }

    char fans[64];
    snprintf(fans, sizeof(fans), tr("模型 %d%% · 热端 %d%% · 辅助 %d/%d%%"),
             p->cooling_fan_pct, p->heatbreak_fan_pct, p->big_fan1_pct, p->big_fan2_pct);
    ui_bambu_update_label(s_dev.lbl_fans, fans);

    if (!snap.connected || !p->has_data) {
        ui_bambu_update_label(s_dev.lbl_hms, tr("等待打印机上报"));
        lv_obj_set_style_text_color(s_dev.lbl_hms, UI_COLOR_TEXT_SEC, 0);
    } else if (p->hms_count > 0 && p->hms_summary[0]) {
        ui_bambu_update_label(s_dev.lbl_hms, p->hms_summary);
        lv_obj_set_style_text_color(s_dev.lbl_hms, UI_COLOR_DANGER, 0);
    } else {
        ui_bambu_update_label(s_dev.lbl_hms, tr("无 HMS 告警"));
        lv_obj_set_style_text_color(s_dev.lbl_hms, UI_COLOR_TEXT_SEC, 0);
    }

    char ams[256];
    ams[0] = 0;
    if (p->ams_tray_count > 0) {
        size_t pos = 0;
        for (int i = 0; i < p->ams_tray_count && pos < sizeof(ams) - 48; i++) {
            const bambu_ams_tray_t *t = &p->ams_trays[i];
            if (!t->present) {
                continue;
            }
            int n = snprintf(ams + pos, sizeof(ams) - pos, "T%s %s %s\n",
                             t->tray_id, t->type[0] ? t->type : "?",
                             t->color_hex[0] ? t->color_hex : "—");
            if (n > 0) {
                pos += (size_t)n;
            }
        }
    }
    if (ams[0]) {
        ui_bambu_update_label(s_dev.lbl_ams, ams);
    } else {
        ui_bambu_update_label(s_dev.lbl_ams, tr("未检测到 AMS 数据"));
    }
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh_ui();
}

static void on_pushall(lv_event_t *e)
{
    (void)e;
    if (bambu_service_request_pushall() == ESP_OK) {
        ui_toast(tr("已请求完整状态同步"), UI_TOAST_INFO);
    } else {
        ui_toast(tr("刷新过于频繁或未连接"), UI_TOAST_ERROR);
    }
}

static void on_light(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    const bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    const bool chamber = sw == s_dev.sw_chamber;
    s_dev.light_touched = lv_tick_get();
    esp_err_t err = chamber ? bambu_service_set_chamber_light(on) : bambu_service_set_work_light(on);
    if (err != ESP_OK) {
        if (on) lv_obj_remove_state(sw, LV_STATE_CHECKED);
        else lv_obj_add_state(sw, LV_STATE_CHECKED);
        s_dev.light_touched = lv_tick_get() - 4001;
    }
    ui_bambu_command_result(err, chamber ? (on ? "打开机箱灯" : "关闭机箱灯") : (on ? "打开工作灯" : "关闭工作灯"));
}

static lv_obj_t *light_switch(lv_obj_t *parent, const char *label)
{
    lv_obj_t *row = ui_create_row(parent);
    lv_obj_set_height(row, 40);
    lv_obj_t *name = ui_create_label_bind(row, label, UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(name, 1);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 52, 28);
    lv_obj_set_ext_click_area(sw, 6);
    lv_obj_set_style_bg_color(sw, UI_COLOR_TRACK, 0);
    lv_obj_set_style_bg_color(sw, UI_COLOR_PRIMARY, LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_add_event_cb(sw, on_light, LV_EVENT_VALUE_CHANGED, NULL);
    return sw;
}

static bool read_temperature(lv_obj_t *ta,int *value)
{
    const char *text=lv_textarea_get_text(ta);char *end=NULL;
    if(!text || !*text)return false;
    long v=strtol(text,&end,10);while(end && *end==' ')++end;
    if(end==text || !end || *end || v<0 || v>1000)return false;
    *value=(int)v;return true;
}

static void on_set_nozzle(lv_event_t *e)
{ (void)e;int value;if(!read_temperature(s_dev.ta_nozzle,&value)){ui_toast(tr("请输入有效的目标温度"),UI_TOAST_ERROR);return;}ui_bambu_command_result(bambu_service_set_nozzle_target_c(value),"喷头目标温度"); }

static void on_set_bed(lv_event_t *e)
{ (void)e;int value;if(!read_temperature(s_dev.ta_bed,&value)){ui_toast(tr("请输入有效的目标温度"),UI_TOAST_ERROR);return;}ui_bambu_command_result(bambu_service_set_bed_target_c(value),"热床目标温度"); }

static void on_buzzer_off(lv_event_t *e)
{ (void)e;ui_bambu_command_result(bambu_studio_stop_buzzer(),"关闭蜂鸣器"); }

static void on_calib(lv_event_t *event)
{
    (void)event;
    bambu_svc_snapshot_t snapshot;
    bambu_service_snapshot(&snapshot);
    esp_err_t result = device_idle(&snapshot) ?
        bambu_studio_start_calibration(true, true, true, false, false, false, false) :
        ESP_ERR_INVALID_STATE;
    ui_bambu_command_result(result, "全校准");
}

static void on_timelapse(lv_event_t *e)
{
    bool enable = (bool)(intptr_t)lv_event_get_user_data(e);
    bambu_svc_snapshot_t snapshot;
    bambu_service_snapshot(&snapshot);
    esp_err_t result = snapshot.connected && snapshot.printer.has_data ?
        bambu_studio_camera_timelapse(enable) : ESP_ERR_INVALID_STATE;
    ui_bambu_command_result(result, "延时摄影");
}

static void on_ams_reset(lv_event_t *event)
{
    (void)event;
    bambu_svc_snapshot_t snapshot;
    bambu_service_snapshot(&snapshot);
    esp_err_t result = device_idle(&snapshot) && snapshot.printer.ams_installed ?
        bambu_studio_ams_reset() : ESP_ERR_INVALID_STATE;
    ui_bambu_command_result(result, "AMS 复位");
}

static lv_obj_t *device_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_dev, 0, sizeof(s_dev));

    const bool land = ui_screen_is_landscape();

    lv_obj_t *root = ui_create_page_root(parent);
    lv_obj_t *content = ui_create_content(root);
    ui_create_page_header_bind(content, "灯光与校准", "灯光、温度、校准与状态同步", pm_back_cb);

    lv_obj_t *body = content;
    if (land) {
        lv_obj_set_flex_grow(content, 1);
        lv_obj_set_style_min_height(content, 0, 0);
        lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        body = lv_obj_create(content);
        lv_obj_remove_style_all(body);
        lv_obj_set_width(body, LV_PCT(100));
        lv_obj_set_flex_grow(body, 1);
        lv_obj_set_style_min_height(body, 0, 0);
        ui_land_cap_scroll_area(body, 0);
        lv_obj_set_flex_flow(body, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(body, UI_PAD_SM, 0);
    }

    lv_obj_t *col_l = body;
    lv_obj_t *col_r = body;
    if (land) {
        lv_obj_t *cols = lv_obj_create(body);
        lv_obj_remove_style_all(cols);
        lv_obj_set_width(cols, LV_PCT(100));
        lv_obj_set_height(cols, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(cols, ui_land_gap(), 0);
        lv_obj_clear_flag(cols, LV_OBJ_FLAG_SCROLLABLE);
        col_l = lv_obj_create(cols);
        col_r = lv_obj_create(cols);
        lv_obj_remove_style_all(col_l);
        lv_obj_remove_style_all(col_r);
        lv_obj_set_width(col_l, 0);
        lv_obj_set_width(col_r, 0);
        lv_obj_set_flex_grow(col_l, 1);
        lv_obj_set_flex_grow(col_r, 1);
        lv_obj_set_height(col_l, LV_SIZE_CONTENT);
        lv_obj_set_height(col_r, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(col_l, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_flow(col_r, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(col_l, UI_PAD_SM, 0);
        lv_obj_set_style_pad_row(col_r, UI_PAD_SM, 0);
    }

    lv_obj_t *sys = ui_create_card(col_l);
    ui_create_section_title_bind(sys, "系统");
    s_dev.lbl_fw = ui_create_label(sys, tr("—"), UI_FONT_BODY, UI_COLOR_TEXT);
    s_dev.lbl_wifi = ui_create_label(sys, tr("—"), UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    ui_create_btn_bind(sys, "刷新打印机状态", LV_PCT(100), UI_BTN_H_SM, UI_BTN_FILLED, on_pushall,
                  NULL);
    lv_obj_t *srow = ui_create_row(sys);
    ui_create_btn_bind(srow, "关蜂鸣器", LV_PCT(48), UI_BTN_H_SM, UI_BTN_OUTLINE, on_buzzer_off,
                  NULL);
    s_dev.btn_calibrate = ui_create_btn_bind(srow, "全校准", LV_PCT(48), UI_BTN_H_SM, UI_BTN_OUTLINE, on_calib, NULL);

    lv_obj_t *light = ui_create_card(col_l);
    ui_create_section_title_bind(light, "灯光");
    s_dev.sw_chamber = light_switch(light, "机箱灯");
    s_dev.sw_work = light_switch(light, "工作灯");

    lv_obj_t *temp = ui_create_card(land ? col_r : body);
    ui_create_section_title_bind(temp, "目标温度");
    ui_create_label_bind(temp, "喷嘴 °C", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    s_dev.ta_nozzle = lv_textarea_create(temp);
    lv_obj_set_width(s_dev.ta_nozzle, LV_PCT(100));
    lv_obj_set_height(s_dev.ta_nozzle, ui_land_input_h());
    lv_textarea_set_one_line(s_dev.ta_nozzle, true);
    ui_style_textarea_field(s_dev.ta_nozzle);
    lv_textarea_set_accepted_chars(s_dev.ta_nozzle, "0123456789");
    lv_textarea_set_max_length(s_dev.ta_nozzle, 3);
    tr_bind_placeholder(s_dev.ta_nozzle, "输入温度");
    ui_keyboard_bind(s_dev.ta_nozzle);
    ui_create_btn_bind(temp, "设置喷嘴", LV_PCT(100), UI_BTN_H_SM, UI_BTN_OUTLINE, on_set_nozzle,
                  NULL);
    ui_create_label_bind(temp, "热床 °C", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    s_dev.ta_bed = lv_textarea_create(temp);
    lv_obj_set_width(s_dev.ta_bed, LV_PCT(100));
    lv_obj_set_height(s_dev.ta_bed, ui_land_input_h());
    lv_textarea_set_one_line(s_dev.ta_bed, true);
    ui_style_textarea_field(s_dev.ta_bed);
    lv_textarea_set_accepted_chars(s_dev.ta_bed, "0123456789");
    lv_textarea_set_max_length(s_dev.ta_bed, 3);
    tr_bind_placeholder(s_dev.ta_bed, "输入温度");
    ui_keyboard_bind(s_dev.ta_bed);
    ui_create_btn_bind(temp, "设置热床", LV_PCT(100), UI_BTN_H_SM, UI_BTN_OUTLINE, on_set_bed, NULL);

    lv_obj_t *fan = ui_create_card(land ? col_r : body);
    ui_create_section_title_bind(fan, "风扇");
    s_dev.lbl_fans = ui_create_label(fan, tr("—"), land ? UI_FONT_CAPTION : UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(s_dev.lbl_fans, LV_PCT(100));
    lv_label_set_long_mode(s_dev.lbl_fans, LV_LABEL_LONG_WRAP);

    lv_obj_t *hms = ui_create_card(land ? col_r : body);
    ui_create_section_title(hms, tr("HMS"));
    s_dev.lbl_hms = ui_create_label(hms, tr("—"), UI_FONT_BODY, UI_COLOR_TEXT);

    lv_obj_t *timelapse = ui_create_card(col_l);
    ui_create_section_title_bind(timelapse, "延时摄影");
    lv_obj_t *trow = ui_create_row(timelapse);
    s_dev.btn_timelapse_on = ui_create_btn_bind(trow, "开启", LV_PCT(48), UI_BTN_H_SM,
                                                UI_BTN_OUTLINE, on_timelapse, (void *)(intptr_t)1);
    s_dev.btn_timelapse_off = ui_create_btn_bind(trow, "关闭", LV_PCT(48), UI_BTN_H_SM,
                                                 UI_BTN_OUTLINE, on_timelapse, NULL);

    lv_obj_t *ams = ui_create_card(body);
    ui_create_section_title_bind(ams, "AMS 槽位");
    s_dev.btn_ams_reset = ui_create_btn_bind(ams, "AMS 复位", LV_PCT(100), UI_BTN_H_SM,
                                            UI_BTN_OUTLINE, on_ams_reset, NULL);
    s_dev.lbl_ams = ui_create_label(ams, tr("—"), UI_FONT_BODY, UI_COLOR_TEXT);
    lv_label_set_long_mode(s_dev.lbl_ams, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_dev.lbl_ams, LV_PCT(100));
    if (land) {
        lv_obj_set_style_max_height(s_dev.lbl_ams, 72, 0);
    }

    s_dev.timer = lv_timer_create(timer_cb, 1000, NULL);
    refresh_ui();
    return root;
}

static void device_destroy(void *user_data)
{
    (void)user_data;
    if (s_dev.timer) {
        lv_timer_delete(s_dev.timer);
        s_dev.timer = NULL;
    }
}

static void device_on_pause(void *user_data)
{
    (void)user_data;
    ui_keyboard_hide();
    if (s_dev.timer) {
        lv_timer_pause(s_dev.timer);
    }
}

static void device_on_resume(void *user_data)
{
    (void)user_data;
    if (s_dev.timer) {
        lv_timer_resume(s_dev.timer);
    }
    refresh_ui();
}

static void device_on_language(void *user_data)
{
    (void)user_data;
    refresh_ui();
}

const page_t page_device = {
    .on_language = device_on_language,
    .name = "设备",
    .create = device_create,
    .destroy = device_destroy,
    .on_pause = device_on_pause,
    .on_resume = device_on_resume,
    .cache = PM_CACHE_KEEP_ALIVE,
    .user_data = NULL,
};
