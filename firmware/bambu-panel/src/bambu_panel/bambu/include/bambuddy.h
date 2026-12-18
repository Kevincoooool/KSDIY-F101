#pragma once

/*
 * Remote printing through a self-hosted Bambuddy server (github.com/maziggy/bambuddy).
 *
 * Bambu Cloud stays read-only on current firmware (Authorization Control rejects
 * unsigned third-party commands). Bambuddy talks to the printer on its LAN in
 * Developer Mode and exposes a REST API, so a panel anywhere that can reach that
 * server (Tailscale, HTTPS reverse proxy) gets status, control and print dispatch.
 *
 * All network work runs on one worker task; the UI copies snapshots and queues commands.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bambu_status.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BAMBUDDY_URL_MAX 128
#define BAMBUDDY_KEY_MAX 96
#define BAMBUDDY_PRINTER_MAX 16
#define BAMBUDDY_FILE_MAX 24
#define BAMBUDDY_QUEUE_MAX 10
#define BAMBUDDY_THUMB_MAX (96 * 1024)
#define BAMBUDDY_CAMERA_MAX (384 * 1024)   /* X1 snapshots are 1080p JPEG */
#define BAMBUDDY_TILE_MAX 6                  /* camera tiles on one screen of the wall */

typedef enum {
    BAMBUDDY_CAM_IDLE = 0,   /* nobody is watching */
    BAMBUDDY_CAM_LOADING,    /* first frame on its way */
    BAMBUDDY_CAM_LIVE,       /* a recent frame is available */
    BAMBUDDY_CAM_ERROR,
} bambuddy_cam_t;

typedef enum {
    BAMBUDDY_OFF = 0,        /* not configured */
    BAMBUDDY_CONNECTING,
    BAMBUDDY_ONLINE,
    BAMBUDDY_UNAUTHORIZED,   /* 401: wrong or revoked API key */
    BAMBUDDY_UNREACHABLE,    /* no Wi-Fi, DNS, TCP or TLS failure */
} bambuddy_link_t;

typedef enum { BAMBUDDY_LIBRARY = 0, BAMBUDDY_ARCHIVE } bambuddy_source_t;

typedef struct {
    int id;
    char name[48];
    char model[24];
    char serial[32];
    bool connected;
} bambuddy_printer_t;

typedef struct {
    int id;
    bambuddy_source_t source;
    char name[80];
    char when[20];          /* "12-06 07:41" (archives) */
    char filament[16];
    char status[16];        /* archives: completed / failed / cancelled */
    int print_seconds;      /* 0 = unknown */
    int grams;              /* 0 = unknown */
    int plate_id;           /* archives: the plate that was printed; 0 = auto */
} bambuddy_file_t;

typedef struct {
    int id;
    char name[80];
    char status[16];        /* pending / printing / completed / failed / cancelled / skipped */
    char waiting[64];       /* why a pending job is not starting yet */
} bambuddy_queue_item_t;

typedef struct {
    bool configured;
    bambuddy_link_t link;
    bool busy;
    char message[128];
    char url[BAMBUDDY_URL_MAX];
    char user[48];
    bool can_control;
    bool can_queue;
    unsigned printer_count;
    int printer_id;
    char printer_name[48];
    char model[24];
    char serial[32];
    bool printer_connected;  /* Bambuddy hears the printer */
    bool has_status;
    bool plate_clear_needed; /* a finished print blocks the queue until the plate is cleared */
    bambu_status_t status;
    unsigned revision;       /* changes whenever status, files or queue change */
    unsigned result_seq;     /* last command outcome, for one toast per command */
    bool result_ok;
    char result[128];
} bambuddy_view_t;

/* One printer of the multi-printer wall: a summary of its last status read. */
typedef struct {
    int id;
    char name[48];
    char model[24];
    bool connected;            /* Bambuddy hears the printer */
    bool has_status;           /* read at least once */
    bool plate_clear_needed;
    bambu_print_state_t state;
    int progress;              /* -1 unknown */
    int remaining_minutes;     /* -1 unknown */
    int layer, layers;         /* -1 unknown */
    float nozzle, nozzle_target, bed, bed_target, chamber;   /* NAN unknown */
    int hms_count;
    char alert[80];            /* first HMS code and description; as bambu_status_t.hms_summary */
    char task[96];             /* as bambu_status_t.task_name: copied whole, never cut mid-character */
    unsigned age_s;            /* seconds since that read, at copy time */
} bambuddy_fleet_printer_t;

typedef struct {
    bambuddy_source_t source;
    int id;
    int plate;              /* 0 = Bambuddy chooses (plate 1 for single-plate files) */
    bool use_ams;
    bool bed_leveling;
    bool timelapse;
} bambuddy_print_t;

void bambuddy_start(void);
void bambuddy_snapshot(bambuddy_view_t *out);
unsigned bambuddy_copy_printers(bambuddy_printer_t out[BAMBUDDY_PRINTER_MAX]);
/* Files of the source last requested with bambuddy_list_files(). */
unsigned bambuddy_copy_files(bambuddy_file_t out[BAMBUDDY_FILE_MAX], bambuddy_source_t *source, bool *loading);
unsigned bambuddy_copy_queue(bambuddy_queue_item_t out[BAMBUDDY_QUEUE_MAX]);
/* Plate count and PNG thumbnail of the file last passed to bambuddy_inspect(); caller frees *png. */
bool bambuddy_copy_detail(int *id, int *plates, uint8_t **png, size_t *png_len, bool *loading);

/* Each returns false when the worker is busy or the request is invalid. */
bool bambuddy_configure(const char *url, const char *api_key);
bool bambuddy_forget(void);
bool bambuddy_select_printer(int printer_id);
bool bambuddy_pause(void);
bool bambuddy_resume(void);
bool bambuddy_stop(void);
bool bambuddy_set_light(bool on);
bool bambuddy_set_speed(int level_1_to_4);
bool bambuddy_clear_plate(void);
bool bambuddy_list_files(bambuddy_source_t source);
bool bambuddy_inspect(bambuddy_source_t source, int id);
bool bambuddy_print(const bambuddy_print_t *job);
bool bambuddy_cancel_queued(int queue_id);
bool bambuddy_refresh(void);

/* Remote camera: Bambuddy's single-frame snapshot (with a camera stream token), refetched
 * interval_ms after the previous frame while a page keeps calling this. A page that stops
 * calling for a few seconds stops the fetches; 0 stops at once and frees the frame. */
void bambuddy_camera_watch(unsigned interval_ms);
/* An explicit target controls only this preview, never printer commands. */
bool bambuddy_camera_connecting(void);
int bambuddy_camera_match(const char *serial);
void bambuddy_camera_target(unsigned interval_ms, int target);
/* message: why there is no picture, or why the shown frame is stale ("" when fresh). */
bambuddy_cam_t bambuddy_camera_status(char *message, size_t cap);
/* Exchange malloc-owned buffers. No network thread may write the UI snapshot. */
bool bambuddy_camera_read_frame(uint8_t *,size_t,size_t *,uint32_t *);
bool bambuddy_camera_take(uint8_t **jpeg, size_t *capacity, size_t *len, uint32_t *seq);
void bambuddy_camera_diagnostics(const char *model);

/* Multi-printer wall. While a page keeps calling this (a lease, like the camera's), the
 * worker reads every printer's status in turn: each about every 5 s, slower past 8. */
void bambuddy_fleet_watch(void);
/* Printers in Bambuddy's order. *revision changes whenever any of them changes. */
unsigned bambuddy_copy_fleet(bambuddy_fleet_printer_t out[BAMBUDDY_PRINTER_MAX], unsigned *revision);
/* Camera tiles for the printers on screen (first BAMBUDDY_TILE_MAX ids): one snapshot
 * at a time, each tile about every 9 s. Call again to renew; count 0 stops them. */
void bambuddy_tiles_watch(const int *printer_ids, unsigned count);
/* Hands over a frame newer than *seq (the caller frees *jpeg). */
bool bambuddy_tile_take(int printer_id, uint32_t *seq, uint8_t **jpeg, size_t *len);
/* LIVE with a message means the last refresh failed but a recent frame exists. */
bambuddy_cam_t bambuddy_tile_status(int printer_id, char *message, size_t cap);

/* Pure helpers, exposed for host tests. */
bambu_print_state_t bambuddy_state_from_text(const char *state);
bool bambuddy_parse_status(const char *json, bambu_status_t *out, bool *connected, bool *plate_clear);

#ifdef __cplusplus
}
#endif
