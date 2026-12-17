/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - 页面转场引擎
 *
 * 默认转场只移动新页。旧页留在底层，Tab 短移，进退方向相反。
 * 预览页可用 PM_TRANS_NONE 立即完成。输入挡板在过渡结束时移除。
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 转场方向（引擎据此决定动画几何，页面不关心） */
typedef enum {
    PM_DIR_PUSH = 0,     /* 进入下一层：新页从右侧短移 */
    PM_DIR_POP,          /* 返回上一层：与 PUSH 严格镜像 */
    PM_DIR_TAB_NEXT,     /* Tab 右切：短距滑入 */
    PM_DIR_TAB_PREV,     /* Tab 左切：镜像 */
} pm_dir_t;

/* 转场类型（page_t.transition 引用；PUSH/POP 方向由 dir 决定） */
typedef enum {
    PM_TRANS_SLIDE = 0,  /* 默认：不透明短移 */
    PM_TRANS_FADE,       /* 新页淡入（显式选择）*/
    PM_TRANS_NONE,       /* 无动画（仍走完成回调，生命周期不变）*/
    PM_TRANS_SLIDE_UP,   /* 垂直短移（进入与返回方向相反） */
} pm_transition_t;

/* 全局动画时长（毫秒）——业务代码禁止自写毫秒，见 DESIGN §6 */
#define PM_T_DUR_FAST    140     /* Tab / 轻量切换 */
#define PM_T_DUR_NORMAL  220     /* push / pop 默认 */
#define PM_T_DUR_SLOW    280     /* Modal / 首屏 */

typedef struct {
    lv_obj_t *from;              /* 旧页；NULL = 无旧页（首屏进场） */
    lv_obj_t *to;                /* 新页；必须非 NULL */
    pm_dir_t dir;
    pm_transition_t type;
    uint16_t duration;           /* 0 = 按导航方向取默认短时长 */
    void (*on_done)(void *ctx);  /* 完成回调（含无动画路径，只触发一次） */
    void *ctx;
} pm_trans_ctx_t;

/** 初始化（shield_parent = 页面容器，挡板常驻其内，转场期间可见） */
void pm_trans_init(lv_obj_t *shield_parent);

/** 外壳即将删除时调用：丢弃挡板/在途转场状态，不触发 on_done（对象已随 shell 销毁） */
void pm_trans_detach_shell(void);

/** 启动一次转场；引擎忙（上次未完）返回 false，调用方应放弃本次请求 */
bool pm_trans_run(const pm_trans_ctx_t *ctx);

/** 转场进行中？ */
bool pm_trans_busy(void);

/** 瞬间完成当前转场（跳到终态并触发 on_done）；空闲时安全空操作 */
void pm_trans_finish_now(void);

/** 全局动画开关（false = 所有转场瞬时完成，生命周期/回调顺序不变） */
void pm_trans_set_enabled(bool on);
bool pm_trans_is_enabled(void);

#ifdef __cplusplus
}
#endif
