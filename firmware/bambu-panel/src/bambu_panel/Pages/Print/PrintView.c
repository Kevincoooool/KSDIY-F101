#include "PrintView.h"

#include "bambu_model.h"
#include "i18n.h"
#include "sdkconfig.h"
#include "ui_keyboard.h"
#include "ui_screen.h"

#ifndef CONFIG_APP_BAMBU_DEFAULT_NICKNAME
#define CONFIG_APP_BAMBU_DEFAULT_NICKNAME "My Printer"
#endif

static void on_pwd_eye(lv_event_t *e)
{
    lv_obj_t *ta = lv_event_get_user_data(e);
    bool hidden = lv_textarea_get_password_mode(ta);
    lv_textarea_set_password_mode(ta, !hidden);
    lv_obj_t *btn = lv_event_get_target(e);
    lv_label_set_text(lv_obj_get_child(btn, 0),
                      hidden ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_EYE_OPEN);
}

static lv_obj_t *mk_input(lv_obj_t *parent, const char *ph, bool flex_grow_in_row)
{
    lv_obj_t *ta = lv_textarea_create(parent);
    if (flex_grow_in_row) {
        lv_obj_set_flex_grow(ta, 1);
        lv_obj_set_width(ta, 0);
    } else {
        lv_obj_set_width(ta, LV_PCT(100));
    }
    lv_obj_set_height(ta, ui_land_input_h());
    tr_bind_placeholder(ta, ph);
    lv_textarea_set_one_line(ta, true);
    ui_style_textarea_field(ta);
    ui_keyboard_bind(ta);
    return ta;
}

static lv_obj_t *field_column(lv_obj_t *row, const char *caption)
{
    lv_obj_t *col = lv_obj_create(row);
    lv_obj_remove_style_all(col);
    lv_obj_set_size(col, 0, LV_SIZE_CONTENT);
    lv_obj_set_flex_grow(col, 1);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    ui_create_label_bind(col, caption, UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    return col;
}

void PrintView_Create(PrintView_t *v, lv_obj_t *parent,
                      const bambu_lan_config_t *saved,
                      lv_event_cb_t on_model_changed,
                      lv_event_cb_t on_discover,
                      lv_event_cb_t on_save,
                      lv_event_cb_t on_pause,
                      lv_event_cb_t on_resume,
                      lv_event_cb_t on_stop,
                      lv_event_cb_t on_speed, lv_event_cb_t on_control)
{
    const bool land = ui_screen_is_landscape();
    const int btn_h = land ? ui_land_btn_h_sm() : UI_BTN_H;

    bambu_model_t model = saved ? saved->model : BAMBU_MODEL_UNKNOWN;
    if (model == BAMBU_MODEL_UNKNOWN) model = BAMBU_MODEL_OTHER;

    lv_obj_t *root = ui_create_page_root(parent);
    v->root = root;
    if (land) {
        lv_obj_set_style_min_height(root, 0, 0);
    }
    lv_obj_t *content = ui_create_content(root);
    ui_create_page_header_bind(content, "局域网连接", NULL, pm_back_cb);
    if (land) {
        lv_obj_set_flex_grow(content, 1);
        lv_obj_set_style_min_height(content, 0, 0);
        lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    }

    lv_obj_t *form = content;
    lv_obj_t *land_left = NULL;
    lv_obj_t *land_right = NULL;
    if (land) {
        form = lv_obj_create(content);
        lv_obj_remove_style_all(form);
        lv_obj_set_width(form, LV_PCT(100));
        lv_obj_set_flex_grow(form, 1);
        lv_obj_set_style_min_height(form, 0, 0);
        lv_obj_set_height(form, LV_PCT(100));
        lv_obj_set_flex_flow(form, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(form, ui_land_gap(), 0);
        lv_obj_clear_flag(form, LV_OBJ_FLAG_SCROLLABLE);

        land_left = lv_obj_create(form);
        land_right = lv_obj_create(form);
        for (lv_obj_t *c = land_left; c; c = (c == land_left) ? land_right : NULL) {
            lv_obj_remove_style_all(c);
            lv_obj_set_width(c, c == land_left ? LV_PCT(38) : 0);
            if (c == land_right) lv_obj_set_flex_grow(c, 1);
            lv_obj_set_height(c, LV_PCT(100));
            lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(c, UI_PAD_SM, 0);
            lv_obj_add_flag(c, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_scrollbar_mode(c, LV_SCROLLBAR_MODE_AUTO);
            lv_obj_set_scroll_dir(c, LV_DIR_VER);
        }
        ui_land_cap_scroll_area(form, ui_land_btn_h() + UI_PAD_SM * 4);
    }

    lv_obj_t *st_parent = land ? land_left : form;
    lv_obj_t *st = ui_create_card(st_parent);
    v->lbl_status = ui_create_label_bind(st, "未连接", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(v->lbl_status, LV_PCT(100));
    lv_label_set_long_mode(v->lbl_status, LV_LABEL_LONG_WRAP);

    lv_obj_t *ctrl = ui_create_card(land ? land_left : form);
    lv_obj_t *row1 = ui_create_row(ctrl);
    v->job_row = row1;
    v->pause = ui_create_btn_bind(row1, "暂停", 0, land ? 42 : 48, UI_BTN_OUTLINE, on_pause, NULL);
    v->resume = ui_create_btn_bind(row1, "继续", 0, land ? 42 : 48, UI_BTN_OUTLINE, on_resume, NULL);
    v->stop = ui_create_btn_bind(row1, "取消", 0, land ? 42 : 48, UI_BTN_OUTLINE, on_stop, NULL);

    v->control = ui_create_btn_bind(ctrl, "设备控制", LV_PCT(100), btn_h,
                              UI_BTN_OUTLINE, on_control, NULL);

    /* Same names as the printer and Bambu Studio use for spd_lvl 1..4. */
    static const char *const speed_names[4] = {"静音", "标准", "运动", "狂暴"};
    if (land) {
        v->speed_box = lv_obj_create(ctrl);
        lv_obj_remove_style_all(v->speed_box);
        lv_obj_set_size(v->speed_box, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(v->speed_box, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(v->speed_box, 4, 0);
        lv_obj_clear_flag(v->speed_box, LV_OBJ_FLAG_SCROLLABLE);
    } else {
        v->speed_box = ui_create_card(form);
    }
    ui_create_label_bind(v->speed_box, "打印速度", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_obj_t *spd_row = ui_create_row(v->speed_box);
    if (land) {
        /* The landscape column is narrow: a 2×2 grid keeps every speed name on one line. */
        lv_obj_set_flex_flow(spd_row, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(spd_row, 4, 0);
    }
    for (int i = 1; i <= 4; i++) {
        v->speed[i - 1] = ui_create_btn_bind(spd_row, speed_names[i - 1], land ? LV_PCT(48) : 0,
                                             40, UI_BTN_SUBTLE, on_speed, (void *)(intptr_t)i);
        /* "Standard"/"Ludicrous" need the caption size to stay on one line. */
        lv_obj_set_style_pad_hor(v->speed[i - 1], 2, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(v->speed[i - 1], 0), UI_FONT_CAPTION, 0);
    }
    if (land) {
        lv_obj_t *job_btns[] = { v->pause, v->resume, v->stop };
        for (unsigned i = 0; i < 3; ++i) {
            lv_obj_set_style_pad_hor(job_btns[i], 2, 0);
            lv_obj_set_style_text_font(lv_obj_get_child(job_btns[i], 0), UI_FONT_CAPTION, 0);
        }
    }

    lv_obj_t *lan = ui_create_card(land ? land_right : form);
    v->guide = land ? ui_create_card(land_left) : lan;
    lv_obj_t *hint = ui_create_label_bind(v->guide, "请在打印机上开启仅局域网和开发者模式，再用同一局域网的 IP 和访问码连接。",
                                    UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(hint, LV_PCT(100));
    ui_create_btn_bind(lan, "扫描局域网打印机", LV_PCT(100), btn_h, UI_BTN_OUTLINE, on_discover,
                  NULL);
    ui_create_label_bind(lan, "机型", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
    v->dd_model = lv_dropdown_create(lan);
    lv_obj_set_width(v->dd_model, LV_PCT(100));
    tr_bind_options(v->dd_model, bambu_model_dropdown_text());
    ui_style_dropdown(v->dd_model);
    lv_dropdown_set_selected(v->dd_model, bambu_model_to_ui_index(model));
    if (on_model_changed) {
        lv_obj_add_event_cb(v->dd_model, on_model_changed, LV_EVENT_VALUE_CHANGED, v);
    }

    v->lbl_lan_hint = ui_create_label_bind(lan, bambu_model_lan_hint(model), UI_FONT_CAPTION,
                                      UI_COLOR_TEXT_SEC);
    lv_label_set_long_mode(v->lbl_lan_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(v->lbl_lan_hint, LV_PCT(100));

    /* Four fields in two equal rows. The previous default object height pushed
     * the access code below the fold even on the saved-printer page. */
    lv_obj_t *where = ui_create_row(lan);
    lv_obj_t *who = ui_create_row(lan);
    lv_obj_t *ip = field_column(where, "打印机 IP");
    lv_obj_t *sn = field_column(where, "序列号 SN");
    lv_obj_t *code = field_column(who, "LAN 访问码");
    lv_obj_t *name = field_column(who, "显示名称");
    v->ta_ip = mk_input(ip, "192.168.0.100", false);
    v->ta_serial = mk_input(sn, "SN", false);
    lv_obj_t *code_row = ui_create_row(code);
    lv_obj_set_style_pad_column(code_row, 4, 0);
    v->ta_code = mk_input(code_row, "8 位访问码", true);
    lv_textarea_set_password_mode(v->ta_code, true);
    ui_create_btn(code_row, LV_SYMBOL_EYE_OPEN, land ? 40 : 46, land ? 40 : 46,
                  UI_BTN_OUTLINE, on_pwd_eye, v->ta_code);
    v->ta_name = mk_input(name, CONFIG_APP_BAMBU_DEFAULT_NICKNAME, false);
    lv_obj_set_style_text_font(v->ta_serial, UI_FONT_CAPTION, 0);
    lv_obj_set_style_min_height(v->ta_serial, land ? 40 : 44, 0);

    lv_obj_t *footer = ui_create_page_footer(root);
    v->connect = ui_create_btn_bind(footer, "保存并连接", LV_PCT(100), ui_land_btn_h(), UI_BTN_FILLED, on_save,
                  NULL);

    if (saved) {
        if (saved->printer_ip[0]) {
            lv_textarea_set_text(v->ta_ip, saved->printer_ip);
        }
        if (saved->serial[0]) {
            lv_textarea_set_text(v->ta_serial, saved->serial);
        }
        if (saved->access_code[0]) {
            lv_textarea_set_text(v->ta_code, saved->access_code);
        }
        if (saved->nickname[0]) {
            lv_textarea_set_text(v->ta_name, saved->nickname);
        }
    }
}
