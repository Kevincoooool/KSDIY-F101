/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * 3mf 内嵌 plate PNG 封面：FTP 后台拉取 + LVGL 异步显示（首页/相机页共用）
 */
#pragma once

#include "lvgl.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct bambu_job_cover bambu_job_cover_t;

/** 绑定已有 img / 占位 label（label 可为 NULL） */
bambu_job_cover_t *bambu_job_cover_create(lv_obj_t *img, lv_obj_t *lbl_ph);
void bambu_job_cover_destroy(bambu_job_cover_t *c);

/** 离开页面时取消在途下载，保留已显示的封面。 */
void bambu_job_cover_cancel(bambu_job_cover_t *c);
void bambu_job_cover_set_standby(bool standby);

/* Single X2D/H3C/P3C worker. A cancelled download still owns its memory until released. */
bool bambu_job_cover_reserve_video(void);
void bambu_job_cover_release_video(void);

/** 页面销毁前调用：作废在途 worker */
void bambu_job_cover_invalidate(bambu_job_cover_t *c);

void bambu_job_cover_show_placeholder(bambu_job_cover_t *c);

void bambu_job_cover_maybe_fetch(bambu_job_cover_t *c, bool job_active,
                                 const char *task_name, const char *gcode_file,
                                 int plate_idx, const char *serial, bool cloud);

#ifdef __cplusplus
}
#endif
