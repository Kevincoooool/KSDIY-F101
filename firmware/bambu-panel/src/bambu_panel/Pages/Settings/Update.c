#include "App.h"
#include "i18n.h"
#include "page_manager.h"
#include "ui_screen.h"
#include "ui_theme.h"
#include "panel_ota.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *summary,*notes,*action,*bar;
static lv_timer_t *timer;
static ota_view_t shown;
static bool en(void) { return i18n_get_lang()==APP_LANG_EN; }
static const char *messages[][2]={
    [OT_IDLE]={"连接 Wi-Fi 后检查新版","Connect to Wi-Fi to check for updates."},
    [OT_CHECK]={"正在检查更新…","Checking for updates…"},
    [OT_CURRENT]={"暂无可用更新","No updates available."},
    [OT_AVAILABLE]={"发现新版本","Update available"},
    [OT_DOWNLOAD]={"正在下载并写入，请勿断电","Installing. Keep power connected."},
    [OT_VERIFY]={"正在读回校验，请勿断电","Verifying flash. Keep power connected."},
    [OT_RESTART]={"校验通过，即将重启","Verified. Restarting…"},
    [OT_LAYOUT]={"请先通过 USB 安装双分区固件","Install the dual-slot USB image first."},
    [OT_WIFI]={"请先连接 Wi-Fi","Connect to Wi-Fi first."},
    [OT_TIME]={"等待网络校时后重试","Retry after the clock has synced."},
    [OT_NETWORK]={"连接失败或版本已撤回，请重试","Connection failed or release withdrawn. Retry."},
    [OT_INVALID]={"固件校验失败或版本已变更，请重新检查","Invalid or changed release. Check again."},
    [OT_FLASH]={"写入或校验失败，未切换启动分区","Flash verification failed. Boot slot unchanged."},
    [OT_ENV]={"启动设置异常，请重启核对版本","Boot settings error. Restart and verify version."},
    [OT_MEMORY]={"内存不足，请关闭预览后重试","Low memory. Close the preview and retry."}
};
static bool writing(ota_step_t s) { return s>=OT_DOWNLOAD && s<=OT_RESTART; }
static bool back(void *ctx)
{
    (void)ctx;
    ota_view_t v;
    panel_ota_snapshot(&v);
    return writing(v.step);
}

static void refresh(lv_timer_t *t)
{
    (void)t;
    ota_view_t v;
    panel_ota_snapshot(&v);
    if (!memcmp(&shown,&v,sizeof(v))) return;
    shown=v;
    bool ready=v.step==OT_AVAILABLE, loading=writing(v.step);
    const char *msg=messages[v.step][en()];
    char line[192];
    if (ready) snprintf(line,sizeof(line),"%s   v%s",msg,v.version);
    else if (loading) snprintf(line,sizeof(line),"%s   %u%%",msg,v.percent);
    else snprintf(line,sizeof(line),"%s",msg);
    lv_label_set_text(summary,line);
    lv_label_set_text(notes,ready ? v.notes : "");
    if (ready && v.notes[0]) lv_obj_remove_flag(notes,LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(notes,LV_OBJ_FLAG_HIDDEN);
    if (loading) {
        lv_obj_remove_flag(bar,LV_OBJ_FLAG_HIDDEN);
        lv_bar_set_value(bar,v.percent,LV_ANIM_OFF);
    } else lv_obj_add_flag(bar,LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(lv_obj_get_child(action,0),ready ? (en()?"Install update":"下载并安装") : (en()?"Check for updates":"检查更新"));
    if (loading || v.step==OT_CHECK || v.step==OT_LAYOUT || v.step==OT_ENV) lv_obj_add_state(action,LV_STATE_DISABLED);
    else lv_obj_remove_state(action,LV_STATE_DISABLED);
}
static void install(void *arg) { (void)arg; panel_ota_start(true); }
static void click(lv_event_t *e)
{
    (void)e;
    if (shown.step==OT_AVAILABLE) {
        ui_confirm_dialog(en()?"Install update?":"确认安装新版？",
            en()?"Keep power and Wi-Fi connected. The screen will restart after verification.":"请保持供电和 Wi-Fi 连接。校验通过后屏幕将自动重启。",
            en()?"Install":"安装",install,NULL);
    } else panel_ota_start(false);
}
static void pause_update(void *ctx)
{
    (void)ctx;
    if (timer) lv_timer_delete(timer);
    timer=NULL;
}
static void resume_update(void *ctx)
{
    (void)ctx;
    if (!timer) timer=lv_timer_create(refresh,250,NULL);
    refresh(NULL);
}
static lv_obj_t *create(lv_obj_t *parent, void *ctx)
{
    (void)ctx;
    lv_obj_t *root=ui_create_page_root(parent);
    lv_obj_t *content=ui_create_content(root);
    ui_create_page_header_bind(content,"固件更新","ksdiy.top",pm_back_cb);
    lv_obj_t *card=ui_create_card(content);
    ui_create_label(card,en()?"Installed   v" APP_VERSION_STR:"当前版本   v" APP_VERSION_STR,UI_FONT_BODY,UI_COLOR_TEXT_SEC);
    summary=ui_create_label(card,"",UI_FONT_BODY,UI_COLOR_TEXT);
    lv_obj_set_width(summary,LV_PCT(100));
    lv_label_set_long_mode(summary,LV_LABEL_LONG_WRAP);
    bar=lv_bar_create(card);
    lv_obj_set_size(bar,LV_PCT(100),8);
    action=ui_create_btn(card,"...",LV_PCT(100),UI_BTN_H_SM,UI_BTN_FILLED,click,NULL);
    notes=ui_create_label(card,"",UI_FONT_BODY,UI_COLOR_TEXT_SEC);
    lv_obj_set_width(notes,LV_PCT(100));
    lv_label_set_long_mode(notes,LV_LABEL_LONG_WRAP);
    memset(&shown,0xff,sizeof(shown));
    refresh(NULL);
    return root;
}
const page_t page_panel_update={.name="固件更新",.create=create,.on_pause=pause_update,
    .on_resume=resume_update,.destroy=pause_update,.on_back=back};
