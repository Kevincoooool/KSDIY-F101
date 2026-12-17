#pragma once

#include "lvgl.h"

void bambu_scroll_bind(lv_obj_t *view, lv_color_t background);
void bambu_scroll_resume(lv_obj_t *root);
void bambu_scroll_pause(lv_obj_t *root);
void bambu_scroll_begin_tab_switch(void);
void bambu_scroll_end_tab_switch(lv_display_t *display);
void bambu_scroll_set_reuse(bool enabled);
bool bambu_scroll_is_active(void);
