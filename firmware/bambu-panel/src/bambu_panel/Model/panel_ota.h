#pragma once
#include <stdbool.h>
typedef enum {
    OT_IDLE, OT_CHECK, OT_CURRENT, OT_AVAILABLE, OT_DOWNLOAD, OT_VERIFY, OT_RESTART,
    OT_LAYOUT, OT_WIFI, OT_TIME, OT_NETWORK, OT_INVALID, OT_FLASH, OT_ENV, OT_MEMORY
} ota_step_t;
typedef struct {
    ota_step_t step;
    unsigned percent;
    char version[24], notes[328];
} ota_view_t;
void panel_ota_snapshot(ota_view_t *out);
void panel_ota_start(bool install);
