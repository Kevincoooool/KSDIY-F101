/* 远程打印（Bambuddy）：状态与控制、文件库 / 打印记录 / 队列、下发打印，以及服务器设置页。 */
#include "Remote.h"
#include "bb_pair.h"
#include "data_bridge.h"
#include "Farm.h"

#include "bambu_cover_png.h"
#include "bambuddy.h"
#include "i18n.h"
#include "page_manager.h"
#include "ui_bambu.h"
#include "ui_keyboard.h"
#include "ui_modal.h"
#include "ui_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void label_text(lv_obj_t *label, const char *text)
{
    if (label && strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static void visible(lv_obj_t *obj, bool show)
{
    if (!obj || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) != show) return;
    if (show) lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static void enabled(lv_obj_t *obj, bool on)
{
    if (!obj) return;
    if (on) lv_obj_remove_state(obj, LV_STATE_DISABLED);
    else lv_obj_add_state(obj, LV_STATE_DISABLED);
}

static void duration(char *out, size_t cap, int seconds)
{
    int minutes = (seconds + 59) / 60;
    if (seconds <= 0) out[0] = 0;
    else if (minutes >= 60) snprintf(out, cap, tr("%d 小时 %d 分"), minutes / 60, minutes % 60);
    else snprintf(out, cap, tr("%d 分钟"), minutes);
}

/* ── shared feedback ───────────────────────────────────────────────── */

void remote_feedback_poll(void)
{
    static bool primed;
    static unsigned seen;
    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    if (!primed) { primed = true; seen = v.result_seq; return; }
    if (v.result_seq == seen) return;
    seen = v.result_seq;
    if (v.result[0]) ui_toast(tr(v.result), v.result_ok ? UI_TOAST_SUCCESS : UI_TOAST_ERROR);
}

static void stop_confirmed(void *arg)
{
    (void)arg;
    if (!bambuddy_stop()) ui_toast(tr("Bambuddy 正忙，请稍后再试"), UI_TOAST_INFO);
}

void remote_confirm_stop(void)
{
    ui_confirm_dialog(tr("停止打印"), tr("将通过 Bambuddy 停止当前打印任务，无法恢复。"),
                      tr("停止打印"), stop_confirmed, NULL);
}

/* ════════════════════ Bambuddy 设置页 ════════════════════ */

static struct {
    lv_obj_t *url, *key, *eye, *connect, *forget, *message, *account, *printer, *open, *status_card;
    lv_timer_t *timer;
    lv_obj_t *import_status;
    int tf;
    uint32_t start;
    unsigned printers_revision;
} setup;

static void pair_end(void *arg)
{
    (void)arg;
    bb_pair_stop();
    if(setup.import_status)visible(setup.import_status,false);
}
static void on_import(lv_event_t *e)
{
    ui_keyboard_hide();
    int tf=lv_event_get_user_data(e)!=NULL;
    if(!bb_pair_begin(tf)){
        ui_toast(tr("请稍后再试"),UI_TOAST_INFO);return;
    }
    setup.tf=tf;
    setup.start=lv_tick_get();
    label_text(setup.import_status,tr("正在生成配对文件…"));
    visible(setup.import_status,true);
}
static void pair_poll(void)
{
    bb_pair_value v;
    int rc=bb_pair_get(&v);
    if(rc==2){
        unsigned seconds=lv_tick_elaps(setup.start)/1000;
        lv_label_set_text_fmt(setup.import_status,"%s  %u s",tr(setup.tf?
            "配对文件已写入 TF 卡。用电脑工具填写后插回卡":
            "请连接 USB 数据线，打开电脑端 Bambuddy 导入工具"),seconds<180?180-seconds:0);
    }else if(rc<0){
        label_text(setup.import_status,tr("导入已结束，请检查连接后重试"));
    }else if(rc==3){
        ui_keyboard_hide();
        lv_textarea_set_password_mode(setup.key,true);
        lv_label_set_text(lv_obj_get_child(setup.eye,0),LV_SYMBOL_EYE_OPEN);
        lv_textarea_set_text(setup.url,v.url);
        lv_textarea_set_text(setup.key,v.key);
        volatile char *p=v.key;
        for(size_t i=0;i<sizeof v.key;i++)p[i]=0;
        label_text(setup.import_status,tr("已填入，请核对地址，再点连接并保存"));
        lv_obj_scroll_to_view(setup.connect,LV_ANIM_OFF);
        ui_toast(tr("请核对地址，再点连接并保存"),UI_TOAST_INFO);
    }
}

static void on_connect(lv_event_t *e)
{
    (void)e;
    ui_keyboard_hide();
    const char *url = lv_textarea_get_text(setup.url);
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
        ui_toast(tr("地址需以 http:// 或 https:// 开头"), UI_TOAST_ERROR);
        return;
    }
    bambuddy_view_t saved;
    bambuddy_snapshot(&saved);
    if (!*lv_textarea_get_text(setup.key) && (!saved.configured || strcmp(url,saved.url))) {
        ui_toast(tr("请填写新地址的 API Key"),UI_TOAST_ERROR);return;
    }
    if (!bambuddy_configure(url, lv_textarea_get_text(setup.key)))
        ui_toast(tr("请填写服务器地址和 API Key"), UI_TOAST_ERROR);
    else
        lv_textarea_set_text(setup.key, "");
}

static void forget_confirmed(void *arg) { (void)arg; bambuddy_forget(); }

static void on_forget(lv_event_t *e)
{
    (void)e;
    ui_confirm_dialog(tr("断开 Bambuddy"), tr("将删除本屏保存的服务器地址和 API Key。"),
                      tr("断开"), forget_confirmed, NULL);
}

static void on_printer(lv_event_t *e)
{
    (void)e;
    bambuddy_printer_t list[BAMBUDDY_PRINTER_MAX];
    unsigned n = bambuddy_copy_printers(list);
    unsigned i = lv_dropdown_get_selected(setup.printer);
    if (i < n) bambuddy_select_printer(list[i].id);
}

static void on_open_remote(lv_event_t *e) { (void)e; pm_push(&page_remote); }

static void on_eye(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_user_data(e);
    bool hidden = lv_textarea_get_password_mode(ta);
    lv_textarea_set_password_mode(ta, !hidden);
    lv_label_set_text(lv_obj_get_child(lv_event_get_target(e), 0), hidden ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
}

static void setup_update(lv_timer_t *t)
{
    pair_poll();
    (void)t;
    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    lv_color_t color = v.link == BAMBUDDY_ONLINE ? UI_COLOR_SUCCESS :
                       v.link == BAMBUDDY_UNAUTHORIZED || v.link == BAMBUDDY_UNREACHABLE ? UI_COLOR_DANGER :
                       UI_COLOR_TEXT_SEC;
    label_text(setup.message, v.busy ? tr("正在连接 Bambuddy…") :
                              v.message[0] ? tr(v.message) : tr("尚未设置"));
    if (!lv_color_eq(lv_obj_get_style_text_color(setup.message, 0), color))
        lv_obj_set_style_text_color(setup.message, color, 0);
    char line[160];
    snprintf(line, sizeof(line), "%s%s%s  ·  %s  ·  %s", v.user[0] ? tr("账号 ") : "", v.user,
             v.user[0] ? "" : tr("未启用登录"), tr(v.can_control ? "可控制打印机" : "不可控制"),
             tr(v.can_queue ? "可下发打印" : "不可下发打印"));
    label_text(setup.account, line);
    visible(setup.status_card, v.configured);
    visible(setup.forget, v.configured);
    visible(setup.account, v.link == BAMBUDDY_ONLINE);
    enabled(setup.connect, !v.busy);
    visible(setup.open, v.link == BAMBUDDY_ONLINE && v.printer_count);
    tr_bind_placeholder(setup.key, v.configured ? "已保存，留空则不修改" : "bb_…");

    bambuddy_printer_t list[BAMBUDDY_PRINTER_MAX];
    unsigned n = bambuddy_copy_printers(list);
    visible(setup.printer, n > 1);
    if (n && v.revision != setup.printers_revision && !lv_dropdown_is_open(setup.printer)) {
        setup.printers_revision = v.revision;
        char options[BAMBUDDY_PRINTER_MAX * 80] = "";
        size_t pos = 0;
        unsigned selected = 0;
        for (unsigned i = 0; i < n; ++i) {
            int k = snprintf(options + pos, sizeof(options) - pos, "%s%s  %s", i ? "\n" : "",
                             list[i].name, list[i].model);
            if (k < 0 || (size_t)k >= sizeof(options) - pos) break;
            pos += (size_t)k;
            if (list[i].id == v.printer_id) selected = i;
        }
        if (strcmp(lv_dropdown_get_options(setup.printer), options)) lv_dropdown_set_options(setup.printer, options);
        if (lv_dropdown_get_selected(setup.printer) != selected) lv_dropdown_set_selected(setup.printer, selected);
    }
}

static lv_obj_t *setup_field(lv_obj_t *parent, const char *caption, const char *placeholder, unsigned max_len)
{
    ui_create_label_bind(parent, caption, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *ta = lv_textarea_create(parent);
    lv_obj_set_width(ta, LV_PCT(100));
    lv_obj_set_height(ta, ui_land_input_h());
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_max_length(ta, max_len);
    tr_bind_placeholder(ta, placeholder);
    ui_style_textarea_field(ta);
    ui_keyboard_bind(ta);
    return ta;
}

static lv_obj_t *setup_create(lv_obj_t *parent, void *arg)
{
    (void)arg;
    memset(&setup, 0, sizeof(setup));
    setup.printers_revision = UINT32_MAX;
    lv_obj_t *root = ui_create_page_root(parent);
    lv_obj_t *content = ui_create_content(root);
    lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    ui_create_page_header_bind(content, "Bambuddy", tr("公网控制与下发打印"), pm_back_cb);

    lv_obj_t *imports = ui_create_row(content);
    ui_create_btn_bind(imports,"从电脑导入",0,ui_land_btn_h(),UI_BTN_FILLED,on_import,NULL);
    ui_create_btn_bind(imports,"TF 卡导入",0,ui_land_btn_h(),UI_BTN_OUTLINE,on_import,(void *)1);
    setup.import_status=ui_create_label(content,"",UI_FONT_CAPTION,UI_COLOR_TEXT_SEC);
    lv_obj_set_width(setup.import_status,LV_PCT(100));
    visible(setup.import_status,false);
    lv_obj_t *intro = ui_create_card(content);
    lv_obj_t *about = ui_create_label_bind(intro,
        "Bambuddy 是自建的拓竹打印管理服务。打印机开启局域网开发者模式并加入 Bambuddy 后，"
        "本屏在任何网络下都能查看、控制打印机并下发打印。外网访问请用 Tailscale 或 HTTPS 反向代理。",
        UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(about, LV_PCT(100));
    lv_label_set_long_mode(about, LV_LABEL_LONG_WRAP);

    lv_obj_t *form = ui_create_card(content);
    setup.url = setup_field(form, "服务器地址", "http://192.168.1.10:8000", BAMBUDDY_URL_MAX - 1);
    ui_create_label_bind(form, "API Key", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *key_row = ui_create_row(form);
    setup.key = lv_textarea_create(key_row);
    lv_obj_set_width(setup.key, 0);
    lv_obj_set_flex_grow(setup.key, 1);
    lv_obj_set_height(setup.key, ui_land_input_h());
    lv_textarea_set_one_line(setup.key, true);
    lv_textarea_set_max_length(setup.key, BAMBUDDY_KEY_MAX - 1);
    lv_textarea_set_password_mode(setup.key, true);
    ui_style_textarea_field(setup.key);
    ui_keyboard_bind(setup.key);
    setup.eye = ui_create_btn(key_row, LV_SYMBOL_EYE_OPEN, ui_land_input_h(), ui_land_input_h(), UI_BTN_OUTLINE, on_eye, setup.key);
    lv_obj_t *key_hint = ui_create_label_bind(form,
        "在 Bambuddy 的「设置 > API Keys」创建，勾选读取状态、控制打印机和管理队列。",
        UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(key_hint, LV_PCT(100));
    lv_label_set_long_mode(key_hint, LV_LABEL_LONG_WRAP);
    lv_obj_t *actions = ui_create_row(form);
    setup.connect = ui_create_btn_bind(actions, "连接并保存", 0, ui_land_btn_h(), UI_BTN_FILLED, on_connect, NULL);
    setup.forget = ui_create_btn_bind(actions, "断开", 0, ui_land_btn_h(), UI_BTN_OUTLINE, on_forget, NULL);

    setup.status_card = ui_create_card(content);
    ui_create_section_title_bind(setup.status_card, "连接状态");
    setup.message = ui_create_label(setup.status_card, "", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(setup.message, LV_PCT(100));
    lv_label_set_long_mode(setup.message, LV_LABEL_LONG_WRAP);
    setup.account = ui_create_label(setup.status_card, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(setup.account, LV_PCT(100));
    lv_label_set_long_mode(setup.account, LV_LABEL_LONG_WRAP);
    setup.printer = lv_dropdown_create(setup.status_card);
    lv_obj_set_width(setup.printer, LV_PCT(100));
    ui_style_dropdown(setup.printer);
    lv_obj_add_event_cb(setup.printer, on_printer, LV_EVENT_VALUE_CHANGED, NULL);
    setup.open = ui_create_btn_bind(setup.status_card, "打开远程打印", LV_PCT(100), ui_land_btn_h(),
                                    UI_BTN_FILLED, on_open_remote, NULL);

    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    lv_textarea_set_text(setup.url, v.url);
    setup.timer = lv_timer_create(setup_update, 400, NULL);
    setup_update(NULL);
    return root;
}

static void setup_destroy(void *arg)
{
    (void)arg;
    ui_keyboard_hide();
    pair_end(NULL);
    if (setup.timer) lv_timer_delete(setup.timer);
    memset(&setup, 0, sizeof(setup));
}

static void setup_language(void *arg) { (void)arg; setup.printers_revision = UINT32_MAX; setup_update(NULL); }

const page_t page_bambuddy = {
    .name = "Bambuddy",
    .create = setup_create,
    .destroy = setup_destroy,
    .on_pause = pair_end,
    .on_language = setup_language,
};

/* ════════════════════ 远程打印页 ════════════════════ */

enum { TAB_LIBRARY, TAB_ARCHIVE, TAB_QUEUE, TAB_COUNT };

static struct {
    lv_obj_t *empty_card, *status_card, *name, *state, *bar, *detail, *alert, *plate_row;
    lv_obj_t *pause, *stop, *light, *speed[4], *wall;
    lv_obj_t *tabs[TAB_COUNT], *tab_row, *list, *list_hint;
    lv_timer_t *timer;
    int tab;
    unsigned list_revision;
    bool list_valid;
} rp;

static bambuddy_file_t rp_files[BAMBUDDY_FILE_MAX];
static bambuddy_queue_item_t rp_queue[BAMBUDDY_QUEUE_MAX];

/* print sheet */
static struct {
    lv_obj_t *card, *image, *image_ph, *plate_label, *plate_row, *busy_hint;
    lv_obj_t *ams, *level, *timelapse;
    lv_timer_t *timer;
    lv_image_dsc_t dsc;
    bambuddy_file_t file;
    int plate, plates;
    bool detail_done;
} sheet;

static const char *state_name(bambu_print_state_t s)
{
    switch (s) {
    case BAMBU_PRINT_IDLE: return "空闲";
    case BAMBU_PRINT_RUNNING: return "打印中";
    case BAMBU_PRINT_PAUSED: return "已暂停";
    case BAMBU_PRINT_PREPARE: return "准备中";
    case BAMBU_PRINT_FINISHED: return "已完成";
    case BAMBU_PRINT_FAILED: return "打印失败";
    default: return "等待状态";
    }
}

static void sheet_drop_image(void)
{
    if (!sheet.dsc.data) return;
    if (sheet.image) lv_image_set_src(sheet.image, NULL);
    lv_image_cache_drop(&sheet.dsc);
    free((void *)sheet.dsc.data);
    memset(&sheet.dsc, 0, sizeof(sheet.dsc));
}

static void sheet_plate_text(void)
{
    char text[32];
    if (sheet.plate) snprintf(text, sizeof(text), tr("第 %d / %d 盘"), sheet.plate, sheet.plates);
    else snprintf(text, sizeof(text), "%s", tr("自动"));
    label_text(sheet.plate_label, text);
}

static void sheet_poll(lv_timer_t *t)
{
    (void)t;
    if (sheet.detail_done) return;
    int id, plates;
    uint8_t *png;
    size_t len;
    bool loading;
    if (!bambuddy_copy_detail(&id, &plates, &png, &len, &loading) || id != sheet.file.id || loading) {
        free(png);
        return;
    }
    sheet.detail_done = true;
    sheet.plates = plates > 0 ? plates : 1;
    if (sheet.file.source == BAMBUDDY_LIBRARY && sheet.plates > 1) {
        sheet.plate = 1;
        visible(sheet.plate_row, true);
        sheet_plate_text();
    }
    bambu_cover_pixels_t px;
    if (png && bambu_cover_png_decode(png, len, 150, &px) == 0) {
        sheet.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        sheet.dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
        sheet.dsc.header.w = px.width;
        sheet.dsc.header.h = px.height;
        sheet.dsc.header.stride = px.stride;
        sheet.dsc.data_size = px.stride * px.height;
        sheet.dsc.data = px.pixels;
        lv_image_set_src(sheet.image, &sheet.dsc);
        visible(sheet.image_ph, false);
    }
    free(png);
}

static void on_plate(lv_event_t *e)
{
    int step = (int)(intptr_t)lv_event_get_user_data(e);
    sheet.plate += step;
    if (sheet.plate < 1) sheet.plate = sheet.plates;
    if (sheet.plate > sheet.plates) sheet.plate = 1;
    sheet_plate_text();
}

static void on_sheet_cancel(lv_event_t *e) { (void)e; ui_modal_close(sheet.card); }

static void on_sheet_print(lv_event_t *e)
{
    (void)e;
    bambuddy_print_t job = {
        .source = sheet.file.source,
        .id = sheet.file.id,
        .plate = sheet.file.source == BAMBUDDY_ARCHIVE ? sheet.file.plate_id : sheet.plate,
        .use_ams = lv_obj_has_state(sheet.ams, LV_STATE_CHECKED),
        .bed_leveling = lv_obj_has_state(sheet.level, LV_STATE_CHECKED),
        .timelapse = lv_obj_has_state(sheet.timelapse, LV_STATE_CHECKED),
    };
    if (bambuddy_print(&job)) ui_toast(tr("正在发送到 Bambuddy…"), UI_TOAST_INFO);
    else ui_toast(tr("Bambuddy 正忙，请稍后再试"), UI_TOAST_INFO);
    ui_modal_close(sheet.card);
}

static lv_obj_t *sheet_switch(lv_obj_t *parent, const char *name, bool on)
{
    lv_obj_t *row = ui_create_row(parent);
    lv_obj_set_height(row, 38);
    lv_obj_t *label = ui_create_label_bind(row, name, UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(label, 1);
    lv_obj_t *sw = lv_switch_create(row);
    lv_obj_set_size(sw, 50, 28);
    lv_obj_set_style_bg_color(sw, UI_COLOR_TRACK, 0);
    lv_obj_set_style_bg_color(sw, UI_COLOR_PRIMARY, LV_PART_INDICATOR | LV_STATE_CHECKED);
    if (on) lv_obj_add_state(sw, LV_STATE_CHECKED);
    return sw;
}

static void sheet_build(lv_obj_t *card, void *arg)
{
    (void)arg;
    sheet.card = card;
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_t *head = ui_create_row(card);
    lv_obj_set_flex_align(head, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_t *frame = lv_obj_create(head);
    lv_obj_set_size(frame, 96, 96);
    lv_obj_set_style_bg_color(frame, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_border_width(frame, 0, 0);
    lv_obj_set_style_radius(frame, 10, 0);
    lv_obj_set_style_pad_all(frame, 2, 0);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    sheet.image_ph = ui_create_label(frame, LV_SYMBOL_IMAGE, UI_FONT_SYMBOL, UI_COLOR_TEXT_SEC);
    lv_obj_center(sheet.image_ph);
    sheet.image = lv_image_create(frame);
    lv_obj_set_size(sheet.image, LV_PCT(100), LV_PCT(100));
    lv_image_set_inner_align(sheet.image, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_center(sheet.image);
    lv_obj_t *info = lv_obj_create(head);
    lv_obj_remove_style_all(info);
    lv_obj_set_size(info, 0, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(info, 1);
    lv_obj_set_flex_flow(info, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(info, 4, 0);
    lv_obj_t *name = ui_create_label(info, sheet.file.name, UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(name, LV_PCT(100));
    lv_label_set_long_mode(name, LV_LABEL_LONG_WRAP);
    char time_text[32], line[96];
    duration(time_text, sizeof(time_text), sheet.file.print_seconds);
    snprintf(line, sizeof(line), "%s%s%s%s%s", time_text, time_text[0] && sheet.file.grams ? "  ·  " : "",
             "", sheet.file.filament, "");
    if (sheet.file.grams) {
        size_t used = strlen(line);
        snprintf(line + used, sizeof(line) - used, "%s%d g", sheet.file.filament[0] ? "  " : "", sheet.file.grams);
    }
    ui_create_label(info, line, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);

    sheet.plate_row = ui_create_row(card);
    lv_obj_t *plate_caption = ui_create_label_bind(sheet.plate_row, "打印盘", UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(plate_caption, 1);
    ui_create_btn(sheet.plate_row, LV_SYMBOL_LEFT, 40, 36, UI_BTN_OUTLINE, on_plate, (void *)(intptr_t)-1);
    sheet.plate_label = ui_create_label(sheet.plate_row, "", UI_FONT_BODY, UI_COLOR_TEXT);
    ui_create_btn(sheet.plate_row, LV_SYMBOL_RIGHT, 40, 36, UI_BTN_OUTLINE, on_plate, (void *)(intptr_t)1);
    lv_obj_add_flag(sheet.plate_row, LV_OBJ_FLAG_HIDDEN);

    sheet.ams = sheet_switch(card, "使用 AMS", true);
    sheet.level = sheet_switch(card, "自动调平", true);
    sheet.timelapse = sheet_switch(card, "延时摄影", false);

    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    bool busy = v.has_status && (v.status.state == BAMBU_PRINT_RUNNING || v.status.state == BAMBU_PRINT_PAUSED ||
                                 v.status.state == BAMBU_PRINT_PREPARE);
    sheet.busy_hint = ui_create_label_bind(card, busy ? "打印机正忙，任务会排进队列，空闲后开始" :
                                           v.plate_clear_needed ? "请先确认打印板已清空，任务才会开始" :
                                           "打印机空闲，发送后立即开始",
                                           UI_FONT_CAPTION, busy || v.plate_clear_needed ? UI_COLOR_WARNING : UI_COLOR_TEXT_SEC);
    lv_obj_set_width(sheet.busy_hint, LV_PCT(100));
    lv_label_set_long_mode(sheet.busy_hint, LV_LABEL_LONG_WRAP);
    lv_obj_t *buttons = ui_create_row(card);
    ui_create_btn_bind(buttons, "取消", 0, UI_BTN_H, UI_BTN_OUTLINE, on_sheet_cancel, NULL);
    lv_obj_t *go = ui_create_btn_bind(buttons, "开始打印", 0, UI_BTN_H, UI_BTN_FILLED, on_sheet_print, NULL);
    enabled(go, v.can_queue && v.link == BAMBUDDY_ONLINE);
    sheet.timer = lv_timer_create(sheet_poll, 150, NULL);
}

static void sheet_closed(lv_obj_t *card, void *arg)
{
    (void)card;
    (void)arg;
    if (sheet.timer) lv_timer_delete(sheet.timer);
    sheet.timer = NULL;
    sheet_drop_image();
    memset(&sheet, 0, sizeof(sheet));
}

static void open_sheet(const bambuddy_file_t *file)
{
    if (sheet.card) return;
    memset(&sheet, 0, sizeof(sheet));
    sheet.file = *file;
    sheet.plates = 1;
    bambuddy_inspect(file->source, file->id);
    static const ui_modal_builder_t builder = {
        .build = sheet_build, .on_close = sheet_closed, .close_on_outside = true,
    };
    ui_modal_open(&builder);
}

static void on_file(lv_event_t *e)
{
    unsigned i = (unsigned)(uintptr_t)lv_event_get_user_data(e);
    if (i < BAMBUDDY_FILE_MAX) open_sheet(&rp_files[i]);
}

static void on_cancel_queued(lv_event_t *e)
{
    int id = (int)(intptr_t)lv_event_get_user_data(e);
    lv_event_stop_bubbling(e);
    if (!bambuddy_cancel_queued(id)) ui_toast(tr("Bambuddy 正忙，请稍后再试"), UI_TOAST_INFO);
}

static lv_obj_t *list_row(void)
{
    lv_obj_t *row = ui_create_card(rp.list);
    lv_obj_set_style_pad_all(row, 10, 0);
    lv_obj_set_style_pad_row(row, 3, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

static void rebuild_list(const bambuddy_view_t *v)
{
    lv_obj_clean(rp.list);
    if (rp.tab == TAB_QUEUE) {
        unsigned n = bambuddy_copy_queue(rp_queue);
        label_text(rp.list_hint, tr(n ? "排队中的任务按顺序在打印机空闲时开始" : "队列为空"));
        for (unsigned i = 0; i < n; ++i) {
            const bambuddy_queue_item_t *q = &rp_queue[i];
            lv_obj_t *row = list_row();
            lv_obj_t *head = ui_create_row(row);
            lv_obj_t *name = ui_create_label(head, q->name, UI_FONT_BODY, UI_COLOR_TEXT);
            lv_obj_set_flex_grow(name, 1);
            lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
            bool printing = !strcmp(q->status, "printing");
            ui_create_label(head, tr(printing ? "打印中" : "排队中"), UI_FONT_CAPTION,
                            printing ? UI_COLOR_PRIMARY : UI_COLOR_WARNING);
            if (!printing) {
                lv_obj_t *x = ui_create_btn_bind(head, "移除", 64, 32, UI_BTN_OUTLINE, on_cancel_queued,
                                                 (void *)(intptr_t)q->id);
                lv_obj_set_style_text_font(lv_obj_get_child(x, 0), UI_FONT_CAPTION, 0);
            }
            if (q->waiting[0]) ui_create_label(row, q->waiting, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
        }
        return;
    }
    bambuddy_source_t source;
    bool loading;
    unsigned n = bambuddy_copy_files(rp_files, &source, &loading);
    bool mine = source == (rp.tab == TAB_ARCHIVE ? BAMBUDDY_ARCHIVE : BAMBUDDY_LIBRARY);
    if (!mine || (loading && !n)) {
        label_text(rp.list_hint, tr("正在读取…"));
        return;
    }
    label_text(rp.list_hint, tr(n ? (rp.tab == TAB_ARCHIVE ? "点任意记录可再次打印" : "点文件选择打印盘和选项") :
                                rp.tab == TAB_ARCHIVE ? "还没有打印记录" :
                                "文件库为空：在 Bambu Studio 中发送到 Bambuddy，或在网页上传已切片的 3MF"));
    for (unsigned i = 0; i < n; ++i) {
        const bambuddy_file_t *f = &rp_files[i];
        lv_obj_t *row = list_row();
        lv_obj_add_event_cb(row, on_file, LV_EVENT_CLICKED, (void *)(uintptr_t)i);
        lv_obj_t *head = ui_create_row(row);
        lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);   /* the whole card takes the tap */
        lv_obj_t *name = ui_create_label(head, f->name, UI_FONT_BODY, UI_COLOR_TEXT);
        lv_obj_set_flex_grow(name, 1);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        if (source == BAMBUDDY_ARCHIVE && f->status[0]) {
            bool ok = !strcmp(f->status, "completed");
            ui_create_label(head, tr(ok ? "已完成" : !strcmp(f->status, "failed") ? "失败" : "已取消"),
                            UI_FONT_CAPTION, ok ? UI_COLOR_PRIMARY : UI_COLOR_WARNING);
        }
        char time_text[32], meta[128];
        duration(time_text, sizeof(time_text), f->print_seconds);
        int k = snprintf(meta, sizeof(meta), "%s", f->when);
        if (time_text[0]) k += snprintf(meta + k, sizeof(meta) - k, "%s%s", k ? "  ·  " : "", time_text);
        if (f->grams && k < (int)sizeof(meta))
            k += snprintf(meta + k, sizeof(meta) - k, "%s%d g", k ? "  ·  " : "", f->grams);
        if (f->filament[0] && k < (int)sizeof(meta))
            snprintf(meta + k, sizeof(meta) - k, "%s%s", k ? "  " : "", f->filament);
        if (meta[0]) ui_create_label(row, meta, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    }
    (void)v;
}

static void select_tab(int tab)
{
    rp.tab = tab;
    for (int i = 0; i < TAB_COUNT; ++i) ui_bambu_action_btn_set_active(rp.tabs[i], i == tab);
    rp.list_valid = false;
    if (tab == TAB_LIBRARY) bambuddy_list_files(BAMBUDDY_LIBRARY);
    else if (tab == TAB_ARCHIVE) bambuddy_list_files(BAMBUDDY_ARCHIVE);
    else bambuddy_refresh();
}

static void on_tab(lv_event_t *e) { select_tab((int)(intptr_t)lv_event_get_user_data(e)); }

static void on_pause(lv_event_t *e)
{
    (void)e;
    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    bool ok = v.status.state == BAMBU_PRINT_PAUSED ? bambuddy_resume() : bambuddy_pause();
    if (!ok) ui_toast(tr("Bambuddy 正忙，请稍后再试"), UI_TOAST_INFO);
}

static void on_stop(lv_event_t *e) { (void)e; remote_confirm_stop(); }

static void on_light(lv_event_t *e)
{
    (void)e;
    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    bambuddy_set_light(!v.status.chamber_light_on);
}

static void on_speed(lv_event_t *e) { bambuddy_set_speed((int)(intptr_t)lv_event_get_user_data(e)); }
static void on_clear_plate(lv_event_t *e) { (void)e; bambuddy_clear_plate(); }
static void on_setup(lv_event_t *e) { (void)e; pm_push(&page_bambuddy); }
static void on_camera(lv_event_t *e) { (void)e; ui_bambu_open_lan_media(true, NULL); }   /* remote-aware */
static void on_wall(lv_event_t *e) { (void)e; pm_push(&page_farm); }

static void remote_update(lv_timer_t *t)
{
    (void)t;
    bambuddy_view_t v;
    bambuddy_snapshot(&v);
    const bool ready = v.configured && v.link == BAMBUDDY_ONLINE && v.printer_count;
    visible(rp.empty_card, !ready);
    visible(rp.status_card, ready);
    visible(rp.tab_row, ready);
    visible(rp.list_hint, ready);
    visible(rp.list, ready);
    if (!ready) {
        lv_obj_t *msg = lv_obj_get_child(rp.empty_card, 1);
        label_text(msg, v.configured ? (v.message[0] ? tr(v.message) : tr("正在连接 Bambuddy…")) :
                   tr("还没有设置 Bambuddy。设置后可以在任何网络下控制打印机并下发打印。"));
        return;
    }
    const bambu_status_t *s = &v.status;
    char text[BAMBU_JOB_NAME_CAP + 64];
    snprintf(text, sizeof(text), "%s  ·  %s", v.printer_name, tr(v.printer_connected ? "在线" : "离线"));
    label_text(rp.name, text);
    visible(rp.wall, v.printer_count >= 2);
    bool job = v.has_status && (s->state == BAMBU_PRINT_RUNNING || s->state == BAMBU_PRINT_PAUSED ||
                                s->state == BAMBU_PRINT_PREPARE);
    if (!v.has_status) snprintf(text, sizeof(text), "%s", tr("等待状态"));
    else if (job && s->task_name[0])
        snprintf(text, sizeof(text), "%s  %d%%  ·  %s", tr(state_name(s->state)),
                 s->progress_percent < 0 ? 0 : s->progress_percent, s->task_name);
    else snprintf(text, sizeof(text), "%s", tr(state_name(s->state)));
    label_text(rp.state, text);
    visible(rp.bar, job);
    if (job) lv_bar_set_value(rp.bar, s->progress_percent < 0 ? 0 : s->progress_percent, LV_ANIM_OFF);
    text[0] = 0;
    if (job && s->remaining_minutes > 0) {
        char left[32];
        duration(left, sizeof(left), s->remaining_minutes * 60);
        snprintf(text, sizeof(text), "%s %s", tr("剩余"), left);
    }
    if (job && s->layer_total > 0) {
        size_t used = strlen(text);
        snprintf(text + used, sizeof(text) - used, tr("%s第 %d / %d 层"), used ? "  ·  " : "",
                 s->layer_current, s->layer_total);
    }
    if (v.has_status) {
        size_t used = strlen(text);
        snprintf(text + used, sizeof(text) - used, tr("%s喷嘴 %.0f°C  热床 %.0f°C"), used ? "\n" : "",
                 s->nozzle_temp, s->bed_temp);
    }
    label_text(rp.detail, text);
    label_text(rp.alert, s->hms_count ? s->hms_summary : "");
    visible(rp.alert, v.has_status && s->hms_count > 0);
    visible(rp.plate_row, v.plate_clear_needed);
    bool control = v.can_control && v.printer_connected && !v.busy;
    label_text(lv_obj_get_child(rp.pause, 0), tr(s->state == BAMBU_PRINT_PAUSED ? "继续" : "暂停"));
    enabled(rp.pause, control && job);
    enabled(rp.stop, control && job);
    enabled(rp.light, control);
    label_text(lv_obj_get_child(rp.light, 0), tr(s->chamber_light_on ? "关灯" : "开灯"));
    for (int i = 0; i < 4; ++i) {
        enabled(rp.speed[i], control && job);
        ui_bambu_action_btn_set_active(rp.speed[i], job && s->speed_level == i + 1);
    }

    if (!rp.list_valid || v.revision != rp.list_revision) {
        /* Rebuild only when idle under the finger; rows hold indices into the copied arrays. */
        if (!lv_obj_is_scrolling(lv_obj_get_parent(rp.list))) {
            rp.list_revision = v.revision;
            rp.list_valid = true;
            rebuild_list(&v);
        }
    }
}

static lv_obj_t *remote_create(lv_obj_t *parent, void *arg)
{
    (void)arg;
    memset(&rp, 0, sizeof(rp));
    lv_obj_t *root = ui_create_page_root(parent);
    lv_obj_t *content = ui_create_content(root);
    lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    ui_create_page_header_bind(content, "远程打印", tr("经 Bambuddy，任何网络可用"), pm_back_cb);

    rp.empty_card = ui_create_card(content);
    ui_create_section_title_bind(rp.empty_card, "Bambuddy");
    lv_obj_t *msg = ui_create_label(rp.empty_card, "", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(msg, LV_PCT(100));
    lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
    ui_create_btn_bind(rp.empty_card, "设置 Bambuddy", LV_PCT(100), ui_land_btn_h(), UI_BTN_FILLED, on_setup, NULL);

    rp.status_card = ui_create_card(content);
    lv_obj_set_style_pad_row(rp.status_card, 6, 0);
    lv_obj_t *top = ui_create_row(rp.status_card);
    rp.name = ui_create_label(top, "", UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(rp.name, 1);
    lv_label_set_long_mode(rp.name, LV_LABEL_LONG_DOT);
    rp.wall = ui_create_btn_bind(top, "多机看板", LV_SIZE_CONTENT, 34, UI_BTN_SUBTLE, on_wall, NULL);
    lv_obj_set_style_pad_hor(rp.wall, 12, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(rp.wall, 0), UI_FONT_CAPTION, 0);
    lv_obj_t *gear = ui_create_btn(top, LV_SYMBOL_SETTINGS, 40, 34, UI_BTN_SUBTLE, on_setup, NULL);
    (void)gear;
    rp.state = ui_create_label(rp.status_card, "", UI_FONT_BODY, UI_COLOR_PRIMARY);
    lv_obj_set_size(rp.state, LV_PCT(100), lv_font_get_line_height(UI_FONT_BODY));
    lv_label_set_long_mode(rp.state, LV_LABEL_LONG_DOT);
    rp.bar = lv_bar_create(rp.status_card);
    lv_obj_set_size(rp.bar, LV_PCT(100), 6);
    lv_bar_set_range(rp.bar, 0, 100);
    lv_obj_set_style_bg_color(rp.bar, UI_COLOR_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_color(rp.bar, UI_COLOR_PRIMARY, LV_PART_INDICATOR);
    rp.detail = ui_create_label(rp.status_card, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(rp.detail, LV_PCT(100));
    rp.alert = ui_create_label(rp.status_card, "", UI_FONT_CAPTION, UI_COLOR_DANGER);
    lv_obj_set_width(rp.alert, LV_PCT(100));
    lv_label_set_long_mode(rp.alert, LV_LABEL_LONG_WRAP);
    rp.plate_row = ui_create_row(rp.status_card);
    lv_obj_t *plate_text = ui_create_label_bind(rp.plate_row, "上一个任务已完成，确认打印板清空后队列才会继续",
                                                UI_FONT_CAPTION, UI_COLOR_WARNING);
    lv_obj_set_flex_grow(plate_text, 1);
    lv_label_set_long_mode(plate_text, LV_LABEL_LONG_WRAP);
    ui_create_btn_bind(rp.plate_row, "已清空", 84, 36, UI_BTN_FILLED, on_clear_plate, NULL);
    lv_obj_t *controls = ui_create_row(rp.status_card);
    rp.pause = ui_create_btn_bind(controls, "暂停", 0, 40, UI_BTN_OUTLINE, on_pause, NULL);
    rp.stop = ui_create_btn_bind(controls, "停止", 0, 40, UI_BTN_OUTLINE, on_stop, NULL);
    lv_obj_set_style_border_color(rp.stop, UI_COLOR_DANGER, 0);
    lv_obj_set_style_text_color(lv_obj_get_child(rp.stop, 0), UI_COLOR_DANGER, 0);
    rp.light = ui_create_btn_bind(controls, "开灯", 0, 40, UI_BTN_SUBTLE, on_light, NULL);
    ui_create_btn_bind(controls, "相机", 0, 40, UI_BTN_SUBTLE, on_camera, NULL);
    lv_obj_t *speeds = ui_create_row(rp.status_card);
    static const char *const names[4] = {"静音", "标准", "运动", "狂暴"};
    for (int i = 0; i < 4; ++i) {
        rp.speed[i] = ui_create_btn_bind(speeds, names[i], 0, 34, UI_BTN_SUBTLE, on_speed, (void *)(intptr_t)(i + 1));
        lv_obj_set_style_pad_hor(rp.speed[i], 2, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(rp.speed[i], 0), UI_FONT_CAPTION, 0);
    }

    lv_obj_t *tabs = rp.tab_row = ui_create_row(content);
    static const char *const tab_names[TAB_COUNT] = {"文件库", "打印记录", "队列"};
    for (int i = 0; i < TAB_COUNT; ++i)
        rp.tabs[i] = ui_create_btn_bind(tabs, tab_names[i], 0, 38, UI_BTN_SUBTLE, on_tab, (void *)(intptr_t)i);
    rp.list_hint = ui_create_label(content, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(rp.list_hint, LV_PCT(100));
    lv_label_set_long_mode(rp.list_hint, LV_LABEL_LONG_WRAP);
    rp.list = lv_obj_create(content);
    lv_obj_remove_style_all(rp.list);
    lv_obj_set_size(rp.list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(rp.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(rp.list, UI_PAD_SM, 0);
    lv_obj_remove_flag(rp.list, LV_OBJ_FLAG_SCROLLABLE);

    select_tab(TAB_LIBRARY);
    rp.timer = lv_timer_create(remote_update, 400, NULL);
    remote_update(NULL);
    return root;
}

static void remote_destroy(void *arg)
{
    (void)arg;
    if (sheet.card) ui_modal_close(sheet.card);
    if (rp.timer) lv_timer_delete(rp.timer);
    memset(&rp, 0, sizeof(rp));
}

static void remote_language(void *arg) { (void)arg; rp.list_valid = false; remote_update(NULL); }

const page_t page_remote = {
    .name = "远程打印",
    .create = remote_create,
    .destroy = remote_destroy,
    .on_language = remote_language,
};
