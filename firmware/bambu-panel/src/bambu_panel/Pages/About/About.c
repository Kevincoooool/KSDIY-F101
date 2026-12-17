/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store  : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - 关于页实现（单文件页：无 Model/View 拆分的最小示例）
 */
#include "About.h"

#include <stdio.h>

#include "App.h"   /* 整机名称、应用说明与版本 */
#include "i18n.h"
#include "page_manager.h"
#include "ui_modal.h"
#include "ui_screen.h"

static void close_release_notes(lv_event_t *event)
{
    ui_modal_close(lv_event_get_user_data(event));
}

static void build_release_notes(lv_obj_t *card, void *arg)
{
    (void)arg;
    ui_create_section_title(card, APP_NAME " v" APP_VERSION_STR);
    lv_obj_t *notes = ui_create_label_bind(card,
        "文件预览可全屏查看。\n屏幕支持自动息屏和触摸唤醒。\n开机动画按屏幕方向以原生分辨率播放。",
        UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(notes, LV_PCT(100));
    lv_label_set_long_mode(notes, LV_LABEL_LONG_WRAP);
    ui_create_btn_bind(card, "确定", LV_PCT(100), UI_BTN_H_SM, UI_BTN_FILLED,
                       close_release_notes, card);
}

static void on_release_notes(lv_event_t *event)
{
    (void)event;
    const ui_modal_builder_t notes = {.build = build_release_notes, .width = 400};
    ui_modal_open(&notes);
}

static lv_obj_t *about_page_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;

    lv_obj_t *root = ui_create_page_root(parent);
    const bool land = ui_screen_is_landscape();
    lv_obj_t *content = ui_create_content(root);
    ui_create_page_header_bind(content, "关于", "关于本机与应用", pm_back_cb);

    lv_obj_t *col_l = content;
    lv_obj_t *col_r = content;
    if (land) {
        lv_obj_t *cols = lv_obj_create(content);
        lv_obj_remove_style_all(cols);
        lv_obj_set_width(cols, LV_PCT(100));
        lv_obj_set_height(cols, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(cols, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(cols, UI_PAD_SM, 0);
        lv_obj_clear_flag(cols, LV_OBJ_FLAG_SCROLLABLE);
        col_l = lv_obj_create(cols);
        col_r = lv_obj_create(cols);
        for (lv_obj_t *c = col_l; c; c = (c == col_l) ? col_r : NULL) {
            lv_obj_remove_style_all(c);
            lv_obj_set_width(c, 0);
            lv_obj_set_flex_grow(c, 1);
            lv_obj_set_height(c, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(c, UI_PAD_SM, 0);
            lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        }
    }

    /* ── 整机与应用信息 ── */
    lv_obj_t *card = ui_create_card(land ? col_l : content);
    lv_obj_t *product_name = ui_create_section_title_bind(card, APP_PRODUCT_NAME);
    lv_obj_set_width(product_name, LV_PCT(100));

    lv_obj_t *logo_row = ui_create_row(card);
    lv_obj_t *logo = ui_create_label(logo_row, "K", land ? UI_FONT_BODY : UI_FONT_TITLE,
                                     UI_COLOR_ACCENT);
    lv_obj_set_style_text_color(logo, UI_COLOR_ACCENT, 0);
    lv_obj_t *name = ui_create_label_bind(logo_row,
                                          land ? "拓竹 LAN 面板" : APP_DESC, NULL,
                                     UI_COLOR_TEXT_SEC);
    lv_obj_set_flex_grow(name, 1);
    if (land) {
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    }

    char ver_row[96];
    snprintf(ver_row, sizeof(ver_row), "%s v%s", APP_NAME, APP_VERSION_STR);
    ui_create_label(card, ver_row, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);

    ui_create_btn_bind(card, LV_SYMBOL_LIST " 版本信息", LV_PCT(100), UI_BTN_H_SM,
                       UI_BTN_OUTLINE, on_release_notes, NULL);

    /* ── 硬件卡 ── */
    lv_obj_t *hw_card = ui_create_card(land ? col_r : content);
    ui_create_section_title_bind(hw_card, "硬件");

    lv_obj_t *chip_row = ui_create_row(hw_card);
    ui_create_label_bind(chip_row, "主控", NULL, UI_COLOR_TEXT_SEC);
    lv_obj_t *chip = ui_create_label(chip_row, "F101S3 + AIC8800D40L", UI_FONT_CAPTION, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(chip, 1);

    lv_obj_t *lcd_row = ui_create_row(hw_card);
    ui_create_label_bind(lcd_row, "屏幕", NULL, UI_COLOR_TEXT_SEC);
    char lcd_txt[48];
    if (ui_screen_is_landscape()) {
        snprintf(lcd_txt, sizeof(lcd_txt), "%dx%d RGB / %dx%d",
                 UI_PANEL_W, UI_PANEL_H,
                 (int)ui_screen_w(), (int)ui_screen_h());
    } else {
        snprintf(lcd_txt, sizeof(lcd_txt), "%dx%d RGB", UI_PANEL_W, UI_PANEL_H);
    }
    lv_obj_t *lcd = ui_create_label(lcd_row, lcd_txt, UI_FONT_CAPTION, UI_COLOR_TEXT);
    lv_obj_set_flex_grow(lcd, 1);

    if (!land) {
        lv_obj_t *audio_row = ui_create_row(hw_card);
        ui_create_label_bind(audio_row, "音频", NULL, UI_COLOR_TEXT_SEC);
        lv_obj_t *audio = ui_create_label_bind(audio_row, "ES8311 / 扬声器", UI_FONT_CAPTION,
                                          UI_COLOR_TEXT);
        lv_obj_set_flex_grow(audio, 1);

        lv_obj_t *power_row = ui_create_row(hw_card);
        ui_create_label_bind(power_row, "电源", NULL, UI_COLOR_TEXT_SEC);
        lv_obj_t *power = ui_create_label(power_row, "AXP2101 PMIC", UI_FONT_CAPTION, UI_COLOR_TEXT);
        lv_obj_set_flex_grow(power, 1);
    }

    /* ── 开源卡 ── */
    lv_obj_t *link_card = ui_create_card(content);
    ui_create_section_title_bind(link_card, "开源");
    ui_create_label_bind(link_card,
                        land ? "酷世DIY · github.com/kevincoooool/ESP32P4_KSDIY"
                             : "淘宝店铺「酷世DIY」\ngithub.com/kevincoooool/ESP32P4_KSDIY\n"
                               "Apache-2.0 License",
                    NULL, UI_COLOR_TEXT_SEC);

    return root;
}

const page_t page_about = {
    .name = "关于",
    .create = about_page_create,
    .destroy = NULL,
    .user_data = NULL,
};
