#include "ui_bambu_command.h"
#include "ui_dispatch.h"
#include "Print.h"
#include "PrintView.h"
#include "../Home/Home.h"
#include "../Control/Control.h"
#include "bambu_cloud.h"
#include "page_manager.h"

#include "bambu_discovery.h"
#include "bambu_model.h"
#include "bambu_profile.h"
#include "bambu_service.h"
#include "i18n.h"
#include "ui_bambu.h"
#include "ui_keyboard.h"
#include "ui_modal.h"
#include "ui_screen.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    PrintView_t view;
    lv_timer_t *timer;
    bool scan_busy;
    char expected_serial[41];
    char command_serial[41];
} print_presenter_t;

typedef struct {
    bambu_discovered_t *list;
    size_t count;
} disc_result_t;

typedef struct {
    disc_result_t *result;
    uint32_t gen;
} disc_ui_done_t;

typedef struct {
    disc_result_t *result;
    print_presenter_t *pres;
    lv_obj_t *modal_card;
} disc_modal_ctx_t;

static print_presenter_t s_print;
static uint32_t s_disc_gen;
static void refresh_status(void);

void print_open_lan(const char *serial)
{
    if (!serial || !serial[0]) {
        pm_push(&page_print);
        return;
    }
    char target[sizeof(s_print.expected_serial)] = {0};
    strlcpy(target, serial, sizeof(target));
    pm_push_params(&page_print, target, sizeof(target));
}

static void apply_discovered(const bambu_discovered_t *d)
{
    if (!d || (s_print.expected_serial[0] && strcasecmp(d->serial, s_print.expected_serial))) {
        return;
    }
    if (strcasecmp(lv_textarea_get_text(s_print.view.ta_serial), d->serial))
        lv_textarea_set_text(s_print.view.ta_code, "");
    lv_textarea_set_text(s_print.view.ta_ip, d->ip);
    lv_textarea_set_text(s_print.view.ta_serial, d->serial);
    lv_textarea_set_text(s_print.view.ta_name, d->name);
    lv_dropdown_set_selected(s_print.view.dd_model, bambu_model_to_ui_index(d->model));
    tr_bind(s_print.view.lbl_lan_hint, bambu_model_lan_hint(d->model));
    refresh_status();
}

static void read_form(bambu_lan_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    const char *ip = lv_textarea_get_text(s_print.view.ta_ip);
    const char *sn = lv_textarea_get_text(s_print.view.ta_serial);
    const char *code = lv_textarea_get_text(s_print.view.ta_code);
    const char *name = lv_textarea_get_text(s_print.view.ta_name);
    if (ip) {
        strncpy(cfg->printer_ip, ip, sizeof(cfg->printer_ip) - 1);
    }
    if (sn) {
        strncpy(cfg->serial, sn, sizeof(cfg->serial) - 1);
    }
    if (code) {
        strncpy(cfg->access_code, code, sizeof(cfg->access_code) - 1);
    }
    if (name) {
        strncpy(cfg->nickname, name, sizeof(cfg->nickname) - 1);
    }
    uint16_t sel = lv_dropdown_get_selected(s_print.view.dd_model);
    cfg->model = bambu_model_from_ui_index(sel);
    bambu_model_t inferred = bambu_model_from_serial(cfg->serial);
    if (cfg->model == BAMBU_MODEL_OTHER || inferred == BAMBU_MODEL_P2S) cfg->model = inferred;
}

static void on_model_changed(lv_event_t *e)
{
    PrintView_t *v = lv_event_get_user_data(e);
    uint16_t sel = lv_dropdown_get_selected(v->dd_model);
    bambu_model_t m = bambu_model_from_ui_index(sel);
    tr_bind(v->lbl_lan_hint, bambu_model_lan_hint(m));
}

/* Never send the previous printer a command after another SN was selected. */
static bool form_matches_session(void)
{
    return !strcasecmp(lv_textarea_get_text(s_print.view.ta_serial), s_print.command_serial);
}

static bool command_status(bambu_svc_snapshot_t *snap)
{
    bambu_service_snapshot(snap);
    if (!form_matches_session()) return false;
    if (!ui_bambu_lan_matches(s_print.command_serial, snap)) return false;
    if (!s_print.expected_serial[0]) return true;
    bambu_cloud_view_t cloud;
    bambu_cloud_device_t selected;
    bambu_cloud_selected_snapshot(&cloud, &selected);
    return cloud.signed_in && !strcasecmp(s_print.expected_serial, selected.serial);
}

static void enable(lv_obj_t *button, bool allowed)
{
    if (allowed) lv_obj_remove_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
}

static void refresh_status(void)
{
    bambu_svc_snapshot_t snap;
    bool ready = command_status(&snap);
    const bool running = ready && snap.printer.state == BAMBU_PRINT_RUNNING;
    const bool paused = ready && snap.printer.state == BAMBU_PRINT_PAUSED;
    const bool preparing = ready && snap.printer.state == BAMBU_PRINT_PREPARE;
    const bool other = !form_matches_session() ||
                       (snap.serial[0] && strcasecmp(s_print.command_serial, snap.serial));
    const bool live = ready && snap.connected && !other;
    char text[128];
    if (other) strlcpy(text, tr("请先连接此打印机"), sizeof(text));
    else if (live) snprintf(text, sizeof(text), "%s  %s", LV_SYMBOL_OK, tr("已连接，状态实时同步"));
    else if (snap.state == BAMBU_SVC_AUTH_ERROR)
        strlcpy(text, tr("认证失败，请检查访问码和开发者模式"), sizeof(text));
    else if (snap.state == BAMBU_SVC_CONNECTING)
        strlcpy(text, tr("正在连接打印机"), sizeof(text));
    else strlcpy(text, tr(snap.message[0] ? snap.message : "未连接"), sizeof(text));
    ui_bambu_update_label(s_print.view.lbl_status, text);
    lv_color_t color = live ? UI_COLOR_SUCCESS :
                       !other && snap.state == BAMBU_SVC_AUTH_ERROR ? UI_COLOR_DANGER : UI_COLOR_TEXT_SEC;
    if (!lv_color_eq(lv_obj_get_style_text_color(s_print.view.lbl_status, 0), color))
        lv_obj_set_style_text_color(s_print.view.lbl_status, color, 0);
    /* This page is for the connection; job buttons appear only when there is a job to act on. */
    const bool job = running || paused || preparing;
    lv_obj_t *job_parts[] = { s_print.view.job_row, s_print.view.speed_box,
                               lv_obj_get_parent(s_print.view.control) };
    for (unsigned i = 0; i < 3; ++i) {
        const bool visible = i == 2 ? live : job;
        if (visible == lv_obj_has_flag(job_parts[i], LV_OBJ_FLAG_HIDDEN)) {
            if (visible) lv_obj_remove_flag(job_parts[i], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(job_parts[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (ui_screen_is_landscape()) {
        if (job) lv_obj_add_flag(s_print.view.guide, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(s_print.view.guide, LV_OBJ_FLAG_HIDDEN);
    }
    enable(s_print.view.pause, running);
    enable(s_print.view.resume, paused);
    enable(s_print.view.stop, running || paused || preparing);
    enable(s_print.view.control, ready);
    for (unsigned i = 0; i < 4; ++i) {
        enable(s_print.view.speed[i], running || paused);
        ui_bambu_action_btn_set_active(s_print.view.speed[i], live && snap.printer.speed_level == (int)i + 1);
    }
}

static void on_save(lv_event_t *e)
{
    (void)e;
    bambu_lan_config_t cfg;
    read_form(&cfg);
    if (!cfg.printer_ip[0] || !cfg.serial[0] || !cfg.access_code[0]) {
        ui_toast(tr("请填写 IP、SN 与访问码"), UI_TOAST_ERROR);
        return;
    }
    if (s_print.expected_serial[0]) {
        bambu_cloud_view_t cloud;
        bambu_cloud_device_t selected;
        bambu_cloud_selected_snapshot(&cloud, &selected);
        if (!cloud.signed_in || strcasecmp(selected.serial, s_print.expected_serial) ||
            strcasecmp(cfg.serial, s_print.expected_serial)) {
            ui_toast(tr("请重新选择打印机"), UI_TOAST_ERROR);
            return;
        }
        cfg.verify_printer = true;
    }
    esp_err_t err=bambu_service_apply_lan(&cfg);
    if(err!=ESP_OK){ui_toast(tr("请检查 IP、SN 与 8 位访问码"),UI_TOAST_ERROR);return;}
    strlcpy(s_print.command_serial, cfg.serial, sizeof(s_print.command_serial));
    refresh_status();
    if (s_print.expected_serial[0]) return;
    home_prefer_lan();
    if(bambu_profile_save(&cfg)!=ESP_OK){ui_toast(tr("正在连接，但配置保存失败，重启后需重新配置"),UI_TOAST_ERROR);return;}
    ui_toast(tr("正在连接打印机…"), UI_TOAST_INFO);
    refresh_status();
}

static void on_pause(lv_event_t *e)
{ (void)e; bambu_svc_snapshot_t snap; ui_bambu_command_result(command_status(&snap) ? bambu_service_pause() : ESP_ERR_INVALID_STATE,"暂停打印"); }

static void on_resume(lv_event_t *e)
{ (void)e; bambu_svc_snapshot_t snap; ui_bambu_command_result(command_status(&snap) ? bambu_service_resume() : ESP_ERR_INVALID_STATE,"继续打印"); }

static void on_stop(lv_event_t *event)
{
    (void)event;
    bambu_svc_snapshot_t snap;
    if (command_status(&snap)) ui_bambu_confirm_stop_print();
    else ui_bambu_command_result(ESP_ERR_INVALID_STATE, "停止打印");
}

static void on_speed(lv_event_t *e)
{ bambu_svc_snapshot_t snap; ui_bambu_command_result(command_status(&snap) ? bambu_service_set_speed_level((int)(intptr_t)lv_event_get_user_data(e)) : ESP_ERR_INVALID_STATE,"打印速度"); }

static void on_control(lv_event_t *event)
{
    (void)event;
    bambu_svc_snapshot_t snap;
    if (command_status(&snap)) pm_push(&page_control);
}

static void disc_modal_close(disc_modal_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }
    if (ctx->modal_card) {
        ui_modal_close(ctx->modal_card);
        ctx->modal_card = NULL;
    }
}

static void on_disc_pick(lv_event_t *e)
{
    disc_modal_ctx_t *ctx = lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    const bambu_discovered_t *d = (const bambu_discovered_t *)lv_obj_get_user_data(btn);
    apply_discovered(d);
    ui_toast(tr("已填入打印机信息，请填写 LAN 访问码后连接"), UI_TOAST_INFO);
    disc_modal_close(ctx);
}

static void disc_modal_on_close(lv_obj_t *card, void *user_data)
{
    (void)card;
    disc_modal_ctx_t *ctx = user_data;
    if (!ctx) {
        return;
    }
    if (ctx->result) {
        free(ctx->result->list);
        free(ctx->result);
    }
    free(ctx);
    s_print.scan_busy = false;
}

static void disc_modal_build(lv_obj_t *card, void *user_data)
{
    disc_modal_ctx_t *ctx = user_data;
    ctx->modal_card = card;
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 8, 0);

    ui_create_label_bind(card, "选择打印机", UI_FONT_TITLE, UI_COLOR_TEXT);
    lv_obj_t *hint = ui_create_label_bind(card, "发现仅用于填写 IP/SN，仍需 LAN 访问码才能连接",
                                         UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(hint, LV_PCT(100));
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);

    lv_obj_t *list = lv_obj_create(card);
    lv_obj_remove_style_all(list);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_style_pad_row(list, 6, 0);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_height(list, LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(list, ui_screen_is_landscape() ? 220 : 320, 0);

    disc_result_t *res = ctx->result;
    for (size_t i = 0; i < res->count; i++) {
        const bambu_discovered_t *d = &res->list[i];
        /* Keep the model visible even when a nickname exceeds the portrait width.
         * The default list button marquee scrolls both the model and the IP away. */
        lv_obj_t *btn = lv_button_create(list);
        lv_obj_set_size(btn, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(btn, UI_COLOR_CARD, 0);
        lv_obj_set_style_bg_color(btn, UI_COLOR_CONTROL, LV_STATE_PRESSED);
        lv_obj_set_style_radius(btn, 10, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_set_style_pad_hor(btn, 12, 0);
        lv_obj_set_style_pad_ver(btn, 10, 0);
        lv_obj_set_style_pad_row(btn, 5, 0);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
        const char *model = bambu_model_short_name(d->model);
        const char *name = d->name;
        bool show_name = *name && strcasecmp(name, model) && strcmp(name, d->serial);
        char title[72], info[64];
        snprintf(title, sizeof(title), "%s%s%s", model, show_name ? "   " : "", show_name ? name : "");
        snprintf(info, sizeof(info), "%s   /   %s", d->ip, d->serial);
        lv_obj_t *label = ui_create_label(btn, title, UI_FONT_BODY, UI_COLOR_TEXT);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
        lv_obj_t *details = ui_create_label(btn, info, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
        lv_obj_set_width(details, LV_PCT(100));
        lv_label_set_long_mode(details, LV_LABEL_LONG_WRAP);
        lv_obj_set_user_data(btn, (void *)&res->list[i]);
        lv_obj_add_event_cb(btn, on_disc_pick, LV_EVENT_CLICKED, ctx);
    }
}

static void show_disc_modal(disc_result_t *res)
{
    disc_modal_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        free(res->list);
        free(res);
        s_print.scan_busy = false;
        return;
    }
    ctx->result = res;
    ctx->pres = &s_print;

    ui_modal_builder_t b = {
        .build = disc_modal_build,
        .on_close = disc_modal_on_close,
        .user_data = ctx,
        .width = 0,
        .dim = 0,
        .close_on_outside = true,
    };
    ui_modal_open(&b);
}

static void discovery_ui_done(void *arg)
{
    disc_ui_done_t *pack = arg;
    if (!pack || pack->gen != s_disc_gen) {
        if (pack && pack->result) {
            free(pack->result->list);
            free(pack->result);
        }
        free(pack);
        return;
    }

    ui_loading_hide();
    s_print.scan_busy = false;
    disc_result_t *res = pack->result;
    free(pack);

    if (res && s_print.expected_serial[0]) {
        size_t matches = 0;
        for (size_t i = 0; i < res->count; ++i)
            if (!strcasecmp(res->list[i].serial, s_print.expected_serial))
                res->list[matches++] = res->list[i];
        res->count = matches;
    }
    if (!res || res->count == 0) {
        ui_toast(tr("未发现打印机（需 WiFi 已连接、打印机 LAN 模式、同网段）"), UI_TOAST_INFO);
        if (res) {
            free(res->list);
            free(res);
        }
        return;
    }
    show_disc_modal(res);
}

static void discovery_worker(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;
    disc_ui_done_t *pack = calloc(1, sizeof(*pack));
    disc_result_t *res = calloc(1, sizeof(*res));
    if (!pack || !res) {
        free(pack);
        free(res);
        disc_ui_done_t *fail = calloc(1, sizeof(*fail));
        if (fail) {
            fail->gen = gen;
            if (!ui_post(discovery_ui_done, fail)) free(fail);
        }
        vTaskDelete(NULL);
        return;
    }
    res->list = calloc(BAMBU_DISCOVERY_MAX_DEVICES, sizeof(bambu_discovered_t));
    if (!res->list) {
        free(res);
        pack->gen = gen;
        if (!ui_post(discovery_ui_done, pack)) {
            if (pack->result) { free(pack->result->list); free(pack->result); }
            free(pack);
        }
        vTaskDelete(NULL);
        return;
    }
    size_t n = BAMBU_DISCOVERY_MAX_DEVICES;
    esp_err_t err = bambu_discovery_scan(8000, res->list, &n);
    if (err != ESP_OK) {
        n = 0;
    }
    res->count = n;
    pack->result = res;
    pack->gen = gen;
    if (!ui_post(discovery_ui_done, pack)) {
            if (pack->result) { free(pack->result->list); free(pack->result); }
            free(pack);
        }
    vTaskDelete(NULL);
}

static void on_discover(lv_event_t *e)
{
    (void)e;
    if (s_print.scan_busy) {
        return;
    }
    s_disc_gen++;
    s_print.scan_busy = true;
    ui_loading_show(true);
    if (xTaskCreate(discovery_worker, "bambu_disc", 6144, (void *)(uintptr_t)s_disc_gen, 5,
                    NULL) != pdPASS) {
        ui_loading_hide();
        s_print.scan_busy = false;
        ui_toast(tr("扫描任务启动失败"), UI_TOAST_ERROR);
    }
}

static void timer_cb(lv_timer_t *t)
{
    (void)t;
    refresh_status();
}

static lv_obj_t *print_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_print, 0, sizeof(s_print));
    const char *expected = pm_params();
    bambu_lan_config_t saved = {0};
    if (expected) {
        strlcpy(s_print.expected_serial, expected, sizeof(s_print.expected_serial));
        if (!ui_bambu_copy_media_config(expected, &saved) &&
            !bambu_cloud_media_credentials(expected, &saved)) memset(&saved, 0, sizeof(saved));
        strlcpy(saved.serial, expected, sizeof(saved.serial));
        if (saved.model == BAMBU_MODEL_UNKNOWN || saved.model == BAMBU_MODEL_OTHER)
            saved.model = bambu_model_from_serial(expected);
    } else if (bambu_service_copy_lan_config(&saved) != ESP_OK) {
        bambu_profile_load(&saved);
    }
    strlcpy(s_print.command_serial, saved.serial, sizeof(s_print.command_serial));
    PrintView_Create(&s_print.view, parent, &saved, on_model_changed, on_discover, on_save,
                     on_pause, on_resume, on_stop, on_speed, on_control);
    if (expected) {
        lv_obj_add_state(s_print.view.ta_serial, LV_STATE_DISABLED);
        tr_bind(lv_obj_get_child(s_print.view.connect, 0), "连接此打印机");
    }
    s_print.timer = lv_timer_create(timer_cb, 1000, NULL);
    refresh_status();
    return s_print.view.root;
}

static void print_destroy(void *user_data)
{
    (void)user_data;
    ++s_disc_gen;
    s_print.scan_busy = false;
    if (s_print.timer) {
        lv_timer_delete(s_print.timer);
        s_print.timer = NULL;
    }
    ui_keyboard_hide();
}

static void print_on_pause(void *user_data)
{
    (void)user_data;
    if (s_print.timer) {
        lv_timer_pause(s_print.timer);
    }
    if (s_print.scan_busy) {
        s_disc_gen++;
        s_print.scan_busy = false;
        ui_loading_hide();
    }
    ui_keyboard_hide();
}

static void print_on_resume(void *user_data)
{
    (void)user_data;
    if (s_print.timer) {
        lv_timer_resume(s_print.timer);
    }
    refresh_status();
}

static void print_on_language(void *user_data)
{
    (void)user_data;
    refresh_status();
}

const page_t page_print = {
    .name = "打印",   /* 打印仪表二级页（与「控制」机芯操作页区分） */
    .create = print_create,
    .destroy = print_destroy,
    .on_pause = print_on_pause,
    .on_language = print_on_language,
    .on_resume = print_on_resume,
    .cache = PM_CACHE_DESTROY_ON_POP,
    .user_data = NULL,
};
