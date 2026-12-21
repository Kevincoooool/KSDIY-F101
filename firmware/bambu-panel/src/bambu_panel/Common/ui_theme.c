/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store  : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - UI 主题实现
 *
 * 1. 中文字体: FreeType 矢量(voice_call.ttf, 全字形覆盖)优先, 失败回退 BSP
 *    点阵 myFont; 两者都挂 montserrat fallback 补 LV_SYMBOL_* 图标混排。
 *    启动即后台预载 TTF(与显示初始化并行), 主题初始化时未完成则先用点阵,
 *    预载完成后 80ms 定时器热升级 + 全屏重绘（UI 不阻塞秒开）。
 * 2. 产品级 Toast 与确认对话框。
 */
#include "ui_theme.h"
#include "ui_symbol_font.h"

#include "i18n.h"
#include "ui_modal.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "ui_theme";

/* ──────────────────── 配色方案（暗色/亮色） ──────────────────── */

const ui_palette_t g_ui_pal_dark = {
    .bg        = LV_COLOR_MAKE(0x14, 0x14, 0x14),
    .bg_bar    = LV_COLOR_MAKE(0x1C, 0x1C, 0x1C),
    .card      = LV_COLOR_MAKE(0x23, 0x23, 0x23),
    .card_hi   = LV_COLOR_MAKE(0x30, 0x30, 0x30),
    .primary   = LV_COLOR_MAKE(0x00, 0xE6, 0x76),
    .accent    = LV_COLOR_MAKE(0x00, 0xE6, 0x76),
    .success   = LV_COLOR_MAKE(0x00, 0xAE, 0x42),
    .danger    = LV_COLOR_MAKE(0xE5, 0x4B, 0x4B),
    .warning   = LV_COLOR_MAKE(0xF0, 0x9A, 0x17),
    .text      = LV_COLOR_MAKE(0xF2, 0xF2, 0xF2),
    .text_sec  = LV_COLOR_MAKE(0xA3, 0xA3, 0xA3),
    .border    = LV_COLOR_MAKE(0x38, 0x38, 0x38),
    .control   = LV_COLOR_MAKE(0x38, 0x38, 0x38),
    .track     = LV_COLOR_MAKE(0x3A, 0x3A, 0x3A),
};

const ui_palette_t g_ui_pal_light = {
    .bg        = LV_COLOR_MAKE(0xEE, 0xF2, 0xF4),
    .bg_bar    = LV_COLOR_MAKE(0xFF, 0xFF, 0xFF),
    .card      = LV_COLOR_MAKE(0xFF, 0xFF, 0xFF),
    .card_hi   = LV_COLOR_MAKE(0xE6, 0xED, 0xF0),
    .primary   = LV_COLOR_MAKE(0x00, 0x64, 0x3D),
    .accent    = LV_COLOR_MAKE(0x00, 0x64, 0x3D),
    .success   = LV_COLOR_MAKE(0x00, 0x64, 0x3D),
    .danger    = LV_COLOR_MAKE(0xA8, 0x24, 0x30),
    .warning   = LV_COLOR_MAKE(0x85, 0x4B, 0x00),
    .text      = LV_COLOR_MAKE(0x16, 0x24, 0x2A),
    .text_sec  = LV_COLOR_MAKE(0x40, 0x51, 0x59),
    .border    = LV_COLOR_MAKE(0xBC, 0xCA, 0xCF),
    .control   = LV_COLOR_MAKE(0x70, 0x81, 0x87),
    .track     = LV_COLOR_MAKE(0xC7, 0xD4, 0xD9),
};

static ui_theme_mode_t s_mode = UI_THEME_DARK;

const ui_palette_t *ui_palette(void)
{
    return s_mode == UI_THEME_LIGHT ? &g_ui_pal_light : &g_ui_pal_dark;
}

void ui_theme_set_mode(ui_theme_mode_t mode)
{
    s_mode = mode;
}

ui_theme_mode_t ui_theme_get_mode(void)
{
    return s_mode;
}

/* ──────────────────── 中文字体（带符号回退） ──────────────────── */

lv_font_t ui_font_display; /* 40px 超大读数 */
lv_font_t ui_font_title;   /* 26px 标题 */
lv_font_t ui_font_list;    /* 22px 列表主标题 */
lv_font_t ui_font_body;    /* 20px 正文 */
lv_font_t ui_font_sub;     /* 18px 列表副标题 / 右侧当前值 */
lv_font_t ui_font_caption; /* 16px 小标签 */
lv_font_t ui_font_num;     /* 48px 大数字 */
lv_font_t ui_font_num_sm;  /* 30px 中数字 */

/* Font initialization is synchronous after lv_init; no preload task needed. */
void ui_theme_font_preload_async(void)
{
    /* The compressed font is unpacked once when the theme creates its fonts. */
}

#if LV_USE_FREETYPE
#include "src/libs/freetype/lv_freetype.h"
#include "src/misc/lv_fs_private.h"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_GZIP_H
#include FT_SYSTEM_H
extern const uint8_t ksdiy_ui_ttf_start[];
extern const uint8_t ksdiy_ui_ttf_end[];
extern const uint32_t ksdiy_ui_ttf_raw_size;
static uint8_t *s_ft_buf;
static lv_fs_path_ex_t s_ft_path;
static bool s_ft_path_ready;
static bool s_ft_ready;

static void *font_zip_alloc(FT_Memory memory, long size)
{
    (void)memory;
    return size > 0 ? lv_malloc((size_t)size) : NULL;
}

static void font_zip_free(FT_Memory memory, void *block)
{
    (void)memory;
    lv_free(block);
}

static void *font_zip_realloc(FT_Memory memory, long old_size,
                              long new_size, void *block)
{
    (void)memory;
    (void)old_size;
    return new_size > 0 ? lv_realloc(block, (size_t)new_size) : NULL;
}

/* The uncompressed TTF lives inside the active NOR RTOS image. Read it
 * through LVGL's small file cache. Lend its RAM copy to the camera only
 * after comparing every byte against the active, bounded TOC entry. */
#ifdef KSDIY_HOST_PREVIEW
/* The host embeds a font and has neither NOR partitions nor a DMA pool. */
#define BB_FONT_FILE "T:/bambu.ttf"
static bool bb_nor_font(uint32_t bytes) { (void)bytes; return false; }
void *bb_font_scratch(void) { return NULL; }
#else
#include <blkpart.h>
#include <env.h>
#include "hal_cache.h"
extern ssize_t blkpart_read(struct part *,uint32_t,uint32_t,void *);
extern const uint8_t __text_start__[];
extern const uint8_t ksdiy_ui_ttf_reserve_end[];
#include "ksdiy_ui_font.h"
extern uint8_t __hd_assets[];
static struct part *font_slot;
static uint32_t font_offset;
#define BB_FONT_FILE "T:/bambu.ttf"
void *bb_font_scratch(void)
{
    return font_slot ? (void *)ksdiy_ui_ttf_start : NULL;
}
static void *bb_open(lv_fs_drv_t *drv,const char *path,lv_fs_mode_t mode)
{
    (void)drv;
    if(mode!=LV_FS_MODE_RD || strcmp(path,"/bambu.ttf")) return NULL;
    return lv_malloc_zeroed(sizeof(uint32_t));
}
static lv_fs_res_t bb_close(lv_fs_drv_t *drv,void *f)
{
    (void)drv;lv_free(f);return LV_FS_RES_OK;
}
static lv_fs_res_t bb_read(lv_fs_drv_t *drv,void *f,void *buf,uint32_t n,uint32_t *got)
{
    (void)drv;
    uint32_t *pos=f,left=ksdiy_ui_ttf_raw_size-*pos;
    *got=0;
    if(n>left)n=left;
    if(n && blkpart_read(font_slot,font_offset+*pos,n,buf)!=(ssize_t)n)return LV_FS_RES_FS_ERR;
    *got=n;*pos+=n;return LV_FS_RES_OK;
}
static lv_fs_res_t bb_seek(lv_fs_drv_t *drv,void *f,uint32_t pos,lv_fs_whence_t how)
{
    (void)drv;
    uint32_t base=how==LV_FS_SEEK_SET?0:how==LV_FS_SEEK_CUR?*(uint32_t*)f:ksdiy_ui_ttf_raw_size;
    if(base+pos>ksdiy_ui_ttf_raw_size)return LV_FS_RES_INV_PARAM;
    *(uint32_t*)f=base+pos;return LV_FS_RES_OK;
}
static lv_fs_res_t bb_tell(lv_fs_drv_t *drv,void *f,uint32_t *pos)
{
    (void)drv;*pos=*(uint32_t*)f;return LV_FS_RES_OK;
}
bool hd_photo_read(const uint8_t *photo, size_t n, uint8_t *dst)
{
    uintptr_t a=(uintptr_t)photo,lo=(uintptr_t)__hd_assets,hi=(uintptr_t)ksdiy_ui_ttf_start;
    if (!n || a<lo || a>=hi || n>hi-a) return false;
    if (!font_slot) {memcpy(dst,photo,n);return true;}
    uint32_t delta=hi-a;
    return delta<=font_offset && blkpart_read(font_slot,font_offset-delta,n,dst)==(ssize_t)n;
}
static bool bb_nor_font(uint32_t bytes)
{
    const uint32_t reserve=(uint32_t)(ksdiy_ui_ttf_reserve_end-ksdiy_ui_ttf_start);
    if(reserve<KSDIY_BAMBU_FONT_RESERVE || ((uintptr_t)ksdiy_ui_ttf_start&4095))return false;
    struct part *b=get_part_by_name("bootB"),*part=get_part_by_name("bootA");
    if(b && b->bytes){
        if(fw_env_open())return false;
        const char *slot=fw_getenv("boot_partition");
        if(slot && !strcmp(slot,"bootB"))part=b;
        else if(!slot || strcmp(slot,"bootA"))part=NULL;
        fw_env_close();
    }
    uint32_t item[18];
    if(!part || blkpart_read(part,432,sizeof(item),item)!=sizeof(item) || memcmp(item,"rtos",5))return false;
    uint32_t rel=(uintptr_t)ksdiy_ui_ttf_start-(uintptr_t)__text_start__;
    if(item[16]>part->bytes || item[17]>part->bytes-item[16] || rel>item[17] || bytes>item[17]-rel)return false;
    uint32_t prefix=(uintptr_t)ksdiy_ui_ttf_start-(uintptr_t)__hd_assets;
    if (prefix<360448 || prefix>rel) return false;
    uint32_t offset=item[16]+rel;
    bytes+=prefix;
    uint8_t *check=lv_malloc(8192);
    if(!check)return false;
    bool valid=true;
    for(uint32_t i=0;i<bytes;i+=8192){
        uint32_t n=bytes-i<8192?bytes-i:8192;
        if(blkpart_read(part,offset-prefix+i,n,check)!=(ssize_t)n || memcmp(check,__hd_assets+i,n)){valid=false;break;}
    }
    lv_free(check);
    if(!valid)return false;
    static lv_fs_drv_t driver;
    lv_fs_drv_init(&driver);driver.letter='T';driver.cache_size=2048;
    driver.open_cb=bb_open;driver.close_cb=bb_close;driver.read_cb=bb_read;
    driver.seek_cb=bb_seek;driver.tell_cb=bb_tell;
    lv_fs_drv_register(&driver);
    hal_dcache_clean_invalidate((unsigned long)__hd_assets,reserve+prefix);
    font_offset=offset; font_slot=part;
    printf("[X2D] verified NOR font %u bytes\n",bytes);
    return true;
}

#endif

static bool font_buffer_init(void)
{
    if (s_ft_path_ready) return true;
    const uint32_t packed_size = (uint32_t)(ksdiy_ui_ttf_end - ksdiy_ui_ttf_start);
    FT_ULong raw_size = ksdiy_ui_ttf_raw_size;
    if(packed_size==raw_size){
        if(!bb_nor_font(packed_size)){
            printf("[X2D] font stays in memory, insufficient DMA workspace for 720p\n");
            s_ft_buf=(uint8_t *)ksdiy_ui_ttf_start;
            lv_fs_make_path_from_buffer(&s_ft_path,LV_FS_MEMFS_LETTER,s_ft_buf,packed_size);
        }
        s_ft_path_ready=true;
        return true;
    }
    struct FT_MemoryRec_ memory = {
        .user = NULL, .alloc = font_zip_alloc,
        .free = font_zip_free, .realloc = font_zip_realloc
    };
    s_ft_buf = lv_malloc((size_t)raw_size);
    if (!s_ft_buf) {
        ESP_LOGE(TAG, "FreeType font buffer allocation failed (%lu bytes)", raw_size);
        return false;
    }
    FT_Error error = FT_Gzip_Uncompress(&memory, s_ft_buf, &raw_size,
                                       ksdiy_ui_ttf_start, packed_size);
    if (error || raw_size != ksdiy_ui_ttf_raw_size) {
        ESP_LOGE(TAG, "FreeType font unpack failed: error=%d bytes=%lu", error, raw_size);
        lv_free(s_ft_buf);
        s_ft_buf = NULL;
        return false;
    }
    lv_fs_make_path_from_buffer(&s_ft_path, LV_FS_MEMFS_LETTER,
                               s_ft_buf, (uint32_t)raw_size);
    s_ft_path_ready = true;
    ESP_LOGI(TAG, "FreeType font unpacked: %u -> %lu bytes", packed_size, raw_size);
    return true;
}

static lv_font_t *ft_create_px(int px)
{
    if (!font_buffer_init()) return NULL;
    return lv_freetype_font_create(s_ft_buf ? (const char *)&s_ft_path : BB_FONT_FILE,
                                  LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                  px, LV_FREETYPE_FONT_STYLE_NORMAL);
}

static bool fonts_init_freetype(void)
{
    static const int sizes[] = {48, 40, 30, 26, 22, 20, 18, 16};
    lv_font_t *faces[8] = {0};
    lv_font_t *targets[] = {&ui_font_num, &ui_font_display, &ui_font_num_sm,
                           &ui_font_title, &ui_font_list, &ui_font_body,
                           &ui_font_sub, &ui_font_caption};
    if (s_ft_ready) return true;
    for (unsigned i = 0; i < 8; ++i) {
        faces[i] = ft_create_px(sizes[i]);
        if (!faces[i]) {
            for (unsigned j = 0; j < i; ++j) lv_freetype_font_delete(faces[j]);
            ESP_LOGE(TAG, "FreeType font create failed at %d px", sizes[i]);
            return false;
        }
    }
    for (unsigned i = 0; i < 8; ++i) {
        *targets[i] = *faces[i];
        targets[i]->fallback = ui_symbol_font(sizes[i]);
    }
    s_ft_ready = true;
    ESP_LOGI(TAG, "FreeType embedded voice_call.ttf: %u bytes, 48/40/30/26/22/20/18/16 px",
             (unsigned)ksdiy_ui_ttf_raw_size);
    return true;
}

bool ui_theme_freetype_ready(void)
{
    return s_ft_ready;
}

const lv_font_t *ui_theme_acquire_font_px(int px)
{
    static struct { int px; lv_font_t *font; } cache[8];
    if (px <= 0 || !s_ft_ready) return NULL;
    for (unsigned i = 0; i < 8; ++i)
        if (cache[i].font && cache[i].px == px) return cache[i].font;
    for (unsigned i = 0; i < 8; ++i) {
        if (!cache[i].font) {
            lv_font_t *font = ft_create_px(px);
            if (!font) return NULL;
            font->fallback = ui_symbol_font(px);
            cache[i].px = px;
            cache[i].font = font;
            return font;
        }
    }
    ESP_LOGW(TAG, "FreeType extra-size cache full (%d px)", px);
    return NULL; /* Existing fonts may still be referenced by widgets. */
}
#else
bool ui_theme_freetype_ready(void) { return false; }
const lv_font_t *ui_theme_acquire_font_px(int px) { (void)px; return NULL; }
#endif

/* FreeType 不可用时回退到 BSP 的 24 和 20px 点阵中文。 */
LV_FONT_DECLARE(bambu_settings_font_20);
static void theme_init_fallback(void)
{
    ui_font_num = lv_font_montserrat_48;
    ui_font_num_sm = lv_font_montserrat_28;

    ui_font_display = bambu_settings_font_20;
    ui_font_display.fallback = ui_symbol_font(48);


    ui_font_title = bambu_settings_font_20;
    ui_font_title.fallback = ui_symbol_font(26);


    ui_font_list = bambu_settings_font_20;
    ui_font_list.fallback = ui_symbol_font(22);


    ui_font_body = bambu_settings_font_20;
    ui_font_body.fallback = ui_symbol_font(20);


    ui_font_sub = bambu_settings_font_20;
    ui_font_sub.fallback = ui_symbol_font(18);


    ui_font_caption = bambu_settings_font_20;   /* 原用 myFont_14，为省 flash 合并到 20px */
    ui_font_caption.fallback = ui_symbol_font(16);


    ESP_LOGI(TAG, "theme fallback ready (settings bitmap + montserrat fallback)");
}

static void fonts_init_native(void)
{
#if LV_USE_FREETYPE
    if (fonts_init_freetype()) {
        ESP_LOGI(TAG, "theme ready (FreeType + symbol fallback)");
        return;
    }
    ESP_LOGW(TAG, "FreeType unavailable, using bitmap fallback");
#endif
    theme_init_fallback();
}

void ui_theme_apply_lvgl(void)
{
#if LV_USE_THEME_DEFAULT
    lv_display_t *disp = lv_display_get_default();
    if (disp) lv_theme_default_init(disp, UI_COLOR_PRIMARY, UI_COLOR_ACCENT,
                                    ui_theme_get_mode() != UI_THEME_LIGHT, UI_FONT_BODY);
#endif
    lv_obj_t *screen = lv_scr_act();
    if (screen) lv_obj_set_style_text_font(screen, UI_FONT_BODY, 0);
}
void ui_theme_init(void)
{
    fonts_init_native();
    ui_theme_apply_lvgl();
}

/* ──────────────────── Toast ──────────────────── */

static lv_obj_t *s_toast = NULL;

static void toast_set_opa_cb(void *var, int32_t v)
{
    lv_obj_t *obj = (lv_obj_t *)var;
    lv_obj_set_style_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(obj, (lv_opa_t)v, 0);
}

/* A replacement must never inherit the previous toast's expiry. */
static void toast_deleted(lv_event_t *e)
{
    if (lv_event_get_target(e) == s_toast) s_toast = NULL;
}

void ui_toast(const char *text, ui_toast_type_t type)
{
    /* 挂顶层图层并置顶：盖过 Modal / 键盘（DESIGN §9，Toast 最高 z） */
    lv_obj_t *layer = lv_layer_top();
    if (!layer) return;

    /* 已有 toast 先移除，保持单例 */
    if (s_toast) {
        lv_obj_delete(s_toast);
        s_toast = NULL;
    }

    lv_color_t accent;
    const char *icon;
    switch (type) {
    case UI_TOAST_SUCCESS: accent = UI_COLOR_SUCCESS; icon = LV_SYMBOL_OK " "; break;
    case UI_TOAST_ERROR:   accent = UI_COLOR_DANGER;  icon = LV_SYMBOL_CLOSE " "; break;
    default:               accent = UI_COLOR_ACCENT;  icon = LV_SYMBOL_BELL " "; break;
    }

    s_toast = lv_obj_create(layer);
    lv_obj_set_width(s_toast, LV_SIZE_CONTENT);
    lv_obj_set_height(s_toast, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_toast, UI_SCREEN_W - 60, 0);
    lv_obj_set_style_bg_color(s_toast, UI_COLOR_CARD_HI, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_toast, 1, 0);
    lv_obj_set_style_border_color(s_toast, accent, 0);
    lv_obj_set_style_radius(s_toast, 12, 0);
    lv_obj_set_style_pad_hor(s_toast, 16, 0);
    lv_obj_set_style_pad_ver(s_toast, 10, 0);
    lv_obj_clear_flag(s_toast, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_toast, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_shadow_width(s_toast, 0, 0);

    lv_obj_t *label = lv_label_create(s_toast);
    char buf[160];
    snprintf(buf, sizeof(buf), "%s%s", icon, text);
    lv_label_set_text(label, buf);
    lv_obj_set_style_text_font(label, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_TEXT, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_center(label);

    /* 置于 Tab 栏上方 + 全图层最高 z */
    lv_obj_align(s_toast, LV_ALIGN_BOTTOM_MID, 0, -(UI_TAB_BAR_H + 20));
    lv_obj_move_to_index(s_toast, -1);

    /* 入场渐显 + 延时消失（只淡 bg_opa，对象 opa 保持 COVER） */
    lv_obj_set_style_opa(s_toast, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_opa(s_toast, LV_OPA_TRANSP, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_toast);
    lv_anim_set_exec_cb(&a, toast_set_opa_cb);
    lv_anim_set_values(&a, LV_OPA_TRANSP, LV_OPA_COVER);
    lv_anim_set_duration(&a, 180);
    lv_anim_start(&a);

    lv_obj_add_event_cb(s_toast, toast_deleted, LV_EVENT_DELETE, NULL);
    lv_obj_delete_delayed(s_toast, type == UI_TOAST_ERROR ? 3600 : 2600);
}

/* ──────────────────── 确认对话框（经 ui_modal 统一层） ──────────────────── */

typedef struct {
    const char *title;
    const char *body;
    const char *confirm;         /* NULL = tr("确定") */
    void (*on_ok)(void *ctx);
    void *ctx;
    lv_obj_t *card;
} ui_confirm_ctx_t;

static void confirm_ok_cb(lv_event_t *e)
{
    ui_confirm_ctx_t *c = (ui_confirm_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *card = c->card;
    if (c->on_ok) {
        c->on_ok(c->ctx);
    }
    ui_modal_close(card);
}

static void confirm_cancel_cb(lv_event_t *e)
{
    ui_confirm_ctx_t *c = (ui_confirm_ctx_t *)lv_event_get_user_data(e);
    (void)e;
    ui_modal_close(c->card);
}

/* ui_modal 关闭前回调：无论哪种关闭路径（按钮/返回链/业务），唯一释放点 */
static void confirm_on_close(lv_obj_t *card, void *ud)
{
    (void)card;
    lv_free(ud);
}

static void confirm_build(lv_obj_t *card, void *ud)
{
    ui_confirm_ctx_t *c = (ui_confirm_ctx_t *)ud;
    c->card = card;

    ui_create_label(card, c->title, UI_FONT_TITLE, UI_COLOR_TEXT);

    lv_obj_t *body_lbl = lv_label_create(card);
    lv_label_set_text(body_lbl, c->body);
    lv_obj_set_style_text_font(body_lbl, UI_FONT_BODY, 0);
    lv_obj_set_style_text_color(body_lbl, UI_COLOR_TEXT_SEC, 0);
    lv_label_set_long_mode(body_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(body_lbl, LV_PCT(100));

    /* 按钮行 */
    lv_obj_t *row = ui_create_row(card);
    lv_obj_set_style_pad_column(row, 10, 0);

    ui_create_btn_bind(row, "取消", 0, UI_BTN_H_SM, UI_BTN_SUBTLE,
                  confirm_cancel_cb, c);
    ui_create_btn(row, c->confirm ? c->confirm : tr("确定"), 0, UI_BTN_H_SM,
                  UI_BTN_SUCCESS, confirm_ok_cb, c);
}

void ui_confirm_dialog(const char *title, const char *body, const char *confirm,
                       void (*on_ok)(void *ctx), void *ctx)
{
    if (!title || !body) {
        return;
    }
    ui_confirm_ctx_t *c = lv_malloc_zeroed(sizeof(ui_confirm_ctx_t));
    if (!c) return;
    c->title = title;
    c->body = body;
    c->confirm = confirm;
    c->on_ok = on_ok;
    c->ctx = ctx;

    ui_modal_builder_t b = {
        .build = confirm_build,
        .on_close = confirm_on_close,
        .user_data = c,
        .dim = LV_OPA_60,   /* 与旧版遮罩浓度一致 */
    };
    if (!ui_modal_open(&b)) lv_free(c);
}
