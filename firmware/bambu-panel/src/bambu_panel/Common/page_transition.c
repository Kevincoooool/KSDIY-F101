/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 */

#include "page_transition.h"

#include "esp_log.h"
#include "src/misc/lv_timer_private.h"

enum {
    FRAME_MS = 16,
    TAB_MS = 100,
    PAGE_MS = 130,
    TAB_SHIFT_PX = 14,
    PAGE_SHIFT_PX = 24,
    VERTICAL_SHIFT_PX = 18,
};

typedef enum { MOTION_X, MOTION_Y, MOTION_FADE } motion_t;

static lv_obj_t *s_shield;
static bool s_busy;
static bool s_enabled = true;

static struct {
    pm_trans_ctx_t ctx;
    motion_t motion;
    int32_t end;
    int32_t last;
    lv_timer_t *animation_timer;
    lv_timer_t *refresh_timer;
    uint32_t animation_period;
    uint32_t refresh_period;
} s_run;

static void transition_step(void *var, int32_t value)
{
    if (value == s_run.last) return;
    s_run.last = value;
    lv_obj_t *obj = var;
    switch (s_run.motion) {
    case MOTION_X: lv_obj_set_style_translate_x(obj, value, 0); break;
    case MOTION_Y: lv_obj_set_style_translate_y(obj, value, 0); break;
    case MOTION_FADE: lv_obj_set_style_opa(obj, (lv_opa_t)value, 0); break;
    }
}

/* Use a faster cadence only while the page is moving. */
static uint32_t accelerate(lv_timer_t *timer)
{
    if (!timer) return 0;
    uint32_t period = timer->period;
    if (period > FRAME_MS) lv_timer_set_period(timer, FRAME_MS);
    return period;
}

static void restore_cadence(void)
{
    if (s_run.animation_period > FRAME_MS)
        lv_timer_set_period(s_run.animation_timer, s_run.animation_period);
    if (s_run.refresh_period > FRAME_MS)
        lv_timer_set_period(s_run.refresh_timer, s_run.refresh_period);
    s_run.animation_period = 0;
    s_run.refresh_period = 0;
}

static void trans_finish(void)
{
    if (!s_busy) return;
    pm_trans_ctx_t ctx = s_run.ctx;
    lv_anim_delete(ctx.to, transition_step);
    if (lv_obj_is_valid(ctx.to)) transition_step(ctx.to, s_run.end);
    if (s_shield && lv_obj_is_valid(s_shield)) lv_obj_add_flag(s_shield, LV_OBJ_FLAG_HIDDEN);
    restore_cadence();
    if (s_run.refresh_timer) lv_timer_ready(s_run.refresh_timer);
    s_busy = false;
    s_run.ctx = (pm_trans_ctx_t){0};
    if (ctx.on_done) ctx.on_done(ctx.ctx);
}

static void transition_completed(lv_anim_t *anim)
{
    (void)anim;
    trans_finish();
}

static void detach_shell(void)
{
    if (s_busy) {
        lv_anim_delete(s_run.ctx.to, transition_step);
        restore_cadence();
    }
    s_run.ctx = (pm_trans_ctx_t){0};
    s_busy = false;
    s_shield = NULL;
}

void pm_trans_init(lv_obj_t *shield_parent)
{
    detach_shell();
    if (!shield_parent) return;
    s_shield = lv_obj_create(shield_parent);
    lv_obj_remove_style_all(s_shield);
    lv_obj_set_size(s_shield, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_shield, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN |
                             LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_clear_flag(s_shield, LV_OBJ_FLAG_SCROLLABLE);
}

void pm_trans_detach_shell(void)
{
    detach_shell();
}

bool pm_trans_busy(void)
{
    return s_busy;
}

void pm_trans_set_enabled(bool on)
{
    s_enabled = on;
    if (!on) trans_finish();
}

bool pm_trans_is_enabled(void)
{
    return s_enabled;
}

void pm_trans_finish_now(void)
{
    trans_finish();
}

bool pm_trans_run(const pm_trans_ctx_t *ctx)
{
    if (!ctx || !ctx->to) {
        ESP_LOGE("pm_trans", "invalid ctx");
        return false;
    }
    if (s_busy) return false;
    if (ctx->type == PM_TRANS_NONE || !s_enabled) {
        if (ctx->on_done) ctx->on_done(ctx->ctx);
        return true;
    }

    const bool tab = ctx->dir == PM_DIR_TAB_NEXT || ctx->dir == PM_DIR_TAB_PREV;
    const int32_t direction = ctx->dir == PM_DIR_POP || ctx->dir == PM_DIR_TAB_PREV ? -1 : 1;
    int32_t start;
    s_run.ctx = *ctx;
    if (ctx->type == PM_TRANS_FADE) {
        s_run.motion = MOTION_FADE;
        s_run.end = lv_obj_get_style_opa(ctx->to, LV_PART_MAIN);
        start = LV_OPA_TRANSP;
    } else if (ctx->type == PM_TRANS_SLIDE_UP) {
        s_run.motion = MOTION_Y;
        s_run.end = lv_obj_get_style_translate_y(ctx->to, LV_PART_MAIN);
        start = s_run.end + direction * VERTICAL_SHIFT_PX;
    } else {
        s_run.motion = MOTION_X;
        s_run.end = lv_obj_get_style_translate_x(ctx->to, LV_PART_MAIN);
        start = s_run.end + direction * (tab ? TAB_SHIFT_PX : PAGE_SHIFT_PX);
    }

    /* The old page stays still beneath the new one. A full-page opacity
     * change would force LVGL to composite the entire content area. */
    lv_obj_move_to_index(ctx->to, -1);
    if (s_shield && lv_obj_is_valid(s_shield)) {
        lv_obj_move_to_index(s_shield, -1);
        lv_obj_clear_flag(s_shield, LV_OBJ_FLAG_HIDDEN);
    }
    s_busy = true;
    s_run.last = s_run.end;
    transition_step(ctx->to, start);
    s_run.animation_timer = lv_anim_get_timer();
    s_run.refresh_timer = lv_display_get_refr_timer(lv_obj_get_display(ctx->to));
    s_run.animation_period = accelerate(s_run.animation_timer);
    s_run.refresh_period = accelerate(s_run.refresh_timer);
    if (s_run.refresh_timer) lv_timer_ready(s_run.refresh_timer);

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, ctx->to);
    lv_anim_set_exec_cb(&anim, transition_step);
    lv_anim_set_values(&anim, start, s_run.end);
    lv_anim_set_duration(&anim, ctx->duration ? ctx->duration : (tab ? TAB_MS : PAGE_MS));
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&anim, transition_completed);
    if (!lv_anim_start(&anim)) trans_finish();
    return true;
}
