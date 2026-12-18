#pragma once

#include "bambu_camera.h"
#include "lvgl.h"

/* The active page owns the single JPEG decoder and the displayed buffer. */
void bambu_preview_open(lv_obj_t *image, const bambu_lan_config_t *config);
/* Same image, fed by Bambuddy snapshots (remote mode); interval_ms paces the refetch.
 * bambu_preview_update() then reports STREAMING with a frame, plus a message when it is stale. */
bool bambu_preview_stalled(lv_obj_t *image, int target);
void bambu_preview_open_target(lv_obj_t *image, unsigned interval_ms, int target);
void bambu_preview_open_remote(lv_obj_t *image, unsigned interval_ms);
/* LVGL context: release the camera while the display sleeps. */
void bambu_preview_set_standby(bool standby);
bool bambu_preview_holds_p2s(lv_obj_t *image);
bool bambu_preview_matches(lv_obj_t *image, const bambu_lan_config_t *config);
void bambu_preview_close(lv_obj_t *image);
/* Release an unbound preview before starting a memory-intensive operation. */
void bambu_preview_release_idle(void);
/* LVGL context. The caller owns the copy of the latest successfully displayed JPEG. */
esp_err_t bambu_preview_copy_displayed_jpeg(lv_obj_t *image, uint8_t **jpeg,
                                            size_t *length, uint32_t *sequence);
bool bambu_preview_update(lv_obj_t *image, bambu_cam_state_t *state,
                          char *message, size_t message_size);
