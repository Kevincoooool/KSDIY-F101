/* 多机看板：Bambuddy 里所有打印机的状态与温度；画面模式下，屏幕上看得见的格子轮流抓拍。 */
#include "Farm.h"

#include "Remote.h"
#include "app_jpeg_dec.h"
#include "bambuddy.h"
#include "i18n.h"
#include "ksdiy_power_key.h"
#include "page_manager.h"
#include "ui_bambu.h"
#include "ui_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { FILTER_ALL, FILTER_RUNNING, FILTER_IDLE, FILTER_FAULT, FILTER_OFFLINE, FILTER_COUNT } farm_filter_t;

typedef enum { TEMP_NOZZLE, TEMP_BED, TEMP_CHAMBER, TEMP_COUNT } farm_temp_t;

typedef struct {
    lv_obj_t *card;            /* tap: that printer's remote page */
    lv_obj_t *stage, *image, *placeholder;
    lv_obj_t *dot, *name, *state, *pct, *bar, *task, *alert;
    /* Phrases in a wrapping row move to the next line whole, never split mid-phrase. */
    lv_obj_t *job, *remain, *layer, *temps, *temp[TEMP_COUNT];
    int id;                    /* printer on this card, -1 = none */
    bool offline;
    int stage_w, stage_h;
    lv_image_dsc_t dsc;
    uint16_t *pixels;          /* this tile's decoded frame */
    size_t pixels_cap;
    uint32_t seq;
} farm_card_t;

static struct {
    lv_obj_t *content, *mode, *mode_label, *summary, *filter_row, *filters[FILTER_COUNT];
    lv_obj_t *setup_card, *setup_msg, *grid, *no_match;
    farm_card_t cards[BAMBUDDY_PRINTER_MAX];
    unsigned card_count, revision;
    int selected;
    bool shown_valid;
    lv_timer_t *timer;
} farm;
static bool camera_mode;                   /* kept across visits */
static farm_filter_t active_filter;
static bambuddy_fleet_printer_t list[BAMBUDDY_PRINTER_MAX];   /* LVGL task only */
static bambuddy_view_t view;                                  /* LVGL task only; large */

static void label_text(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

static void visible(lv_obj_t *obj, bool show)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN) == show) lv_obj_set_flag(obj, LV_OBJ_FLAG_HIDDEN, !show);
}

/* Sets the text and hides the label while it is empty; true when it shows. */
static bool phrase_text(lv_obj_t *label, const char *text)
{
    label_text(label, text);
    visible(label, text[0] != 0);
    return text[0] != 0;
}

static void text_color(lv_obj_t *obj, lv_color_t color)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(obj, 0), color)) lv_obj_set_style_text_color(obj, color, 0);
}

bool farm_available(void)
{
    bambuddy_snapshot(&view);
    return view.configured && view.link == BAMBUDDY_ONLINE && view.printer_count >= 2;
}

/* ── printer state ─────────────────────────────────────────────────── */

static bool is_offline(const bambuddy_fleet_printer_t *p) { return p->has_status && !p->connected; }

static bool is_printing(bambu_print_state_t s)
{
    return s == BAMBU_PRINT_RUNNING || s == BAMBU_PRINT_PREPARE;
}

static bool has_job(const bambuddy_fleet_printer_t *p)
{
    return is_printing(p->state) || p->state == BAMBU_PRINT_PAUSED;
}

static bool needs_attention(const bambuddy_fleet_printer_t *p)
{
    return p->state == BAMBU_PRINT_FAILED || p->state == BAMBU_PRINT_PAUSED || p->hms_count > 0;
}

static bool matches(const bambuddy_fleet_printer_t *p, farm_filter_t filter)
{
    if (filter == FILTER_ALL) return true;
    if (filter == FILTER_OFFLINE) return is_offline(p);
    if (!p->has_status || is_offline(p)) return false;
    if (filter == FILTER_RUNNING) return is_printing(p->state);
    if (filter == FILTER_FAULT) return needs_attention(p);
    return p->state == BAMBU_PRINT_IDLE || p->state == BAMBU_PRINT_FINISHED;
}

static const char *state_text(const bambuddy_fleet_printer_t *p, lv_color_t *color)
{
    *color = UI_COLOR_TEXT_SEC;
    if (!p->has_status) return "等待状态";
    if (!p->connected) return "离线";
    switch (p->state) {
    case BAMBU_PRINT_RUNNING: *color = UI_COLOR_SUCCESS; return "打印中";
    case BAMBU_PRINT_PREPARE: *color = UI_COLOR_SUCCESS; return "准备中";
    case BAMBU_PRINT_PAUSED: *color = UI_COLOR_WARNING; return "已暂停";
    case BAMBU_PRINT_FAILED: *color = UI_COLOR_DANGER; return "打印失败";
    case BAMBU_PRINT_FINISHED: return "已完成";
    case BAMBU_PRINT_IDLE: return "空闲";
    default: return "在线";
    }
}

static void remain_text(const bambuddy_fleet_printer_t *p, char *out, size_t cap)
{
    out[0] = 0;
    if (p->remaining_minutes >= 60)
        snprintf(out, cap, tr("剩余 %d 小时 %d 分"), p->remaining_minutes / 60, p->remaining_minutes % 60);
    else if (p->remaining_minutes >= 0)
        snprintf(out, cap, tr("剩余 %d 分钟"), p->remaining_minutes);
}

/* "喷头 220°", or "喷头 180/220°" while it is still heating toward the target. */
static void temp_text(const char *key, float now, float target, char *out, size_t cap)
{
    out[0] = 0;
    if (!isfinite(now)) return;
    if (isfinite(target) && target > 0 && fabsf(now - target) >= 5)
        snprintf(out, cap, "%s %.0f/%.0f°", tr(key), now, target);
    else
        snprintf(out, cap, "%s %.0f°", tr(key), now);
}

/* ── cards ─────────────────────────────────────────────────────────── */

static void on_card(lv_event_t *e)
{
    const farm_card_t *c = lv_event_get_user_data(e);
    if (c->id < 0) return;
    bambuddy_snapshot(&view);
    if (view.printer_id != c->id && !bambuddy_select_printer(c->id)) {
        ui_toast(tr("Bambuddy 正忙，请稍后再试"), UI_TOAST_INFO);
        return;
    }
    pm_push(&page_remote);
}

static lv_obj_t *line(lv_obj_t *parent, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = ui_create_label(parent, "", font, color);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    return label;
}

static lv_obj_t *plain_row(lv_obj_t *parent)
{
    lv_obj_t *row = ui_create_row(parent);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);   /* the card takes the tap */
    return row;
}

static lv_obj_t *phrase_row(lv_obj_t *parent)
{
    lv_obj_t *row = plain_row(parent);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_set_style_pad_row(row, 0, 0);
    return row;
}

/* As wide as its text; a phrase longer than the card wraps inside itself. */
static lv_obj_t *phrase(lv_obj_t *row, int max_width)
{
    lv_obj_t *label = ui_create_label(row, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_style_max_width(label, max_width, 0);   /* pixels: a percentage does not limit a label */
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    return label;
}

static int grid_columns(void) { return ui_screen_is_landscape() ? 3 : 2; }

static void create_card(farm_card_t *c)
{
    const bool wide = ui_screen_is_landscape();
    const int columns = grid_columns();
    const int content_width = ui_screen_w() - (wide ? 72 + 2 * UI_PAD_SM : 2 * UI_PAD);
    const int gap = 8, pad = 10;
    const int width = (content_width - gap * (columns - 1)) / columns;
    memset(c, 0, sizeof(*c));
    c->id = -1;
    c->card = ui_create_card(farm.grid);
    lv_obj_set_width(c->card, width);
    lv_obj_set_style_pad_all(c->card, pad, 0);
    lv_obj_set_style_pad_row(c->card, 4, 0);
    lv_obj_set_style_bg_color(c->card, UI_COLOR_CARD_HI, LV_STATE_PRESSED);
    lv_obj_add_event_cb(c->card, on_card, LV_EVENT_CLICKED, c);

    c->stage_w = width - 2 * pad;
    c->stage_h = c->stage_w * 9 / 16;
    c->stage = lv_obj_create(c->card);
    lv_obj_remove_style_all(c->stage);
    lv_obj_set_size(c->stage, c->stage_w, c->stage_h);
    lv_obj_set_style_bg_color(c->stage, lv_color_hex(0x0D1117), 0);
    lv_obj_set_style_bg_opa(c->stage, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(c->stage, 8, 0);
    lv_obj_set_style_clip_corner(c->stage, true, 0);
    lv_obj_remove_flag(c->stage, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    c->image = lv_image_create(c->stage);
    lv_obj_set_size(c->image, LV_PCT(100), LV_PCT(100));
    lv_image_set_inner_align(c->image, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_remove_flag(c->image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c->image, LV_OBJ_FLAG_HIDDEN);
    c->placeholder = ui_create_label(c->stage, "", UI_FONT_CAPTION, lv_color_hex(0x91a9bd));
    lv_obj_set_width(c->placeholder, LV_PCT(90));
    lv_obj_set_style_text_align(c->placeholder, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(c->placeholder, LV_LABEL_LONG_WRAP);
    lv_obj_center(c->placeholder);

    lv_obj_t *top = plain_row(c->card);
    c->dot = lv_obj_create(top);
    lv_obj_remove_style_all(c->dot);
    lv_obj_set_size(c->dot, 8, 8);
    lv_obj_set_style_radius(c->dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(c->dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(c->dot, UI_COLOR_TEXT_SEC, 0);
    c->name = line(top, UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(c->name, 0);
    lv_obj_set_flex_grow(c->name, 1);

    lv_obj_t *row = plain_row(c->card);
    c->state = line(row, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(c->state, 0);
    lv_obj_set_flex_grow(c->state, 1);
    c->pct = ui_create_label(row, "", UI_FONT_NUM_SM, UI_COLOR_TEXT);

    c->bar = lv_bar_create(c->card);
    lv_obj_set_size(c->bar, LV_PCT(100), 4);
    lv_bar_set_range(c->bar, 0, 100);
    lv_obj_set_style_bg_color(c->bar, UI_COLOR_TRACK, LV_PART_MAIN);
    lv_obj_set_style_bg_color(c->bar, UI_COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_remove_flag(c->bar, LV_OBJ_FLAG_CLICKABLE);
    c->job = phrase_row(c->card);
    c->remain = phrase(c->job, c->stage_w);
    c->layer = phrase(c->job, c->stage_w);
    c->task = line(c->card, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_set_height(c->task, lv_font_get_line_height(UI_FONT_CAPTION));   /* one line, then … */
    c->temps = phrase_row(c->card);
    for (unsigned i = 0; i < TEMP_COUNT; ++i) c->temp[i] = phrase(c->temps, c->stage_w);
    c->alert = line(c->card, UI_FONT_CAPTION, UI_COLOR_DANGER);
}

static void drop_frame(farm_card_t *c)
{
    lv_obj_add_flag(c->image, LV_OBJ_FLAG_HIDDEN);
    if (c->dsc.data) {
        lv_image_set_src(c->image, NULL);
        lv_image_cache_drop(&c->dsc);
        lv_image_header_cache_drop(&c->dsc);
        memset(&c->dsc, 0, sizeof(c->dsc));
    }
    free(c->pixels);
    c->pixels = NULL;
    c->pixels_cap = 0;
    c->seq = 0;
}

static void update_card(farm_card_t *c, const bambuddy_fleet_printer_t *p, bool selected)
{
    if (c->id != p->id) {
        drop_frame(c);                     /* the filter put another printer here */
        c->id = p->id;
    }
    char text[96];
    if (p->name[0]) label_text(c->name, p->name);
    else {
        snprintf(text, sizeof(text), "#%d", p->id);
        label_text(c->name, text);
    }
    const bool live = p->has_status && p->connected;
    c->offline = is_offline(p);
    text_color(c->name, c->offline ? UI_COLOR_TEXT_SEC : UI_COLOR_TEXT);
    lv_color_t dot = live ? UI_COLOR_SUCCESS : UI_COLOR_TEXT_SEC;
    if (!lv_color_eq(lv_obj_get_style_bg_color(c->dot, 0), dot)) lv_obj_set_style_bg_color(c->dot, dot, 0);

    lv_color_t color;
    label_text(c->state, tr(state_text(p, &color)));
    text_color(c->state, color);
    const bool job = live && has_job(p) && p->progress >= 0;
    if (job) snprintf(text, sizeof(text), "%d%%", p->progress > 100 ? 100 : p->progress);
    else text[0] = 0;
    label_text(c->pct, text);
    visible(c->bar, job);
    if (job && lv_bar_get_value(c->bar) != p->progress) lv_bar_set_value(c->bar, p->progress, LV_ANIM_OFF);

    const bool working = live && has_job(p);
    remain_text(p, text, sizeof(text));
    bool any = phrase_text(c->remain, working ? text : "");
    if (working && p->layers > 0 && p->layer >= 0)
        snprintf(text, sizeof(text), tr("第 %d / %d 层"), p->layer, p->layers);
    else
        text[0] = 0;
    any |= phrase_text(c->layer, text);
    visible(c->job, any);
    const bool ended = live && (p->state == BAMBU_PRINT_FINISHED || p->state == BAMBU_PRINT_FAILED);
    phrase_text(c->task, ended ? p->task : "");

    temp_text("喷头", live ? p->nozzle : NAN, p->nozzle_target, text, sizeof(text));
    any = phrase_text(c->temp[TEMP_NOZZLE], text);
    temp_text("热床", live ? p->bed : NAN, p->bed_target, text, sizeof(text));
    any |= phrase_text(c->temp[TEMP_BED], text);
    temp_text("腔体", live ? p->chamber : NAN, NAN, text, sizeof(text));
    any |= phrase_text(c->temp[TEMP_CHAMBER], text);
    visible(c->temps, any);
    phrase_text(c->alert, p->hms_count ? p->alert : p->plate_clear_needed ? tr("待清空打印板") : "");
    text_color(c->alert, p->hms_count ? UI_COLOR_DANGER : UI_COLOR_WARNING);

    /* A fault outranks the highlight of the printer this panel follows. */
    const bool fault = p->hms_count || p->state == BAMBU_PRINT_FAILED;
    lv_color_t border = fault ? UI_COLOR_DANGER : selected ? UI_COLOR_ACCENT : UI_COLOR_BORDER;
    if (!lv_color_eq(lv_obj_get_style_border_color(c->card, 0), border))
        lv_obj_set_style_border_color(c->card, border, 0);
    visible(c->stage, camera_mode);
}

/* LVGL task. The decoder output is shared, so each tile keeps its own copy. */
static void show_frame(farm_card_t *c, uint8_t *jpeg, size_t len)
{
    uint8_t *rgb = NULL;
    uint32_t w = 0, h = 0;
    const esp_err_t rc = app_jpeg_dec_process_to(jpeg, len, (uint32_t)c->stage_w, (uint32_t)c->stage_h,
                                                 &rgb, &w, &h);
    free(jpeg);
    if (rc != ESP_OK || !rgb) return;
    const size_t bytes = (size_t)w * h * 2;
    lv_image_cache_drop(&c->dsc);
    lv_image_header_cache_drop(&c->dsc);
    if (bytes > c->pixels_cap) {
        uint16_t *grown = realloc(c->pixels, bytes);
        if (!grown) {
            drop_frame(c);
            return;
        }
        c->pixels = grown;
        c->pixels_cap = bytes;
    }
    memcpy(c->pixels, rgb, bytes);
    c->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    c->dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    c->dsc.header.w = (uint16_t)w;
    c->dsc.header.h = (uint16_t)h;
    c->dsc.header.stride = w * 2;
    c->dsc.data = (const uint8_t *)c->pixels;
    c->dsc.data_size = bytes;
    lv_image_set_src(c->image, &c->dsc);
    lv_obj_invalidate(c->image);
    visible(c->image, true);
}

/* Camera mode: the cards whose picture area is on screen become the watched tiles. */
static void update_tiles(void)
{
    int ids[BAMBUDDY_TILE_MAX];
    unsigned n = 0;
    const bool scrolling = lv_obj_is_scrolling(farm.content);
    for (unsigned i = 0; i < farm.card_count; ++i) {
        farm_card_t *c = &farm.cards[i];
        if (c->id < 0 || lv_obj_has_flag(c->card, LV_OBJ_FLAG_HIDDEN) || !lv_obj_is_visible(c->stage)) continue;
        if (c->offline) {                  /* Bambuddy cannot reach its camera either */
            drop_frame(c);
            label_text(c->placeholder, tr("打印机离线"));
            visible(c->placeholder, true);
            continue;
        }
        if (n < BAMBUDDY_TILE_MAX) ids[n++] = c->id;
        uint8_t *jpeg;
        size_t len;
        /* Decode between drags, not during them. */
        if (!scrolling && bambuddy_tile_take(c->id, &c->seq, &jpeg, &len)) show_frame(c, jpeg, len);
        char why[64];
        const bambuddy_cam_t state = bambuddy_tile_status(c->id, why, sizeof(why));
        if (state == BAMBUDDY_CAM_ERROR) drop_frame(c);
        const bool picture = !lv_obj_has_flag(c->image, LV_OBJ_FLAG_HIDDEN);
        label_text(c->placeholder, picture ? "" : tr(state == BAMBUDDY_CAM_ERROR && why[0] ? why : "正在获取画面…"));
        visible(c->placeholder, !picture);
    }
    bambuddy_tiles_watch(ids, n);
}

static void style_filters(void)
{
    for (unsigned i = 0; i < FILTER_COUNT; ++i) {
        lv_obj_t *button = farm.filters[i];
        const bool active = i == active_filter;
        lv_color_t surface = active ? UI_COLOR_ACCENT : UI_COLOR_CARD_HI;
        if (!lv_color_eq(lv_obj_get_style_bg_color(button, 0), surface)) lv_obj_set_style_bg_color(button, surface, 0);
        text_color(lv_obj_get_child(button, 0), active ? ui_on_fill(surface) : UI_COLOR_TEXT);
    }
}

/* Cards in one row take the tallest one's height, so the wall reads as a grid. */
static void equalize_rows(unsigned shown)
{
    for (unsigned i = 0; i < shown; ++i) lv_obj_set_style_min_height(farm.cards[i].card, 0, 0);
    lv_obj_update_layout(farm.grid);
    for (unsigned start = 0; start < shown;) {
        const int32_t y = lv_obj_get_y(farm.cards[start].card);
        int32_t tallest = 0;
        unsigned end = start;
        for (; end < shown && lv_obj_get_y(farm.cards[end].card) == y; ++end) {
            const int32_t h = lv_obj_get_height(farm.cards[end].card);
            if (h > tallest) tallest = h;
        }
        for (unsigned i = start; i < end; ++i) lv_obj_set_style_min_height(farm.cards[i].card, tallest, 0);
        start = end;
    }
}

static void rebuild(unsigned n)
{
    unsigned shown = 0, printing = 0, attention = 0, offline = 0;
    for (unsigned i = 0; i < n; ++i) {
        const bambuddy_fleet_printer_t *p = &list[i];
        if (is_offline(p)) ++offline;
        else if (p->has_status && is_printing(p->state)) ++printing;
        if (!is_offline(p) && p->has_status && needs_attention(p)) ++attention;
        if (!matches(p, active_filter)) continue;
        farm_card_t *c = &farm.cards[shown];
        if (shown == farm.card_count) {
            create_card(c);
            ++farm.card_count;
        }
        update_card(c, p, p->id == farm.selected);
        visible(c->card, true);
        ++shown;
    }
    for (unsigned i = shown; i < farm.card_count; ++i) {
        drop_frame(&farm.cards[i]);
        farm.cards[i].id = -1;
        visible(farm.cards[i].card, false);
    }
    char text[96];
    int used = snprintf(text, sizeof(text), tr("%u 台打印机 · %u 台打印中"), n, printing);
    if (attention && used > 0 && (size_t)used < sizeof(text))
        used += snprintf(text + used, sizeof(text) - (size_t)used, tr(" · %u 台需处理"), attention);
    if (offline && used > 0 && (size_t)used < sizeof(text))
        snprintf(text + used, sizeof(text) - (size_t)used, tr(" · %u 台离线"), offline);
    label_text(farm.summary, text);
    style_filters();
    visible(farm.grid, shown > 0);
    visible(farm.no_match, shown == 0);
    if (shown) equalize_rows(shown);
}

/* ── page ──────────────────────────────────────────────────────────── */

static void farm_update(lv_timer_t *t)
{
    (void)t;
    if (ksdiy_power_key_screen_asleep()) return;       /* leases lapse while the screen is dark */
    bambuddy_snapshot(&view);
    char mode[48];
    snprintf(mode, sizeof(mode), "%s %s", camera_mode ? LV_SYMBOL_LIST : LV_SYMBOL_VIDEO,
             tr(camera_mode ? "状态" : "画面"));
    label_text(farm.mode_label, mode);
    const bool ready = view.configured && view.link == BAMBUDDY_ONLINE && view.printer_count;
    visible(farm.mode, ready);
    visible(farm.setup_card, !ready);
    visible(farm.summary, ready);
    visible(farm.filter_row, ready);
    if (!ready) {
        visible(farm.grid, false);
        visible(farm.no_match, false);
        label_text(farm.setup_msg, view.configured ? (view.message[0] ? tr(view.message) : tr("正在连接 Bambuddy…")) :
                   tr("多机看板需要 Bambuddy：它管理局域网里的所有打印机，本屏在任何网络下都能看到它们。"));
        bambuddy_tiles_watch(NULL, 0);
        farm.shown_valid = false;
        return;
    }
    bambuddy_fleet_watch();
    unsigned revision;
    const unsigned n = bambuddy_copy_fleet(list, &revision);
    if (!farm.shown_valid || revision != farm.revision || view.printer_id != farm.selected) {
        farm.shown_valid = true;
        farm.revision = revision;
        farm.selected = view.printer_id;
        rebuild(n);
    }
    if (camera_mode) update_tiles();
}

static void on_mode(lv_event_t *e)
{
    (void)e;
    camera_mode = !camera_mode;
    if (!camera_mode) {
        bambuddy_tiles_watch(NULL, 0);
        for (unsigned i = 0; i < farm.card_count; ++i) drop_frame(&farm.cards[i]);
    }
    farm.shown_valid = false;
    farm_update(NULL);
}

static void on_filter(lv_event_t *e)
{
    active_filter = (farm_filter_t)(uintptr_t)lv_event_get_user_data(e);
    farm.shown_valid = false;
    farm_update(NULL);
    lv_obj_scroll_to_y(farm.content, 0, LV_ANIM_OFF);
}

static void on_setup(lv_event_t *e) { (void)e; pm_push(&page_bambuddy); }

static lv_obj_t *farm_create(lv_obj_t *parent, void *arg)
{
    (void)arg;
    memset(&farm, 0, sizeof(farm));
    farm.selected = -1;
    lv_obj_t *root = ui_create_page_root(parent);
    farm.content = ui_create_content(root);
    lv_obj_add_flag(farm.content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *header = ui_create_page_header_bind(farm.content, "多机看板", NULL, pm_back_cb);
    farm.mode = ui_create_btn(header, "", LV_SIZE_CONTENT, 40, UI_BTN_SUBTLE, on_mode, NULL);
    lv_obj_set_style_pad_hor(farm.mode, 14, 0);
    farm.mode_label = lv_obj_get_child(farm.mode, 0);
    lv_obj_set_style_text_font(farm.mode_label, UI_FONT_CAPTION, 0);

    farm.summary = line(farm.content, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    farm.filter_row = ui_create_row(farm.content);
    lv_obj_set_style_pad_column(farm.filter_row, 6, 0);
    static const char *const keys[FILTER_COUNT] = {"全部", "打印中", "空闲", "异常", "离线"};
    for (unsigned i = 0; i < FILTER_COUNT; ++i) {
        lv_obj_t *button = ui_create_btn_bind(farm.filter_row, keys[i], 1, 38, UI_BTN_SUBTLE,
                                              on_filter, (void *)(uintptr_t)i);
        farm.filters[i] = button;
        lv_obj_set_flex_grow(button, 1);
        lv_obj_set_style_pad_all(button, 3, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(button, 0), UI_FONT_CAPTION, 0);
    }

    farm.setup_card = ui_create_card(farm.content);
    ui_create_section_title_bind(farm.setup_card, "Bambuddy");
    farm.setup_msg = ui_create_label(farm.setup_card, "", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(farm.setup_msg, LV_PCT(100));
    lv_label_set_long_mode(farm.setup_msg, LV_LABEL_LONG_WRAP);
    ui_create_btn_bind(farm.setup_card, "设置 Bambuddy", LV_PCT(100), ui_land_btn_h(), UI_BTN_FILLED, on_setup, NULL);

    farm.no_match = ui_create_label_bind(farm.content, "当前分类暂无打印机", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    farm.grid = lv_obj_create(farm.content);
    lv_obj_remove_style_all(farm.grid);
    lv_obj_set_size(farm.grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(farm.grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_style_pad_gap(farm.grid, 8, 0);
    lv_obj_remove_flag(farm.grid, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    farm.timer = lv_timer_create(farm_update, 500, NULL);
    farm_update(NULL);
    return root;
}

static void farm_pause(void *arg)
{
    (void)arg;
    if (farm.timer) lv_timer_pause(farm.timer);
    bambuddy_tiles_watch(NULL, 0);
}

static void farm_resume(void *arg)
{
    (void)arg;
    if (farm.timer) lv_timer_resume(farm.timer);
    farm.shown_valid = false;
    farm_update(NULL);
}

static void farm_destroy(void *arg)
{
    (void)arg;
    if (farm.timer) lv_timer_delete(farm.timer);
    bambuddy_tiles_watch(NULL, 0);
    for (unsigned i = 0; i < farm.card_count; ++i) drop_frame(&farm.cards[i]);
    /* A 1080p tile can leave a large decode surface behind; the next user re-creates it. */
    app_jpeg_dec_deinit();
    memset(&farm, 0, sizeof(farm));
}

static void farm_language(void *arg)
{
    (void)arg;
    farm.shown_valid = false;
    farm_update(NULL);
}

const page_t page_farm = {
    .name = "多机看板",
    .create = farm_create,
    .destroy = farm_destroy,
    .on_pause = farm_pause,
    .on_resume = farm_resume,
    .on_language = farm_language,
};
