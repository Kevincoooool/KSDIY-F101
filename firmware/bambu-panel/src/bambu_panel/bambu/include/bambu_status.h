#pragma once

/*
 * Bambu MQTT reports are incremental patches: a missing field means
 * "unchanged", not zero.  This transport-neutral state object keeps the merge
 * rule in one place so the Windows/OpenSSL client and a future ESP-IDF MQTT
 * port can share the same printer semantics.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BAMBU_JOB_NAME_CAP 176

typedef enum {
    BAMBU_PRINT_UNKNOWN = 0,
    BAMBU_PRINT_IDLE,
    BAMBU_PRINT_RUNNING,
    BAMBU_PRINT_PAUSED,
    BAMBU_PRINT_PREPARE,
    BAMBU_PRINT_FINISHED,
    BAMBU_PRINT_FAILED,
} bambu_print_state_t;

#define BAMBU_AMS_UNITS 4
#define BAMBU_AMS_TRAYS (BAMBU_AMS_UNITS * 4)

typedef struct {
    bool present;
    int unit_id,slot_id;
    int remain_percent; /* -1 means printer did not report an estimate */
    char color_hex[9];   /* RRGGBBAA 或空 */
    char type[16];       /* PLA / PETG … */
    char tray_id[4];
} bambu_ams_tray_t;

/* Standard AMS uses unit*4+slot. HT uses 128..135, external spools
 * use 254/255. Empty/unload is distinct from a missing report. */
enum { BAMBU_SLOT_UNKNOWN = -1, BAMBU_SLOT_EMPTY = -2 };
typedef struct {
    int16_t now, target, stat;
} bambu_extruder_report_t;

typedef struct {
    int16_t legacy_now, legacy_target, legacy_stat;
    bambu_extruder_report_t tool[2];
    uint32_t tool_state;
    bool have_state, stage_change;
    uint8_t tools_seen;
    int16_t targets[16];
    uint8_t target_count, substep;
    bool multi;
    uint8_t sequence[20], count;
    char ext_color[2][9];
    char ht_color[8][9];
    char ext_type[2][12],ht_type[8][12];
} bambu_filament_report_t;

typedef struct {
    bool busy;
    uint8_t step, index, total;
    int16_t now, target;
    char color[2][9];
} bambu_filament_view_t;

enum { BB_CAM_UNKNOWN, BB_CAM_READY, BB_CAM_RELEASED, BB_CAM_ABSENT };
typedef struct {
    uint8_t ready, count, ids[8], current;
    bool have_current;
} bb_liveview_t;

int bb_next_camera(const bb_liveview_t *cam);
const char *bb_camera_wait(const bb_liveview_t *cam);

/* 0/1 are installed tools, 0x10..0x17 are rack positions.
 * The rack is independent of the two physical extruders. */
#define BB_NOZZLES 10
typedef struct {
    int16_t slot;
    uint16_t temp, target, diameter_um;
    uint8_t rgb[3];
    bool seen, has_temp, has_color;
} bb_nozzle_t;

typedef struct {
    uint32_t exist;
    bool have_exist;
    bb_nozzle_t items[BB_NOZZLES];
} bb_nozzles_t;

typedef struct {
    bb_liveview_t camera;
    bb_nozzles_t nozzles;
    bool has_data;
    bambu_print_state_t state;
    float nozzle_temp;
    float nozzle_target;
    float bed_temp;
    float bed_target;
    float chamber_temp;
    int progress_percent;
    int remaining_minutes;
    int layer_current;
    int layer_total;
    char task_name[BAMBU_JOB_NAME_CAP];
    char gcode_file[BAMBU_JOB_NAME_CAP];  /* 当前任务 gcode_file 原文（/data/… 为 ramdisk 不可达，候选回退 subtask） */
    int plate_idx;        /* 当前盘号：0 未知，否则 1..N（封面 = Metadata/plate_N.png） */
    int speed_level;       /* spd_lvl 1..4 */
    int speed_mag;         /* 百分比倍率 */
    int wifi_signal;       /* dBm 或设备原始值 */
    int cooling_fan_pct;
    int heatbreak_fan_pct;
    int big_fan1_pct;
    int big_fan2_pct;
    uint32_t print_error;
    bool mqtt_verify_failed;
    int hms_count;
    char hms_summary[80];  /* 首条 HMS 或条数摘要 */
    bool chamber_light_on;
    bool work_light_on;
    bambu_ams_tray_t ams_trays[BAMBU_AMS_TRAYS];
    int ams_tray_count;
    bool ams_installed;
    int ams_active_tray;
    bambu_filament_report_t filament;
    char fw_version[32];
    char fw_machine[32];
    /** print.fun 十六进制能力串（report 合并）；对齐 Bambu Studio DevUtil::get_flag_bits */
    char fun_hex[48];
    bool cap_mqtt_homing;     /* fun bit 32 → back_to_center */
    bool cap_mqtt_axis;       /* fun bit 38 → xyz_ctrl */
    bool cap_mqtt_bed_temp;   /* fun bit 39 → set_bed_temp */
} bambu_status_t;

bool bb_nozzle_line(const bambu_status_t *s, unsigned index, char *line, size_t size,
                    uint32_t *color);
void bambu_filament_reset(bambu_status_t *s);
void bambu_filament_view(const bambu_status_t *s, bambu_filament_view_t *view);
struct cJSON;
bool bambu_merge_filament(bambu_status_t *s, struct cJSON *print);
void bambu_status_reset(bambu_status_t *status);
bool bambu_status_apply_json(bambu_status_t *status,
                             const char *json, size_t json_len);
/** 从完整 report JSON 合并 print 扩展字段与 info.get_version（可与 stream 结果叠加） */
bool bambu_status_apply_report_json(bambu_status_t *status,
                                    const char *json, size_t json_len);

#ifdef __cplusplus
}
#endif
