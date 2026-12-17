#include "Files.h"

#include "bambu_ftp.h"
#include "bambu_cloud.h"
#include "bambu_cover_png.h"
#include "bambu_scroll.h"
#include "bambu_preview.h"
#include "bambu_profile.h"
#include "bambu_service.h"
#include "ui_bambu_command.h"
#include "i18n.h"
#include "page_manager.h"
#include "ui_bambu.h"
#include "ui_dispatch.h"
#include "ui_modal.h"
#include "ui_screen.h"

#include "../Print/Print.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    FILES_SRC_CACHE = 0,
    FILES_SRC_SDCARD,
    FILES_SRC_TFCARD,
} files_src_t;

typedef struct {
    bool cancelled;
} files_read_t;

typedef struct {
    files_read_t read;
    bambu_ftp_entry_t entries[CONFIG_BAMBU_FTP_LIST_MAX];
    size_t count;
    esp_err_t err;
    files_src_t src;
    bool read_only;
    char cloud_serial[41];
    uint32_t gen;
    char directory[BAMBU_FTP_NAME_MAX];
    char printer_serial[sizeof(((bambu_lan_config_t *)0)->serial)];
} files_load_result_t;

typedef struct {
    uint32_t gen;
    bambu_ack_state_t ack;
    bool send_fail;
    char result[24];
    char name[BAMBU_FTP_NAME_MAX];
    uint32_t printer_generation;
} files_start_ctx_t;

static files_start_ctx_t s_confirm_print;
static char s_confirm_print_body[BAMBU_FTP_NAME_MAX + 256];

typedef struct {
    uint32_t gen;
    esp_err_t err;
    char name[BAMBU_FTP_NAME_MAX];
    bambu_lan_config_t printer;
} files_del_ctx_t;

typedef struct {
    bambu_lan_config_t cfg;
    char local[BAMBU_FTP_NAME_MAX],remote[BAMBU_FTP_NAME_MAX];
    volatile bool cancel,done;
    unsigned refs;
    uint32_t sent,total;
    esp_err_t err;
} files_upload_ctx_t;


/* 800px of viewport plus an item at each edge fits in 14 fixed-height rows. */
enum { FILES_VISIBLE_ROW_MAX = 14 };

typedef struct {
    lv_obj_t *root;
    lv_obj_t *list;
    lv_obj_t *list_content;
    lv_obj_t *rows[FILES_VISIBLE_ROW_MAX];
    int row_index[FILES_VISIBLE_ROW_MAX];
    unsigned row_count;
    lv_obj_t *lbl_path;
    lv_obj_t *lbl_storage;
    lv_obj_t *lbl_empty;
    const char *list_status_key;
    char ftps_status[80];
    lv_obj_t *lbl_detail_name;
    lv_obj_t *lbl_detail_meta;
    lv_obj_t *preview;
    lv_obj_t *img_preview;      /* 文件封面（.3mf 内嵌 plate PNG，选中即拉） */
    lv_obj_t *btn_expand_preview;
    lv_obj_t *cover_viewer;
    lv_obj_t *lbl_preview_ph;   /* 非 3mf / 拉取失败的占位图标 */
    lv_obj_t *storage_btns[3];
    lv_obj_t *btn_refresh;
    lv_obj_t *btn_connect;
    lv_obj_t *btn_parent;
    lv_obj_t *actions;
    lv_obj_t *btn_start_print;
    lv_obj_t *btn_delete_file;
    files_src_t src;
    bool read_only;
    char cloud_serial[41];
    char directory[BAMBU_FTP_NAME_MAX];
    int selected;
    uint32_t load_gen;
    uint32_t op_gen;
    bool visible;
    bool reload_after_connect;
    bool load_busy;
    lv_timer_t *read_timer;
    bool start_busy;
    bool del_busy;
    files_load_result_t *pending;
    files_upload_ctx_t *upload;
    lv_timer_t *upload_timer;
    /* 详情封面状态：cover_png 为当前显示（换选释放），cover_name 记账防重拉 */
    lv_image_dsc_t cover_dsc;
    uint8_t *cover_png;
    size_t cover_len;
    char cover_name[BAMBU_FTP_NAME_MAX];
} files_ui_t;

static files_ui_t s_files;
static uint32_t s_files_generation;
static bool s_files_alive;

/* Owner stays outside the page cache. Only LVGL can replace it, after the worker has closed FTPS. */
static files_read_t *s_active_read;

/* A file mutation remains in flight even if its UI instance is evicted. */
static const void *s_active_file_action;

static bool files_action_busy(void)
{
    taskENTER_CRITICAL();
    bool busy = s_active_file_action != NULL;
    taskEXIT_CRITICAL();
    return busy;
}

static bool files_reserve_action(const void *owner)
{
    taskENTER_CRITICAL();
    bool available = s_active_file_action == NULL;
    if (available) s_active_file_action = owner;
    taskEXIT_CRITICAL();
    return available;
}

static void files_finish_action(const void *owner)
{
    taskENTER_CRITICAL();
    if (s_active_file_action == owner) s_active_file_action = NULL;
    taskEXIT_CRITICAL();
}

static bool files_read_cancelled(void *arg)
{
    const files_read_t *read = arg;
    taskENTER_CRITICAL();
    bool cancelled = read->cancelled;
    taskEXIT_CRITICAL();
    return cancelled;
}

static void files_cancel_read(void)
{
    if (!s_active_read) return;
    taskENTER_CRITICAL();
    s_active_read->cancelled = true;
    taskEXIT_CRITICAL();
}

static bool files_begin_action(const void *owner)
{
    if (!files_reserve_action(owner)) {
        ui_toast(tr("文件操作处理中，请稍候"), UI_TOAST_INFO);
        return false;
    }
    files_cancel_read();
    return true;
}

static bool files_finish_read(files_read_t *read)
{
    s_active_read = NULL;
    return s_files.visible && !files_read_cancelled(read);
}

static void files_post_completion(ui_work_fn done, void *result)
{
    /* Ownership is returned even if navigation has temporarily filled the UI queue. */
    TickType_t delay = pdMS_TO_TICKS(25);
    while (!ui_post(done, result)) vTaskDelay(delay ? delay : 1);
}

static bambu_ftp_scope_t scope_for_src(files_src_t s)
{
    return (s == FILES_SRC_CACHE) ? BAMBU_FTP_SCOPE_CACHE : BAMBU_FTP_SCOPE_SDCARD;
}

static bool files_browses_directory(files_src_t src, bool read_only)
{
    return src == FILES_SRC_SDCARD || (src == FILES_SRC_CACHE && read_only);
}

static const char *path_title_for_src(files_src_t s)
{
    switch (s) {
    case FILES_SRC_CACHE:
        return tr("缓存 > 打印文件");
    case FILES_SRC_SDCARD:
        return tr("打印机存储");
    default:
        return tr("本机 TF卡 > /sdcard");
    }
}

static void storage_btn_set_selected(int idx)
{
    for (int i = 0; i < 3; i++) {
        if (!s_files.storage_btns[i]) {
            continue;
        }
        bool sel = (i == idx);
        lv_obj_set_style_border_width(s_files.storage_btns[i], sel ? 2 : 1, 0);
        lv_obj_set_style_border_color(s_files.storage_btns[i],
                                      sel ? UI_COLOR_ACCENT : UI_COLOR_BORDER, 0);
        lv_obj_set_style_bg_color(s_files.storage_btns[i],
                                  sel ? UI_COLOR_CARD_HI : UI_COLOR_CARD, 0);
        lv_obj_t *ic = lv_obj_get_child(s_files.storage_btns[i], 0);
        if (ic) {
            lv_obj_set_style_text_color(ic, sel ? UI_COLOR_ACCENT : UI_COLOR_TEXT_SEC, 0);
        }
    }
}

static void list_clear(void)
{
    if (!s_files.list_content) return;
    s_files.row_count = 0;
    lv_obj_clean(s_files.list_content);
    lv_obj_set_height(s_files.list_content, 1);
    lv_obj_scroll_to_y(s_files.list, 0, LV_ANIM_OFF);
}

/** 自适应尺寸文本：MB 一位小数 / KB 整数 / 未知返回 fallback */
static void fmt_size(uint32_t bytes, char *out, size_t cap, const char *fallback)
{
    if (bytes >= 1024UL * 1024UL) {
        snprintf(out, cap, "%u.%u MB", (unsigned)(bytes >> 20),
                 (unsigned)((bytes >> 10) & 0x3FF) * 10U / 1024U);
    } else if (bytes > 0) {
        snprintf(out, cap, "%u KB", (unsigned)(bytes >> 10));
    } else {
        snprintf(out, cap, "%s", fallback);
    }
}

/* ── 详情封面：选中 .3mf 即经 FTPS 拉内嵌 plate PNG（复用 Job 页同款流式解析） ── */

enum { k_files_cover_buf = 192u * 1024u, k_files_cover_pad = 6 };

typedef struct {
    files_read_t read;
    uint32_t generation;
    uint32_t load_gen;
    bool read_only;
    char cloud_serial[41];
    char printer_serial[sizeof(((bambu_lan_config_t *)0)->serial)];
    char name[BAMBU_FTP_NAME_MAX];
    bambu_cover_pixels_t thumbnail;   /* NULL = 拉取失败（name 仍记账防风暴） */
} files_cover_done_t;

/* 后缀 ".3mf" 忽略大小写（与 Job.c ends_with_3mf 同规则） */
static bool files_name_is_3mf(const char *s)
{
    size_t n = strlen(s);
    if (n < 5) {
        return false;
    }
    const char *e = s + n - 4;
    return e[0] == '.' &&
           (e[1] | 0x20) == '3' && (e[2] | 0x20) == 'm' && (e[3] | 0x20) == 'f';
}

static void files_cover_viewer_closed(lv_obj_t *card, void *arg)
{
    (void)card;
    (void)arg;
    s_files.cover_viewer = NULL;
}

static void on_close_cover_viewer(lv_event_t *event)
{
    ui_modal_close(lv_event_get_user_data(event));
}

static void files_build_cover_viewer(lv_obj_t *card, void *arg)
{
    (void)arg;
    lv_obj_t *header = ui_create_row(card);
    const char *basename = strrchr(s_files.cover_name, '/');
    lv_obj_t *title = ui_create_label(header, basename ? basename + 1 : s_files.cover_name,
                                      UI_FONT_BODY, UI_COLOR_TEXT);
    lv_obj_set_width(title, 0);
    lv_obj_set_flex_grow(title, 1);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    ui_create_btn_bind(header, LV_SYMBOL_CLOSE " 退出全屏", LV_SIZE_CONTENT, 44,
                       UI_BTN_SUBTLE, on_close_cover_viewer, card);

    lv_obj_t *image = lv_image_create(card);
    lv_obj_set_size(image, LV_PCT(100), 0);
    lv_obj_set_flex_grow(image, 1);
    lv_image_set_src(image, &s_files.cover_dsc);
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_antialias(image, true);
}

static void on_expand_cover(lv_event_t *event)
{
    (void)event;
    if (!s_files.visible || !s_files.cover_png || s_files.cover_viewer ||
        lv_obj_has_flag(s_files.img_preview, LV_OBJ_FLAG_HIDDEN)) return;

    const ui_modal_builder_t viewer = {
        .build = files_build_cover_viewer,
        .on_close = files_cover_viewer_closed,
        .fullscreen = true,
    };
    s_files.cover_viewer = ui_modal_open(&viewer);
}

static void files_cover_show_thumbnail(void)
{
    lv_obj_clear_flag(s_files.img_preview, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_files.lbl_preview_ph, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_files.btn_expand_preview, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_files.preview, LV_OBJ_FLAG_CLICKABLE);
}

static void files_cover_show_placeholder(void)
{
    if (s_files.cover_viewer) ui_modal_close(s_files.cover_viewer);
    if (s_files.preview) lv_obj_clear_flag(s_files.preview, LV_OBJ_FLAG_CLICKABLE);
    if (s_files.btn_expand_preview) lv_obj_add_flag(s_files.btn_expand_preview, LV_OBJ_FLAG_HIDDEN);
    if (s_files.img_preview) {
        lv_obj_add_flag(s_files.img_preview, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_files.lbl_preview_ph) {
        lv_obj_clear_flag(s_files.lbl_preview_ph, LV_OBJ_FLAG_HIDDEN);
    }
}

static void files_cover_clear(void)
{
    /* Delete both views of the descriptor before releasing the shared pixels. */
    files_cover_show_placeholder();
    if (s_files.img_preview) lv_image_set_src(s_files.img_preview, NULL);
    lv_image_cache_drop(&s_files.cover_dsc);
    lv_image_header_cache_drop(&s_files.cover_dsc);
    free(s_files.cover_png);
    s_files.cover_png = NULL;
    s_files.cover_len = 0;
    s_files.cover_name[0] = 0;
}

static const bambu_ftp_entry_t *files_current_entry(void)
{
    if (!s_files.pending || s_files.selected < 0 ||
        (size_t)s_files.selected >= s_files.pending->count) {
        return NULL;
    }
    return &s_files.pending->entries[s_files.selected];
}

static void files_schedule_read(void);
static void files_request_reload(void);

static void update_file_actions(void)
{
    const bambu_ftp_entry_t *entry = files_current_entry();
    bool local = s_files.src == FILES_SRC_TFCARD;
    bool has_file = entry && !entry->directory;
    bool printable = has_file && (local || bambu_ftp_is_printable_path(entry->name));
    bool can_start = printable && (!local || !s_files.read_only);
    bool can_delete = !local && !s_files.read_only && has_file;
    if (can_start || can_delete) lv_obj_clear_flag(s_files.actions, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_files.actions, LV_OBJ_FLAG_HIDDEN);
    if (can_start) {
        lv_obj_clear_flag(s_files.btn_start_print, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_files.btn_start_print, LV_OBJ_FLAG_HIDDEN);
    }
    if (can_delete) {
        lv_obj_clear_flag(s_files.btn_delete_file, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_files.btn_delete_file, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_t *label = lv_obj_get_child(s_files.btn_start_print, 0);
    if (label) lv_label_set_text(label, tr(local ? "上传到打印机" : "开始打印"));
}

static void files_cover_ui_done(void *p)
{
    files_cover_done_t *done = p;
    if (!files_finish_read(&done->read) || done->generation != s_files_generation ||
        done->load_gen != s_files.load_gen || done->read_only != s_files.read_only ||
        strcmp(done->cloud_serial, s_files.cloud_serial)) {
        free(done->thumbnail.pixels);
        free(done);
        files_schedule_read();
        return;
    }
    const bambu_ftp_entry_t *sel = files_current_entry();
    bool current = sel && strcmp(sel->name, done->name) == 0;
    if (current) {
        files_cover_clear();
        strlcpy(s_files.cover_name, done->name, sizeof(s_files.cover_name));
    }
    if (!current || !done->thumbnail.pixels) {
        free(done->thumbnail.pixels);
        free(done);
        files_schedule_read();
        return;
    }

    const bambu_cover_pixels_t *thumbnail = &done->thumbnail;
    s_files.cover_png = thumbnail->pixels;
    s_files.cover_len = thumbnail->stride * thumbnail->height;
    uint32_t w = thumbnail->width;
    uint32_t h = thumbnail->height;
    lv_image_dsc_t *d = &s_files.cover_dsc;
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = LV_COLOR_FORMAT_ARGB8888;
    d->header.w = (uint16_t)w;
    d->header.h = (uint16_t)h;
    d->header.stride = thumbnail->stride;
    d->data_size = s_files.cover_len;
    d->data = thumbnail->pixels;
    lv_image_set_src(s_files.img_preview, d);

    /* 等比缩进预览盒（竖屏固定高度 / 横屏 flex 撑满详情列） */
    lv_obj_update_layout(s_files.preview);
    int32_t bw = lv_obj_get_width(s_files.preview);
    int32_t bh = lv_obj_get_height(s_files.preview);
    int32_t inner_w = bw - 2 * k_files_cover_pad;
    int32_t inner_h = bh - 2 * k_files_cover_pad;
    if (inner_w < 8) {
        inner_w = 8;
    }
    if (inner_h < 8) {
        inner_h = 8;
    }
    lv_image_set_scale(s_files.img_preview, LV_MIN(inner_w * 256 / w, inner_h * 256 / h));
    lv_image_set_antialias(s_files.img_preview, true);
    lv_obj_center(s_files.img_preview);
    files_cover_show_thumbnail();
    free(done);
}

static void files_cover_worker(void *arg)
{
    files_cover_done_t *done = arg;
    bambu_lan_config_t cfg = {0};
    bambu_ftp_cancel_t cancel = {files_read_cancelled, &done->read};
    const char *serial = done->read_only ? done->cloud_serial : NULL;
    bool available = !files_read_cancelled(&done->read) &&
                     ui_bambu_copy_media_config(serial, &cfg) &&
                     !strcasecmp(cfg.serial, done->printer_serial);
    uint8_t *buf = available ? heap_caps_malloc(k_files_cover_buf, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    size_t len = 0;
    if (buf && bambu_ftp_fetch_cover_cancellable(&cfg, done->name, 0, buf, k_files_cover_buf,
                                                &len, &cancel) == ESP_OK &&
        len >= 32 && !files_read_cancelled(&done->read)) {
        (void)bambu_cover_png_decode(buf, len, 192, &done->thumbnail);
    }
    memset(&cfg, 0, sizeof(cfg));
    free(buf);
    files_post_completion(files_cover_ui_done, done);
    vTaskDelete(NULL);
}

static const bambu_ftp_entry_t *cover_to_read(void)
{
    const bambu_ftp_entry_t *sel = files_current_entry();
    if (s_files.src == FILES_SRC_TFCARD || !s_files.img_preview || !sel || sel->directory ||
        !files_name_is_3mf(sel->name) || !strcmp(sel->name, s_files.cover_name)) return NULL;
    return sel;
}

static void files_start_cover(const bambu_ftp_entry_t *sel)
{
    files_cover_done_t *done = calloc(1, sizeof(*done));
    if (!done) return;
    done->generation = s_files_generation;
    done->load_gen = s_files.load_gen;
    done->read_only = s_files.read_only;
    strlcpy(done->cloud_serial, s_files.cloud_serial, sizeof(done->cloud_serial));
    strlcpy(done->printer_serial, s_files.pending->printer_serial, sizeof(done->printer_serial));
    strlcpy(done->name, sel->name, sizeof(done->name));
    s_active_read = &done->read;
    if (xTaskCreate(files_cover_worker, "bambu_fcover", BAMBU_FTP_TASK_STACK, done, 5, NULL) != pdPASS) {
        s_active_read = NULL;
        free(done);
    }
}

static int file_row_step(void)
{
    return UI_BAMBU_FILE_ROW_HEIGHT + UI_PAD_SM;
}

static void update_file_rows(void)
{
    const files_load_result_t *res = s_files.pending;
    const unsigned pool_size = s_files.row_count;
    if (!res || !pool_size) return;

    const int step = file_row_step();
    const int first = LV_MAX(0, lv_obj_get_scroll_y(s_files.list) / step - 1);
    const bool browse = files_browses_directory(res->src, res->read_only);
    for (unsigned i = 0; i < pool_size; ++i) {
        const int index = first + (int)i;
        const unsigned slot = (unsigned)index % pool_size;
        lv_obj_t *row = s_files.rows[slot];

        if ((size_t)index >= res->count) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            s_files.row_index[slot] = -1;
            continue;
        }
        if (s_files.row_index[slot] == index) continue;

        const bambu_ftp_entry_t *entry = &res->entries[index];
        const char *name = entry->name;
        if (browse) {
            const char *slash = strrchr(name, '/');
            if (slash) name = slash + 1;
        }
        char meta[24];
        if (entry->directory) strlcpy(meta, tr("目录"), sizeof(meta));
        else fmt_size(entry->size_bytes, meta, sizeof(meta), "--");

        s_files.row_index[slot] = index;
        lv_obj_set_user_data(row, (void *)(intptr_t)index);
        lv_obj_set_y(row, index * step);
        ui_bambu_file_row_set(row, name, meta, entry->directory);
        ui_bambu_file_row_select(row, index == s_files.selected);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_file_list_scroll(lv_event_t *event)
{
    if (lv_event_get_target_obj(event) == s_files.list) update_file_rows();
}

static void select_file_row(int index, bool selected)
{
    if (index < 0 || !s_files.row_count) return;
    unsigned slot = (unsigned)index % s_files.row_count;
    if (s_files.row_index[slot] == index)
        ui_bambu_file_row_select(s_files.rows[slot], selected);
}

static void update_detail_labels(const bambu_ftp_entry_t *e)
{
    lv_label_set_text(s_files.lbl_detail_name, e->name);
    char meta[48];
    if (e->directory) strlcpy(meta, tr("目录"), sizeof(meta));
    else fmt_size(e->size_bytes, meta, sizeof(meta),
                  s_files.src==FILES_SRC_TFCARD ? tr("来自本机 TF卡") : tr("来自打印机 FTPS"));
    lv_label_set_text(s_files.lbl_detail_meta, meta);
}

static void update_detail(int idx)
{
    if (!s_files.pending || idx < 0 || (size_t)idx >= s_files.pending->count) {
        return;
    }
    select_file_row(s_files.selected, false);
    select_file_row(idx, true);
    s_files.selected = idx;
    update_file_actions();
    const bambu_ftp_entry_t *e = &s_files.pending->entries[idx];
    update_detail_labels(e);
    if (s_files.cover_png && !strcmp(e->name, s_files.cover_name)) {
        files_cover_show_thumbnail();
    } else {
        files_cover_show_placeholder();
    }
    files_schedule_read();
}

static void on_file_row(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_CLICKED && code != LV_EVENT_SHORT_CLICKED) {
        return;
    }
    int idx = (int)(intptr_t)lv_obj_get_user_data(lv_event_get_current_target_obj(e));
    if (files_browses_directory(s_files.src, s_files.read_only) &&
        s_files.pending && idx >= 0 && (size_t)idx < s_files.pending->count &&
        s_files.pending->entries[idx].directory) {
        if (!s_files.load_busy && !s_files.start_busy && !s_files.del_busy) {
            strlcpy(s_files.directory, s_files.pending->entries[idx].name, sizeof(s_files.directory));
            files_request_reload();
        }
        return;
    }
    if (idx == s_files.selected) {
        return;
    }
    update_detail(idx);
}

static void update_path_label(void)
{
    const bool browse = files_browses_directory(s_files.src, s_files.read_only);
    if (browse) {
        char label[BAMBU_FTP_NAME_MAX + 32];
        snprintf(label, sizeof(label), "%s /%s", tr("打印机存储"), s_files.directory);
        lv_label_set_text(s_files.lbl_path, label);
    } else {
        lv_label_set_text(s_files.lbl_path, path_title_for_src(s_files.src));
    }
    bool can_go_up = browse && s_files.directory[0] &&
                     !(s_files.src == FILES_SRC_CACHE && !strcmp(s_files.directory, "cache"));
    if (can_go_up) lv_obj_clear_flag(s_files.btn_parent, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_files.btn_parent, LV_OBJ_FLAG_HIDDEN);
}

static void on_parent_directory(lv_event_t *e)
{
    (void)e;
    if (!files_browses_directory(s_files.src, s_files.read_only) ||
        s_files.load_busy || s_files.start_busy || s_files.del_busy || !s_files.directory[0] ||
        (s_files.src == FILES_SRC_CACHE && !strcmp(s_files.directory, "cache"))) return;
    char *slash = strrchr(s_files.directory, '/');
    if (slash) *slash = 0;
    else s_files.directory[0] = 0;
    files_request_reload();
}

static void set_list_status(const char *key)
{
    s_files.list_status_key = key;
    const char *text = tr(key);
    lv_label_set_text(s_files.lbl_storage, text);
    lv_label_set_text(s_files.lbl_empty, text);
    const files_load_result_t *result = s_files.pending;
    bool can_connect = result && !s_files.load_busy && result->src != FILES_SRC_TFCARD &&
                       (result->err == ESP_ERR_NOT_FOUND || result->err == ESP_ERR_INVALID_STATE ||
                        result->err == ESP_ERR_INVALID_RESPONSE ||
                        result->err == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST);
    lv_obj_set_flag(s_files.btn_connect, LV_OBJ_FLAG_HIDDEN, !can_connect);
}

static void set_list_count(const files_load_result_t *res)
{
    char text[48];
    bool browse = files_browses_directory(res->src, res->read_only);
    s_files.list_status_key = NULL;
    lv_obj_add_flag(s_files.btn_connect, LV_OBJ_FLAG_HIDDEN);
    snprintf(text, sizeof(text), tr(browse ? "%u 项" : "%u 文件"), (unsigned)res->count);
    lv_label_set_text(s_files.lbl_storage, text);
}

static void apply_load_result(files_load_result_t *res)
{
    if (!res || !s_files_alive || res->gen != s_files.load_gen ||
        res->read_only != s_files.read_only || strcmp(res->cloud_serial, s_files.cloud_serial)) {
        free(res);
        return;
    }

    s_files.load_busy = false;
    if (s_files.pending) {
        free(s_files.pending);
    }
    s_files.pending = res;

    list_clear();
    lv_obj_clear_flag(s_files.list, LV_OBJ_FLAG_HIDDEN);
    update_path_label();
    s_files.selected = -1;
    files_cover_clear();
    update_file_actions();

    if (res->err != ESP_OK || res->count == 0) {
        const char *hint;
        if (res->err == ESP_ERR_INVALID_RESPONSE)
            hint = "存储认证被拒 (530)";
        else if (res->err == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST)
            hint = "990 端口未连接，请检查局域网模式";
        else if (res->err == BAMBU_FTP_ERR_CLOCK) hint = "请先联网校时";
        else if (res->err == BAMBU_FTP_ERR_CERT) hint = "请检查打印机序列号和证书";
        else if (res->err == BAMBU_FTP_ERR_BUSY) hint = "FTPS 421：服务暂不可用";
        else if (res->err >= BAMBU_FTP_ERR_ALERT_BASE && res->err < BAMBU_FTP_ERR_ALERT_BASE+256) {
            snprintf(s_files.ftps_status,sizeof(s_files.ftps_status),"FTPS TLS Alert %u",(unsigned)(res->err-BAMBU_FTP_ERR_ALERT_BASE));
            hint=s_files.ftps_status;
        } else if (res->err >= BAMBU_FTP_ERR_TLS_BASE && res->err < BAMBU_FTP_ERR_ALERT_BASE) {
            snprintf(s_files.ftps_status,sizeof(s_files.ftps_status),"FTPS TLS -0x%04X",(unsigned)(res->err-BAMBU_FTP_ERR_TLS_BASE));
            hint=s_files.ftps_status;
        } else if (res->err == BAMBU_FTP_ERR_TLS) hint = "FTPS 握手失败";
        else if (res->err == BAMBU_FTP_ERR_DATA) hint = "FTPS 数据通道失败，请重试";
        else if (res->err == BAMBU_FTP_ERR_DIR)
            hint = res->src == FILES_SRC_CACHE ? "缓存不可用，请查看打印机存储" : "请检查打印机存储设备";
        else if (res->err == ESP_ERR_NO_MEM) hint = "内存不足，请关闭相机后重试";
        else if (res->src == FILES_SRC_TFCARD && res->err == ESP_ERR_NOT_FOUND)
            hint = "请检查本机 TF 卡并刷新";
        else if (res->err == ESP_ERR_NOT_FOUND || res->err == ESP_ERR_INVALID_STATE)
            hint = res->read_only && res->src != FILES_SRC_TFCARD ?
                   "当前打印机暂未连到局域网" : "请先连接打印机";
        else hint = res->err == ESP_OK ? "目录为空" : "读取目录失败";
        set_list_status(hint);
        lv_obj_clear_flag(s_files.lbl_empty, LV_OBJ_FLAG_HIDDEN);
        if (res->err != ESP_OK && res->err != ESP_ERR_NOT_FOUND)
            ui_toast(tr(hint), UI_TOAST_ERROR);
        lv_label_set_text(s_files.lbl_detail_name, tr("选择文件查看详情"));
        lv_label_set_text(s_files.lbl_detail_meta, "");
        return;
    }

    lv_obj_add_flag(s_files.lbl_empty, LV_OBJ_FLAG_HIDDEN);
    set_list_count(res);

    const int step = file_row_step();
    const int view_height = lv_obj_get_height(s_files.list);
    const unsigned visible_rows = view_height > 0
        ? (unsigned)((view_height + step - 1) / step + 2)
        : FILES_VISIBLE_ROW_MAX;
    const unsigned pool_size = LV_MIN(res->count, LV_MIN(visible_rows, FILES_VISIBLE_ROW_MAX));
    lv_obj_set_height(s_files.list_content, (int)res->count * step - UI_PAD_SM);
    for (unsigned i = 0; i < pool_size; ++i) {
        lv_obj_t *row = ui_bambu_file_row(s_files.list_content);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_event_cb(row, on_file_row, LV_EVENT_CLICKED, NULL);
        lv_obj_add_event_cb(row, on_file_row, LV_EVENT_SHORT_CLICKED, NULL);
        s_files.rows[i] = row;
        s_files.row_index[i] = -1;
    }
    s_files.row_count = pool_size;
    update_file_rows();
    update_detail(0);
}

static void load_ui_done(void *p)
{
    files_load_result_t *result = p;
    if (files_finish_read(&result->read)) apply_load_result(result);
    else free(result);
    files_schedule_read();
}

/* A bounded root/subdirectory scan. Local files are never removed by the FTP delete button. */
static void scan_local(files_load_result_t *pack,const char *path,unsigned depth)
{
    DIR *dir=opendir(path);if(!dir){if(depth==0)pack->err=ESP_ERR_NOT_FOUND;return;}
    struct dirent *de;
    while(!files_read_cancelled(&pack->read) && pack->count<CONFIG_BAMBU_FTP_LIST_MAX && (de=readdir(dir))){
        if(de->d_name[0]=='.')continue;
        char name[BAMBU_FTP_NAME_MAX];
        if(snprintf(name,sizeof(name),"%s/%s",path,de->d_name)>=(int)sizeof(name))continue;
        struct stat st;if(stat(name,&st))continue;
        if(S_ISDIR(st.st_mode)){if(depth<1)scan_local(pack,name,depth+1);continue;}
        const char *ext=strrchr(name,'.');
        if(!S_ISREG(st.st_mode)||!ext||(strcasecmp(ext,".3mf")&&strcasecmp(ext,".gcode")))continue;
        if(st.st_size<0 || (uint64_t)st.st_size>UINT32_MAX)continue;
        bambu_ftp_entry_t *entry=&pack->entries[pack->count++];
        snprintf(entry->name,sizeof(entry->name),"%s",name);entry->size_bytes=(uint32_t)st.st_size;
    }
    closedir(dir);
}

static void files_load_worker(void *arg)
{
    files_load_result_t *pack = arg;
    if (pack->src == FILES_SRC_TFCARD) {
        pack->err = ESP_OK;
        scan_local(pack, "/sdcard", 0);
    } else {
        bambu_lan_config_t cfg = {0};
        bambu_ftp_cancel_t cancel = {files_read_cancelled, &pack->read};
        const char *serial = pack->read_only ? pack->cloud_serial : NULL;
        pack->err = ESP_ERR_NOT_FOUND;
        if (!files_read_cancelled(&pack->read) && ui_bambu_copy_media_config(serial, &cfg)) {
            strlcpy(pack->printer_serial, cfg.serial, sizeof(pack->printer_serial));
            if (files_browses_directory(pack->src, pack->read_only)) {
                pack->err = bambu_ftp_list_directory_cancellable(&cfg, pack->directory, pack->entries,
                                                                 CONFIG_BAMBU_FTP_LIST_MAX, &pack->count, &cancel);
            } else {
                pack->err = bambu_ftp_list_files_cancellable(&cfg, scope_for_src(pack->src), pack->entries,
                                                             CONFIG_BAMBU_FTP_LIST_MAX, &pack->count, &cancel);
            }
        }
        memset(&cfg, 0, sizeof(cfg));
    }
    files_post_completion(load_ui_done, pack);
    vTaskDelete(NULL);
}

static void files_start_load(void)
{
    set_list_status("正在读取文件…");
    files_load_result_t *request = calloc(1, sizeof(*request));
    if (request) {
        request->gen = s_files.load_gen;
        request->src = s_files.src;
        request->read_only = s_files.read_only;
        strlcpy(request->cloud_serial, s_files.cloud_serial, sizeof(request->cloud_serial));
        strlcpy(request->directory, s_files.directory, sizeof(request->directory));
        s_active_read = &request->read;
        if (xTaskCreate(files_load_worker, "bambu_ftp", BAMBU_FTP_TASK_STACK,
                        request, 5, NULL) == pdPASS) return;
        s_active_read = NULL;
        free(request);
    }
    s_files.load_busy = false;
    set_list_status("列表任务启动失败，请刷新");
}

enum { FILES_READ_DELAY_MS = 240 };

static void files_read_tick(lv_timer_t *timer)
{
    if (!s_files.visible || s_active_read || s_files.start_busy || s_files.del_busy) {
        lv_timer_pause(timer);
        return;
    }
    /* A mutation from an evicted page can finish without notifying this page.
       Keep the pending read armed until that mutation closes its connection. */
    if (files_action_busy()) return;
    lv_timer_pause(timer);
    if (s_files.load_busy) {
        if (s_files.read_only && s_files.src != FILES_SRC_TFCARD) {
            if (ui_bambu_media_is_resolving()) {
                lv_timer_resume(timer);
                return;
            }
            const char *serial = ui_bambu_media_cloud_serial();
            strlcpy(s_files.cloud_serial, serial ? serial : "", sizeof(s_files.cloud_serial));
        }
        files_start_load();
    } else {
        const bambu_ftp_entry_t *sel = cover_to_read();
        if (sel) files_start_cover(sel);
    }
}

static void files_schedule_read(void)
{
    if (!s_files.visible || s_active_read || s_files.start_busy || s_files.del_busy ||
        (!s_files.load_busy && !cover_to_read())) return;
    if (!s_files.read_timer)
        s_files.read_timer = lv_timer_create(files_read_tick, FILES_READ_DELAY_MS, NULL);
    if (!s_files.read_timer) {
        if (s_files.load_busy) {
            s_files.load_busy = false;
            set_list_status("列表任务启动失败，请刷新");
        }
        return;
    }
    lv_timer_reset(s_files.read_timer);
    lv_timer_resume(s_files.read_timer);
}

static void files_request_reload(void)
{
    /* A printer switch invalidates old rows even while its command is finishing. */
    s_files.load_gen = ++s_files_generation;
    s_files.load_busy = true;
    files_cancel_read();
    /* Keep the clicked LVGL row alive until its event finishes. Hide the old
       rows immediately and release their data before starting a new listing. */
    lv_obj_add_flag(s_files.list, LV_OBJ_FLAG_HIDDEN);
    free(s_files.pending);
    s_files.pending = NULL;
    s_files.selected = -1;
    files_cover_clear();
    update_file_actions();
    update_path_label();
    lv_label_set_text(s_files.lbl_detail_name, tr("选择文件查看详情"));
    lv_label_set_text(s_files.lbl_detail_meta, "");
    bool connecting = s_files.src != FILES_SRC_TFCARD && ui_bambu_media_is_resolving();
    set_list_status(connecting ? "正在查找打印机…" : "正在读取文件…");
    lv_obj_clear_flag(s_files.lbl_empty, LV_OBJ_FLAG_HIDDEN);
    files_schedule_read();
}

static void on_storage(lv_event_t *e)
{
    if (s_files.start_busy || s_files.del_busy) return;
    files_src_t src = (files_src_t)(intptr_t)lv_event_get_user_data(e);
    if (src == s_files.src) {
        return;
    }
    s_files.src = src;
    strlcpy(s_files.directory, src == FILES_SRC_CACHE ? "cache" : "", sizeof(s_files.directory));
    storage_btn_set_selected((int)src);
    files_request_reload();
}

/* ── 开始打印：发送 → 等 result 应答（最多 5s）→ 按 ack 结果提示 ── */

static void start_print_ui_done(void *p)
{
    files_start_ctx_t *ctx = p;
    files_finish_action(ctx);
    if (!ctx || !s_files_alive || ctx->gen != s_files.op_gen) {
        free(ctx);
        return;
    }
    s_files.start_busy = false;
    if (pm_page_is_top(&page_files)) ui_loading_hide();
    if (s_files.load_busy) {
        free(ctx);
        files_schedule_read();
        return;
    }
    if (ctx->send_fail) {
        ui_toast(tr("未能下发，请检查打印机连接和空闲状态"), UI_TOAST_ERROR);
    } else if (ctx->ack == BAMBU_ACK_OK) {
        ui_toast(tr("打印机已接受任务"), UI_TOAST_SUCCESS);
        if (pm_page_is_top(&page_files)) print_open_lan(s_files.read_only ? s_files.cloud_serial : NULL);
    } else if (ctx->ack == BAMBU_ACK_FAIL) {
        char buf[96];
        snprintf(buf, sizeof(buf), "%s: %s", tr("打印机拒绝"), ctx->result[0] ? ctx->result : "?");
        ui_toast(buf, UI_TOAST_ERROR);
    } else {
        ui_toast(tr("超时未确认，请查看打印机实际状态"), UI_TOAST_INFO);
    }
    free(ctx);
}

static void start_print_worker(void *arg)
{
    files_start_ctx_t *ctx = arg;
    esp_err_t err = bambu_service_start_sd_print(ctx->name, ctx->printer_generation);
    if (err != ESP_OK) {
        ctx->ack = BAMBU_ACK_FAIL;
        ctx->send_fail = true;
    } else {
        uint32_t seq = bambu_service_last_seq();
        ctx->ack = bambu_service_wait_ack(seq, 5000, ctx->result, sizeof(ctx->result));
    }
    files_post_completion(start_print_ui_done, ctx);
    vTaskDelete(NULL);
}

static void files_request_reload(void);
static void upload_release(files_upload_ctx_t *ctx)
{
    taskENTER_CRITICAL();bool last=--ctx->refs==0;taskEXIT_CRITICAL();
    if(last){memset(&ctx->cfg,0,sizeof(ctx->cfg));free(ctx);}
}
static void upload_cancel(files_upload_ctx_t *ctx)
{
    taskENTER_CRITICAL();
    ctx->cancel = true;
    taskEXIT_CRITICAL();
}

static bool upload_progress(uint32_t sent,uint32_t total,void *arg)
{
    files_upload_ctx_t *ctx=arg;
    taskENTER_CRITICAL();ctx->sent=sent;ctx->total=total;bool keep=!ctx->cancel;taskEXIT_CRITICAL();
    return keep;
}
static void upload_worker(void *arg)
{
    files_upload_ctx_t *ctx=arg;
    esp_err_t err=bambu_ftp_upload_file(&ctx->cfg,ctx->local,ctx->remote,upload_progress,ctx);
    files_finish_action(ctx);
    taskENTER_CRITICAL();ctx->err=err;ctx->done=true;taskEXIT_CRITICAL();
    upload_release(ctx);vTaskDelete(NULL);
}
static void upload_tick(lv_timer_t *timer)
{
    files_upload_ctx_t *ctx=s_files.upload;
    if(!ctx)return;
    taskENTER_CRITICAL();bool done=ctx->done;uint32_t sent=ctx->sent,total=ctx->total;esp_err_t err=ctx->err;taskEXIT_CRITICAL();
    if (!s_files.load_busy) {
        char text[64];
        snprintf(text, sizeof(text), tr("上传 %lu / %lu KB"), (unsigned long)(sent / 1024), (unsigned long)(total / 1024));
        lv_label_set_text(s_files.lbl_storage, text);
    }
    if(!done)return;
    s_files.upload=NULL;s_files.upload_timer=NULL;s_files.start_busy=false;lv_timer_delete(timer);
    upload_release(ctx);
    if (s_files.load_busy) {
        files_schedule_read();
        return;
    }
    if(err==ESP_OK){ui_toast(tr("上传完成，可在缓存中选择打印"),UI_TOAST_SUCCESS);s_files.src=FILES_SRC_CACHE;storage_btn_set_selected(0);
        s_files.selected = -1;
        update_file_actions();
        files_request_reload();}
    else ui_toast(err==ESP_ERR_INVALID_STATE?tr("已取消或同名文件已存在"):tr("上传失败，请检查连接和存储空间"),UI_TOAST_ERROR);
}
static void start_upload(const bambu_ftp_entry_t *entry)
{
    files_upload_ctx_t *ctx=calloc(1,sizeof(*ctx));if(!ctx)return;
    if(bambu_service_copy_lan_config(&ctx->cfg)!=ESP_OK){free(ctx);return;}
    const char *base=strrchr(entry->name,'/');base=base?base+1:entry->name;
    if(snprintf(ctx->remote,sizeof(ctx->remote),"cache/%s",base)>=(int)sizeof(ctx->remote)){free(ctx);return;}
    snprintf(ctx->local,sizeof(ctx->local),"%s",entry->name);ctx->refs=2;
    if (!files_begin_action(ctx)) {
        memset(&ctx->cfg, 0, sizeof(ctx->cfg));
        free(ctx);
        return;
    }
    s_files.upload=ctx;s_files.start_busy=true;
    s_files.upload_timer=lv_timer_create(upload_tick,200,NULL);
    if(!s_files.upload_timer || xTaskCreate(upload_worker,"bambu_upload",BAMBU_FTP_TASK_STACK,ctx,5,NULL)!=pdPASS){
        if(s_files.upload_timer)lv_timer_delete(s_files.upload_timer);
        s_files.upload_timer=NULL;s_files.upload=NULL;s_files.start_busy=false;
        files_finish_action(ctx);
        upload_release(ctx);upload_release(ctx);
        ui_toast(tr("任务启动失败"),UI_TOAST_ERROR);
    }
}

static void confirm_sd_print(void *arg)
{
    const files_start_ctx_t *confirmed = arg;
    const bambu_ftp_entry_t *entry = files_current_entry();
    if (!s_files_alive || !pm_page_is_top(&page_files) || confirmed->gen != s_files.load_gen ||
        s_files.start_busy || s_files.load_busy || s_files.del_busy ||
        !entry || entry->directory || strcmp(entry->name, confirmed->name)) return;

    files_start_ctx_t *ctx = malloc(sizeof(*ctx));
    if (!ctx) {
        ui_toast(tr("任务启动失败"), UI_TOAST_ERROR);
        return;
    }
    *ctx = *confirmed;
    ctx->gen = s_files.op_gen;
    if (!files_begin_action(ctx)) {
        free(ctx);
        return;
    }
    s_files.start_busy = true;
    ui_loading_show(true);
    if (xTaskCreate(start_print_worker, "bambu_start", 6144, ctx, 5, NULL) != pdPASS) {
        files_finish_action(ctx);
        s_files.start_busy = false;
        ui_loading_hide();
        free(ctx);
        ui_toast(tr("任务启动失败"), UI_TOAST_ERROR);
    }
}

static void open_lan_print(void *arg)
{
    (void)arg;
    if (!pm_page_is_top(&page_files)) return;
    s_files.reload_after_connect = true;
    print_open_lan(s_files.read_only ? s_files.cloud_serial : NULL);
}

static void on_connect_storage(lv_event_t *event)
{
    (void)event;
    open_lan_print(NULL);
}

static void on_open_lan_print(void *arg)
{
    (void)arg;
    (void)ui_post(open_lan_print, NULL);
}

static void on_start_print(lv_event_t *e)
{
    (void)e;
    if (s_files.upload) {
        upload_cancel(s_files.upload);
        ui_toast(tr("正在取消上传"), UI_TOAST_INFO);
        return;
    }
    if (s_files.start_busy || s_files.load_busy || s_files.del_busy) return;
    if (files_action_busy()) {
        ui_toast(tr("文件操作处理中，请稍候"), UI_TOAST_INFO);
        return;
    }
    const bambu_ftp_entry_t *entry = files_current_entry();
    if (!entry || entry->directory) return;
    if (s_files.src == FILES_SRC_TFCARD) {
        if (s_files.read_only) return;
        bambu_svc_snapshot_t snap;
        bambu_service_snapshot(&snap);
        if (!snap.connected) {
            ui_toast(tr("请先连接打印机"), UI_TOAST_ERROR);
            return;
        }
        start_upload(entry);
        return;
    }
    if (!bambu_ftp_is_printable_path(entry->name)) return;

    char printer[48];
    uint32_t generation;
    esp_err_t ready = bambu_service_prepare_sd_print(s_files.pending->printer_serial,
                                                    &generation, printer, sizeof(printer));
    if (ready == BAMBU_ERR_CONFIRM_MODE || ready == BAMBU_ERR_MQTT_REJECTED) {
        ui_bambu_command_result(ready,"打印");
        return;
    }
    if (ready == ESP_ERR_INVALID_STATE) {
        ui_toast(tr("打印机未空闲，暂不能启动新任务"), UI_TOAST_INFO);
        return;
    }
    if (ready != ESP_OK) {
        ui_confirm_dialog(tr("连接打印机"), tr("请先通过局域网连接这台打印机，再从 TF 卡选择文件打印。"),
                          tr("去连接"), on_open_lan_print, NULL);
        return;
    }

    s_confirm_print.gen = s_files.load_gen;
    s_confirm_print.printer_generation = generation;
    strlcpy(s_confirm_print.name, entry->name, sizeof(s_confirm_print.name));
    const char *base = strrchr(entry->name, '/');
    base = base ? base + 1 : entry->name;
    char plate[40] = "";
    if (files_name_is_3mf(base))
        snprintf(plate, sizeof(plate), "\n%s %d", tr("打印盘"), bambu_service_project_plate(base));
    snprintf(s_confirm_print_body, sizeof(s_confirm_print_body), "%s\n/%s%s\n%s", printer,
             entry->name, plate, tr("请确认文件已切片并适配这台打印机。"));
    ui_confirm_dialog(tr("确认打印"), s_confirm_print_body, tr("开始打印"),
                      confirm_sd_print, &s_confirm_print);
}

/* ── 删除文件：ui_confirm_dialog 确认 → FTPS DELE → 重载列表 ──
 * 对话框不拷贝文本指针 → 用页面静态缓冲（Files 单例 + modal 互斥，无重入） */
static uint32_t s_del_list_gen;
static char s_del_name[BAMBU_FTP_NAME_MAX];
static char s_del_body[BAMBU_FTP_NAME_MAX + 128];
static char s_del_serial[sizeof(((bambu_lan_config_t *)0)->serial)];

static void files_request_reload(void);

static void del_ui_done(void *p)
{
    files_del_ctx_t *ctx = p;
    files_finish_action(ctx);
    if (!ctx || !s_files_alive || ctx->gen != s_files.op_gen) {
        free(ctx);
        return;
    }
    s_files.del_busy = false;
    if (pm_page_is_top(&page_files)) ui_loading_hide();
    if (s_files.load_busy) {
        free(ctx);
        files_schedule_read();
        return;
    }
    if (ctx->err == ESP_OK) {
        char buf[112];
        snprintf(buf, sizeof(buf), "%s", tr("已删除，正在刷新"));
        ui_toast(buf, UI_TOAST_SUCCESS);
        free(ctx);
        files_request_reload();
        return;
    }
    char buf[96];
    if (ctx->err == ESP_ERR_INVALID_RESPONSE) {
        snprintf(buf, sizeof(buf), "%s", tr("访问码错误或 FTPS 拒绝"));
    } else if (ctx->err == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST) {
        snprintf(buf, sizeof(buf), "%s", tr("无法连接 FTPS :990"));
    } else {
        snprintf(buf, sizeof(buf), "%s", tr("删除失败（打印机正占用该文件？）"));
    }
    ui_toast(buf, UI_TOAST_ERROR);
    free(ctx);
}

static void del_worker(void *arg)
{
    files_del_ctx_t *ctx = arg;
    ctx->err = bambu_ftp_delete_file(&ctx->printer, ctx->name);
    memset(&ctx->printer, 0, sizeof(ctx->printer));
    files_post_completion(del_ui_done, ctx);
    vTaskDelete(NULL);
}

static void del_spawn(const char *name)
{
    if (s_files.del_busy) return;
    if (files_action_busy()) {
        ui_toast(tr("文件操作处理中，请稍候"), UI_TOAST_INFO);
        return;
    }
    files_del_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        ui_toast(tr("删除失败"), UI_TOAST_ERROR);
        return;
    }
    if (!ui_bambu_copy_media_config(NULL, &ctx->printer) ||
        strcasecmp(ctx->printer.serial, s_del_serial)) {
        free(ctx);
        ui_toast(tr("打印机已切换，请刷新后重试"), UI_TOAST_ERROR);
        return;
    }
    ctx->printer.verify_printer = true;
    ctx->gen = s_files.op_gen;
    snprintf(ctx->name, sizeof(ctx->name), "%s", name);
    if (!files_begin_action(ctx)) {
        memset(&ctx->printer, 0, sizeof(ctx->printer));
        free(ctx);
        return;
    }

    s_files.del_busy = true;
    ui_loading_show(true);
    if (xTaskCreate(del_worker, "bambu_del", BAMBU_FTP_TASK_STACK, ctx, 5, NULL) != pdPASS) {
        files_finish_action(ctx);
        s_files.del_busy = false;
        ui_loading_hide();
        free(ctx);
        ui_toast(tr("删除失败"), UI_TOAST_ERROR);
    }
}

static void on_del_ok(void *ctx)
{
    (void)ctx;
    const bambu_ftp_entry_t *entry = files_current_entry();
    if (pm_page_is_top(&page_files) && !s_files.read_only && !s_files.load_busy &&
        s_del_list_gen == s_files.load_gen && !s_files.start_busy && !s_files.del_busy &&
        entry && !entry->directory && !strcmp(s_del_name, entry->name) &&
        !strcasecmp(s_del_serial, s_files.pending->printer_serial))
        del_spawn(s_del_name);
}

static void on_delete_file(lv_event_t *e)
{
    (void)e;
    if (s_files.read_only) return;
    if (!s_files.pending || s_files.selected < 0 ||
        (size_t)s_files.selected >= s_files.pending->count) {
        ui_toast(tr("请选择文件"), UI_TOAST_INFO);
        return;
    }
    if (s_files.src==FILES_SRC_TFCARD || s_files.start_busy || s_files.del_busy || s_files.load_busy) {
        return;
    }
    snprintf(s_del_name, sizeof(s_del_name), "%s",
             s_files.pending->entries[s_files.selected].name);
    if (!s_files.pending->printer_serial[0]) return;
    s_del_list_gen = s_files.load_gen;
    strlcpy(s_del_serial, s_files.pending->printer_serial, sizeof(s_del_serial));
    snprintf(s_del_body, sizeof(s_del_body), "%s\n%s\n%s", s_del_serial, s_del_name,
             tr("将从打印机存储删除，不可恢复"));
    ui_confirm_dialog(tr("删除文件"), s_del_body, tr("删除"), on_del_ok, NULL);
}

static void on_refresh_list(lv_event_t *e)
{
    (void)e;
    if (s_files.load_busy || s_files.start_busy || s_files.del_busy) return;
    if (s_files.src != FILES_SRC_TFCARD) ui_bambu_retry_media();
    files_request_reload();
}

static void files_retranslate_static(void)
{
    if (s_files.lbl_path && lv_obj_is_valid(s_files.lbl_path)) update_path_label();
    if (s_files.btn_start_print && lv_obj_is_valid(s_files.btn_start_print)) update_file_actions();
    static const char *const stor_keys[] = { "缓存", "打印机存储", "本机TF卡" };
    for (int i = 0; i < 3; i++) {
        if (!s_files.storage_btns[i] || !lv_obj_is_valid(s_files.storage_btns[i])) {
            continue;
        }
        lv_obj_t *lb = lv_obj_get_child(s_files.storage_btns[i], 1);
        if (lb) {
            lv_label_set_text(lb, tr(stor_keys[i]));
        }
    }
    if (s_files.btn_refresh && lv_obj_is_valid(s_files.btn_refresh)) {
        lv_obj_t *lbl = lv_obj_get_child(s_files.btn_refresh, 0);
        if (lbl) {
            char refr_lbl[32];
            snprintf(refr_lbl, sizeof(refr_lbl), LV_SYMBOL_REFRESH " %s", tr("刷新"));
            lv_label_set_text(lbl, refr_lbl);
        }
    }
}

static void files_on_language(void *user_data)
{
    (void)user_data;
    files_retranslate_static();
    if (s_files.list_status_key) set_list_status(s_files.list_status_key);
    else if (s_files.pending) set_list_count(s_files.pending);
    for (unsigned i = 0; i < s_files.row_count; ++i) s_files.row_index[i] = -1;
    update_file_rows();
    if (s_files.pending && s_files.selected >= 0 &&
        (size_t)s_files.selected < s_files.pending->count)
        update_detail_labels(&s_files.pending->entries[s_files.selected]);
    else
        lv_label_set_text(s_files.lbl_detail_name, tr("选择文件查看详情"));
}

static void files_destroy_page(void *user_data)
{
    (void)user_data;
    bambu_scroll_pause(s_files.root);
    s_files_alive = false;
    if (s_files.visible) {
        files_cancel_read();
        if (s_files.start_busy || s_files.del_busy) ui_loading_hide();
    }
    s_files.visible = false;
    if (s_files.read_timer) {
        lv_timer_delete(s_files.read_timer);
        s_files.read_timer = NULL;
    }
    if (s_files.upload) {
        upload_cancel(s_files.upload);
        upload_release(s_files.upload);
        s_files.upload = NULL;
    }
    if(s_files.upload_timer){lv_timer_delete(s_files.upload_timer);s_files.upload_timer=NULL;}
    s_files.op_gen = s_files.load_gen = ++s_files_generation;
    if (s_files.pending) {
        free(s_files.pending);
        s_files.pending = NULL;
    }
    files_cover_clear();
}

static void files_build_list_column(lv_obj_t *list_card)
{
    lv_obj_set_style_bg_color(list_card, UI_COLOR_CARD, 0);
    lv_obj_set_flex_flow(list_card, LV_FLEX_FLOW_COLUMN);
    lv_obj_t *hdr = ui_create_row(list_card);
    s_files.lbl_path = ui_create_label(hdr, path_title_for_src(FILES_SRC_SDCARD), UI_FONT_CAPTION,
                                       UI_COLOR_TEXT_SEC);
    lv_obj_set_flex_grow(s_files.lbl_path, 1);
    lv_label_set_long_mode(s_files.lbl_path, LV_LABEL_LONG_DOT);
    s_files.btn_parent = ui_create_btn_bind(hdr, "上一级", LV_SIZE_CONTENT, ui_land_btn_h_sm(),
                                       UI_BTN_SUBTLE, on_parent_directory, NULL);
    lv_obj_add_flag(s_files.btn_parent, LV_OBJ_FLAG_HIDDEN);
    char refr_lbl[32];
    snprintf(refr_lbl, sizeof(refr_lbl), LV_SYMBOL_REFRESH " %s", tr("刷新"));
    s_files.btn_refresh = ui_create_btn(hdr, refr_lbl, LV_SIZE_CONTENT, ui_land_btn_h_sm(),
                                        UI_BTN_SUBTLE, on_refresh_list, NULL);

    s_files.lbl_empty = ui_create_label(list_card, "", UI_FONT_BODY, UI_COLOR_TEXT_SEC);
    lv_obj_set_width(s_files.lbl_empty, LV_PCT(100));
    lv_label_set_long_mode(s_files.lbl_empty, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_files.lbl_empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_ver(s_files.lbl_empty, UI_PAD, 0);
    lv_obj_add_flag(s_files.lbl_empty, LV_OBJ_FLAG_HIDDEN);

    s_files.btn_connect = ui_create_btn_bind(list_card, "连接打印机", LV_PCT(100),
                                              UI_BTN_H_SM, UI_BTN_OUTLINE, on_connect_storage, NULL);
    lv_obj_add_flag(s_files.btn_connect, LV_OBJ_FLAG_HIDDEN);

    s_files.list = lv_obj_create(list_card);
    lv_obj_remove_style_all(s_files.list);
    lv_obj_set_width(s_files.list, LV_PCT(100));
    lv_obj_set_flex_grow(s_files.list, 1);
    lv_obj_set_style_min_height(s_files.list, 120, 0);
    lv_obj_add_flag(s_files.list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(s_files.list, LV_DIR_VER);
    bambu_scroll_bind(s_files.list, UI_COLOR_CARD);
    lv_obj_add_event_cb(s_files.list, on_file_list_scroll, LV_EVENT_SCROLL, NULL);

    s_files.list_content = lv_obj_create(s_files.list);
    lv_obj_remove_style_all(s_files.list_content);
    lv_obj_set_size(s_files.list_content, LV_PCT(100), 1);
    lv_obj_clear_flag(s_files.list_content, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
}

static void files_build_detail_panel(lv_obj_t *detail)
{
    const bool land = ui_screen_is_landscape();

    lv_obj_set_style_bg_color(detail, UI_COLOR_CARD, 0);
    s_files.lbl_detail_name = ui_create_label(detail, tr("选择文件查看详情"), UI_FONT_BODY, UI_COLOR_TEXT);
    lv_label_set_long_mode(s_files.lbl_detail_name, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(s_files.lbl_detail_name, LV_PCT(100));
    s_files.preview = lv_obj_create(detail);
    lv_obj_set_width(s_files.preview, LV_PCT(100));
    if (land) {
        lv_obj_set_height(s_files.preview, LV_PCT(100));
        lv_obj_set_flex_grow(s_files.preview, 1);
        lv_obj_set_style_min_height(s_files.preview, 96, 0);
    } else {
        lv_obj_set_height(s_files.preview, 140);
    }
    lv_obj_set_style_bg_color(s_files.preview, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_radius(s_files.preview, 12, 0);
    lv_obj_clear_flag(s_files.preview, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_files.preview, on_expand_cover, LV_EVENT_CLICKED, NULL);
    s_files.lbl_preview_ph = ui_create_label(s_files.preview, LV_SYMBOL_IMAGE, UI_FONT_SYMBOL,
                                             UI_COLOR_TEXT_SEC);
    lv_obj_center(s_files.lbl_preview_ph);
    s_files.img_preview = lv_image_create(s_files.preview);
    lv_obj_center(s_files.img_preview);
    lv_obj_add_flag(s_files.img_preview, LV_OBJ_FLAG_HIDDEN);
    s_files.btn_expand_preview = ui_create_btn_bind(s_files.preview, "全屏", LV_SIZE_CONTENT,
                                                    40, UI_BTN_SUBTLE, on_expand_cover, NULL);
    lv_obj_align(s_files.btn_expand_preview, LV_ALIGN_BOTTOM_RIGHT, -6, -6);
    lv_obj_add_flag(s_files.btn_expand_preview, LV_OBJ_FLAG_HIDDEN);
    s_files.lbl_detail_meta = ui_create_label(detail, "", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
}

/* This row is a sibling of the scrolling content in both orientations. */
static void files_build_actions(lv_obj_t *root)
{
    lv_obj_t *row = ui_create_row(root);
    s_files.actions = row;
    lv_obj_set_style_bg_color(row, UI_COLOR_CARD, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(row, LV_BORDER_SIDE_TOP, 0);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, UI_COLOR_BORDER, 0);
    lv_obj_set_style_pad_hor(row, UI_PAD, 0);
    lv_obj_set_style_pad_ver(row, 6, 0);
    lv_obj_set_style_pad_column(row, UI_PAD_SM, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    s_files.btn_start_print = ui_create_btn_bind(row, "开始打印", 0, 44,
                                            UI_BTN_FILLED, on_start_print, NULL);
    s_files.btn_delete_file = ui_create_btn_bind(row, "删除文件", 0, 44,
                                                 UI_BTN_OUTLINE, on_delete_file, NULL);
    lv_obj_set_flex_grow(s_files.btn_start_print, 2);
    lv_obj_set_flex_grow(s_files.btn_delete_file, 1);
    lv_obj_set_style_text_color(lv_obj_get_child(s_files.btn_delete_file, 0), UI_COLOR_DANGER, 0);
    lv_obj_set_style_border_color(s_files.btn_delete_file, UI_COLOR_DANGER, 0);
}

static void files_build_storage_btns(lv_obj_t *parent, bool portrait)
{
    if (portrait) {
        lv_obj_t *stor = ui_create_row(parent);
        lv_obj_set_style_pad_column(stor, UI_PAD_SM, 0);
        for (int i = 0; i < 3; i++) {
            lv_obj_t *cell = lv_obj_create(stor);
            lv_obj_remove_style_all(cell);
            lv_obj_set_flex_grow(cell, 1);
            lv_obj_set_height(cell, LV_SIZE_CONTENT);
            lv_obj_clear_flag(cell, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t *btn = NULL;
            if (i == 0) {
                btn = ui_bambu_storage_nav_btn(cell, LV_SYMBOL_DRIVE, tr("缓存"), false, on_storage,
                                               (void *)(intptr_t)FILES_SRC_CACHE);
            } else if (i == 1) {
                btn = ui_bambu_storage_nav_btn(cell, LV_SYMBOL_SD_CARD, tr("打印机存储"), true, on_storage,
                                               (void *)(intptr_t)FILES_SRC_SDCARD);
            } else {
                btn = ui_bambu_storage_nav_btn(cell, LV_SYMBOL_WIFI, tr("本机TF卡"), false, on_storage,
                                               (void *)(intptr_t)FILES_SRC_TFCARD);
            }
            s_files.storage_btns[i] = btn;
        }
        s_files.lbl_storage = ui_create_label_bind(parent, "加载中…", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
        storage_btn_set_selected(FILES_SRC_SDCARD);
        return;
    }

    lv_obj_set_width(parent, LV_PCT(20));
    lv_obj_set_height(parent, LV_PCT(100));
    s_files.storage_btns[0] =
        ui_bambu_storage_nav_btn(parent, LV_SYMBOL_DRIVE, tr("缓存"), false, on_storage,
                                 (void *)(intptr_t)FILES_SRC_CACHE);
    s_files.storage_btns[1] =
        ui_bambu_storage_nav_btn(parent, LV_SYMBOL_SD_CARD, tr("打印机存储"), true, on_storage,
                                 (void *)(intptr_t)FILES_SRC_SDCARD);
    s_files.storage_btns[2] =
        ui_bambu_storage_nav_btn(parent, LV_SYMBOL_WIFI, tr("本机TF卡"), false, on_storage,
                                 (void *)(intptr_t)FILES_SRC_TFCARD);
    storage_btn_set_selected(FILES_SRC_SDCARD);
    s_files.lbl_storage = ui_create_label_bind(parent, "加载中…", UI_FONT_CAPTION, UI_COLOR_TEXT_SEC);
}

static void sync_media_view(void)
{
    const char *serial = ui_bambu_media_cloud_serial();
    s_files.read_only = serial != NULL;
    strlcpy(s_files.cloud_serial, serial ? serial : "", sizeof(s_files.cloud_serial));
    update_file_actions();
}

static void files_on_pause(void *user_data)
{
    (void)user_data;
    if (s_files.cover_viewer) ui_modal_close(s_files.cover_viewer);
    bambu_scroll_pause(s_files.root);
    s_files.visible = false;
    files_cancel_read();
    if (s_files.read_timer) lv_timer_pause(s_files.read_timer);
}

static void files_on_leave(void *user_data)
{
    (void)user_data;
    /* A cached tab keeps its folder, but its rows and decoded cover would
       compete with the live camera for large contiguous heap blocks. */
    files_cancel_read();
    s_files.load_gen = ++s_files_generation;
    s_files.load_busy = false;
    list_clear();
    free(s_files.pending);
    s_files.pending = NULL;
    s_files.selected = -1;
    files_cover_clear();
}

static void files_on_resume(void *user_data)
{
    (void)user_data;
    bambu_preview_release_idle();
    bambu_scroll_resume(s_files.root);
    s_files.visible = true;
    const char *serial = ui_bambu_media_cloud_serial();
    bool changed = s_files.read_only != (serial != NULL) ||
                   strcmp(s_files.cloud_serial, serial ? serial : "");
    if (!serial && s_files.pending && s_files.pending->printer_serial[0]) {
        bambu_lan_config_t lan;
        if (!ui_bambu_copy_media_config(NULL, &lan) ||
            strcasecmp(lan.serial, s_files.pending->printer_serial)) changed = true;
        memset(&lan, 0, sizeof(lan));
    }
    sync_media_view();
    bool reload_after_connect = s_files.reload_after_connect;
    s_files.reload_after_connect = false;
    if (changed && s_files.src != FILES_SRC_TFCARD) {
        s_files.src = FILES_SRC_SDCARD;
        s_files.directory[0] = 0;
        storage_btn_set_selected(FILES_SRC_SDCARD);
        files_request_reload();
        return;
    }
    if ((!s_files.pending && !s_files.load_busy) || reload_after_connect)
        files_request_reload();
    else files_schedule_read();
}

static lv_obj_t *files_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_files, 0, sizeof(s_files));
    s_files_alive = true;
    s_files.op_gen = ++s_files_generation;
    s_files.src = FILES_SRC_SDCARD;
    s_files.selected = -1;

    const bool land = ui_screen_is_landscape();

    lv_obj_t *root = ui_create_page_root(parent);
    s_files.root = root;
    lv_obj_set_style_pad_row(root, 0, 0);
    lv_obj_set_style_bg_color(root, UI_COLOR_BG, 0);
    lv_obj_t *content = ui_create_content(root);
    ui_create_tab_root_header_bind(content, "设备存储", NULL);
    if(land)files_build_storage_btns(content,true);

    lv_obj_set_flex_grow(content, 1);
    lv_obj_set_style_min_height(content, 0, 0);

    if (!land) {
        lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        bambu_scroll_bind(content, UI_COLOR_BG);
        lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(content, UI_PAD_SM, 0);

        lv_obj_t *stor_card = ui_create_card(content);
        lv_obj_set_style_bg_color(stor_card, UI_COLOR_CARD, 0);
        files_build_storage_btns(stor_card, true);

        lv_obj_t *list_card = ui_create_card(content);
        lv_obj_set_width(list_card, LV_PCT(100));
        lv_obj_set_height(list_card, ui_page_body_h() / 2);
        files_build_list_column(list_card);

        lv_obj_t *detail = ui_create_card(content);
        lv_obj_set_width(detail, LV_PCT(100));
        files_build_detail_panel(detail);
    } else {
        lv_obj_clear_flag(content, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *row = lv_obj_create(content);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, LV_PCT(100));
        lv_obj_set_flex_grow(row, 1);
        lv_obj_set_style_min_height(row, 0, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_style_pad_column(row, UI_PAD_SM, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);



        lv_obj_t *list_card = ui_create_card(row);
        lv_obj_set_flex_grow(list_card, 1);
        lv_obj_set_height(list_card, LV_PCT(100));
        lv_obj_set_style_min_height(list_card, 0, 0);
        files_build_list_column(list_card);

        lv_obj_t *detail = ui_create_card(row);
        lv_obj_set_width(detail, LV_PCT(36));
        lv_obj_set_height(detail, LV_PCT(100));
        files_build_detail_panel(detail);
    }

    files_build_actions(root);
    sync_media_view();
    return root;
}

const page_t page_files = {
    .name = "文件",
    .create = files_create,
    .destroy = files_destroy_page,
    .on_language = files_on_language,
    .on_pause = files_on_pause,
    .on_leave = files_on_leave,
    .on_resume = files_on_resume,
    .cache = PM_CACHE_KEEP_ALIVE,
    .user_data = NULL,
};
