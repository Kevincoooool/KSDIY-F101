/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store  : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - 输入法键盘（覆盖层）实现
 *
 * 键盘挂载在 lv_layer_top()，只创建一次，之后显示/隐藏复用：
 * 每次新建会重排按键矩阵、重新栅格化按键字形，弹出时整页卡顿。
 * 弹出不做滑入动画，只在输入框被挡住时无动画滚动一次，整屏只重绘一帧。
 * 收起采用延迟一帧判定，避免「焦点从输入框 A 切到 B」时误关键盘。
 */
#include "ui_keyboard.h"

#include <stdbool.h>

/* ──────────────────── 内部状态 ──────────────────── */

static lv_obj_t *s_kb = NULL;   /* 键盘本体（隐藏时保留） */
static lv_obj_t *s_ta = NULL;   /* 当前绑定的输入框 */
static int s_kb_theme = -1;     /* 创建键盘时的主题，主题切换后重建 */

static bool kb_visible(void)
{
    return s_kb && !lv_obj_has_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

/* ──────────────────── 收起判定 ──────────────────── */

static void hide_deferred_cb(void *arg)
{
    (void)arg;
    if (!kb_visible()) return;
    /* 绑定输入框仍持有焦点（焦点刚切换过来）：保持键盘 */
    if (s_ta && lv_obj_has_state(s_ta, LV_STATE_FOCUSED)) return;
    ui_keyboard_hide();
}

/* ──────────────────── 键盘事件 ──────────────────── */

static void kb_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_CANCEL || code == LV_EVENT_READY) {
        ui_keyboard_hide();
    } else if (code == LV_EVENT_DELETE) {
        /* 顶层图层被整体清理（重建外壳）时随之失效 */
        s_kb = NULL;
        s_ta = NULL;
    }
}

static void ta_focus_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *ta = lv_event_get_target(e);

    if (code == LV_EVENT_FOCUSED) {
        ui_keyboard_attach(ta);
    } else if (code == LV_EVENT_DEFOCUSED && s_ta == ta) {
        /* 焦点可能正切换到另一输入框，延迟一帧再决定是否收起 */
        lv_async_call(hide_deferred_cb, NULL);
    }
}

static void unpan(void);

/* 输入框随页面删除：键盘不能继续指向它 */
static void ta_delete_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_ta) return;
    s_ta = NULL;
    unpan();
    if (s_kb) {
        lv_keyboard_set_textarea(s_kb, NULL);
        lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
    }
}

static void watch_delete(lv_obj_t *ta)
{
    for (uint32_t i = 0; i < lv_obj_get_event_count(ta); ++i) {
        if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(ta, i)) == ta_delete_cb) return;
    }
    lv_obj_add_event_cb(ta, ta_delete_cb, LV_EVENT_DELETE, NULL);
}

/* ──────────────────── 键盘创建 ──────────────────── */

static void kb_create(void)
{
    if (s_kb && s_kb_theme == (int)ui_theme_get_mode()) return;
    if (s_kb) lv_obj_delete(s_kb); /* 主题已切换：按新配色重建 */
    s_kb_theme = (int)ui_theme_get_mode();

    s_kb = lv_keyboard_create(lv_layer_top());
    /* 横屏 480 px 高：键盘占 45%，给页面和输入框留出空间（与应用框架一致） */
    const bool compact = UI_SCREEN_W > UI_SCREEN_H;
    lv_obj_set_size(s_kb, UI_SCREEN_W, compact ? UI_SCREEN_H * 45 / 100 : UI_KB_H);
    lv_obj_align(s_kb, LV_ALIGN_BOTTOM_MID, 0, 0);

    /* 暗色工业风样式 */
    lv_obj_set_style_bg_color(s_kb, UI_COLOR_BG_BAR, 0);
    lv_obj_set_style_bg_opa(s_kb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_kb, 1, 0);
    lv_obj_set_style_border_color(s_kb, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_side(s_kb, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_radius(s_kb, 0, 0);
    lv_obj_set_style_pad_all(s_kb, 6, 0);
    lv_obj_set_style_pad_row(s_kb, 6, 0);
    lv_obj_set_style_pad_column(s_kb, 5, 0);

    /* 按键样式：加高加大，便于触控 */
    const bool light = ui_theme_get_mode() == UI_THEME_LIGHT;
    lv_obj_set_style_bg_color(s_kb, light ? UI_COLOR_BG : UI_COLOR_CARD, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(s_kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_text_color(s_kb, UI_COLOR_TEXT, LV_PART_ITEMS);
    lv_obj_set_style_border_width(s_kb, light ? 1 : 0, LV_PART_ITEMS);
    if (light) lv_obj_set_style_border_color(s_kb, UI_COLOR_BORDER, LV_PART_ITEMS);
    lv_obj_set_style_radius(s_kb, 8, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(s_kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_min_height(s_kb, UI_KB_KEY_H, LV_PART_ITEMS);
    lv_obj_set_style_pad_ver(s_kb, 4, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(s_kb, UI_COLOR_CARD_HI, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(s_kb, UI_COLOR_PRIMARY, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(s_kb, ui_on_fill(UI_COLOR_PRIMARY), LV_PART_ITEMS | LV_STATE_CHECKED);

    /* 按键字号 28px FreeType；符号走 montserrat fallback */
    const lv_font_t *font = compact ? UI_FONT_TITLE : UI_FONT_KB;
    lv_obj_set_style_text_font(s_kb, font, LV_PART_ITEMS);
    lv_obj_set_style_text_font(s_kb, font, 0);

    lv_obj_add_event_cb(s_kb, kb_event_cb, LV_EVENT_ALL, NULL);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

/* ──────────────────── 输入框始终可见 ────────────────────
 * 先无动画滚动可滚动的父容器；滚动余量不够（页面底部、弹窗）时，
 * 把输入框所在的顶层对象整体上移（translate），收起键盘时复原。 */

static lv_obj_t *s_pan = NULL;  /* 被整体上移的顶层对象 */

static void pan_delete_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) == s_pan) s_pan = NULL;
}

static void unpan(void)
{
    if (!s_pan) return;
    lv_obj_remove_event_cb(s_pan, pan_delete_cb);
    lv_obj_remove_local_style_prop(s_pan, LV_STYLE_TRANSLATE_Y, LV_PART_MAIN);
    s_pan = NULL;
}

/* 屏幕或顶层图层的直接子对象：页面根或弹窗根 */
static lv_obj_t *pan_root(lv_obj_t *obj)
{
    while (lv_obj_get_parent(obj) && lv_obj_get_parent(lv_obj_get_parent(obj))) obj = lv_obj_get_parent(obj);
    return lv_obj_get_parent(obj) ? obj : NULL;
}

static void reveal_above_keyboard(lv_obj_t *ta)
{
    unpan();
    lv_obj_update_layout(lv_obj_get_screen(ta));
    lv_obj_update_layout(s_kb);
    lv_area_t kb, box;
    lv_obj_get_coords(s_kb, &kb);
    lv_obj_get_coords(ta, &box);
    const int32_t gap = 8;
    int32_t hidden = box.y2 + gap - kb.y1;
    for (lv_obj_t *p = lv_obj_get_parent(ta); p && hidden > 0; p = lv_obj_get_parent(p)) {
        if (!lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE)) continue;
        int32_t step = LV_MIN(hidden, lv_obj_get_scroll_bottom(p));
        if (step <= 0) continue;
        lv_obj_scroll_by(p, 0, -step, LV_ANIM_OFF);
        hidden -= step;
    }
    if (hidden <= 0) return;
    lv_obj_t *root = pan_root(ta);
    if (!root || root == s_kb) return;
    lv_obj_get_coords(ta, &box);
    /* 输入框比可视区还高时，优先露出顶部（光标所在的首行） */
    int32_t shift = LV_MIN(box.y2 + gap - kb.y1, box.y1 - gap);
    if (shift <= 0) return;
    lv_obj_set_style_translate_y(root, -shift, LV_PART_MAIN);
    lv_obj_add_event_cb(root, pan_delete_cb, LV_EVENT_DELETE, NULL);
    s_pan = root;
}

/* ──────────────────── 公开接口 ──────────────────── */

void ui_keyboard_bind(lv_obj_t *ta)
{
    if (!ta) return;
    /* LVGL 9 点击聚焦需要显式标志（textarea 构造只加 SCROLL_ON_FOCUS），
     * 否则指针点击不产生 LV_EVENT_FOCUSED，键盘永远不触发。 */
    lv_obj_add_flag(ta, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    /* 聚焦时 LVGL 默认带动画滚动到输入框；由键盘按实际遮挡一次滚动 */
    lv_obj_remove_flag(ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_add_event_cb(ta, ta_focus_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(ta, ta_focus_cb, LV_EVENT_DEFOCUSED, NULL);
}

void ui_keyboard_attach(lv_obj_t *ta)
{
    if (!ta) return;

    kb_create();
    if (!s_kb) return;

    watch_delete(ta);
    lv_obj_remove_flag(ta, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    s_ta = ta;
    if (lv_keyboard_get_textarea(s_kb) != ta) lv_keyboard_set_textarea(s_kb, ta);

    /* 密码框保持默认全键盘（WiFi 密码含混合字符），
     * 布局可用键盘自带的切换按钮（LV_SYMBOL_KEYBOARD）变换。 */
    if (lv_obj_has_flag(s_kb, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_kb);
    }
    reveal_above_keyboard(ta);
}

void ui_keyboard_detach(lv_obj_t *ta)
{
    if (!kb_visible() || !s_ta || s_ta != ta) return;
    lv_async_call(hide_deferred_cb, NULL);
}

void ui_keyboard_hide(void)
{
    s_ta = NULL;
    unpan();
    if (!s_kb) return;
    /* 解绑会清掉输入框的焦点态，光标随之停止闪烁 */
    lv_keyboard_set_textarea(s_kb, NULL);
    lv_obj_add_flag(s_kb, LV_OBJ_FLAG_HIDDEN);
}

bool ui_keyboard_active(void)
{
    return kb_visible();
}
