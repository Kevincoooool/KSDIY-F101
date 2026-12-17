/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - Modal 统一层实现
 *
 * 结构（lv_layer_top 之下，z 序：modal_root < keyboard < toast）：
 *   modal_root（惰性创建，move_to_index(0) 压到键盘下）
 *   └── mask_n（全屏遮罩，CLICKABLE 吃输入；层叠时变暗自然加深）
 *       └── card（居中卡片，业务在 build 里自绘）
 *
 * 每层一个堆 ctx（挂 card->user_data）：
 *   - 进/出动画 var 都指 ctx → lv_anim_delete(ctx,NULL) 可掐掉在途动画
 *   - closing 标志防二次关（close_top/业务/出动画完成三路交汇只删一次）
 *
 * 遮罩使用固定透明度。只移动卡片，避免逐帧缩放卡片和重绘全屏遮罩。
 */
#include "ui_modal.h"

#include <stdlib.h>

#include "i18n.h"
#include "page_transition.h"
#include "ui_common.h"

typedef struct {
    ui_modal_builder_t b;      /* 构建描述副本（含 on_close/user_data） */
    lv_obj_t *card;
    lv_obj_t *mask;
    bool closing;
} modal_ctx_t;

static lv_obj_t *s_modal_root = NULL;   /* 惰性：首个 modal 打开时创建 */
static lv_obj_t *s_loading = NULL;      /* Loading 单例 */

/* ──────────────────── 动画 ──────────────────── */

enum {
    MODAL_SHIFT_PX = 12,
    MODAL_OPEN_MS = 120,
    MODAL_CLOSE_MS = 90,
};

static void modal_step_cb(void *var, int32_t y)
{
    modal_ctx_t *c = var;
    if (lv_obj_get_style_translate_y(c->card, 0) != y)
        lv_obj_set_style_translate_y(c->card, y, 0);
}

static void modal_delete(lv_obj_t *mask)
{
    lv_obj_delete(mask);
    if (s_modal_root && lv_obj_get_child_count(s_modal_root) == 0) {
        lv_obj_delete(s_modal_root);
        s_modal_root = NULL;
    }
}

static void modal_mask_deleted(lv_event_t *e)
{
    modal_ctx_t *c = lv_event_get_user_data(e);
    lv_anim_delete(c, NULL);
    lv_free(c);
}

static void modal_out_done_cb(lv_anim_t *a)
{
    modal_ctx_t *c = a->var;
    modal_delete(c->mask);
}

static bool modal_animate(modal_ctx_t *c, int32_t from, int32_t to, bool closing)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, c);
    lv_anim_set_exec_cb(&a, modal_step_cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, closing ? MODAL_CLOSE_MS : MODAL_OPEN_MS);
    lv_anim_set_path_cb(&a, closing ? lv_anim_path_ease_in : lv_anim_path_ease_out);
    if (closing) lv_anim_set_completed_cb(&a, modal_out_done_cb);
    return lv_anim_start(&a) != NULL;
}

/* ──────────────────── Modal 根 ──────────────────── */

static lv_obj_t *modal_root_get(void)
{
    if (s_modal_root) {
        return s_modal_root;
    }
    lv_obj_t *root = lv_obj_create(lv_layer_top());
    s_modal_root = root;
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_OFF);
    /* 压到图层最底：键盘/Toast 建在其上（键盘先建的场合 move 后自动顶上来） */
    lv_obj_move_to_index(root, 0);
    return root;
}

/* ──────────────────── 公开 API ──────────────────── */

static void on_outside_click(lv_event_t *e)
{
    modal_ctx_t *c = (modal_ctx_t *)lv_event_get_user_data(e);
    /* 事件不冒泡（card 未设 EVENT_BUBBLE），到这里的都是点到 mask 空白区 */
    (void)e;
    ui_modal_close(c->card);
}

lv_obj_t *ui_modal_open(const ui_modal_builder_t *b)
{
    if (!b || !b->build) {
        return NULL;
    }
    modal_ctx_t *c = lv_malloc_zeroed(sizeof(*c));
    if (!c) return NULL;
    lv_obj_t *root = modal_root_get();

    lv_obj_t *mask = lv_obj_create(root);
    lv_obj_set_size(mask, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(mask, lv_color_black(), 0);
    lv_obj_set_style_opa(mask, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(mask, b->fullscreen ? LV_OPA_COVER : (b->dim ? b->dim : LV_OPA_60), 0);
    lv_obj_set_style_border_width(mask, 0, 0);
    lv_obj_set_style_radius(mask, 0, 0);
    lv_obj_set_style_pad_all(mask, 0, 0);
    lv_obj_clear_flag(mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(mask, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(mask, LV_OBJ_FLAG_CLICKABLE);      /* 吃输入 */

    lv_obj_t *card = lv_obj_create(mask);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_all(card, 16, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);

    if (b->fullscreen) {
        lv_obj_set_size(card, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(card, UI_COLOR_BG, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_style_radius(card, 0, 0);
        lv_obj_set_style_shadow_width(card, 0, 0);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
    } else {
        lv_obj_set_size(card, b->width ? b->width : UI_SCREEN_W - 56, LV_SIZE_CONTENT);
        lv_obj_set_style_bg_color(card, UI_COLOR_CARD_HI, 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, UI_COLOR_BORDER, 0);
        lv_obj_set_style_radius(card, 16, 0);
        lv_obj_set_style_shadow_width(card, 8, 0);
        lv_obj_set_style_shadow_color(card, lv_color_black(), 0);
        lv_obj_set_style_shadow_opa(card, LV_OPA_30, 0);
        lv_obj_set_style_max_height(card, UI_SCREEN_H * 7 / 10, 0);
        lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_AUTO);
    }

    c->b = *b;
    c->card = card;
    c->mask = mask;
    lv_obj_add_event_cb(mask, modal_mask_deleted, LV_EVENT_DELETE, c);
    lv_obj_set_user_data(card, c);

    b->build(card, b->user_data);

    if (b->close_on_outside) {
        lv_obj_add_event_cb(mask, on_outside_click, LV_EVENT_CLICKED, c);
    }

    if (!b->fullscreen) modal_animate(c, MODAL_SHIFT_PX, 0, false);
    return card;
}

static void modal_begin_close(modal_ctx_t *c)
{
    if (c->closing) return;
    c->closing = true;
    lv_anim_delete(c, NULL);
    if (c->b.on_close) c->b.on_close(c->card, c->b.user_data);
}

void ui_modal_close(lv_obj_t *card)
{
    if (!card || !lv_obj_is_valid(card)) return;
    modal_ctx_t *c = lv_obj_get_user_data(card);
    if (!c || c->closing || c->card != card) return;
    lv_obj_t *mask = c->mask;
    if (!s_modal_root || lv_obj_get_parent(card) != mask ||
        lv_obj_get_parent(mask) != s_modal_root) return;

    if (c->b.fullscreen) {
        modal_begin_close(c);
        if (lv_obj_is_valid(mask)) modal_delete(mask);
        return;
    }

    /* The close callback may release widget data. Block input until the card is gone. */
    lv_obj_t *shield = lv_obj_create(mask);
    lv_obj_remove_style_all(shield);
    lv_obj_set_size(shield, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(shield, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(shield, LV_OBJ_FLAG_CLICKABLE);

    modal_begin_close(c);
    if (!lv_obj_is_valid(mask)) return;
    int32_t y = lv_obj_get_style_translate_y(card, 0);
    if (!modal_animate(c, y, MODAL_SHIFT_PX, true)) modal_delete(mask);
}

void ui_modal_close_all(void)
{
    while (s_modal_root) {
        lv_obj_t *mask = lv_obj_get_child(s_modal_root, -1);
        lv_obj_t *card = mask ? lv_obj_get_child(mask, 0) : NULL;
        if (!card) break;
        modal_ctx_t *c = lv_obj_get_user_data(card);
        modal_begin_close(c);
        if (lv_obj_is_valid(mask)) modal_delete(mask);
    }
}

void ui_modal_close_top(void)
{
    if (!s_modal_root) {
        return;
    }
    uint32_t n = lv_obj_get_child_count(s_modal_root);
    if (n == 0) {
        return;
    }
    lv_obj_t *mask = lv_obj_get_child(s_modal_root, n - 1);
    if (lv_obj_get_child_count(mask) == 0) {
        return;
    }
    ui_modal_close(lv_obj_get_child(mask, 0));
}

bool ui_modal_is_open(void)
{
    return s_modal_root && lv_obj_get_child_count(s_modal_root) > 0;
}

/* ──────────────────── Loading ──────────────────── */

/* 三圆点脉动（零小部件依赖，固件 Kconfig 不必开 LV_USE_SPINNER） */
static void dot_pulse_cb(void *var, int32_t mix)
{
    lv_color_t color = lv_color_mix(UI_COLOR_PRIMARY, UI_COLOR_CARD_HI, (uint8_t)mix);
    lv_obj_set_style_bg_color(var, color, 0);
}

static void loading_build(bool blocking)
{
    lv_obj_t *parent = lv_layer_top();
    if (blocking) {
        // A transparent hit shield avoids the RGB565 full-screen alpha fill.
        lv_obj_t *shield = lv_obj_create(parent);
        lv_obj_remove_style_all(shield);
        lv_obj_set_size(shield, LV_PCT(100), LV_PCT(100));
        lv_obj_center(shield);
        lv_obj_clear_flag(shield, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(shield, LV_OBJ_FLAG_CLICKABLE);
        parent = shield;
    }

    lv_obj_t *box = lv_obj_create(parent);
    s_loading = blocking ? parent : box;
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, 172, 56);
    lv_obj_set_style_bg_color(box, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(box, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_radius(box, UI_CARD_RADIUS, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(box, 12, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(box);

    lv_obj_t *dots = lv_obj_create(box);
    lv_obj_remove_style_all(dots);
    lv_obj_set_size(dots, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(dots, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(dots, 5, 0);
    lv_obj_clear_flag(dots, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *dot = lv_obj_create(dots);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 7, 7);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        dot_pulse_cb(dot, LV_OPA_40);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, dot);
        lv_anim_set_exec_cb(&a, dot_pulse_cb);
        lv_anim_set_values(&a, LV_OPA_40, LV_OPA_COVER);
        lv_anim_set_duration(&a, 260);
        lv_anim_set_reverse_duration(&a, 260);
        lv_anim_set_delay(&a, i * 130);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_repeat_delay(&a, 260);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }

    lv_obj_t *label = lv_label_create(box);
    tr_bind(label, "加载中...");
    lv_obj_set_style_text_font(label, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_TEXT, 0);
}

void ui_loading_show(bool blocking)
{
    if (!s_loading) {
        loading_build(blocking);
    }
}

void ui_loading_hide(void)
{
    if (!s_loading) {
        return;
    }
    lv_obj_t *w = s_loading;
    s_loading = NULL;
    lv_obj_delete(w);   /* 析构自动清 dot 动画 */
}

bool ui_loading_is_open(void)
{
    return s_loading != NULL;
}
