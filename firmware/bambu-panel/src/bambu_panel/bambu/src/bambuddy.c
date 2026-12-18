/* Bambuddy REST client: one worker owns REST requests; the UI reads snapshots. */
#include "bambuddy.h"
#include "bambu_model.h"
#include "bambu_cJSON.h"
#include "bambu_https.h"
#include "bambu_camera.h"
#include "esp_log.h"
#include "HAL_WiFi.h"
#include "ksdiy_power_key.h"
#include "nvs.h"
#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define TAG "bambuddy"
#define NVS_NS "bambuddy"
#define NVS_KEY "cfg"
#define POLL_MS 4000
#define QUEUE_POLL_MS 15000
#define TIMEOUT_MS 8000
#define CAMERA_TIMEOUT_MS 18000            /* Bambuddy itself waits up to 15 s for the printer */
#define CAMERA_LEASE_MS 6000               /* a page that stops asking stops the fetches */
#define CAMERA_STALE_MS 30000              /* wall thumbnails */
#define PREVIEW_STALE_MS 8000
#define TOKEN_LIFE_MS (50 * 60 * 1000)     /* camera stream tokens live 60 min */
#define TOKEN_MAX 64
#define FLEET_POLL_MS 5000                 /* each printer of the wall, at least */
#define FLEET_SPACING_MS 600               /* ...and no more than one read per 0.6 s */
#define TILE_INTERVAL_MS 8000              /* one tile's refresh */
#define TILE_SPACING_MS 1500               /* gap between two tile snapshots */

typedef struct {
    uint32_t version;
    char url[BAMBUDDY_URL_MAX];
    char key[BAMBUDDY_KEY_MAX];
    int printer_id;
} stored_t;

typedef enum {
    CMD_CONFIGURE, CMD_FORGET, CMD_SELECT, CMD_PAUSE, CMD_RESUME, CMD_STOP, CMD_LIGHT, CMD_SPEED,
    CMD_CLEAR_PLATE, CMD_LIST, CMD_INSPECT, CMD_PRINT, CMD_CANCEL, CMD_REFRESH,
} kind_t;

typedef struct {
    kind_t kind;
    int value;
    bambuddy_print_t job;
    char url[BAMBUDDY_URL_MAX];
    char key[BAMBUDDY_KEY_MAX];
} command_t;

static SemaphoreHandle_t lock;
static QueueHandle_t commands;
static stored_t cfg;                       /* worker-owned copy of the credentials */
static bambuddy_view_t view;
static bambuddy_printer_t printers[BAMBUDDY_PRINTER_MAX];
static bambuddy_file_t files[BAMBUDDY_FILE_MAX];
static unsigned file_count;
static bambuddy_source_t file_source;
static bool files_loading;
static bambuddy_queue_item_t queue_items[BAMBUDDY_QUEUE_MAX];
static unsigned queue_count;
static int detail_id = -1, detail_plates;
static uint8_t *detail_png;
static size_t detail_png_len;
static bool detail_loading;

static struct {
    int target; /* negative selects the ordinary Bambuddy view */
    unsigned interval_ms;      /* 0 = nobody watching */
    TickType_t lease;          /* last bambuddy_camera_watch() */
    uint8_t *jpeg;
    size_t len, capacity;
    uint32_t seq, generation;
    bool running, renew;
    unsigned failures;
    bambuddy_cam_t state;
    char message[64];
} cam;
/* Worker-only camera bookkeeping. */
static char cam_token[TOKEN_MAX];
static bool cam_tokenless;                 /* Bambuddy without the token endpoint */
static TickType_t cam_token_at, cam_done_at, cam_frame_at;

/* Wall: shared under the lock, except fleet_polled (worker-only, same order as fleet). */
static bambuddy_fleet_printer_t fleet[BAMBUDDY_PRINTER_MAX];
static TickType_t fleet_status_at[BAMBUDDY_PRINTER_MAX];
static TickType_t fleet_polled[BAMBUDDY_PRINTER_MAX];
static unsigned fleet_count, fleet_revision;
static TickType_t fleet_lease;

static struct {
    int id;                    /* -1 = free slot */
    uint8_t *jpeg;             /* newest frame not yet taken by the page */
    size_t len;
    uint32_t seq;
    bambuddy_cam_t state;
    char message[64];
    TickType_t done_at, frame_at;
} tiles[BAMBUDDY_TILE_MAX];
static TickType_t tiles_lease, tiles_last_fetch;

static void wipe(void *ptr, size_t len)
{
    volatile unsigned char *p = ptr;
    while (len--) *p++ = 0;
}

static void locked(void) { xSemaphoreTake(lock, portMAX_DELAY); }
static void unlocked(void) { xSemaphoreGive(lock); }

static void camera_reset_locked(void)
{
    cam.generation++;
    cam.failures = 0;
    free(cam.jpeg);
    cam.jpeg = NULL;
    cam.capacity = cam.len = 0;
    cam.message[0] = 0;
    cam.state = cam.interval_ms ? BAMBUDDY_CAM_LOADING : BAMBUDDY_CAM_IDLE;
    cam_frame_at = 0;
}

/* ── pure JSON mapping ─────────────────────────────────────────────── */

bambu_print_state_t bambuddy_state_from_text(const char *s)
{
    if (!s) return BAMBU_PRINT_UNKNOWN;
    if (!strcasecmp(s, "IDLE")) return BAMBU_PRINT_IDLE;
    if (!strcasecmp(s, "RUNNING")) return BAMBU_PRINT_RUNNING;
    if (!strcasecmp(s, "PAUSE") || !strcasecmp(s, "PAUSED")) return BAMBU_PRINT_PAUSED;
    if (!strcasecmp(s, "PREPARE") || !strcasecmp(s, "SLICING")) return BAMBU_PRINT_PREPARE;
    if (!strcasecmp(s, "FINISH") || !strcasecmp(s, "FINISHED")) return BAMBU_PRINT_FINISHED;
    if (!strcasecmp(s, "FAILED")) return BAMBU_PRINT_FAILED;
    return BAMBU_PRINT_UNKNOWN;
}

static const cJSON *item(const cJSON *o, const char *key) { return cJSON_GetObjectItemCaseSensitive(o, key); }

static double number(const cJSON *o, const char *key, double fallback)
{
    const cJSON *v = item(o, key);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring[0]) return atof(v->valuestring);   /* "-52dBm" → -52 */
    return fallback;
}

static void text(const cJSON *o, const char *key, char *out, size_t cap)
{
    const cJSON *v = item(o, key);
    if (cJSON_IsString(v) && v->valuestring) snprintf(out, cap, "%s", v->valuestring);
}

static bool flag(const cJSON *o, const char *key, bool fallback)
{
    const cJSON *v = item(o, key);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : fallback;
}

/* GET /api/v1/printers/{id}/status → the panel's printer model (same struct as LAN MQTT). */
bool bambuddy_parse_status(const char *json, bambu_status_t *p, bool *connected, bool *plate_clear)
{
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!cJSON_IsObject(root)) { cJSON_Delete(root); return false; }
    bambu_status_reset(p);
    p->has_data = true;
    if (connected) *connected = flag(root, "connected", false);
    if (plate_clear) *plate_clear = flag(root, "awaiting_plate_clear", false);
    const cJSON *state = item(root, "state");
    p->state = bambuddy_state_from_text(cJSON_IsString(state) ? state->valuestring : NULL);
    const double progress = number(root, "progress", -1);
    p->progress_percent = progress < 0 ? -1 : (int)(progress + 0.5);   /* absent stays unknown */
    if (p->progress_percent > 100) p->progress_percent = 100;
    p->remaining_minutes = (int)number(root, "remaining_time", -1);
    p->layer_current = (int)number(root, "layer_num", -1);
    p->layer_total = (int)number(root, "total_layers", -1);
    text(root, "subtask_name", p->task_name, sizeof(p->task_name));
    text(root, "current_print", p->task_name, sizeof(p->task_name));   /* the human name wins */
    text(root, "gcode_file", p->gcode_file, sizeof(p->gcode_file));
    p->plate_idx = (int)number(root, "current_plate_id", 0);
    const cJSON *t = item(root, "temperatures");
    if (cJSON_IsObject(t)) {
        p->nozzle_temp = (float)number(t, "nozzle", p->nozzle_temp);
        p->nozzle_target = (float)number(t, "nozzle_target", p->nozzle_target);
        p->bed_temp = (float)number(t, "bed", p->bed_temp);
        p->bed_target = (float)number(t, "bed_target", p->bed_target);
        p->chamber_temp = (float)number(t, "chamber", p->chamber_temp);
    }
    p->speed_level = (int)number(root, "speed_level", 0);
    p->wifi_signal = (int)number(root, "wifi_signal", 0);
    p->cooling_fan_pct = (int)number(root, "cooling_fan_speed", 0);
    p->heatbreak_fan_pct = (int)number(root, "heatbreak_fan_speed", 0);
    p->big_fan1_pct = (int)number(root, "big_fan1_speed", 0);
    p->big_fan2_pct = (int)number(root, "big_fan2_speed", 0);
    p->chamber_light_on = flag(root, "chamber_light", false);
    text(root, "firmware_version", p->fw_version, sizeof(p->fw_version));
    const cJSON *hms = item(root, "hms_errors");
    if (cJSON_IsArray(hms)) {
        p->hms_count = cJSON_GetArraySize(hms);
        const cJSON *first = cJSON_GetArrayItem(hms, 0);
        if (first) {
            text(first, "full_code", p->hms_summary, sizeof(p->hms_summary));
            char description[64] = "";
            text(first, "description", description, sizeof(description));
            if (description[0]) {
                size_t used = strlen(p->hms_summary);
                snprintf(p->hms_summary + used, sizeof(p->hms_summary) - used, "%s%s",
                         used ? " " : "", description);
            }
        }
    }
    const cJSON *ams = item(root, "ams");
    p->ams_installed = flag(root, "ams_exists", cJSON_IsArray(ams) && cJSON_GetArraySize(ams) > 0);
    const cJSON *unit;
    cJSON_ArrayForEach(unit, ams) {
        int unit_id = (int)number(unit, "id", 0);
        const cJSON *tray;
        cJSON_ArrayForEach(tray, item(unit, "tray")) {
            if (p->ams_tray_count >= BAMBU_AMS_TRAYS) break;
            int slot = (int)number(tray, "id", 0);
            bambu_ams_tray_t *out = &p->ams_trays[p->ams_tray_count++];
            out->unit_id = unit_id;
            out->slot_id = slot;
            text(tray, "tray_type", out->type, sizeof(out->type));
            text(tray, "tray_color", out->color_hex, sizeof(out->color_hex));
            out->remain_percent = (int)number(tray, "remain", -1);
            int state_code = (int)number(tray, "state", 0);
            out->present = flag(tray, "exists", out->type[0] != 0) && state_code != 9;
            snprintf(out->tray_id, sizeof(out->tray_id), "%d", unit_id * 4 + slot);
        }
    }
    bambu_merge_filament(p, root);
    cJSON_Delete(root);
    return true;
}

/* ── transport ─────────────────────────────────────────────────────── */

static void set_message(bambuddy_link_t link, const char *message)
{
    locked();
    view.link = link;
    snprintf(view.message, sizeof(view.message), "%s", message);
    view.revision++;
    unlocked();
}

static void result(bool ok, const char *message)
{
    locked();
    view.result_ok = ok;
    snprintf(view.result, sizeof(view.result), "%s", message);
    view.result_seq++;
    unlocked();
}

/* FastAPI errors are {"detail": "..."} (or a validation list); keep the readable part. */
static void error_text(const bambu_https_response_t *r, char *out, size_t cap)
{
    cJSON *root = r->body ? cJSON_Parse(r->body) : NULL;
    const cJSON *detail = item(root, "detail");
    if (cJSON_IsString(detail)) snprintf(out, cap, "%s", detail->valuestring);
    else if (cJSON_IsArray(detail)) text(cJSON_GetArrayItem(detail, 0), "msg", out, cap);
    else snprintf(out, cap, "HTTP %d", r->status);
    cJSON_Delete(root);
}

/* One request. Returns the HTTP status (0 = transport failure) and keeps the link state honest. */
static int call(const char *method, const char *path, const char *json, size_t limit,
                bambu_https_response_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!HAL_WiFi_IsConnected()) {
        set_message(BAMBUDDY_UNREACHABLE, "Wi-Fi 未连接");
        return 0;
    }
    esp_err_t rc = bambu_http_request(cfg.url, method, path, cfg.key, json, limit, TIMEOUT_MS, out);
    if (rc != ESP_OK) {
        ESP_LOGW(TAG, "%s %s failed: %s", method, path, esp_err_to_name(rc));
        set_message(BAMBUDDY_UNREACHABLE, rc == ESP_ERR_INVALID_ARG ? "地址格式不正确" : "无法连接 Bambuddy 服务器");
        free(out->body);
        out->body = NULL;
        return 0;
    }
    if (out->status == 401) set_message(BAMBUDDY_UNAUTHORIZED, "API Key 无效或已被撤销");
    return out->status;
}

static cJSON *get_json(const char *path, size_t limit, int *status)
{
    bambu_https_response_t r;
    *status = call("GET", path, NULL, limit, &r);
    cJSON *root = *status == 200 && r.body ? cJSON_Parse(r.body) : NULL;
    free(r.body);
    return root;
}

/* List endpoints answer either a bare array or an object wrapping one. */
static const cJSON *list_of(const cJSON *root)
{
    if (cJSON_IsArray(root)) return root;
    static const char *keys[] = {"items", "files", "results", "data", "archives"};
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
        if (cJSON_IsArray(item(root, keys[i]))) return item(root, keys[i]);
    return NULL;
}

/* ── worker steps ──────────────────────────────────────────────────── */

static void fleet_reset(bambuddy_fleet_printer_t *f, const bambuddy_printer_t *p)
{
    memset(f, 0, sizeof(*f));
    f->id = p->id;
    f->state = BAMBU_PRINT_UNKNOWN;
    f->progress = f->remaining_minutes = f->layer = f->layers = -1;
    f->nozzle = f->nozzle_target = f->bed = f->bed_target = f->chamber = NAN;
}

/* Under the lock, from the worker: the printer list changed; keep what is known by id. */
static void fleet_adopt_locked(const bambuddy_printer_t *list, unsigned n)
{
    static bambuddy_fleet_printer_t next[BAMBUDDY_PRINTER_MAX];
    TickType_t status_at[BAMBUDDY_PRINTER_MAX] = {0}, polled[BAMBUDDY_PRINTER_MAX] = {0};
    for (unsigned i = 0; i < n; ++i) {
        unsigned j = 0;
        while (j < fleet_count && fleet[j].id != list[i].id) ++j;
        if (j < fleet_count) {
            next[i] = fleet[j];
            status_at[i] = fleet_status_at[j];
            polled[i] = fleet_polled[j];
        } else {
            fleet_reset(&next[i], &list[i]);
        }
        snprintf(next[i].name, sizeof(next[i].name), "%s", list[i].name);
        snprintf(next[i].model, sizeof(next[i].model), "%s", list[i].model);
    }
    memcpy(fleet, next, sizeof(next[0]) * n);
    memcpy(fleet_status_at, status_at, sizeof(status_at));
    memcpy(fleet_polled, polled, sizeof(polled));
    fleet_count = n;
    fleet_revision++;
}

static void fleet_store(int id, const bambu_status_t *s, bool connected, bool plate)
{
    locked();
    for (unsigned i = 0; i < fleet_count; ++i) {
        if (fleet[i].id != id) continue;
        bambuddy_fleet_printer_t *f = &fleet[i];
        f->has_status = true;
        f->connected = connected;
        f->plate_clear_needed = plate;
        f->state = s->state;
        f->progress = s->progress_percent;
        f->remaining_minutes = s->remaining_minutes;
        f->layer = s->layer_current;
        f->layers = s->layer_total;
        f->nozzle = s->nozzle_temp;
        f->nozzle_target = s->nozzle_target;
        f->bed = s->bed_temp;
        f->bed_target = s->bed_target;
        f->chamber = s->chamber_temp;
        f->hms_count = s->hms_count;
        snprintf(f->alert, sizeof(f->alert), "%s", s->hms_count ? s->hms_summary : "");
        strlcpy(f->task, s->task_name, sizeof(f->task));
        fleet_status_at[i] = xTaskGetTickCount();
        fleet_revision++;
        break;
    }
    unlocked();
}

static bool load_identity(void)
{
    int status;
    cJSON *me = get_json("/api/v1/auth/me", 8192, &status);
    bool control = true, queue = true;     /* auth disabled: no /me, permissions are not enforced */
    char user[48] = "";
    if (status == 401) { cJSON_Delete(me); return false; }
    if (cJSON_IsObject(me)) {
        text(me, "username", user, sizeof(user));
        const cJSON *perms = item(me, "permissions");
        if (cJSON_IsArray(perms)) {
            control = queue = false;
            const cJSON *p;
            cJSON_ArrayForEach(p, perms) {
                if (!cJSON_IsString(p)) continue;
                if (!strcmp(p->valuestring, "printers:control")) control = true;
                if (!strncmp(p->valuestring, "queue:create", 12)) queue = true;
            }
        }
    }
    cJSON_Delete(me);

    cJSON *list = get_json("/api/v1/printers/", 32768, &status);
    const cJSON *array = list_of(list);
    if (!array) {
        cJSON_Delete(list);
        if (status && status != 401) {
            char message[96];
            snprintf(message, sizeof(message), status == 403 ? "API Key 缺少「读取状态」权限" :
                     "服务器响应异常 (HTTP %d)", status);
            set_message(BAMBUDDY_UNREACHABLE, message);
        }
        return false;
    }
    static bambuddy_printer_t found[BAMBUDDY_PRINTER_MAX];   /* worker-only; keeps the stack small */
    memset(found, 0, sizeof(found));
    unsigned n = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, array) {
        if (n >= BAMBUDDY_PRINTER_MAX) break;
        bambuddy_printer_t *pr = &found[n];
        memset(pr, 0, sizeof(*pr));
        pr->id = (int)number(entry, "id", -1);
        if (pr->id < 0 || !flag(entry, "is_active", true)) continue;
        text(entry, "name", pr->name, sizeof(pr->name));
        char raw[sizeof(pr->model)] = {0};
        text(entry, "model", raw, sizeof(raw));
        text(entry, "serial_number", pr->serial, sizeof(pr->serial));
        snprintf(pr->model, sizeof(pr->model), "%s", bambu_model_display_name(raw, NULL, pr->serial));
        ++n;
    }
    cJSON_Delete(list);
    bool keep = false;
    for (unsigned i = 0; i < n; ++i) keep |= found[i].id == cfg.printer_id;
    if (!keep) cfg.printer_id = n ? found[0].id : -1;
    locked();
    if (view.printer_id != cfg.printer_id) camera_reset_locked();
    fleet_adopt_locked(found, n);
    memcpy(printers, found, sizeof(found));
    view.printer_count = n;
    view.printer_id = cfg.printer_id;
    view.can_control = control;
    view.can_queue = queue;
    snprintf(view.user, sizeof(view.user), "%s", user);
    view.link = BAMBUDDY_ONLINE;
    snprintf(view.message, sizeof(view.message), "%s", n ? "已连接 Bambuddy" : "Bambuddy 中还没有打印机");
    for (unsigned i = 0; i < n; ++i) {
        if (printers[i].id != cfg.printer_id) continue;
        snprintf(view.printer_name, sizeof(view.printer_name), "%s", printers[i].name);
        snprintf(view.model, sizeof(view.model), "%s", printers[i].model);
        snprintf(view.serial, sizeof(view.serial), "%s", printers[i].serial);
    }
    view.revision++;
    unlocked();
    return true;
}

static void poll_status(void)
{
    if (cfg.printer_id < 0) return;
    char path[64];
    snprintf(path, sizeof(path), "/api/v1/printers/%d/status", cfg.printer_id);
    bambu_https_response_t r;
    int status = call("GET", path, NULL, 64 * 1024, &r);
    static bambu_status_t parsed;   /* worker-only; too large for the task stack */
    bool connected = false, plate = false;
    bool ok = status == 200 && bambuddy_parse_status(r.body, &parsed, &connected, &plate);
    free(r.body);
    if (status == 404) {
        /* The printer was deleted or the key lost access: pick again from the list. */
        load_identity();
        return;
    }
    if (!ok) return;
    fleet_store(cfg.printer_id, &parsed, connected, plate);
    locked();
    view.status = parsed;
    view.has_status = true;
    view.printer_connected = connected;
    view.plate_clear_needed = plate;
    if (view.link != BAMBUDDY_ONLINE) {
        view.link = BAMBUDDY_ONLINE;
        snprintf(view.message, sizeof(view.message), "已连接 Bambuddy");
    }
    view.revision++;
    unlocked();
}

static void poll_queue(void)
{
    if (cfg.printer_id < 0) return;
    char path[96];
    snprintf(path, sizeof(path), "/api/v1/queue/?printer_id=%d&status=pending,printing", cfg.printer_id);
    int status;
    cJSON *root = get_json(path, 64 * 1024, &status);
    const cJSON *array = list_of(root);
    if (!array) { cJSON_Delete(root); return; }
    static bambuddy_queue_item_t found[BAMBUDDY_QUEUE_MAX];
    memset(found, 0, sizeof(found));
    unsigned n = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, array) {
        if (n >= BAMBUDDY_QUEUE_MAX) break;
        bambuddy_queue_item_t *q = &found[n++];
        memset(q, 0, sizeof(*q));
        q->id = (int)number(entry, "id", -1);
        text(entry, "library_file_name", q->name, sizeof(q->name));
        text(entry, "archive_name", q->name, sizeof(q->name));
        text(entry, "status", q->status, sizeof(q->status));
        text(entry, "waiting_reason", q->waiting, sizeof(q->waiting));
        if (!q->name[0]) snprintf(q->name, sizeof(q->name), "#%d", q->id);
    }
    cJSON_Delete(root);
    locked();
    memcpy(queue_items, found, sizeof(found));
    queue_count = n;
    view.revision++;
    unlocked();
}

static void when_text(const cJSON *o, const char *key, char *out, size_t cap)
{
    char iso[40] = "";
    text(o, key, iso, sizeof(iso));     /* 2026-12-06T07:41:12... → 12-06 07:41 */
    if (strlen(iso) >= 16) snprintf(out, cap, "%.5s %.5s", iso + 5, iso + 11);
}

static void list_files(bambuddy_source_t source)
{
    int status;
    cJSON *root = source == BAMBUDDY_ARCHIVE ?
        get_json("/api/v1/archives/?limit=24", 128 * 1024, &status) :
        get_json("/api/v1/library/files?include_root=true&recursive=true", 256 * 1024, &status);
    const cJSON *array = list_of(root);
    static bambuddy_file_t found[BAMBUDDY_FILE_MAX];
    memset(found, 0, sizeof(found));
    unsigned n = 0;
    const cJSON *entry;
    cJSON_ArrayForEach(entry, array) {
        if (n >= BAMBUDDY_FILE_MAX) break;
        bambuddy_file_t *f = &found[n];
        memset(f, 0, sizeof(*f));
        f->source = source;
        f->id = (int)number(entry, "id", -1);
        if (f->id < 0) continue;
        char type[16] = "";
        text(entry, "file_type", type, sizeof(type));
        /* The library also holds STL and images; only sliced files can be printed. */
        if (source == BAMBUDDY_LIBRARY && type[0] && !strstr(type, "3mf") && !strstr(type, "gcode")) continue;
        text(entry, "filename", f->name, sizeof(f->name));
        text(entry, "print_name", f->name, sizeof(f->name));
        text(entry, "filament_type", f->filament, sizeof(f->filament));
        text(entry, "status", f->status, sizeof(f->status));
        when_text(entry, source == BAMBUDDY_ARCHIVE ? "completed_at" : "created_at", f->when, sizeof(f->when));
        f->print_seconds = (int)number(entry, "print_time_seconds", 0);
        f->grams = (int)(number(entry, "filament_used_grams", 0) + 0.5);
        f->plate_id = (int)number(entry, "plate_id", 0);
        ++n;
    }
    cJSON_Delete(root);
    locked();
    if (file_source == source) {
        memcpy(files, found, sizeof(found));
        file_count = n;
        files_loading = false;
        view.revision++;
    }
    unlocked();
    if (!array) result(false, status == 403 ? "API Key 缺少读取文件的权限" : "无法读取 Bambuddy 文件列表");
}

static void inspect(bambuddy_source_t source, int id)
{
    int plates = 1;
    char path[96];
    if (source == BAMBUDDY_LIBRARY) {
        int status;
        snprintf(path, sizeof(path), "/api/v1/library/files/%d/plates", id);
        cJSON *root = get_json(path, 32 * 1024, &status);
        const cJSON *array = list_of(root);
        if (!array) array = item(root, "plates");
        if (cJSON_IsArray(array) && cJSON_GetArraySize(array) > 0) plates = cJSON_GetArraySize(array);
        cJSON_Delete(root);
        snprintf(path, sizeof(path), "/api/v1/library/files/%d/plate-thumbnail/1", id);
    } else {
        snprintf(path, sizeof(path), "/api/v1/archives/%d/thumbnail", id);
    }
    bambu_https_response_t r;
    int status = call("GET", path, NULL, BAMBUDDY_THUMB_MAX, &r);
    if (status != 200 && source == BAMBUDDY_LIBRARY) {
        free(r.body);
        snprintf(path, sizeof(path), "/api/v1/library/files/%d/plate-thumbnail/0", id);
        status = call("GET", path, NULL, BAMBUDDY_THUMB_MAX, &r);
    }
    bool png = status == 200 && r.length > 8 && !memcmp(r.body, "\x89PNG", 4);
    locked();
    if (detail_id == id) {
        free(detail_png);
        detail_png = png ? (uint8_t *)r.body : NULL;
        detail_png_len = png ? r.length : 0;
        if (png) r.body = NULL;
        detail_plates = plates;
        detail_loading = false;
        view.revision++;
    }
    unlocked();
    free(r.body);
}

/* POST without a body; the controls take query parameters. */
static void control(const char *path_format, int value, const char *done, const char *action)
{
    if (cfg.printer_id < 0) { result(false, "请先选择打印机"); return; }
    char path[128];
    snprintf(path, sizeof(path), path_format, cfg.printer_id, value);
    bambu_https_response_t r;
    int status = call("POST", path, NULL, 8192, &r);
    char message[128];
    if (status >= 200 && status < 300) {
        snprintf(message, sizeof(message), "%s", done);
        result(true, message);
    } else if (status) {
        char why[96];
        error_text(&r, why, sizeof(why));
        snprintf(message, sizeof(message), "%s失败：%s", action, why);
        result(false, message);
    } else {
        snprintf(message, sizeof(message), "%s未发送：无法连接 Bambuddy", action);
        result(false, message);
    }
    free(r.body);
}

static void print_job(const bambuddy_print_t *job)
{
    if (cfg.printer_id < 0) { result(false, "请先选择打印机"); return; }
    char body[320];
    char plate[16] = "null";
    if (job->plate > 0) snprintf(plate, sizeof(plate), "%d", job->plate);
    snprintf(body, sizeof(body),
             "{\"printer_id\":%d,\"%s\":%d,\"plate_id\":%s,\"use_ams\":%s,"
             "\"bed_levelling\":\"%s\",\"timelapse\":%s,\"flow_cali\":\"auto\",\"vibration_cali\":true}",
             cfg.printer_id, job->source == BAMBUDDY_ARCHIVE ? "archive_id" : "library_file_id", job->id,
             plate, job->use_ams ? "true" : "false", job->bed_leveling ? "auto" : "off",
             job->timelapse ? "true" : "false");
    bambu_https_response_t r;
    int status = call("POST", "/api/v1/queue/", body, 16384, &r);
    char message[128];
    if (status >= 200 && status < 300) {
        cJSON *root = r.body ? cJSON_Parse(r.body) : NULL;
        char waiting[64] = "";
        text(root, "waiting_reason", waiting, sizeof(waiting));
        cJSON_Delete(root);
        if (waiting[0]) snprintf(message, sizeof(message), "已加入队列，等待：%s", waiting);
        else snprintf(message, sizeof(message), "已发送，打印机空闲时立即开始");
        result(true, message);
    } else if (status) {
        char why[96];
        error_text(&r, why, sizeof(why));
        snprintf(message, sizeof(message), "打印未开始：%s", why);
        result(false, message);
    } else {
        result(false, "打印未发送：无法连接 Bambuddy");
    }
    free(r.body);
    poll_queue();
}

/* ── remote camera ─────────────────────────────────────────────────── */

/* Camera requests never touch the link state: a slow or missing camera is not a dead server. */
static int camera_call(const char *method, const char *path, size_t limit, int timeout_ms,
                       bambu_https_response_t *out, esp_err_t *rc)
{
    memset(out, 0, sizeof(*out));
    *rc = bambu_http_request(cfg.url, method, path, cfg.key, NULL, limit, timeout_ms, out);
    if (*rc == ESP_OK) return out->status;
    free(out->body);
    out->body = NULL;
    return 0;
}

static void camera_publish(uint32_t generation, bool ok, const char *why, uint8_t *jpeg, size_t len)
{
    TickType_t now = xTaskGetTickCount();
    locked();
    if (!cam.interval_ms || generation != cam.generation) {
        free(jpeg);                        /* the page left while the frame was on its way */
    } else if (ok) {
        free(cam.jpeg);
        cam.jpeg = jpeg;
        cam.capacity = cam.len = len;
        cam.seq++;
        cam.state = BAMBUDDY_CAM_LIVE;
        cam.message[0] = 0;
        cam_frame_at = now;
    } else {
        /* A missed refresh keeps the last frame for a while, marked stale. */
        const bool keep = cam.jpeg && now - cam_frame_at < pdMS_TO_TICKS(PREVIEW_STALE_MS);
        if (!keep) {
            free(cam.jpeg);
            cam.jpeg = NULL;
            cam.capacity = cam.len = 0;
        }
        cam.state = keep ? BAMBUDDY_CAM_LIVE : BAMBUDDY_CAM_ERROR;
        snprintf(cam.message, sizeof(cam.message), "%s", why);
    }
    unlocked();
}

/* POST /printers/camera/stream-token → {"token": "..."}; the snapshot route reads ?token= only.
 * 1: cam_token is set; 0: older Bambuddy without tokens; -1: failed, see why. */
static int camera_token(char *why, size_t cap)
{
    TickType_t now = xTaskGetTickCount();
    if (cam_tokenless) return 0;
    if (cam_token[0] && now - cam_token_at < pdMS_TO_TICKS(TOKEN_LIFE_MS)) return 1;
    cam_token[0] = 0;
    bambu_https_response_t r;
    esp_err_t rc;
    int status = camera_call("POST", "/api/v1/printers/camera/stream-token", 4096, TIMEOUT_MS, &r, &rc);
    if (status == 200) {
        cJSON *root = r.body ? cJSON_Parse(r.body) : NULL;
        text(root, "token", cam_token, sizeof(cam_token));
        cJSON_Delete(root);
        /* It goes into the URL: accept the token_urlsafe alphabet only. */
        bool clean = cam_token[0] != 0;
        for (const char *p = cam_token; *p; ++p)
            clean &= (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') ||
                     (*p >= '0' && *p <= '9') || *p == '-' || *p == '_';
        if (!clean) wipe(cam_token, sizeof(cam_token));
    }
    free(r.body);
    if (cam_token[0]) {
        cam_token_at = now;
        return 1;
    }
    if (status == 404 || status == 405) {
        cam_tokenless = true;              /* older Bambuddy: the snapshot is open or uses the key */
        return 0;
    }
    snprintf(why, cap, "%s", status == 401 ? "API Key 无效或已被撤销" :
                             status == 403 ? "API Key 缺少「查看相机」权限" :
                             status ? "Bambuddy 拒绝了相机请求" : "无法连接 Bambuddy 服务器");
    return -1;
}

/* One JPEG of printer_id. On failure *jpeg stays NULL and why says why. */
static bool snapshot_fetch(int printer_id, int timeout_ms, uint8_t **jpeg, size_t *len, char *why, size_t cap)
{
    *jpeg = NULL;
    *len = 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        const int token = camera_token(why, cap);
        if (token < 0) return false;
        char path[64 + TOKEN_MAX];
        snprintf(path, sizeof(path), "/api/v1/printers/%d/camera/snapshot%s%s", printer_id,
                 token ? "?token=" : "", token ? cam_token : "");
        bambu_https_response_t r;
        esp_err_t rc;
        int status = camera_call("GET", path, BAMBUDDY_CAMERA_MAX, timeout_ms, &r, &rc);
        wipe(path, sizeof(path));
        if (status == 200 && r.length > 4 && (uint8_t)r.body[0] == 0xFF && (uint8_t)r.body[1] == 0xD8) {
            *jpeg = (uint8_t *)r.body;
            *len = r.length;
            return true;
        }
        if (status == 401 && token && attempt == 0) {
            free(r.body);
            wipe(cam_token, sizeof(cam_token));   /* expired or revoked: mint once more */
            continue;
        }
        if (status == 200) snprintf(why, cap, "Bambuddy 返回的不是图片");
        else if (status == 401 || status == 403) snprintf(why, cap, "API Key 缺少「查看相机」权限");
        else if (status == 503) snprintf(why, cap, "打印机相机暂不可用");
        else if (status == 404) {
            error_text(&r, why, cap);
            if (!strcmp(why, "Not Found")) snprintf(why, cap, "此版本 Bambuddy 不支持相机抓拍");
        } else if (status) snprintf(why, cap, "相机请求失败 (HTTP %d)", status);
        else snprintf(why, cap, rc == ESP_ERR_INVALID_SIZE ? "画面过大，无法显示" : "无法连接 Bambuddy 服务器");
        free(r.body);
        return false;
    }
    return false;
}

#include "worker.inc"

static void fetch_snapshot(uint32_t generation, int target)
{
    uint8_t *jpeg;
    size_t len;
    char why[64] = "";
    const bool ok = snapshot_fetch(target, 6500, &jpeg, &len, why, sizeof(why));
    camera_publish(generation, ok, why, jpeg, len);
}

/* ── multi-printer wall ────────────────────────────────────────────── */

/* Worker: one status read per call, for the printer whose last read is oldest. The
 * selected printer is read by poll_status() already. */
static void fleet_step(TickType_t now)
{
    int ids[BAMBUDDY_PRINTER_MAX];
    locked();
    const bool watching = fleet_lease && now - fleet_lease < pdMS_TO_TICKS(CAMERA_LEASE_MS);
    const unsigned n = fleet_count;
    for (unsigned i = 0; i < n; ++i) ids[i] = fleet[i].id;
    unlocked();
    if (!watching || !n) return;
    const unsigned period_ms = n * FLEET_SPACING_MS > FLEET_POLL_MS ? n * FLEET_SPACING_MS : FLEET_POLL_MS;
    int pick = -1;
    TickType_t oldest = 0;
    for (unsigned i = 0; i < n; ++i) {
        if (ids[i] == cfg.printer_id) continue;
        const TickType_t age = fleet_polled[i] ? now - fleet_polled[i] : (TickType_t)-1;
        if ((!fleet_polled[i] || age >= pdMS_TO_TICKS(period_ms)) && (pick < 0 || age > oldest)) {
            pick = (int)i;
            oldest = age;
        }
    }
    if (pick < 0) return;
    fleet_polled[pick] = now ? now : 1;    /* failures wait their turn too */
    char path[64];
    snprintf(path, sizeof(path), "/api/v1/printers/%d/status", ids[pick]);
    bambu_https_response_t r;
    const int status = call("GET", path, NULL, 64 * 1024, &r);
    static bambu_status_t parsed;   /* worker-only; too large for the task stack */
    bool connected = false, plate = false;
    if (status == 200 && bambuddy_parse_status(r.body, &parsed, &connected, &plate))
        fleet_store(ids[pick], &parsed, connected, plate);
    free(r.body);
}

/* One counter for every tile frame: a tile that restarts (scrolled away and back, page paused)
 * never repeats a sequence number its card already holds, so its first frame is not skipped. */
static uint32_t tile_frames;

static void tile_free_locked(unsigned i)
{
    free(tiles[i].jpeg);
    memset(&tiles[i], 0, sizeof(tiles[i]));
    tiles[i].id = -1;
}

static void tile_publish(int id, bool ok, const char *why, uint8_t *jpeg, size_t len)
{
    const TickType_t now = xTaskGetTickCount();
    locked();
    unsigned i = 0;
    while (i < BAMBUDDY_TILE_MAX && tiles[i].id != id) ++i;
    if (i == BAMBUDDY_TILE_MAX) {
        free(jpeg);                        /* scrolled away while the frame was on its way */
    } else if (ok) {
        free(tiles[i].jpeg);
        tiles[i].jpeg = jpeg;
        tiles[i].len = len;
        tiles[i].seq = ++tile_frames;
        tiles[i].state = BAMBUDDY_CAM_LIVE;
        tiles[i].message[0] = 0;
        tiles[i].frame_at = now;
    } else {
        /* The page keeps showing a recent frame, marked stale; an old one is withdrawn. */
        const bool recent = tiles[i].frame_at && now - tiles[i].frame_at < pdMS_TO_TICKS(CAMERA_STALE_MS);
        tiles[i].state = recent ? BAMBUDDY_CAM_LIVE : BAMBUDDY_CAM_ERROR;
        snprintf(tiles[i].message, sizeof(tiles[i].message), "%s", why);
    }
    if (i < BAMBUDDY_TILE_MAX) tiles[i].done_at = now ? now : 1;
    unlocked();
}

/* Worker: one snapshot per call, for the visible tile waiting longest. */
static void tiles_step(TickType_t now)
{
    int id = -1;
    locked();
    if (tiles_lease && now - tiles_lease >= pdMS_TO_TICKS(CAMERA_LEASE_MS)) {
        for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) tile_free_locked(i);
        tiles_lease = 0;                   /* the page went away without saying so */
    }
    if (tiles_lease && (!tiles_last_fetch || now - tiles_last_fetch >= pdMS_TO_TICKS(TILE_SPACING_MS))) {
        TickType_t oldest = 0;
        for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) {
            if (tiles[i].id < 0) continue;
            const TickType_t age = tiles[i].done_at ? now - tiles[i].done_at : (TickType_t)-1;
            if ((!tiles[i].done_at || age >= pdMS_TO_TICKS(TILE_INTERVAL_MS)) && (id < 0 || age > oldest)) {
                id = tiles[i].id;
                oldest = age;
            }
        }
    }
    unlocked();
    if (id < 0) return;
    uint8_t *jpeg;
    size_t len;
    char why[64] = "";
    const bool ok = snapshot_fetch(id, CAMERA_TIMEOUT_MS, &jpeg, &len, why, sizeof(why));
    tiles_last_fetch = xTaskGetTickCount();
    if (!tiles_last_fetch) tiles_last_fetch = 1;
    tile_publish(id, ok, why, jpeg, len);
}

/* Worker: fetch when a page is watching and the previous frame is interval_ms old. */
static void camera_step(void)
{
    unsigned interval;
    locked();
    TickType_t now = xTaskGetTickCount();
    if (cam.interval_ms && now - cam.lease >= pdMS_TO_TICKS(CAMERA_LEASE_MS)) {
        cam.interval_ms = 0;               /* the page went away without saying so */
        camera_reset_locked();
    }
    interval = cam.interval_ms;
    bool busy = cam.running;
    int target = cam.target >= 0 ? cam.target : cfg.printer_id;
    bool stream = interval && interval <= 1500 && cam.failures < 2;
    uint32_t generation = cam.generation;
    if (cam.renew) {
        cam.renew = false;
        wipe(cam_token,sizeof(cam_token));
    }
    unlocked();
    if (!interval || target < 0 || busy) return;
    if (stream && stream_start(generation,target)) return;
    if (cam_done_at && now - cam_done_at < pdMS_TO_TICKS(interval)) return;
    fetch_snapshot(generation,target);
    cam_done_at = xTaskGetTickCount();
}

static void camera_forget_token(void)
{
    locked();
    camera_reset_locked();
    unlocked();
    wipe(cam_token, sizeof(cam_token));
    cam_tokenless = false;
}

static void save(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    if (cfg.url[0]) nvs_set_blob(h, NVS_KEY, &cfg, sizeof(cfg));
    else nvs_erase_key(h, NVS_KEY);
    nvs_commit(h);
    nvs_close(h);
}

static void load(void)
{
    nvs_handle_t h;
    size_t len = sizeof(cfg);
    memset(&cfg, 0, sizeof(cfg));
    cfg.printer_id = -1;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, NVS_KEY, &cfg, &len) != ESP_OK || len != sizeof(cfg) || cfg.version != 1) {
        wipe(&cfg, sizeof(cfg));
        cfg.printer_id = -1;
    }
    cfg.url[sizeof(cfg.url) - 1] = cfg.key[sizeof(cfg.key) - 1] = 0;
    nvs_close(h);
}

static void publish_config(void)
{
    locked();
    view.configured = cfg.url[0] != 0;
    snprintf(view.url, sizeof(view.url), "%s", cfg.url);
    view.printer_id = cfg.printer_id;
    if (!view.configured) {
        view.link = BAMBUDDY_OFF;
        view.has_status = false;
        view.printer_count = 0;
        view.printer_name[0] = view.user[0] = view.message[0] = 0;
        file_count = queue_count = 0;
        fleet_count = 0;
        fleet_revision++;
        for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) tile_free_locked(i);
    }
    view.revision++;
    unlocked();
}

static void handle(command_t *c)
{
    switch (c->kind) {
    case CMD_CONFIGURE: {
        if (!c->key[0] && (!cfg.key[0] || strcmp(c->url,cfg.url))) {
            result(false,"请填写新地址的 API Key");return;
        }
        stored_t previous = cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.version = 1;
        cfg.printer_id = -1;
        snprintf(cfg.url, sizeof(cfg.url), "%s", c->url);
        /* An empty key field keeps the saved key (the UI never shows it again). */
        snprintf(cfg.key, sizeof(cfg.key), "%s", c->key[0] ? c->key : previous.key);
        set_message(BAMBUDDY_CONNECTING, "正在连接 Bambuddy…");
        if (load_identity()) {
            camera_forget_token();
            save();
            publish_config();
            poll_status();
            poll_queue();
            result(true, "Bambuddy 已连接并保存");
        } else {
            char why[128];
            locked();
            snprintf(why, sizeof(why), "%s", view.message);
            unlocked();
            cfg = previous;       /* keep the last working server */
            publish_config();
            result(false, why);
        }
        wipe(&previous, sizeof(previous));
        break;
    }
    case CMD_FORGET:
        camera_forget_token();
        wipe(&cfg, sizeof(cfg));
        cfg.printer_id = -1;
        save();
        publish_config();
        result(true, "已断开 Bambuddy");
        break;
    case CMD_SELECT:
        cfg.printer_id = c->value;
        locked();
        camera_reset_locked();
        cam_done_at = 0;
        view.has_status = false;
        queue_count = 0;
        unlocked();
        save();
        load_identity();
        poll_status();
        poll_queue();
        break;
    case CMD_PAUSE: control("/api/v1/printers/%d/print/pause", 0, "已暂停打印", "暂停"); break;
    case CMD_RESUME: control("/api/v1/printers/%d/print/resume", 0, "已继续打印", "继续"); break;
    case CMD_STOP: control("/api/v1/printers/%d/print/stop", 0, "已停止打印", "停止"); break;
    case CMD_LIGHT:
        control(c->value ? "/api/v1/printers/%d/chamber-light?on=true" : "/api/v1/printers/%d/chamber-light?on=false",
                0, c->value ? "灯已打开" : "灯已关闭", "灯光");
        break;
    case CMD_SPEED: control("/api/v1/printers/%d/print-speed?mode=%d", c->value, "打印速度已调整", "调速"); break;
    case CMD_CLEAR_PLATE: control("/api/v1/printers/%d/clear-plate", 0, "已确认打印板清空，队列继续", "确认清板"); break;
    case CMD_LIST: list_files((bambuddy_source_t)c->value); break;
    case CMD_INSPECT: inspect(c->job.source, c->job.id); break;
    case CMD_PRINT: print_job(&c->job); break;
    case CMD_CANCEL: {
        char path[48];
        snprintf(path, sizeof(path), "/api/v1/queue/%d", c->value);
        bambu_https_response_t r;
        int status = call("DELETE", path, NULL, 8192, &r);
        free(r.body);
        result(status >= 200 && status < 300, status >= 200 && status < 300 ? "已从队列移除" : "移除失败，请稍后重试");
        poll_queue();
        break;
    }
    case CMD_REFRESH:
        if (load_identity()) { poll_status(); poll_queue(); }
        break;
    }
    /* Commands change printer state; read it back promptly. */
    if (c->kind >= CMD_PAUSE && c->kind <= CMD_CLEAR_PLATE) poll_status();
    wipe(c, sizeof(*c));
}

/* Only the REST worker may close its idle TLS connection. A local camera
 * waits for this acknowledgement before reserving the H.264 buffers. */
static bool background_idle;
bool bambuddy_background_idle(void)
{
    if (!lock) return true;
    locked();
    bool ready = !view.configured || (background_idle && !cam.running);
    unlocked();
    return ready;
}

static void worker(void *arg)
{
    (void)arg;
    TickType_t last_poll = 0, last_queue = 0;
    bool identified = false;
    for (;;) {
        if (ksdiy_power_key_deep_standby()) {
            ksdiy_power_key_wait_awake(30000);
            last_poll = last_queue = 0;      /* fresh status as soon as the screen is back */
            continue;
        }
        command_t c;
        locked();
        bool retry = cam.interval_ms && cam.interval_ms <= 1500 && !cam.running;
        unlocked();
        if (xQueueReceive(commands, &c, pdMS_TO_TICKS(retry ? 100 : 500)) == pdTRUE) {
            locked(); background_idle = false; view.busy = true; unlocked();
            handle(&c);
            locked(); view.busy = false; unlocked();
            if (c.kind == CMD_CONFIGURE || c.kind == CMD_SELECT || c.kind == CMD_REFRESH) identified = true;
            last_poll = xTaskGetTickCount();
            continue;
        }
        if (bambu_camera_rtsp_active()) {
            bambu_http_drop_idle();
            locked(); background_idle = true; unlocked();
            continue;
        }
        locked(); background_idle = false; unlocked();
        if (!cfg.url[0] || !HAL_WiFi_IsConnected()) { identified = false; continue; }
        /* During a cloud preview the cloud service owns status updates.
         * Never parse another HTTPS trust chain on top of the video buffers. */
        locked();
        bool dedicated = cam.interval_ms && cam.target >= 0;
        bool streaming = cam.running;
        unlocked();
        if (dedicated || streaming) {
            bambu_http_drop_idle();
            camera_step();
            continue;
        }
        TickType_t now = xTaskGetTickCount();
        if (!identified) {
            /* Saved server: identify once per link-up, then poll; back off after failures. */
            if (last_poll && now - last_poll < pdMS_TO_TICKS(10000)) continue;
            last_poll = now;
            if (!load_identity()) continue;
            identified = true;
            last_queue = 0;
        }
        if (now - last_poll >= pdMS_TO_TICKS(POLL_MS)) {
            last_poll = now;
            poll_status();
            bambuddy_link_t link;
            locked(); link = view.link; unlocked();
            if (link == BAMBUDDY_UNAUTHORIZED || link == BAMBUDDY_UNREACHABLE) identified = false;
        }
        if (!last_queue || now - last_queue >= pdMS_TO_TICKS(QUEUE_POLL_MS)) {
            last_queue = now;
            poll_queue();
        }
        if (identified) {
            camera_step();
            fleet_step(xTaskGetTickCount());
            tiles_step(xTaskGetTickCount());
        }
    }
}

void bambuddy_start(void)
{
    if (lock) return;
    lock = xSemaphoreCreateMutex();
    commands = xQueueCreate(2, sizeof(command_t));
    if (!lock || !commands) return;
    load();
    for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) tiles[i].id = -1;
    publish_config();
    if (cfg.url[0]) set_message(BAMBUDDY_CONNECTING, "正在连接 Bambuddy…");
    if (xTaskCreate(worker, "bambuddy", 8192, NULL, 4, NULL) != pdPASS)
        ESP_LOGE(TAG, "worker task failed");
}

static bool post(command_t *c)
{
    if (!commands) { wipe(c, sizeof(*c)); return false; }
    bool ok = xQueueSend(commands, c, 0) == pdTRUE;
    wipe(c, sizeof(*c));
    return ok;
}

static bool simple(kind_t kind, int value)
{
    command_t c = {.kind = kind, .value = value};
    return post(&c);
}

void bambuddy_snapshot(bambuddy_view_t *out)
{
    if (!lock) { memset(out, 0, sizeof(*out)); return; }
    locked(); *out = view; unlocked();
}

unsigned bambuddy_copy_printers(bambuddy_printer_t out[BAMBUDDY_PRINTER_MAX])
{
    if (!lock) return 0;
    locked();
    unsigned n = view.printer_count;
    memcpy(out, printers, sizeof(printers));
    unlocked();
    return n;
}

unsigned bambuddy_copy_files(bambuddy_file_t out[BAMBUDDY_FILE_MAX], bambuddy_source_t *source, bool *loading)
{
    if (!lock) return 0;
    locked();
    unsigned n = file_count;
    memcpy(out, files, sizeof(files));
    if (source) *source = file_source;
    if (loading) *loading = files_loading;
    unlocked();
    return n;
}

unsigned bambuddy_copy_queue(bambuddy_queue_item_t out[BAMBUDDY_QUEUE_MAX])
{
    if (!lock) return 0;
    locked();
    unsigned n = queue_count;
    memcpy(out, queue_items, sizeof(queue_items));
    unlocked();
    return n;
}

bool bambuddy_copy_detail(int *id, int *plates, uint8_t **png, size_t *png_len, bool *loading)
{
    if (!lock) return false;
    locked();
    *id = detail_id;
    *plates = detail_plates;
    *loading = detail_loading;
    *png = NULL;
    *png_len = 0;
    if (detail_png && (*png = malloc(detail_png_len))) {
        memcpy(*png, detail_png, detail_png_len);
        *png_len = detail_png_len;
    }
    unlocked();
    return true;
}

bool bambuddy_configure(const char *url, const char *api_key)
{
    if (!url || !api_key || !*url || strlen(url) >= BAMBUDDY_URL_MAX || strlen(api_key) >= BAMBUDDY_KEY_MAX ||
        (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)))
        return false;
    command_t c = {.kind = CMD_CONFIGURE};
    snprintf(c.url, sizeof(c.url), "%s", url);
    snprintf(c.key, sizeof(c.key), "%s", api_key);
    return post(&c);
}

bool bambuddy_forget(void) { return simple(CMD_FORGET, 0); }
bool bambuddy_select_printer(int printer_id) { return printer_id >= 0 && simple(CMD_SELECT, printer_id); }
bool bambuddy_pause(void) { return simple(CMD_PAUSE, 0); }
bool bambuddy_resume(void) { return simple(CMD_RESUME, 0); }
bool bambuddy_stop(void) { return simple(CMD_STOP, 0); }
bool bambuddy_set_light(bool on) { return simple(CMD_LIGHT, on); }
bool bambuddy_set_speed(int level) { return level >= 1 && level <= 4 && simple(CMD_SPEED, level); }
bool bambuddy_clear_plate(void) { return simple(CMD_CLEAR_PLATE, 0); }
bool bambuddy_refresh(void) { return simple(CMD_REFRESH, 0); }
bool bambuddy_cancel_queued(int id) { return id >= 0 && simple(CMD_CANCEL, id); }

bool bambuddy_list_files(bambuddy_source_t source)
{
    if (!lock) return false;
    locked();
    if (file_source != source) file_count = 0;
    file_source = source;
    files_loading = true;
    view.revision++;
    unlocked();
    return simple(CMD_LIST, source);
}

bool bambuddy_inspect(bambuddy_source_t source, int id)
{
    if (!lock || id < 0) return false;
    locked();
    detail_id = id;
    detail_plates = 1;
    detail_loading = true;
    free(detail_png);
    detail_png = NULL;
    detail_png_len = 0;
    unlocked();
    command_t c = {.kind = CMD_INSPECT, .job = {.source = source, .id = id}};
    return post(&c);
}

bool bambuddy_print(const bambuddy_print_t *job)
{
    if (!job || job->id < 0) return false;
    command_t c = {.kind = CMD_PRINT, .job = *job};
    return post(&c);
}

static int unique_camera(const bambuddy_printer_t *list,unsigned count,const char *serial)
{
    if (!serial || !*serial || strlen(serial) >= sizeof(list->serial)) return -1;
    int id = -1;
    for (unsigned i=0; i<count; ++i) {
        if (strcasecmp(list[i].serial,serial)) continue;
        if (id >= 0) return -1;
        id = list[i].id;
    }
    return id;
}

bool bambuddy_camera_connecting(void)
{
    if (!lock) return false;
    locked();
    bool pending = view.configured &&
                   (view.link == BAMBUDDY_CONNECTING || view.link == BAMBUDDY_UNREACHABLE);
    unlocked();
    return pending;
}

int bambuddy_camera_match(const char *serial)
{
    if (!lock) return -1;
    locked();
    int id = view.configured && view.link == BAMBUDDY_ONLINE ?
             unique_camera(printers,view.printer_count,serial) : -1;
    unlocked();
    return id;
}

void bambuddy_camera_watch(unsigned interval_ms)
{
    bambuddy_camera_target(interval_ms,-1);
}

void bambuddy_camera_target(unsigned interval_ms,int target)
{
    if (!lock) return;
    locked();
    if (cam.interval_ms != interval_ms || cam.target != target) {
        cam.target = target;
        cam.interval_ms = interval_ms;
        camera_reset_locked();
    }
    cam.lease = xTaskGetTickCount();
    unlocked();
}

bambuddy_cam_t bambuddy_camera_status(char *message, size_t cap)
{
    if (message && cap) message[0] = 0;
    if (!lock) return BAMBUDDY_CAM_IDLE;
    locked();
    bambuddy_cam_t state = cam.state;
    if (message && cap) snprintf(message, cap, "%s", cam.message);
    unlocked();
    return state;
}

void bambuddy_fleet_watch(void)
{
    if (!lock) return;
    locked();
    fleet_lease = xTaskGetTickCount();
    if (!fleet_lease) fleet_lease = 1;
    unlocked();
}

unsigned bambuddy_copy_fleet(bambuddy_fleet_printer_t out[BAMBUDDY_PRINTER_MAX], unsigned *revision)
{
    if (!lock) return 0;
    const TickType_t now = xTaskGetTickCount();
    locked();
    const unsigned n = fleet_count;
    memcpy(out, fleet, sizeof(fleet[0]) * n);
    for (unsigned i = 0; i < n; ++i)
        out[i].age_s = fleet_status_at[i] ? (now - fleet_status_at[i]) / configTICK_RATE_HZ : 0;
    if (revision) *revision = fleet_revision;
    unlocked();
    return n;
}

void bambuddy_tiles_watch(const int *ids, unsigned count)
{
    if (!lock) return;
    if (count > BAMBUDDY_TILE_MAX) count = BAMBUDDY_TILE_MAX;
    locked();
    for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) {
        if (tiles[i].id < 0) continue;
        bool wanted = false;
        for (unsigned k = 0; k < count; ++k) wanted |= ids[k] == tiles[i].id;
        if (!wanted) tile_free_locked(i);
    }
    for (unsigned k = 0; k < count; ++k) {
        unsigned i = 0, free_slot = BAMBUDDY_TILE_MAX;
        for (; i < BAMBUDDY_TILE_MAX && tiles[i].id != ids[k]; ++i)
            if (tiles[i].id < 0 && free_slot == BAMBUDDY_TILE_MAX) free_slot = i;
        if (i < BAMBUDDY_TILE_MAX || free_slot == BAMBUDDY_TILE_MAX || ids[k] < 0) continue;
        tiles[free_slot].id = ids[k];
        tiles[free_slot].state = BAMBUDDY_CAM_LOADING;
    }
    tiles_lease = count ? xTaskGetTickCount() : 0;
    if (count && !tiles_lease) tiles_lease = 1;
    unlocked();
}

bool bambuddy_tile_take(int printer_id, uint32_t *seq, uint8_t **jpeg, size_t *len)
{
    *jpeg = NULL;
    *len = 0;
    if (!lock) return false;
    bool taken = false;
    locked();
    for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) {
        if (tiles[i].id != printer_id || !tiles[i].jpeg || tiles[i].seq == *seq) continue;
        *jpeg = tiles[i].jpeg;
        *len = tiles[i].len;
        *seq = tiles[i].seq;
        tiles[i].jpeg = NULL;
        taken = true;
        break;
    }
    unlocked();
    return taken;
}

bambuddy_cam_t bambuddy_tile_status(int printer_id, char *message, size_t cap)
{
    if (message && cap) message[0] = 0;
    if (!lock) return BAMBUDDY_CAM_IDLE;
    bambuddy_cam_t state = BAMBUDDY_CAM_IDLE;
    locked();
    for (unsigned i = 0; i < BAMBUDDY_TILE_MAX; ++i) {
        if (tiles[i].id != printer_id) continue;
        state = tiles[i].state;
        if (message && cap) snprintf(message, cap, "%s", tiles[i].message);
        break;
    }
    unlocked();
    return state;
}

bool bambuddy_camera_take(uint8_t **jpeg, size_t *capacity, size_t *len, uint32_t *seq)
{
    if (!lock || !jpeg || !capacity || !len || !seq) return false;
    locked();
    if (!cam.jpeg || !cam.len || cam.seq == *seq || cam.state != BAMBUDDY_CAM_LIVE) {
        unlocked();
        return false;
    }
    uint8_t *old = *jpeg;
    size_t old_capacity = *capacity;
    *jpeg = cam.jpeg;
    *capacity = cam.capacity;
    *len = cam.len;
    *seq = cam.seq;
    cam.jpeg = cam.running ? old : NULL;
    cam.capacity = cam.running ? old_capacity : 0;
    cam.len = 0;
    bool recycle = cam.running;
    unlocked();
    if (!recycle) free(old);
    return true;
}

void bambuddy_camera_diagnostics(const char *model)
{
    if (!lock) return;
    int id = -1;
    unsigned matches = 0;
    locked();
    if (model && (!strcmp(model,"H3C") || !strcmp(model,"X2D"))) {
        for (unsigned i = 0; i < view.printer_count; ++i) {
            if (!strcasecmp(printers[i].model,model)) {
                id=printers[i].id;
                ++matches;
            }
        }
    }
    int current = view.printer_id;
    unsigned seq = cam.seq;
    bool running = cam.running;
    bool matched = cam.interval_ms && cam.target >= 0;
    unlocked();
    if (model) {
        bool ok = matches == 1 && (id == current || bambuddy_select_printer(id));
        printf("[R7] select=%d\n",ok);
    } else {
        printf("[R8] matched=%d\n",matched);
        printf("[R7] rx=%u running=%d\n",seq,running);
    }
}

bool bambuddy_camera_read_frame(uint8_t *jpeg, size_t capacity, size_t *len, uint32_t *seq)
{
    if (len) *len = 0;
    if (!lock || !len || !seq) return false;
    locked();
    bool fresh = cam.state == BAMBUDDY_CAM_LIVE && cam.jpeg && cam.len && cam.seq != *seq;
    if (fresh) *len = cam.len;
    fresh = fresh && jpeg && cam.len <= capacity;
    if (fresh) {
        memcpy(jpeg, cam.jpeg, cam.len);
        *seq = cam.seq;
        /* Consumer owns a copy. Allow the producer to reuse the slot. */
        cam.len = 0;
    }
    unlocked();
    return fresh;
}
