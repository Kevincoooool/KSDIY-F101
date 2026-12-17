#include "Control.h"
#include "../Device/Device.h"

#include "JobModel.h"
#include "bambu_service.h"
#include "bambu_studio_api.h"
#include "page_manager.h"
#include "i18n.h"
#include "ui_bambu.h"
#include "ui_screen.h"
#include "bambu_profile.h"
#include "ui_bambu_command.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float step_mm;
    lv_obj_t *lbl_motion_hint;
    lv_obj_t *lbl_extrusion_hint;
    lv_obj_t *lbl_nozzle_tgt;
    lv_obj_t *lbl_bed_tgt;
    lv_obj_t *lbl_status;
    lv_obj_t *lbl_fans[3];
    lv_obj_t *step_btns[3];
    lv_obj_t *btn_pause, *btn_stop;
    lv_obj_t *btn_nozzle_down, *btn_bed_down;
    lv_obj_t *fans[15], *speeds[4];
    unsigned fan_count;
    lv_obj_t *motion[12], *extrusion[2], *temperature[12];
    unsigned motion_count, extrusion_count, temperature_count;
    uint32_t temp_seq, temp_started;
    lv_timer_t *timer;
} ctrl_ui_t;

static ctrl_ui_t s_ctrl;

static const char *motion_block_reason(const bambu_svc_snapshot_t *snap)
{
    if (!snap->connected) return "需要局域网连接";
    if (!snap->printer.has_data) return "等待打印机上报";

    bambu_print_state_t state = snap->printer.state;
    if (state == BAMBU_PRINT_IDLE || state == BAMBU_PRINT_FINISHED || state == BAMBU_PRINT_FAILED)
        return NULL;

    return "打印机忙，手动控制已锁定";
}

static const char *extrusion_block_reason(const bambu_svc_snapshot_t *snap, const char *motion_reason)
{
    if (motion_reason) return motion_reason;
    if (!(snap->printer.nozzle_temp >= 170.f)) return "喷嘴达到 170 °C 后可进退料";
    return NULL;
}

static bool manual_allowed(bool extrude)
{
    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    const char *reason = motion_block_reason(&snap);
    return (extrude ? extrusion_block_reason(&snap, reason) : reason) == NULL;
}

static lv_obj_t *tracked_button(lv_obj_t *parent,const char *text,int32_t w,int32_t h,
                                ui_btn_style_t style,lv_event_cb_t cb,void *data,int group)
{
    lv_obj_t *btn=ui_create_btn(parent,group == 2 ? text : tr(text),w,h,style,cb,data);
    if (group != 2) tr_bind(lv_obj_get_child(btn, 0), text);
    if(group==0 && s_ctrl.motion_count<12)s_ctrl.motion[s_ctrl.motion_count++]=btn;
    if(group==1 && s_ctrl.extrusion_count<2)s_ctrl.extrusion[s_ctrl.extrusion_count++]=btn;
    if(group==2 && s_ctrl.temperature_count<12)s_ctrl.temperature[s_ctrl.temperature_count++]=btn;
    return btn;
}
#define motion_btn(...) tracked_button(__VA_ARGS__,0)
#define extrusion_btn(...) tracked_button(__VA_ARGS__,1)
#define temperature_btn(...) tracked_button(__VA_ARGS__,2)

static void set_enabled(lv_obj_t *button,bool enabled)
{
    if (!button || lv_obj_has_state(button, LV_STATE_DISABLED) == !enabled) return;
    if (enabled) lv_obj_remove_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void jog(char axis,float dir)
{
    esp_err_t rc=manual_allowed(false)?bambu_service_jog_axis(axis,s_ctrl.step_mm*dir,axis=='Z'?900:3000):ESP_ERR_INVALID_STATE;
    ui_bambu_command_result(rc,"手动移动");
}

static void on_jog(lv_event_t *e)
{
    const char *tag = (const char *)lv_event_get_user_data(e);
    if (!tag) {
        return;
    }
    if (strcmp(tag, "X+") == 0) {
        jog('X', 1);
    } else if (strcmp(tag, "X-") == 0) {
        jog('X', -1);
    } else if (strcmp(tag, "Y+") == 0) {
        jog('Y', 1);
    } else if (strcmp(tag, "Y-") == 0) {
        jog('Y', -1);
    } else if (strcmp(tag, "Z+") == 0) {
        jog('Z', 1);
    } else if (strcmp(tag, "Z-") == 0) {
        jog('Z', -1);
    }
}

static void on_step(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx == 1) {
        s_ctrl.step_mm = 1.f;
    } else if (idx == 2) {
        s_ctrl.step_mm = 10.f;
    } else {
        s_ctrl.step_mm = 0.1f;
    }
    ui_bambu_step_pills_set_active(s_ctrl.step_btns, idx);
}

static void on_home(lv_event_t *e)
{ (void)e;ui_bambu_command_result(manual_allowed(false)?bambu_service_home_axes():ESP_ERR_INVALID_STATE,"回零"); }

static void on_extrude(lv_event_t *e)
{
    bool out=(bool)(intptr_t)lv_event_get_user_data(e);
    ui_bambu_command_result(manual_allowed(true)?bambu_service_extrude_mm(out?10.f:-10.f):ESP_ERR_INVALID_STATE,out?"进料":"退料");
}

static void send_temperature(bool bed,int value)
{
    bambu_svc_snapshot_t snap;bambu_service_snapshot(&snap);
    if(!snap.connected || !snap.printer.has_data || s_ctrl.temp_seq){
        ui_toast(tr(s_ctrl.temp_seq?"请等待上一条指令确认":"请先连接并同步打印机状态"),UI_TOAST_INFO);return;
    }
    esp_err_t rc=bed?bambu_service_set_bed_target_c(value):bambu_service_set_nozzle_target_c(value);
    ui_bambu_command_result(rc,bed?"热床目标温度":"喷头目标温度");
    if(rc==ESP_OK){s_ctrl.temp_seq=bambu_service_last_seq();s_ctrl.temp_started=lv_tick_get();}
}

static void on_temp_preset(lv_event_t *e)
{
    intptr_t pack=(intptr_t)lv_event_get_user_data(e);
    send_temperature((pack>>16)!=0,(int)(pack&0xffff));
}

static void on_temp_adj(lv_event_t *e)
{
    intptr_t pack=(intptr_t)lv_event_get_user_data(e);
    bool bed=(pack&2)!=0;
    bambu_svc_snapshot_t snap;bambu_service_snapshot(&snap);
    if(!snap.connected || !snap.printer.has_data){ui_toast(tr("请先连接并同步打印机状态"),UI_TOAST_ERROR);return;}
    float target = bed ? snap.printer.bed_target : snap.printer.nozzle_target;
    if (!isfinite(target) || target < 0.f || target > 320.f) {
        ui_toast(tr("请先设置目标温度"), UI_TOAST_INFO);
        return;
    }
    bool increase = (pack & 1) != 0;
    if (!increase && target == 0.f) return;
    int adjusted = (int)target + (increase ? 5 : -5);
    send_temperature(bed, adjusted < 0 ? 0 : adjusted);
}

static void on_pause(lv_event_t *e)
{
    (void)e;JobModel_t m;JobModel_GetSnapshot(&m, NULL);
    ui_bambu_command_result(m.can_resume?bambu_service_resume():m.can_pause?bambu_service_pause():ESP_ERR_INVALID_STATE,m.can_resume?"继续打印":"暂停打印");
}

static void on_stop(lv_event_t *e)
{
    (void)e;
    ui_bambu_confirm_stop_print();
}

static void on_level(lv_event_t *e)
{
    (void)e;ui_bambu_command_result(manual_allowed(false)?bambu_studio_start_calibration(false,true,false,false,false,false,false):ESP_ERR_INVALID_STATE,"自动调平");
}

static void on_speed(lv_event_t *e)
{ ui_bambu_command_result(bambu_service_set_speed_level((int)(intptr_t)lv_event_get_user_data(e)),"打印速度"); }
static void on_fan(lv_event_t *e)
{
    unsigned packed=(unsigned)(uintptr_t)lv_event_get_user_data(e);
    unsigned fan=packed>>8,percent=packed&255;
    if(fan<1||fan>3||percent>100)return;
    /* Studio DevFan legacy protocol: part=1, auxiliary=2, chamber=3. */
    char gcode[40];snprintf(gcode,sizeof(gcode),"M106 P%u S%u",fan,(percent*255+50)/100);
    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    esp_err_t rc = snap.connected && snap.printer.has_data ?
                   bambu_service_send_gcode_line(gcode) : ESP_ERR_INVALID_STATE;
    ui_bambu_command_result(rc,"风扇");
}
static void build_fan_speed(lv_obj_t *parent)
{
    lv_obj_t *card=ui_create_card(parent);ui_create_section_title_bind(card,"打印速度");
    lv_obj_t *speeds=ui_create_row(card);const char *names[]={"静音","标准","运动","狂暴"};
    for(int i=0;i<4;++i)s_ctrl.speeds[i]=ui_create_btn_bind(speeds,names[i],0,36,UI_BTN_OUTLINE,on_speed,(void*)(intptr_t)(i+1));
    card=ui_create_card(parent);ui_create_section_title_bind(card,"风扇");
    bambu_lan_config_t profile;
    if (bambu_service_copy_lan_config(&profile) != ESP_OK) bambu_profile_load(&profile);
    const char *fan_names[]={"模型风扇","辅助风扇","机箱风扇"};
    int count=bambu_model_supports_chamber(profile.model)?3:1;
    for(int i=0;i<count;++i){
        lv_obj_t *head=ui_create_row(card);ui_create_label_bind(head,fan_names[i],UI_FONT_BODY,UI_COLOR_TEXT);
        s_ctrl.lbl_fans[i]=ui_create_label(head,"—",UI_FONT_CAPTION,UI_COLOR_TEXT_SEC);
        lv_obj_t *row=ui_create_row(card);
        for(int p=0;p<=100;p+=25){char label[12];snprintf(label,sizeof(label),"%d%%",p);s_ctrl.fans[s_ctrl.fan_count++]=ui_create_btn(row,label,0,34,UI_BTN_OUTLINE,on_fan,(void*)(uintptr_t)(((i+1)<<8)|p));}
    }
}
static void refresh_ui(void)
{
    JobModel_t m;
    JobModel_GetSnapshot(&m, NULL);
    char status[120];
    snprintf(status, sizeof(status), "%s | %s", m.mode_text, tr(m.state_text));
    ui_bambu_update_label(s_ctrl.lbl_status, status);
    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    int fan_values[]={snap.printer.cooling_fan_pct,snap.printer.big_fan1_pct,snap.printer.big_fan2_pct};
    for(int i=0;i<3;++i)if(s_ctrl.lbl_fans[i]){char text[16];if(snap.connected&&snap.printer.has_data)snprintf(text,sizeof(text),"%d%%",fan_values[i]);else snprintf(text,sizeof(text),"—");ui_bambu_update_label(s_ctrl.lbl_fans[i],text);}
    if(s_ctrl.temp_seq && (!snap.connected || lv_tick_get()-s_ctrl.temp_started>=10000 ||
       bambu_service_ack_query(s_ctrl.temp_seq,NULL,0)!=BAMBU_ACK_PENDING))s_ctrl.temp_seq=0;
    const char *motion_reason = motion_block_reason(&snap);
    const char *extrusion_reason = extrusion_block_reason(&snap, motion_reason);
    ui_bambu_update_label(s_ctrl.lbl_motion_hint, tr(motion_reason ? motion_reason : "控制前请开启仅局域网和开发者模式"));
    ui_bambu_update_label(s_ctrl.lbl_extrusion_hint, tr(extrusion_reason ? extrusion_reason : "每次进退料 10 mm"));
    for (unsigned i = 0; i < s_ctrl.motion_count; ++i)
        set_enabled(s_ctrl.motion[i], motion_reason == NULL);
    for (unsigned i = 0; i < 3; ++i)
        set_enabled(s_ctrl.step_btns[i], motion_reason == NULL);
    for (unsigned i = 0; i < s_ctrl.extrusion_count; ++i)
        set_enabled(s_ctrl.extrusion[i], extrusion_reason == NULL);

    bool ready = snap.connected && snap.printer.has_data;
    for (unsigned i = 0; i < s_ctrl.fan_count; ++i) set_enabled(s_ctrl.fans[i], ready);
    for (unsigned i = 0; i < 4; ++i) set_enabled(s_ctrl.speeds[i], m.can_pause || m.can_resume);

    bool can_set_temp = ready && !s_ctrl.temp_seq;
    for (unsigned i = 0; i < s_ctrl.temperature_count; ++i) {
        lv_obj_t *button = s_ctrl.temperature[i];
        bool enabled = can_set_temp;
        if (button == s_ctrl.btn_nozzle_down) enabled = enabled && snap.printer.nozzle_target > 0.f;
        if (button == s_ctrl.btn_bed_down) enabled = enabled && snap.printer.bed_target > 0.f;
        set_enabled(button, enabled);
    }
    set_enabled(s_ctrl.btn_pause,m.can_pause||m.can_resume);set_enabled(s_ctrl.btn_stop,m.can_cancel);
    if(s_ctrl.btn_pause){lv_obj_t *label=lv_obj_get_child(s_ctrl.btn_pause,0);if(label)ui_bambu_update_label(label,tr(m.can_resume?"继续":"暂停"));}
    if (snap.connected && snap.printer.has_data) {
        char n[16];
        snprintf(n, sizeof(n), "%.0f", snap.printer.nozzle_target);
        ui_bambu_update_label(s_ctrl.lbl_nozzle_tgt, n);
        snprintf(n, sizeof(n), "%.0f", snap.printer.bed_target);
        ui_bambu_update_label(s_ctrl.lbl_bed_tgt, n);
    } else {
        ui_bambu_update_label(s_ctrl.lbl_nozzle_tgt,"—");ui_bambu_update_label(s_ctrl.lbl_bed_tgt,"—");
    }
}

static void refresh_timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh_ui();
}

/* Preserve the full movement distance on the narrow landscape cards. */
static void compact_action_labels(lv_obj_t *row)
{
    if (!ui_screen_is_landscape()) return;
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); ++i) {
        lv_obj_t *btn = lv_obj_get_child(row, i);
        lv_obj_set_style_pad_hor(btn, 2, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(btn, 0), UI_FONT_CAPTION, 0);
    }
}

static void control_build_action_row(lv_obj_t *parent)
{
    lv_obj_t *act = ui_create_row(parent);
    const lv_coord_t act_h = ui_land_btn_h_sm();
    motion_btn(act, "回零", 0, act_h, UI_BTN_OUTLINE, on_home, NULL);
    motion_btn(act, "自动调平", 0, act_h, UI_BTN_OUTLINE, on_level, NULL);
    s_ctrl.btn_pause=ui_create_btn_bind(act, "暂停", 0, act_h, UI_BTN_FILLED, on_pause, NULL);
    s_ctrl.btn_stop=ui_create_btn_bind(act, "停止", 0, act_h, UI_BTN_DANGER, on_stop, NULL);
    compact_action_labels(act);
}

static void control_build_xyz_card(lv_obj_t *left, bool with_actions)
{
    const bool land = ui_screen_is_landscape();

    lv_obj_set_style_bg_color(left, UI_BAMBU_CARD, 0);
    ui_create_section_title_bind(left, "XYZ 移动控制");
    if (land) {
        lv_obj_t *prow = ui_create_row(left);
        const char *labels[] = { "0.1", "1", "10" };
        for (int i = 0; i < 3; i++) {
            s_ctrl.step_btns[i] = ui_create_btn(prow, labels[i], 0, 40, UI_BTN_OUTLINE,
                                                on_step, (void *)(intptr_t)i);
        }
        ui_bambu_step_pills_set_active(s_ctrl.step_btns, 0);
    } else {
        ui_bambu_step_pills_create(left, s_ctrl.step_btns, on_step);
    }

    lv_obj_t *pad_row = ui_create_row(left);
    if (!land) {
        lv_obj_set_flex_grow(pad_row, 1);
        lv_obj_set_style_min_height(pad_row, 116, 0);
    } else {
        lv_obj_set_flex_grow(pad_row, 0);
    }
    lv_obj_set_style_pad_column(pad_row, land ? UI_PAD_SM : 24, 0);
    lv_obj_set_flex_align(pad_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    /* Portrait has the room for thumb-sized jog keys; landscape stays compact. */
    const int jog_sz = land ? 44 : 60;
    const int jog_h = land ? 42 : 50;
    const int jog_gap = land ? 4 : 6;
    const lv_coord_t dpad_w = (lv_coord_t)(jog_sz * 3 + jog_gap * 2);

    lv_obj_t *col = lv_obj_create(pad_row);
    lv_obj_remove_style_all(col);
    lv_obj_set_width(col, dpad_w);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(col, jog_gap, 0);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);

    motion_btn(col, LV_SYMBOL_UP, jog_sz, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"Y+");
    lv_obj_t *mid = ui_create_row(col);
    lv_obj_set_width(mid, dpad_w);
    lv_obj_set_style_pad_column(mid, jog_gap, 0);
    motion_btn(mid, LV_SYMBOL_LEFT, jog_sz, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"X-");
    motion_btn(mid, LV_SYMBOL_HOME, jog_sz, jog_h, UI_BTN_FILLED, on_home, NULL);
    motion_btn(mid, LV_SYMBOL_RIGHT, jog_sz, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"X+");
    motion_btn(col, LV_SYMBOL_DOWN, jog_sz, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"Y-");

    lv_obj_t *zcol = lv_obj_create(pad_row);
    lv_obj_remove_style_all(zcol);
    const int z_w = land ? 46 : jog_sz;
    lv_obj_set_size(zcol, z_w, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(zcol, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(zcol, land ? 6 : 14, 0);
    lv_obj_clear_flag(zcol, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *z_up = motion_btn(zcol, "Z" LV_SYMBOL_UP, z_w, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"Z-");
    lv_obj_t *z_down = motion_btn(zcol, "Z" LV_SYMBOL_DOWN, z_w, jog_h, UI_BTN_OUTLINE, on_jog, (void *)"Z+");
    lv_obj_set_style_pad_hor(z_up, 0, 0);
    lv_obj_set_style_pad_hor(z_down, 0, 0);

    s_ctrl.lbl_motion_hint = ui_create_label(left, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(s_ctrl.lbl_motion_hint, LV_PCT(100));

    if (with_actions) {
        control_build_action_row(left);
    }
}

static void on_device_details(lv_event_t *event)
{
    (void)event;
    pm_push(&page_device);
}

static void control_build_temp_stack(lv_obj_t *parent)
{
    lv_obj_t *ex_card = ui_create_card(parent);
    lv_obj_set_style_bg_color(ex_card, UI_BAMBU_CARD, 0);
    ui_create_section_title_bind(ex_card, "挤出控制");
    lv_obj_t *ex = ui_create_row(ex_card);
    extrusion_btn(ex, "退料 10 mm", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_OUTLINE, on_extrude,
                  (void *)(intptr_t)0);
    extrusion_btn(ex, "进料 10 mm", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_FILLED, on_extrude,
                  (void *)(intptr_t)1);
    compact_action_labels(ex);
    s_ctrl.lbl_extrusion_hint = ui_create_label(ex_card, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(s_ctrl.lbl_extrusion_hint, LV_PCT(100));

    lv_obj_t *noz = ui_create_card(parent);
    lv_obj_set_style_bg_color(noz, UI_BAMBU_CARD, 0);
    ui_create_label_bind(noz, "喷头 °C", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *nr = ui_create_row(noz);
    s_ctrl.btn_nozzle_down = temperature_btn(nr, LV_SYMBOL_MINUS, 42, 40, UI_BTN_OUTLINE,
                                                on_temp_adj, (void *)(intptr_t)0);
    s_ctrl.lbl_nozzle_tgt = ui_create_label(nr, "—", UI_FONT_NUM_SM, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(s_ctrl.lbl_nozzle_tgt, 1);
    temperature_btn(nr, LV_SYMBOL_PLUS, 42, 40, UI_BTN_OUTLINE, on_temp_adj, (void *)(intptr_t)1);
    lv_obj_t *np = ui_create_row(noz);
    for (int t = 180; t <= 240; t += 20) {
        char tb[8];
        snprintf(tb, sizeof(tb), "%d", t);
        temperature_btn(np, tb, 0, 40, UI_BTN_OUTLINE, on_temp_preset, (void *)(intptr_t)t);
    }

    lv_obj_t *bed = ui_create_card(parent);
    lv_obj_set_style_bg_color(bed, UI_BAMBU_CARD, 0);
    ui_create_label_bind(bed, "热床 °C", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *br = ui_create_row(bed);
    s_ctrl.btn_bed_down = temperature_btn(br, LV_SYMBOL_MINUS, 42, 40, UI_BTN_OUTLINE,
                                             on_temp_adj, (void *)(intptr_t)2);
    s_ctrl.lbl_bed_tgt = ui_create_label(br, "—", UI_FONT_NUM_SM, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(s_ctrl.lbl_bed_tgt, 1);
    temperature_btn(br, LV_SYMBOL_PLUS, 42, 40, UI_BTN_OUTLINE, on_temp_adj, (void *)(intptr_t)3);
    int beds[] = { 40, 60, 80, 100 };
    lv_obj_t *bpr = ui_create_row(bed);
    for (size_t i = 0; i < 4; i++) {
        char tb[8];
        snprintf(tb, sizeof(tb), "%d", beds[i]);
        temperature_btn(bpr, tb, 0, 40, UI_BTN_OUTLINE, on_temp_preset,
                      (void *)(intptr_t)(beds[i] | (1 << 16)));
    }

    lv_obj_t *st = ui_create_card(parent);
    lv_obj_set_style_bg_color(st, UI_BAMBU_CARD, 0);
    ui_create_section_title_bind(st, "当前状态");
    s_ctrl.lbl_status = ui_create_label(st, "—", UI_FONT_BODY, UI_COLOR_PRIMARY);
    ui_create_btn_bind(st, "设备与 AMS", LV_PCT(100), UI_BTN_H_SM,
                       UI_BTN_OUTLINE, on_device_details, NULL);
    build_fan_speed(parent);
}

static lv_obj_t *control_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_ctrl, 0, sizeof(s_ctrl));
    s_ctrl.step_mm = 0.1f;

    const bool land = ui_screen_is_landscape();

    lv_obj_t *root = ui_create_page_root(parent);
    lv_obj_set_style_bg_color(root, UI_BAMBU_BG, 0);
    lv_obj_t *content = ui_create_content(root);
    ui_create_page_header_bind(content, "控制", "XYZ · 温度", pm_back_cb);

    if (!land) {
        lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(content, UI_PAD_SM, 0);
        lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_AUTO);
        lv_obj_t *xyz = ui_create_card(content);
        control_build_xyz_card(xyz, true);
        control_build_temp_stack(content);
        s_ctrl.timer = lv_timer_create(refresh_timer_cb, 1000, NULL);
        refresh_ui();
        return root;
    }

    lv_obj_t *row = lv_obj_create(content);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_grow(row, 1);
    lv_obj_set_style_min_height(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, UI_PAD_SM, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_style_min_height(content, 0, 0);
    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *left_col = lv_obj_create(row);
    lv_obj_remove_style_all(left_col);
    lv_obj_set_width(left_col, LV_PCT(58));
    lv_obj_set_height(left_col, LV_PCT(100));
    lv_obj_set_flex_flow(left_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(left_col, 2, 0);
    lv_obj_clear_flag(left_col, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *left = ui_create_card(left_col);
    lv_obj_set_width(left, LV_PCT(100));
    lv_obj_set_flex_grow(left, 1);
    lv_obj_set_style_min_height(left, 0, 0);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    control_build_xyz_card(left, false);
    control_build_action_row(left_col);

    lv_obj_t *right = lv_obj_create(row);
    lv_obj_remove_style_all(right);
    lv_obj_set_flex_grow(right, 1);
    lv_obj_set_height(right, LV_PCT(100));
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(right, UI_PAD_SM, 0);
    lv_obj_add_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(right, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_scroll_dir(right, LV_DIR_VER);

    control_build_temp_stack(right);

    s_ctrl.timer = lv_timer_create(refresh_timer_cb, 1000, NULL);
    refresh_ui();
    return root;
}

static void control_destroy(void *user_data)
{
    (void)user_data;
    if (s_ctrl.timer) {
        lv_timer_delete(s_ctrl.timer);
        s_ctrl.timer = NULL;
    }
}

static void control_on_pause(void *user_data)
{
    (void)user_data;
    if (s_ctrl.timer) lv_timer_pause(s_ctrl.timer);
}

static void control_on_resume(void *user_data)
{
    (void)user_data;
    if (s_ctrl.timer) lv_timer_resume(s_ctrl.timer);
    refresh_ui();
}

static void control_on_language(void *user_data)
{
    (void)user_data;
    refresh_ui();
}

const page_t page_control = {
    .on_language = control_on_language,
    .name = "控制",
    .create = control_create,
    .destroy = control_destroy,
    .on_pause = control_on_pause,
    .on_resume = control_on_resume,
    .cache = PM_CACHE_KEEP_ALIVE,
    .user_data = NULL,
};

