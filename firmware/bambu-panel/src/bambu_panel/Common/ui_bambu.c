#include "ui_bambu.h"

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "bambu_cloud.h"
#include "bambu_discovery.h"
#include "bambu_profile.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ui_dispatch.h"
#include "ui_theme.h"
#include "page_manager.h"
#include "i18n.h"
#include "ui_widgets.h"   /* UI_FONT_SYMBOL_SM（新模板移至 ui_widgets.h）*/

typedef struct {
    bambu_lan_config_t cfg;
    char expected_serial[41];
    uint32_t generation;
    bool cancelled;
} media_request_t;

/* Only the UI task changes the selected media context or owns a request. */
static media_request_t *media_request;
static bool cloud_media;
static bool media_resolving;
static uint32_t media_generation;
static char media_serial[41];

const char *ui_bambu_media_cloud_serial(void)
{
    return cloud_media ? media_serial : NULL;
}

bool ui_bambu_lan_matches(const char *serial, const bambu_svc_snapshot_t *snap)
{
    return serial && serial[0] && snap->connected && snap->printer.has_data &&
           !strcasecmp(serial, snap->serial);
}

bool ui_bambu_selected_matches(const char *serial)
{
    bambu_cloud_view_t cloud;
    bambu_cloud_device_t selected;
    bambu_cloud_selected_snapshot(&cloud, &selected);
    return cloud.signed_in && serial[0] && !strcasecmp(serial, selected.serial);
}

bool ui_bambu_copy_media_config(const char *serial, bambu_lan_config_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!serial) {
        if (bambu_service_copy_lan_config(out) != ESP_OK) bambu_profile_load(out);
        return out->serial[0] && out->printer_ip[0] && out->access_code[0];
    }

    if (!ui_bambu_selected_matches(serial)) return false;
    /* A LAN connection entered for the selected cloud printer exists only
       in the service. Prefer it to an older cloud or saved access code. */
    if (bambu_service_copy_lan_config(out) == ESP_OK && !strcasecmp(serial, out->serial) &&
        out->printer_ip[0] && out->access_code[0]) {
        out->verify_printer = true;
        return true;
    }
    if (bambu_cloud_copy_media(out) && !strcasecmp(serial, out->serial) &&
        out->printer_ip[0] && out->access_code[0]) return true;

    /* A saved access code may be used only for the same printer, with peer identity checked. */
    bambu_profile_load(out);
    if (!strcasecmp(serial, out->serial) && out->printer_ip[0] && out->access_code[0]) {
        out->verify_printer = true;
        return true;
    }

    return bambu_cloud_media_credentials(serial, out) && out->printer_ip[0];
}

static void start_media_search(void);

bool ui_bambu_media_is_resolving(void)
{
    return media_resolving;
}

static void media_search_done(void *arg)
{
    media_request_t *request = arg;
    bool current = cloud_media && request->generation == media_generation;
    media_request = NULL;
    if (current) {
        if (ui_bambu_selected_matches(request->cfg.serial)) {
            strlcpy(media_serial, request->cfg.serial, sizeof(media_serial));
            if (request->cfg.printer_ip[0]) bambu_cloud_set_media(&request->cfg);
        }
        media_resolving = false;
    }
    memset(request, 0, sizeof(*request));
    free(request);
    if (!current && media_resolving) start_media_search();
}

static bool media_search_cancelled(const media_request_t *request)
{
    taskENTER_CRITICAL();
    bool cancelled = request->cancelled;
    taskEXIT_CRITICAL();
    return cancelled;
}

static void media_search_worker(void *arg)
{
    media_request_t *request = arg;
    if (request->expected_serial[0]) {
        if (ui_bambu_copy_media_config(request->expected_serial, &request->cfg)) goto done;
        if (!bambu_cloud_media_credentials(request->expected_serial, &request->cfg)) goto done;
    } else {
        /* A saved cloud account can be available before its printer list. */
        for (unsigned attempt = 0; attempt < 60 && !media_search_cancelled(request); ++attempt) {
            bambu_cloud_view_t cloud;
            bambu_cloud_device_t selected;
            bambu_cloud_selected_snapshot(&cloud, &selected);
            if (!cloud.signed_in) break;
            if (selected.serial[0] && ui_bambu_copy_media_config(selected.serial, &request->cfg))
                goto done;
            if (selected.serial[0] && bambu_cloud_media_credentials(selected.serial, &request->cfg))
                break;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
    if (!media_search_cancelled(request) && request->cfg.serial[0] && !request->cfg.printer_ip[0]) {
        bambu_discovered_t found[BAMBU_DISCOVERY_MAX_DEVICES];
        size_t count = BAMBU_DISCOVERY_MAX_DEVICES;
        if (bambu_discovery_scan(11000, found, &count) == ESP_OK) {
            for (size_t i = 0; i < count; ++i) {
                if (strcasecmp(request->cfg.serial, found[i].serial)) continue;
                strlcpy(request->cfg.printer_ip, found[i].ip, sizeof(request->cfg.printer_ip));
                if (request->cfg.model == BAMBU_MODEL_OTHER) request->cfg.model = found[i].model;
                break;
            }
        }
    }

done:
    /* The UI must receive ownership back even during a burst of navigation. */
    while (!ui_post(media_search_done, request)) vTaskDelay(pdMS_TO_TICKS(25));
    vTaskDelete(NULL);
}

static void start_media_search(void)
{
    if (media_request) return;
    media_request_t *request = calloc(1, sizeof(*request));
    if (request) {
        request->generation = media_generation;
        strlcpy(request->expected_serial, media_serial, sizeof(request->expected_serial));
        media_request = request;
        if (xTaskCreate(media_search_worker, "bambu_media", 6144, request, 4, NULL) == pdPASS)
            return;
        media_request = NULL;
        free(request);
    }
    media_resolving = false;
}

void ui_bambu_retry_media(void)
{
    if (!cloud_media || media_resolving) return;
    media_resolving = true;
    start_media_search();
}

void ui_bambu_prepare_media(const char *serial)
{
    bool changed = cloud_media != (serial != NULL) ||
                   (serial && strcasecmp(serial, media_serial));
    if (changed) {
        cloud_media = serial != NULL;
        strlcpy(media_serial, serial ? serial : "", sizeof(media_serial));
        ++media_generation;
        media_resolving = false;
        if (media_request) {
            taskENTER_CRITICAL();
            media_request->cancelled = true;
            taskEXIT_CRITICAL();
        }
    }
    /* An A -> B -> A round trip can leave the same UI serial while the
       underlying address has changed. Always consult the actual target. */
    if (cloud_media && !media_resolving) {
        bambu_lan_config_t current;
        if (!ui_bambu_copy_media_config(media_serial, &current)) {
            media_resolving = true;
            start_media_search();
        }
        memset(&current, 0, sizeof(current));
    }
}

void ui_bambu_open_lan_media(bool camera, const char *serial)
{
    ui_bambu_prepare_media(serial);
    pm_switch_tab(camera ? 3 : 1);
}

static void style_bambu_card(lv_obj_t *card)
{
    lv_obj_set_style_bg_color(card, UI_BAMBU_CARD, 0);
    lv_obj_set_style_border_color(card, UI_COLOR_BORDER, 0);
}

/** LVGL9 默认 obj 可点击，会抢 lv_btn 行内子控件的事件，导致“点不动” */
static void ui_clear_clickable_subtree(lv_obj_t *root)
{
    if (!root) {
        return;
    }
    lv_obj_clear_flag(root, LV_OBJ_FLAG_CLICKABLE);
    uint32_t n = lv_obj_get_child_count(root);
    for (uint32_t i = 0; i < n; i++) {
        ui_clear_clickable_subtree(lv_obj_get_child(root, i));
    }
}

lv_obj_t *ui_bambu_chip(lv_obj_t *parent, const char *text)
{
    lv_obj_t *chip = lv_obj_create(parent);
    lv_obj_set_height(chip, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(chip, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_bg_opa(chip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chip, 1, 0);
    lv_obj_set_style_border_color(chip, UI_COLOR_BORDER, 0);
    lv_obj_set_style_radius(chip, 20, 0);
    lv_obj_set_style_pad_hor(chip, 10, 0);
    lv_obj_set_style_pad_ver(chip, 4, 0);
    lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *lb = lv_label_create(chip);
    lv_label_set_text(lb, text);
    lv_obj_set_style_text_font(lb, UI_FONT_CAPTION, 0);
    lv_obj_set_style_text_color(lb, UI_COLOR_TEXT_SEC, 0);
    lv_obj_center(lb);
    return chip;
}

lv_obj_t *ui_bambu_temp_tile(lv_obj_t *parent, const char *title, lv_obj_t **val_out,
                             lv_color_t accent)
{
    lv_obj_t *card = ui_create_card(parent);
    style_bambu_card(card);
    lv_obj_set_flex_grow(card, 1);
    lv_obj_set_width(card, 0);
    lv_obj_set_style_pad_row(card, 4, 0);
    lv_obj_set_style_min_height(card, 72, 0);
    if (ui_screen_is_landscape()) lv_obj_set_style_pad_hor(card, 4, 0);
    ui_create_label_bind(card, title, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    *val_out = ui_create_label(card, "--", UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(*val_out, LV_PCT(100));
    lv_label_set_long_mode(*val_out, LV_LABEL_LONG_WRAP);
    lv_obj_t *bar = lv_obj_create(card);
    lv_obj_set_size(bar, LV_PCT(100), 3);
    lv_obj_set_style_bg_color(bar, accent, 0);
    lv_obj_set_style_radius(bar, 2, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    return card;
}

lv_obj_t *ui_bambu_cam_panel(lv_obj_t *parent, lv_obj_t **img_out, lv_obj_t **status_out,
                             lv_obj_t **title_out)
{
    lv_obj_t *panel = ui_create_card(parent);
    style_bambu_card(panel);
    lv_obj_set_size(panel, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_pad_all(panel, UI_PAD_SM, 0);
    lv_obj_set_flex_flow(panel, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *hdr = ui_create_row(panel);
    lv_obj_t *t = ui_create_label_bind(hdr, "实时相机", UI_FONT_CAPTION, UI_COLOR_TEXT);
    *title_out = t;
    lv_obj_set_style_max_width(t, LV_PCT(48), 0);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    *status_out = ui_create_label(hdr, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_flex_grow(*status_out, 1);
    lv_label_set_long_mode(*status_out, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(*status_out, LV_TEXT_ALIGN_RIGHT, 0);

    lv_obj_t *viewport = lv_obj_create(panel);
    lv_obj_remove_style_all(viewport);
    lv_obj_remove_flag(viewport, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(viewport, LV_PCT(100));
    lv_obj_set_flex_grow(viewport, 1);
    lv_obj_set_style_bg_color(viewport, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_bg_opa(viewport, LV_OPA_COVER, 0);
    /* Keep the rounded outer card and composite video directly in the viewport. */

    *img_out = lv_image_create(viewport);
    lv_obj_set_size(*img_out, LV_PCT(100), LV_PCT(100));
    return panel;
}

lv_obj_t *ui_bambu_action_btn(lv_obj_t *parent, const char *icon, const char *label,
                              bool primary, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_height(btn, LV_PCT(100));
    lv_obj_set_style_min_height(btn, ui_screen_is_landscape() ? 48 : 64, 0);
    lv_obj_set_style_radius(btn, 12, 0);
    lv_obj_set_style_border_width(btn, primary ? 0 : 1, 0);
    lv_obj_set_style_border_color(btn, UI_COLOR_BORDER, 0);
    lv_obj_set_style_bg_color(btn, primary ? UI_COLOR_PRIMARY : UI_BAMBU_CARD, 0);
    lv_obj_set_style_bg_color(btn, primary ? ui_pressed_fill(UI_COLOR_PRIMARY) : UI_COLOR_CARD_HI,
                              LV_STATE_PRESSED);
    if (ui_theme_get_mode() == UI_THEME_LIGHT) ui_style_light_disabled(btn, primary);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_shadow_color(btn, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_hor(btn, 4, 0);
    lv_obj_set_style_pad_ver(btn, 4, 0);
    lv_obj_set_style_pad_row(btn, 3, 0);
    if (cb) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    const bool land = ui_screen_is_landscape();
    lv_obj_t *ic = lv_label_create(btn);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_font(ic, land ? UI_FONT_SYMBOL_SM : UI_FONT_SYMBOL, 0);
    lv_obj_set_style_text_color(ic, primary ? ui_on_fill(UI_COLOR_PRIMARY) : UI_COLOR_PRIMARY, 0);
    lv_obj_t *lb = lv_label_create(btn);
    tr_bind(lb, label);
    lv_obj_set_style_text_font(lb, land ? UI_FONT_CAPTION : UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(lb, primary ? ui_on_fill(UI_COLOR_PRIMARY) : UI_COLOR_TEXT, 0);
    lv_obj_set_width(lb, LV_PCT(100));
    lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
    return btn;
}

void ui_bambu_action_btn_set_active(lv_obj_t *btn, bool active)
{
    if (!btn) {
        return;
    }
    lv_obj_set_style_bg_color(btn, active ? UI_COLOR_PRIMARY : UI_BAMBU_CARD, 0);
    lv_obj_set_style_bg_color(btn, active ? ui_pressed_fill(UI_COLOR_PRIMARY) : UI_COLOR_CARD_HI,
                              LV_STATE_PRESSED);
    if (ui_theme_get_mode() == UI_THEME_LIGHT) ui_style_light_disabled(btn, active);
    lv_obj_set_style_border_width(btn, active ? 0 : 1, 0);
    lv_obj_set_style_shadow_width(btn, active ? 10 : 0, 0);
    lv_obj_set_style_shadow_opa(btn, active ? LV_OPA_40 : LV_OPA_TRANSP, 0);
    lv_obj_t *ic = lv_obj_get_child(btn, 0);
    lv_obj_t *lb = lv_obj_get_child(btn, 1);
    if (ic) {
        lv_obj_set_style_text_color(ic, active ? ui_on_fill(UI_COLOR_PRIMARY) : UI_COLOR_PRIMARY, 0);
    }
    if (lb) {
        lv_obj_set_style_text_color(lb, active ? ui_on_fill(UI_COLOR_PRIMARY) : UI_COLOR_TEXT, 0);
    }
}

lv_obj_t *ui_bambu_ams_column(lv_obj_t *parent, int slot_1based, ui_bambu_ams_col_t *out)
{
    memset(out, 0, sizeof(*out));
    lv_obj_t *card = ui_create_card(parent);
    out->card = card;
    style_bambu_card(card);
    lv_obj_set_flex_grow(card, 1);
    lv_obj_set_width(card, LV_PCT(24));
    lv_obj_set_style_min_height(card, 0, 0);
    lv_obj_set_height(card, LV_PCT(100));
    lv_obj_set_style_pad_all(card, UI_PAD_SM, 0);
    lv_obj_set_style_pad_row(card, 4, 0);

    char num[8];
    snprintf(num, sizeof(num), "%d", slot_1based);
    ui_create_label(card, num, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);

    out->spool = lv_obj_create(card);
    lv_obj_set_size(out->spool, 44, 44);
    lv_obj_set_style_radius(out->spool, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(out->spool, lv_color_hex(0x2A3544), 0);
    lv_obj_set_style_border_width(out->spool, 2, 0);
    lv_obj_set_style_border_color(out->spool, UI_COLOR_BORDER, 0);
    lv_obj_clear_flag(out->spool, LV_OBJ_FLAG_SCROLLABLE);

    out->lbl_status = ui_create_label_bind(card, "空闲", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    out->lbl_mat = ui_create_label(card, "—", UI_FONT_BODY, UI_COLOR_TEXT);
    out->lbl_sub = ui_create_label(card, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *labels[] = {out->lbl_status, out->lbl_mat, out->lbl_sub};
    for (unsigned i = 0; i < sizeof(labels) / sizeof(labels[0]); ++i) {
        lv_obj_set_width(labels[i], LV_PCT(100));
        lv_label_set_long_mode(labels[i], LV_LABEL_LONG_DOT);
    }

    out->bar = lv_bar_create(card);
    lv_obj_set_width(out->bar, LV_PCT(100));
    lv_obj_set_height(out->bar, 5);
    lv_bar_set_range(out->bar, 0, 100);
    lv_obj_set_style_bg_color(out->bar, UI_COLOR_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_color(out->bar, UI_COLOR_PRIMARY, LV_PART_INDICATOR);
    return card;
}

void ui_bambu_ams_column_select(ui_bambu_ams_col_t *col, bool selected)
{
    if (!col || !col->card) {
        return;
    }
    int32_t width = selected ? 2 : 1;
    lv_color_t border = selected ? UI_COLOR_PRIMARY : UI_COLOR_BORDER;
    if (lv_obj_get_style_border_width(col->card, 0) == width &&
        lv_color_eq(lv_obj_get_style_border_color(col->card, 0), border)) return;
    lv_obj_set_style_border_width(col->card, width, 0);
    lv_obj_set_style_border_color(col->card, border, 0);
    lv_obj_set_style_shadow_width(col->card, selected ? 14 : 0, 0);
    lv_obj_set_style_shadow_color(col->card, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_shadow_opa(col->card, LV_OPA_TRANSP, 0);
}

void ui_bambu_update_label(lv_obj_t *label, const char *text)
{
    if (label && strcmp(lv_label_get_text(label), text))
        lv_label_set_text(label, text);
}

void ui_bambu_ams_column_tint(ui_bambu_ams_col_t *col, lv_color_t spool, int remain_pct)
{
    if (!col) {
        return;
    }
    if (col->spool && !lv_color_eq(lv_obj_get_style_bg_color(col->spool, 0), spool)) {
        lv_obj_set_style_bg_color(col->spool, spool, 0);
    }
    if (col->bar) {
        if (remain_pct < 0) {
            remain_pct = 0;
        }
        if (remain_pct > 100) {
            remain_pct = 100;
        }
        if (lv_bar_get_value(col->bar) != remain_pct)
            lv_bar_set_value(col->bar, remain_pct, LV_ANIM_OFF);
        if (!lv_color_eq(lv_obj_get_style_bg_color(col->bar, LV_PART_INDICATOR), spool))
            lv_obj_set_style_bg_color(col->bar, spool, LV_PART_INDICATOR);
    }
}

lv_obj_t *ui_bambu_file_row(lv_obj_t *parent)
{
    lv_obj_t *row = lv_btn_create(parent);
    lv_obj_set_width(row, LV_PCT(100));
    lv_obj_set_height(row, UI_BAMBU_FILE_ROW_HEIGHT);
    lv_obj_set_style_bg_color(row, UI_COLOR_CARD, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_left(row, 48, 0);
    lv_obj_set_style_pad_right(row, 32, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UI_COLOR_BORDER, 0);
    lv_obj_set_style_radius(row, 10, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);

    lv_obj_t *icon = ui_create_label(row, LV_SYMBOL_FILE, UI_FONT_SYMBOL, UI_COLOR_PRIMARY);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, -36, 0);

    lv_obj_t *title = ui_create_label(row, "", UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(title, LV_PCT(100));
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 7);

    lv_obj_t *meta = ui_create_label(row, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_align(meta, LV_ALIGN_BOTTOM_LEFT, 0, -7);

    lv_obj_t *mark = ui_create_label(row, LV_SYMBOL_OK, UI_FONT_SYMBOL_SM, UI_COLOR_PRIMARY);
    lv_obj_align(mark, LV_ALIGN_RIGHT_MID, 21, 0);
    lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
    for (uint32_t i = 0; i < lv_obj_get_child_count(row); ++i)
        ui_clear_clickable_subtree(lv_obj_get_child(row, i));
    return row;
}

void ui_bambu_file_row_set(lv_obj_t *row, const char *name, const char *detail, bool directory)
{
    ui_bambu_update_label(lv_obj_get_child(row, 0), directory ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_FILE);
    ui_bambu_update_label(lv_obj_get_child(row, 1), name);
    ui_bambu_update_label(lv_obj_get_child(row, 2), detail);
}

void ui_bambu_file_row_select(lv_obj_t *row, bool selected)
{
    lv_obj_set_style_border_color(row, selected ? UI_COLOR_ACCENT : UI_COLOR_BORDER, 0);
    lv_obj_set_style_bg_color(row, selected ? UI_COLOR_CARD_HI : UI_COLOR_CARD, 0);
    lv_obj_t *mark = lv_obj_get_child(row, -1);
    if (selected) lv_obj_clear_flag(mark, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
}


lv_obj_t *ui_bambu_storage_nav_btn(lv_obj_t *parent, const char *icon, const char *label,
                                   bool selected, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_width(btn, LV_PCT(100));
    lv_obj_set_height(btn, ui_land_btn_h_sm() + (ui_screen_is_landscape() ? 6 : 4));
    lv_obj_set_style_bg_color(btn, UI_BAMBU_CARD, 0);
    lv_obj_set_style_border_width(btn, selected ? 2 : 1, 0);
    lv_obj_set_style_border_color(btn, selected ? UI_COLOR_PRIMARY : UI_COLOR_BORDER, 0);
    lv_obj_set_style_radius(btn, 12, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_shadow_color(btn, UI_COLOR_PRIMARY, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(btn, 4, 0);
    lv_obj_set_style_pad_hor(btn, 4, 0);
    if (cb) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    lv_obj_t *ic = lv_label_create(btn);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_font(ic, UI_FONT_SYMBOL, 0);
    lv_obj_set_style_text_color(ic, selected ? UI_COLOR_PRIMARY : UI_COLOR_TEXT_SEC, 0);
    lv_obj_t *lb = lv_label_create(btn);
    lv_label_set_text(lb, label);
    lv_obj_set_style_text_font(lb, UI_FONT_CAPTION, 0);
    lv_obj_set_style_text_color(lb, UI_COLOR_TEXT, 0);
    lv_label_set_long_mode(lb, LV_LABEL_LONG_DOT);
    lv_obj_set_flex_grow(lb, 1);
    return btn;
}

lv_obj_t *ui_bambu_task_bar_create(lv_obj_t *page_root, ui_bambu_task_bar_t *out)
{
    memset(out, 0, sizeof(*out));
    lv_obj_t *strip = lv_obj_create(page_root);
    out->root = strip;
    lv_obj_set_width(strip, LV_PCT(100));
    lv_obj_set_height(strip, LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(strip, ui_screen_is_landscape() ? 56 : 64, 0);
    lv_obj_set_style_bg_color(strip, UI_BAMBU_CARD, 0);
    lv_obj_set_style_bg_opa(strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(strip, 1, 0);
    lv_obj_set_style_border_color(strip, UI_COLOR_BORDER, 0);
    lv_obj_set_style_radius(strip, 12, 0);
    lv_obj_set_style_pad_all(strip, UI_PAD_SM, 0);
    lv_obj_set_flex_flow(strip, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(strip, 4, 0);
    lv_obj_clear_flag(strip, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *top = ui_create_row(strip);
    lv_obj_t *thumb = lv_obj_create(top);
    lv_obj_set_size(thumb, 36, 36);
    lv_obj_set_style_radius(thumb, 6, 0);
    lv_obj_set_style_bg_color(thumb, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_border_width(thumb, 0, 0);
    lv_obj_clear_flag(thumb, LV_OBJ_FLAG_SCROLLABLE);

    out->lbl_file = ui_create_label(top, "—", UI_FONT_CAPTION, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(out->lbl_file, 1);
    lv_label_set_long_mode(out->lbl_file, LV_LABEL_LONG_DOT);
    out->lbl_pct = ui_create_label(top, "0%", UI_FONT_BODY, UI_COLOR_PRIMARY);

    out->bar = lv_bar_create(strip);
    lv_obj_set_width(out->bar, LV_PCT(100));
    lv_obj_set_height(out->bar, 6);
    lv_bar_set_range(out->bar, 0, 100);
    lv_obj_set_style_bg_color(out->bar, UI_COLOR_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_color(out->bar, UI_COLOR_PRIMARY, LV_PART_INDICATOR);
    lv_obj_set_style_radius(out->bar, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(out->bar, 4, LV_PART_INDICATOR);

    lv_obj_t *bot = ui_create_row(strip);
    out->lbl_layer = ui_create_label_bind(bot, "层 — / —", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_flex_grow(out->lbl_layer, 1);
    out->lbl_time = ui_create_label(bot, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    return strip;
}

void ui_bambu_task_bar_update(ui_bambu_task_bar_t *s, const char *file, int pct,
                              const char *layer_line, const char *time_line)
{
    if (!s || !s->root) {
        return;
    }
    if (s->lbl_file && file) {
        lv_label_set_text(s->lbl_file, file);
    }
    if (pct < 0) {
        pct = 0;
    }
    if (pct > 100) {
        pct = 100;
    }
    if (s->lbl_pct) {
        char b[8];
        snprintf(b, sizeof(b), "%d%%", pct);
        lv_label_set_text(s->lbl_pct, b);
    }
    if (s->bar) {
        lv_bar_set_value(s->bar, pct, LV_ANIM_OFF);
    }
    if (s->lbl_layer && layer_line && layer_line[0]) {
        lv_label_set_text(s->lbl_layer, layer_line);
    }
    if (s->lbl_time && time_line && time_line[0]) {
        lv_label_set_text(s->lbl_time, time_line);
    }
}

void ui_bambu_step_pills_create(lv_obj_t *parent, lv_obj_t *btns_out[3], lv_event_cb_t cb)
{
    ui_create_label_bind(parent, "步进距离 (mm)", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *row = ui_create_row(parent);
    const char *labels[] = { "0.1", "1", "10" };
    for (int i = 0; i < 3; i++) {
        btns_out[i] = ui_create_btn(row, labels[i], 0, 40, UI_BTN_OUTLINE, cb,
                                    (void *)(intptr_t)i);
    }
    ui_bambu_step_pills_set_active(btns_out, 0);
}

void ui_bambu_step_pills_set_active(lv_obj_t *btns[3], int idx)
{
    for (int i = 0; i < 3; i++) {
        if (!btns[i]) {
            continue;
        }
        bool on = (i == idx);
        lv_obj_set_style_bg_color(btns[i], on ? UI_COLOR_PRIMARY : UI_COLOR_BG, 0);
        lv_obj_set_style_bg_opa(btns[i], on ? LV_OPA_20 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(btns[i], on ? UI_COLOR_PRIMARY : UI_COLOR_BORDER, 0);
        lv_obj_set_style_border_width(btns[i], on ? 2 : 1, 0);
    }
}

/* The same row is used on the dashboard and consumables page. Keep its
 * children alive between reports and leave the print progress independent. */
void ui_change_create(ui_change_row_t *r,lv_obj_t *parent)
{
    r->row=lv_obj_create(parent);
    lv_obj_remove_style_all(r->row);
    lv_obj_set_size(r->row,LV_PCT(100),lv_font_get_line_height(UI_FONT_BODY)+2);
    lv_obj_set_flex_flow(r->row,LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(r->row,LV_FLEX_ALIGN_START,LV_FLEX_ALIGN_CENTER,LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(r->row,6,0);
    lv_obj_clear_flag(r->row,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    r->step=ui_create_label(r->row,"",UI_FONT_BODY,UI_COLOR_PRIMARY);
    for(int i=0;i<2;i++){
        if(i)ui_create_label(r->row,LV_SYMBOL_RIGHT,UI_FONT_SYMBOL_SM,UI_COLOR_TEXT_SEC);
        lv_obj_t *dot=r->dots[i]=lv_obj_create(r->row);
        lv_obj_remove_style_all(dot);
        lv_obj_clear_flag(dot,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(dot,18,18);
        lv_obj_set_style_radius(dot,LV_RADIUS_CIRCLE,0);
        lv_obj_set_style_border_width(dot,1,0);
        lv_obj_set_style_border_color(dot,UI_COLOR_TEXT_SEC,0);
        lv_obj_set_style_bg_opa(dot,LV_OPA_COVER,0);
        r->names[i]=ui_create_label(r->row,"",UI_FONT_BODY,UI_COLOR_TEXT);
    }
    lv_obj_add_flag(r->row,LV_OBJ_FLAG_HIDDEN);
}

void ui_change_update(ui_change_row_t *r,const bambu_filament_view_t *v)
{
    static const char *const steps[]={"换料中","换料暂停","加热喷嘴","切断耗材","抽回旧料","送入新料","夹取新料","冲刷旧料","确认出料","切换挤出机","切换热端","耗材冷却","切换器进料","切换器退料","切换通道","批量退料","工具归位","冲刷耗材","清理余料"};
    if(!v->busy){lv_obj_add_flag(r->row,LV_OBJ_FLAG_HIDDEN);return;}
    lv_obj_remove_flag(r->row,LV_OBJ_FLAG_HIDDEN);
    const char *stage=tr(steps[v->step<sizeof(steps)/sizeof(*steps)?v->step:0]);
    char progress[64];
    if(v->total)snprintf(progress,sizeof(progress),"%u/%u  %s",v->index,v->total,stage);
    ui_bambu_update_label(r->step,v->total?progress:stage);
    for(int i=0;i<2;i++){
        int k=i?v->target:v->now;
        char name[24];
        if(k==BAMBU_SLOT_EMPTY)snprintf(name,sizeof(name),"%s",tr(i?"卸料":"空槽"));
        else if(k==254 || k==255)snprintf(name,sizeof(name),"%s%d",tr("外置"),256-k);
        else if(k>=128 && k<=135)snprintf(name,sizeof(name),"HT-%c",'A'+k-128);
        else if(k>=0 && k<64)snprintf(name,sizeof(name),"%c%d",'A'+k/4,k%4+1);
        else strcpy(name,"—");
        ui_bambu_update_label(r->names[i],name);
        const char *s=v->color[i];
        if(strlen(s)<6 || strspn(s,"0123456789abcdefABCDEF")<6){
            lv_obj_add_flag(r->dots[i],LV_OBJ_FLAG_HIDDEN);
        }else{
            char rgb[7];memcpy(rgb,s,6);rgb[6]=0;
            lv_color_t color=lv_color_hex((uint32_t)strtoul(rgb,NULL,16));
            if(!lv_color_eq(lv_obj_get_style_bg_color(r->dots[i],0),color))
                lv_obj_set_style_bg_color(r->dots[i],color,0);
            lv_obj_remove_flag(r->dots[i],LV_OBJ_FLAG_HIDDEN);
        }
    }
}
