#include "ui_bambu_command.h"
#include "Filament.h"
#include "../Home/HomeModel.h"

#include "bambu_service.h"
#include "bambu_cloud.h"
#include "bambu_scroll.h"
#include "bambu_studio_api.h"
#include "page_manager.h"
#include "i18n.h"
#include "ui_bambu.h"
#include "ui_screen.h"
#include "ui_modal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    ui_change_row_t change;
    lv_obj_t *root;
    lv_obj_t *lbl_mat;
    lv_obj_t *spool, *empty_ams;
    lv_obj_t *lbl_color;
    lv_obj_t *lbl_remain;
    ui_bambu_ams_col_t slots[4];
    int selected_slot;
    lv_obj_t *unit_select,*load_btn,*unload_btn;
    lv_obj_t *nozzle_btn,*nozzle_card;
    lv_obj_t *lines[BB_NOZZLES],*dots[BB_NOZZLES];
    int unit_ids[BAMBU_AMS_UNITS],unit_count,selected_unit;
    lv_timer_t *timer;
} filament_ui_t;

static filament_ui_t s_fil;

static bool filament_snapshot(bambu_svc_snapshot_t *snap)
{
    HomeModel_t selected;
    HomeModel_GetSnapshot(&selected);
    bambu_service_snapshot(snap);
    if (!selected.remote && ui_bambu_lan_matches(selected.serial,snap))return true;
    snap->connected=false;
    bambu_status_reset(&snap->printer);
    if(selected.cloud){
        static bambu_cloud_view_t cloud; /* UI task only */
        bambu_cloud_device_t device;
        bambu_cloud_selected_snapshot(&cloud,&device);
        if(cloud.live && selected.serial[0] && !strcmp(selected.serial,device.serial)){
            snap->connected=true;snap->printer=cloud.status;
        }
    }
    return false; /* cloud status is read-only */
}

static const bambu_ams_tray_t *selected_tray(const bambu_status_t *p,int slot)
{
    int uid=s_fil.unit_count?s_fil.unit_ids[s_fil.selected_unit]:-1;
    for(unsigned i=0;i<BAMBU_AMS_TRAYS;++i){
        const bambu_ams_tray_t *t=&p->ams_trays[i];
        if(t->unit_id==uid && t->slot_id==slot)return t;
    }
    return NULL;
}

static lv_color_t reported_color(const char *hex)
{
    if(!hex || strlen(hex)<6)return lv_color_hex(0x42484D);
    unsigned color=0;
    for(unsigned i=0;i<6;++i){
        unsigned char c=hex[i];unsigned n;
        if(c>='0' && c<='9')n=c-'0';else if(c>='a'&&c<='f')n=c-'a'+10;
        else if(c>='A'&&c<='F')n=c-'A'+10;else return lv_color_hex(0x42484D);
        color=(color<<4)|n;
    }
    return lv_color_hex(color);
}

/* Users pick spools by colour, not by RRGGBBAA; name the nearest common filament colour. */
static const char *color_name(const char *hex)
{
    static const struct { uint32_t rgb; const char *name; } named[] = {
        {0xFFFFFF, "白色"}, {0x000000, "黑色"}, {0x8E9089, "灰色"}, {0xC0C0C0, "银色"},
        {0xE02020, "红色"}, {0xFF6A13, "橙色"}, {0xF4EE2A, "黄色"}, {0x00AE42, "绿色"},
        {0x00B1B7, "青色"}, {0x0A2CA5, "蓝色"}, {0x5E43B7, "紫色"}, {0xF55A74, "粉色"},
        {0x7D4A2D, "棕色"}, {0xE4BD68, "金色"}, {0xF7E6DE, "米色"},
    };
    if (!hex || strlen(hex) < 6) return NULL;
    lv_color_t c = reported_color(hex);
    uint32_t best = UINT32_MAX;
    const char *name = NULL;
    for (unsigned i = 0; i < sizeof(named) / sizeof(named[0]); ++i) {
        int dr = (int)c.red - (int)(named[i].rgb >> 16 & 0xFF);
        int dg = (int)c.green - (int)(named[i].rgb >> 8 & 0xFF);
        int db = (int)c.blue - (int)(named[i].rgb & 0xFF);
        uint32_t d = (uint32_t)(2 * dr * dr + 4 * dg * dg + 3 * db * db);
        if (d < best) { best = d; name = named[i].name; }
    }
    return tr(name);
}

static bool can_change_filament(const bambu_svc_snapshot_t *snap)
{
    bambu_print_state_t state = snap->printer.state;
    bambu_filament_view_t view;
    bambu_filament_view(&snap->printer,&view);
    return !view.busy && snap->connected && snap->printer.has_data && snap->printer.ams_installed &&
           (state == BAMBU_PRINT_IDLE || state == BAMBU_PRINT_FINISHED || state == BAMBU_PRINT_FAILED) &&
           snap->printer.nozzle_temp >= 0.f && snap->printer.nozzle_temp <= 350.f &&
           snap->printer.nozzle_target >= 0.f && snap->printer.nozzle_target <= 350.f;
}

static void on_ams_load(lv_event_t *e)
{
    (void)e;
    int slot = s_fil.selected_slot - 1;
    if (slot < 0 || slot > 3) {
        return;
    }
    bambu_svc_snapshot_t snap;
    if(!filament_snapshot(&snap))return;
    const bambu_ams_tray_t *tray=selected_tray(&snap.printer,slot);
    if(!can_change_filament(&snap) || !tray || !tray->present){ui_toast(tr("该槽位无可用耗材"),UI_TOAST_ERROR);return;}
    int cur = (int)snap.printer.nozzle_temp;
    int tar = (int)snap.printer.nozzle_target;
    if (tar < 180) {
        tar = 220;
    }
    esp_err_t err = bambu_studio_ams_change_filament(true,tray->unit_id,tray->slot_id,cur,tar);
    ui_bambu_command_result(err,"AMS 进料");
}

static void on_ams_unload(lv_event_t *e)
{
    (void)e;
    bambu_svc_snapshot_t snap;
    if(!filament_snapshot(&snap))return;
    if(!can_change_filament(&snap)){ui_toast(tr("请确认 AMS 已连接且打印机空闲"),UI_TOAST_ERROR);return;}
    int unit=s_fil.unit_count?s_fil.unit_ids[s_fil.selected_unit]:0;
    int cur = (int)snap.printer.nozzle_temp;
    int tar = (int)snap.printer.nozzle_target;
    esp_err_t err = bambu_studio_ams_change_filament(false,unit,0,cur,tar);
    ui_bambu_command_result(err,"AMS 退料");
}

static void update_detail_from(int slot, const bambu_svc_snapshot_t *source,bool local)
{
    if (slot < 1 || slot > 4 || !s_fil.lbl_mat) {
        return;
    }
    s_fil.selected_slot = slot;
    for (int i = 0; i < 4; i++) {
        ui_bambu_ams_column_select(&s_fil.slots[i], (i + 1) == slot);
    }
    const bambu_ams_tray_t *t=selected_tray(&source->printer,slot-1);
    if(source->connected && source->printer.has_data && t && t->present){
        ui_bambu_update_label(s_fil.lbl_mat,t->type[0]?t->type:tr("未知耗材"));
        char color[48];const char *cn=color_name(t->color_hex);
        if(cn)snprintf(color,sizeof(color),"%s  #%.6s",cn,t->color_hex);else strlcpy(color,"—",sizeof(color));
        ui_bambu_update_label(s_fil.lbl_color,color);
        char remain[40];
        if(t->remain_percent>=0)snprintf(remain,sizeof(remain),"%s %d%%",tr("剩余"),t->remain_percent);
        else snprintf(remain,sizeof(remain),"%s",tr("打印机未上报剩余量"));
        ui_bambu_update_label(s_fil.lbl_remain,remain);
    }else{
        ui_bambu_update_label(s_fil.lbl_mat,tr(!source->connected?"未连接":source->printer.ams_installed?"空槽位":"未安装 AMS"));
        ui_bambu_update_label(s_fil.lbl_color,"—");ui_bambu_update_label(s_fil.lbl_remain,"—");
    }
    lv_color_t color = t && t->present ? reported_color(t->color_hex) : UI_COLOR_CARD_HI;
    if (s_fil.spool && !lv_color_eq(lv_obj_get_style_bg_color(s_fil.spool, 0), color))
        lv_obj_set_style_bg_color(s_fil.spool, color, 0);
    if(s_fil.load_btn){if(local && can_change_filament(source) && t && t->present)lv_obj_remove_state(s_fil.load_btn,LV_STATE_DISABLED);else lv_obj_add_state(s_fil.load_btn,LV_STATE_DISABLED);}
    if(s_fil.unload_btn){if(local && can_change_filament(source))lv_obj_remove_state(s_fil.unload_btn,LV_STATE_DISABLED);else lv_obj_add_state(s_fil.unload_btn,LV_STATE_DISABLED);}

}

static void on_slot_click(lv_event_t *e)
{
    bambu_svc_snapshot_t snap;
    bool local=filament_snapshot(&snap);
    update_detail_from((int)(intptr_t)lv_event_get_user_data(e),&snap,local);
}

static void nozzle_close(lv_obj_t *card,void *arg)
{
    (void)card;(void)arg;
    s_fil.nozzle_card=NULL;
    memset(s_fil.lines,0,sizeof(s_fil.lines));
    memset(s_fil.dots,0,sizeof(s_fil.dots));
}

static void refresh_nozzles(const bambu_status_t *s)
{
    unsigned count=0;
    char line[112];
    uint32_t color;
    for(unsigned i=0;i<BB_NOZZLES;i++){
        bool present=bb_nozzle_line(s,i,line,sizeof(line),&color);
        if(present)count++;
        if(!s_fil.nozzle_card)continue;
        if(present && !s_fil.lines[i]){
            lv_obj_t *row=ui_create_row(s_fil.nozzle_card);
            lv_obj_t *dot=s_fil.dots[i]=lv_obj_create(row);
            lv_obj_remove_style_all(dot);
            lv_obj_set_size(dot,18,18);
            lv_obj_set_style_radius(dot,LV_RADIUS_CIRCLE,0);
            lv_obj_set_style_border_width(dot,1,0);
            lv_obj_set_style_border_color(dot,UI_COLOR_TEXT_SEC,0);
            s_fil.lines[i]=ui_create_label(row,"",UI_FONT_CAPTION,UI_COLOR_TEXT);
            lv_obj_set_flex_grow(s_fil.lines[i],1);
            lv_label_set_long_mode(s_fil.lines[i],LV_LABEL_LONG_WRAP);
        }
        if(!s_fil.lines[i])continue;
        lv_obj_set_flag(lv_obj_get_parent(s_fil.lines[i]),LV_OBJ_FLAG_HIDDEN,!present);
        if(!present)continue;
        ui_bambu_update_label(s_fil.lines[i],line);
        lv_obj_set_style_bg_opa(s_fil.dots[i],color==UINT32_MAX?LV_OPA_TRANSP:LV_OPA_COVER,0);
        if(color!=UINT32_MAX)lv_obj_set_style_bg_color(s_fil.dots[i],lv_color_hex(color),0);
    }
    lv_obj_set_flag(s_fil.nozzle_btn,LV_OBJ_FLAG_HIDDEN,!count);
    if(count){
        snprintf(line,sizeof(line),"%s · %u",tr("喷嘴"),count);
        ui_bambu_update_label(lv_obj_get_child(s_fil.nozzle_btn,0),line);
    }else if(s_fil.nozzle_card)ui_modal_close(s_fil.nozzle_card);
}

static void build_nozzles(lv_obj_t *card,void *arg)
{
    (void)arg;
    ui_create_section_title_bind(card,"喷嘴与耗材");
    s_fil.nozzle_card=card;
}

static void on_nozzles(lv_event_t *e)
{
    (void)e;
    if(s_fil.nozzle_card)return;
    ui_modal_builder_t b={.build=build_nozzles,.on_close=nozzle_close,
        .width=ui_screen_is_landscape()?560:420,.close_on_outside=true};
    ui_modal_open(&b);
    bambu_svc_snapshot_t snap;
    filament_snapshot(&snap);
    refresh_nozzles(&snap.printer);
}

static void refresh_slots(void)
{
    bambu_svc_snapshot_t snap;
    bool local=filament_snapshot(&snap);
    const bambu_status_t *p=&snap.printer;
    bambu_filament_view_t view={0};
    if(snap.connected)bambu_filament_view(p,&view);
    ui_change_update(&s_fil.change,&view);
    refresh_nozzles(p);
    if(view.busy)lv_obj_add_flag(s_fil.empty_ams,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(s_fil.empty_ams,LV_OBJ_FLAG_HIDDEN);
    int ids[BAMBU_AMS_UNITS],count=0;
    for(unsigned i=0;p->ams_installed && i<BAMBU_AMS_TRAYS;++i){
        int uid=p->ams_trays[i].unit_id;if(uid<0)continue;
        bool found=false;for(int k=0;k<count;++k)if(ids[k]==uid)found=true;
        if(!found && count<BAMBU_AMS_UNITS)ids[count++]=uid;
    }
    if(s_fil.empty_ams){ui_bambu_update_label(s_fil.empty_ams,tr(!snap.connected?"连接当前打印机的局域网后查看耗材":p->ams_installed?"选择槽位查看耗材信息":"未安装 AMS，可在控制页操作外置耗材"));}
    if(s_fil.unit_select){if(count)lv_obj_remove_state(s_fil.unit_select,LV_STATE_DISABLED);else lv_obj_add_state(s_fil.unit_select,LV_STATE_DISABLED);}
    if (!count && s_fil.unit_select) {
        const char *no_units = tr("未安装 AMS");
        if (strcmp(lv_dropdown_get_options(s_fil.unit_select), no_units))
            lv_dropdown_set_options(s_fil.unit_select, no_units);
    }
    bool changed=count!=s_fil.unit_count;
    for(int i=0;i<count;++i)if(ids[i]!=s_fil.unit_ids[i])changed=true;
    if(changed){
        s_fil.unit_count=count;memcpy(s_fil.unit_ids,ids,(size_t)count*sizeof(ids[0]));
        if(s_fil.selected_unit>=count)s_fil.selected_unit=0;
        char choices[100]="";size_t used=0;
        for(int i=0;i<count;++i)used+=(size_t)snprintf(choices+used,sizeof(choices)-used,"%sAMS %c",i?"\n":"","ABCDEFGHIJKLMNOP"[ids[i]&15]);
        if(count && s_fil.unit_select){lv_dropdown_set_options(s_fil.unit_select,choices);lv_dropdown_set_selected(s_fil.unit_select,s_fil.selected_unit);}
    }
    for(int i=0;i<4;++i){
        ui_bambu_ams_col_t *c=&s_fil.slots[i];const bambu_ams_tray_t *t=selected_tray(p,i);
        bool present=snap.connected && p->has_data && t && t->present;
        ui_bambu_update_label(c->lbl_mat,present?(t->type[0]?t->type:tr("未知耗材")):tr(p->ams_installed?"空槽位":"未安装"));
        const char *cn=present?color_name(t->color_hex):NULL;
        ui_bambu_update_label(c->lbl_sub,cn?cn:"—");
        char name[12];
        if(count)snprintf(name,sizeof(name),"%c%d",'A'+s_fil.unit_ids[s_fil.selected_unit],i+1);
        else snprintf(name,sizeof(name),"%d",i+1);
        ui_bambu_update_label(lv_obj_get_child(c->card,0),name);
        int global=t?t->unit_id*4+t->slot_id:-1;
        const char *tag=p->ams_active_tray==global?"使用中":
            view.busy && view.target==global?"目标槽":"待机";
        ui_bambu_update_label(c->lbl_status,present?tr(tag):"—");
        ui_bambu_ams_column_tint(c,present?reported_color(t->color_hex):lv_color_hex(0x42484D),present&&t->remain_percent>=0?t->remain_percent:0);
    }
    update_detail_from(s_fil.selected_slot,&snap,local);
}

static void on_unit_changed(lv_event_t *e)
{
    s_fil.selected_unit=lv_dropdown_get_selected(lv_event_get_target(e));refresh_slots();
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!bambu_scroll_is_active()) refresh_slots();
}

static lv_obj_t *filament_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_fil, 0, sizeof(s_fil));
    s_fil.selected_slot = 1;

    lv_obj_t *root = ui_create_page_root(parent);
    s_fil.root = root;
    lv_obj_set_style_bg_color(root, UI_BAMBU_BG, 0);
    lv_obj_t *content = ui_create_content(root);
    ui_create_tab_root_header_bind(content, "耗材管理", NULL);
    ui_change_create(&s_fil.change,content);
    s_fil.empty_ams=ui_create_label(content,"",UI_FONT_CAPTION,UI_COLOR_TEXT_SEC);
    lv_obj_set_width(s_fil.empty_ams, LV_PCT(100));
    lv_label_set_long_mode(s_fil.empty_ams, LV_LABEL_LONG_WRAP);
    lv_obj_t *selectors=ui_create_row(content);
    s_fil.nozzle_btn=ui_create_btn_bind(selectors,"喷嘴",130,40,UI_BTN_SUBTLE,on_nozzles,NULL);
    s_fil.unit_select=lv_dropdown_create(selectors);lv_dropdown_set_options(s_fil.unit_select,tr("未安装 AMS"));
    lv_obj_set_width(s_fil.unit_select,180);
    ui_style_dropdown(s_fil.unit_select);
    lv_obj_add_event_cb(s_fil.unit_select,on_unit_changed,LV_EVENT_VALUE_CHANGED,NULL);

    const bool land = ui_screen_is_landscape();

    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_style_min_height(content, 0, 0);

    if (!land) {
        lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        bambu_scroll_bind(content, UI_COLOR_BG);
        lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(content, UI_PAD_SM, 0);

        lv_obj_t *slots = ui_create_card(content);
        lv_obj_set_style_bg_color(slots, UI_BAMBU_CARD, 0);
        ui_create_section_title_bind(slots, "AMS 槽位");
        for (int r = 0; r < 2; r++) {
            lv_obj_t *cols = ui_create_row(slots);
            lv_obj_set_style_pad_column(cols, UI_PAD_SM, 0);
            for (int c = 0; c < 2; c++) {
                int slot = r * 2 + c + 1;
                ui_bambu_ams_column(cols, slot, &s_fil.slots[slot - 1]);
                lv_obj_set_width(s_fil.slots[slot - 1].card, LV_PCT(48));
                lv_obj_set_height(s_fil.slots[slot - 1].card, LV_SIZE_CONTENT);
                lv_obj_add_event_cb(s_fil.slots[slot - 1].card, on_slot_click, LV_EVENT_CLICKED,
                                    (void *)(intptr_t)slot);
            }
        }

        lv_obj_t *detail = ui_create_card(content);
        lv_obj_set_style_bg_color(detail, UI_BAMBU_CARD, 0);
        ui_create_section_title_bind(detail, "耗材详情");
        lv_obj_t *det_row = ui_create_row(detail);
        lv_obj_t *big_spool = lv_obj_create(det_row);
    s_fil.spool=big_spool;
        lv_obj_set_size(big_spool, 72, 72);
        lv_obj_set_style_radius(big_spool, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(big_spool, UI_COLOR_TEXT_SEC, 0);
        lv_obj_clear_flag(big_spool, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *spec = lv_obj_create(det_row);
        lv_obj_remove_style_all(spec);
        lv_obj_set_flex_grow(spec, 1);
        lv_obj_set_flex_flow(spec, LV_FLEX_FLOW_COLUMN);
        s_fil.lbl_mat = ui_create_label(spec, "—", UI_FONT_BODY, UI_COLOR_TEXT);
        s_fil.lbl_color = ui_create_label(spec, "—", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
        s_fil.lbl_remain = ui_create_label(spec, "—", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
        lv_obj_t *act = ui_create_row(detail);
        s_fil.unload_btn=ui_create_btn_bind(act, "退料", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_OUTLINE, on_ams_unload,
                      NULL);
        s_fil.load_btn=ui_create_btn_bind(act, "进料", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_FILLED, on_ams_load,
                      NULL);
        s_fil.timer = lv_timer_create(timer_cb, 500, NULL);
        refresh_slots();
        return root;
    }

    lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *row = lv_obj_create(content);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_flex_grow(row, 1);
    lv_obj_set_style_min_height(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(row, UI_PAD_SM, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *slots = ui_create_card(row);
    lv_obj_set_style_bg_color(slots, UI_BAMBU_CARD, 0);
    lv_obj_set_flex_grow(slots, 3);
    lv_obj_set_height(slots, LV_PCT(100));
    ui_create_section_title_bind(slots, "AMS 槽位");
    lv_obj_t *cols = ui_create_row(slots);
    lv_obj_set_flex_grow(cols, 1);
    lv_obj_set_height(cols, LV_PCT(100));
    for (int i = 0; i < 4; i++) {
        ui_bambu_ams_column(cols, i + 1, &s_fil.slots[i]);
        lv_obj_add_event_cb(s_fil.slots[i].card, on_slot_click, LV_EVENT_CLICKED,
                            (void *)(intptr_t)(i + 1));
    }

    lv_obj_t *detail = ui_create_card(row);
    lv_obj_set_style_bg_color(detail, UI_BAMBU_CARD, 0);
    lv_obj_set_flex_grow(detail, 2);
    ui_create_section_title_bind(detail, "耗材详情");
    lv_obj_t *det_row = ui_create_row(detail);
    lv_obj_t *big_spool = lv_obj_create(det_row);
    s_fil.spool=big_spool;
    lv_obj_set_size(big_spool, 72, 72);
    lv_obj_set_style_radius(big_spool, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(big_spool, UI_COLOR_TEXT_SEC, 0);
    lv_obj_clear_flag(big_spool, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *spec = lv_obj_create(det_row);
    lv_obj_remove_style_all(spec);
    lv_obj_set_flex_grow(spec, 1);
    lv_obj_set_flex_flow(spec, LV_FLEX_FLOW_COLUMN);
    s_fil.lbl_mat = ui_create_label(spec, "—", UI_FONT_BODY, UI_COLOR_TEXT);
    s_fil.lbl_color = ui_create_label(spec, "—", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    s_fil.lbl_remain = ui_create_label(spec, "—", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);

    lv_obj_t *act = ui_create_row(detail);
    s_fil.unload_btn=ui_create_btn_bind(act, "退料", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_OUTLINE, on_ams_unload,
                  NULL);
    s_fil.load_btn=ui_create_btn_bind(act, "进料", LV_PCT(48), ui_land_btn_h_sm(), UI_BTN_FILLED, on_ams_load,
                  NULL);
    s_fil.timer = lv_timer_create(timer_cb, 500, NULL);
    refresh_slots();
    return root;
}

static void filament_on_pause(void *user_data)
{
    (void)user_data;
    if(s_fil.nozzle_card)ui_modal_close(s_fil.nozzle_card);
    bambu_scroll_pause(s_fil.root);
    if (s_fil.timer) lv_timer_pause(s_fil.timer);
}

static void filament_on_resume(void *user_data)
{
    (void)user_data;
    if (!ui_screen_is_landscape()) bambu_scroll_resume(s_fil.root);
    if (s_fil.timer) {
        lv_timer_resume(s_fil.timer);
        lv_timer_ready(s_fil.timer);
    }
}

static void filament_destroy(void *user_data)
{
    filament_on_pause(user_data);
    if (s_fil.timer) {
        lv_timer_delete(s_fil.timer);
        s_fil.timer = NULL;
    }
}

static void filament_on_language(void *user_data)
{
    (void)user_data;
    refresh_slots();
}

const page_t page_filament = {
    .name = "耗材",
    .create = filament_create,
    .destroy = filament_destroy,
    .on_pause = filament_on_pause,
    .on_resume = filament_on_resume,
    .on_language = filament_on_language,
    .cache = PM_CACHE_KEEP_ALIVE,
    .user_data = NULL,
};
