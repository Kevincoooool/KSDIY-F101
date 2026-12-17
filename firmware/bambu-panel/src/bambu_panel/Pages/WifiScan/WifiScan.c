/*
 * SPDX-FileCopyrightText: 2024-2026 Kevincoooool
 * SPDX-License-Identifier: Apache-2.0
 *
 * KSDIY ESP32-P4/C5 Development Board
 * Author : Kevincoooool (https://github.com/kevincoooool)
 * Store  : 淘宝店铺「酷世DIY」
 * GitHub : https://github.com/kevincoooool/ESP32P4_KSDIY
 *
 * KSDIY 通用应用模板 - WiFi 扫描页 Presenter 实现
 */
#include "WifiScan.h"
#include "WifiScanModel.h"
#include "WifiScanView.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_wifi.h"

#include "../Settings/Settings.h"
#include "i18n.h"
#include "data_bridge.h"
#include "ui_dispatch.h"
#include "ui_events.h"

static const char *TAG = "page_wifi_scan";

typedef struct {
    WifiScanView_t view;
    char selected_ssid[33];
    uint8_t selected_auth;
    char last_pass[65];       /* 失败重试用（重试同密码 / 回填编辑） */
    bool connecting;          /* 连接流程进行中：锁定列表点击与刷新 */
    char conn_text[56];       /* "正在连接 %s" 基底，省点动画只拼后缀 */
    lv_timer_t *dots_timer;
    uint8_t dots;
    lv_timer_t *pop_timer;    /* 连接成功后 800ms 自动返回，一次性 */
    volatile bool alive;
} wifi_scan_presenter_t;

static wifi_scan_presenter_t s_scan;

static bool wifi_evt_cb(uint8_t id, int16_t arg, void *user_data);
static void on_fail_retry(lv_event_t *e);
static void on_fail_reinput(lv_event_t *e);
static void on_connect_click(lv_event_t *e);

/* ── 连接中动画与状态 ── */

static void dots_stop(void)
{
    if (s_scan.dots_timer) {
        lv_timer_del(s_scan.dots_timer);
        s_scan.dots_timer = NULL;
    }
}

static void dots_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_scan.view.lbl_status || !s_scan.connecting) {
        return;
    }
    s_scan.dots = (s_scan.dots + 1) % 4;
    char buf[72];
    snprintf(buf, sizeof(buf), "%s%.*s", s_scan.conn_text, (int)s_scan.dots, "...");
    WifiScanView_SetStatus(&s_scan.view, buf);
}

/* ── 密码弹窗 ── */

static void on_cancel_pwd(lv_event_t *e)
{
    (void)e;
    WifiScanView_ClosePwdDialog(&s_scan.view);
}

static void begin_connect(const char *ssid, const char *pass)
{
    WifiScanView_ClosePwdDialog(&s_scan.view);
    WifiScanView_CloseFailDialog(&s_scan.view);

    if (ssid != s_scan.selected_ssid)
        strlcpy(s_scan.selected_ssid, ssid, sizeof(s_scan.selected_ssid));
    if (pass != s_scan.last_pass)
        strlcpy(s_scan.last_pass, pass ? pass : "", sizeof(s_scan.last_pass));

    esp_err_t rc = WifiScanModel_Connect(s_scan.selected_ssid, s_scan.last_pass);
    if (rc != ESP_OK) {
        WifiScanView_SetStatus(&s_scan.view, tr(HAL_WiFi_ReasonText(rc)));
        WifiScanView_ShowFailDialog(&s_scan.view, s_scan.selected_ssid,
                                    tr(HAL_WiFi_ReasonText(rc)), rc,
                                    on_fail_retry, on_fail_reinput);
        return;
    }
    s_scan.connecting = true;
    s_scan.dots = 0;


    snprintf(s_scan.conn_text, sizeof(s_scan.conn_text), tr("正在连接 %s"), ssid);
    WifiScanView_SetStatus(&s_scan.view, s_scan.conn_text);
    dots_stop();
    s_scan.dots_timer = lv_timer_create(dots_cb, 400, NULL);
    bridge_add_log(tr("[WiFi] 扫描连接: %s"), ssid);
}

/* 连接成功：一次性延时返回，让用户看清"已连接"再退页 */
static void pop_later_cb(lv_timer_t *t)
{
    s_scan.pop_timer = NULL;
    lv_timer_del(t);
    if (s_scan.alive) {
        pm_pop();
    }
}

/* ── 桥事件订阅：连接结果（页面在场时优先于 App.c 全局兜底） ── */

static bool wifi_evt_cb(uint8_t id, int16_t arg, void *user_data)
{
    (void)user_data;
    if (!s_scan.alive || !s_scan.connecting) {
        return false;   /* 非本页发起的连接交给全局兜底提示 */
    }

    if (id == WIFI_EVT_CONNECTED) {
        settings_wifi_fill_fields(s_scan.selected_ssid, s_scan.last_pass);
        s_scan.connecting = false;
        dots_stop();
        WifiScanView_SetStatus(&s_scan.view, tr("WiFi 已连接"));
        ui_toast(tr("WiFi 已连接"), UI_TOAST_SUCCESS);
        if (!s_scan.pop_timer) {
            s_scan.pop_timer = lv_timer_create(pop_later_cb, 800, NULL);
            lv_timer_set_repeat_count(s_scan.pop_timer, 1);
        }
        return true;
    }
    if (id == WIFI_EVT_CONNECT_FAIL) {
        s_scan.connecting = false;
        dots_stop();
        WifiScanView_SetStatus(&s_scan.view, tr("连接失败，请重试"));
        WifiScanView_ShowFailDialog(&s_scan.view, s_scan.selected_ssid,
                                    tr(HAL_WiFi_ReasonText(arg)), arg,
                                    on_fail_retry, on_fail_reinput);
        return true;
    }
    return false;   /* LOST 等仍交全局兜底（页内无连接时不拦） */
}

/* ── 失败弹窗动作 ── */

static void on_fail_retry(lv_event_t *e)
{
    (void)e;
    begin_connect(s_scan.selected_ssid, s_scan.last_pass);
}

static void on_fail_reinput(lv_event_t *e)
{
    (void)e;
    WifiScanView_CloseFailDialog(&s_scan.view);
    WifiScanView_ShowPwdDialog(&s_scan.view, s_scan.selected_ssid,
                               s_scan.selected_auth, on_cancel_pwd, on_connect_click);
    /* 回填上次密码：改错字而非重敲整串（密码模式显示掩码） */
    if (s_scan.view.pwd_ta && s_scan.last_pass[0]) {
        lv_textarea_set_text(s_scan.view.pwd_ta, s_scan.last_pass);
    }
}

static void on_connect_click(lv_event_t *e)
{
    (void)e;
    /* 必须先拷出密码：关弹窗会删 textarea，其缓冲随遮罩释放，
     * 删后再读 = use-after-free，密码尾部混入堆残渣字节（渲染成删不掉
     * 的"O"，backspace 触发 lv_text_cut 越界崩溃），存进 NVS 后恶性循环 */
    char pass[65];
    if (s_scan.view.pwd_ta) {
        strlcpy(pass, lv_textarea_get_text(s_scan.view.pwd_ta), sizeof(pass));
    } else {
        pass[0] = '\0';
    }
    if (s_scan.selected_auth != WIFI_AUTH_OPEN && pass[0] == '\0') {
        ui_toast(tr("请输入 WiFi 密码"), UI_TOAST_ERROR);
        return;
    }
    begin_connect(s_scan.selected_ssid, pass);
}

static void on_ap_click(lv_event_t *e)
{
    if (s_scan.connecting) {
        ui_toast(tr("设备忙，请稍候"), UI_TOAST_INFO);
        return;
    }
    /* current_target = 注册回调的按钮；target 可能是内部 label */
    lv_obj_t *btn = lv_event_get_current_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(btn);
    const wifi_ap_t *ap = WifiScanModel_GetAp((uint16_t)idx);
    if (!ap) {
        return;
    }
    strlcpy(s_scan.selected_ssid, ap->ssid, sizeof(s_scan.selected_ssid));
    s_scan.selected_auth = ap->authmode;
    WifiScanView_ShowPwdDialog(&s_scan.view, ap->ssid, ap->authmode,
                               on_cancel_pwd, on_connect_click);
}

/* ── 扫描 ── */

/* The worker publishes only a completion flag after the model has copied
 * the APs. Never depend on a free ui_post slot or a page pointer. */
static unsigned scan_ready;
static esp_err_t scan_error;
static lv_timer_t *scan_timer;
static uint32_t scan_since;
static bool submitted;
static unsigned attempts;

static void on_scan_done(uint16_t count, esp_err_t err, void *ctx)
{
    (void)count;
    (void)ctx;
    scan_error = err;
    __atomic_store_n(&scan_ready, 1, __ATOMIC_RELEASE);
}

static void stop_scan_timer(void)
{
    if (scan_timer) lv_timer_del(scan_timer);
    scan_timer = NULL;
}

static void scan_failed(void)
{
    stop_scan_timer();
    WifiScanView_SetStatus(&s_scan.view, tr("扫描失败，请稍后重试"));
    ESP_LOGW(TAG, "scan did not complete");
}

static void poll_scan(lv_timer_t *timer)
{
    (void)timer;
    if (!s_scan.alive || s_scan.connecting) {
        stop_scan_timer();
        return;
    }
    if (submitted && __atomic_load_n(&scan_ready, __ATOMIC_ACQUIRE)) {
        uint16_t count = WifiScanModel_GetApCount();
        if ((scan_error != ESP_OK || !count) && attempts < 2) {
            submitted = false;
            return;
        }
        if (scan_error != ESP_OK) {
            scan_failed();
            return;
        }
        stop_scan_timer();
        char buf[48];
        snprintf(buf, sizeof(buf), tr("发现 %u 个热点"), (unsigned)count);
        WifiScanView_SetStatus(&s_scan.view, buf);
        WifiScanView_ShowApList(&s_scan.view, WifiScanModel_GetApList(), count,
                                s_scan.selected_ssid, on_ap_click);
        bool sorted = true;
        for (unsigned i = 1; i < count; ++i)
            if (WifiScanModel_GetAp(i-1)->rssi < WifiScanModel_GetAp(i)->rssi) sorted = false;
        ESP_LOGI(TAG, "scan complete sorted=%u first=%d last=%d aps=%u rows=%u",
                 (unsigned)sorted, count ? (int)WifiScanModel_GetAp(0)->rssi : 0,
                 count ? (int)WifiScanModel_GetAp(count-1)->rssi : 0, (unsigned)count,
                 (unsigned)lv_obj_get_child_count(s_scan.view.ap_list));
        return;
    }
    if (lv_tick_elaps(scan_since) >= 15000) {
        scan_failed();
        return;
    }
    /* An unrelated scan or a previous page may still own the radio. */
    if (submitted || WifiScanModel_IsScanning()) return;
    __atomic_store_n(&scan_ready, 0, __ATOMIC_RELEASE);
    esp_err_t rc = WifiScanModel_StartScan(on_scan_done, NULL);
    if (rc == ESP_OK) {
        submitted = true;
        ++attempts;
    } else if (rc != ESP_ERR_INVALID_STATE) {
        scan_failed();
    }
}

static void start_scan(void)
{
    if (scan_timer) return;
    WifiScanView_SetStatus(&s_scan.view, tr("正在扫描..."));
    WifiScanView_ShowScanning(&s_scan.view);
    scan_since = lv_tick_get();
    submitted = false;
    attempts = 0;
    scan_timer = lv_timer_create(poll_scan, 120, NULL);
    if (!scan_timer) scan_failed();
}

static void on_refresh(lv_event_t *e)
{
    (void)e;
    if (s_scan.connecting) {
        ui_toast(tr("设备忙，请稍候"), UI_TOAST_INFO);
        return;
    }
    WifiScanView_ClosePwdDialog(&s_scan.view);
    start_scan();
}

/* ── 页面生命周期 ── */

static lv_obj_t *wifi_scan_page_create(lv_obj_t *parent, void *user_data)
{
    (void)user_data;
    memset(&s_scan, 0, sizeof(s_scan));

    s_scan.alive = true;

    WifiScanView_Create(&s_scan.view, parent, on_refresh, pm_back_cb);
    start_scan();

    ESP_LOGI(TAG, "WiFi scan page ready");
    return s_scan.view.root;
}

static void wifi_scan_page_destroy(void *user_data)
{
    (void)user_data;
    s_scan.alive = false;
    stop_scan_timer();
    ui_events_unsubscribe(wifi_evt_cb);
    dots_stop();
    if (s_scan.pop_timer) {
        lv_timer_del(s_scan.pop_timer);
        s_scan.pop_timer = NULL;
    }
    WifiScanView_ClosePwdDialog(&s_scan.view);
    WifiScanView_CloseFailDialog(&s_scan.view);
    memset(&s_scan, 0, sizeof(s_scan));
}

/* 被覆盖/弹出 → 退订连接事件（结果交 App.c 全局兜底提示）+ 停省点动画 */
static void wifi_scan_on_pause(void *user_data)
{
    (void)user_data;
    ui_events_unsubscribe(wifi_evt_cb);
    dots_stop();
}

/* 回到顶层 → 重挂事件订阅；连接仍在进行则恢复省点动画 */
static void wifi_scan_on_resume(void *user_data)
{
    (void)user_data;
    ui_events_subscribe(wifi_evt_cb, NULL);
    if (s_scan.connecting && !s_scan.dots_timer) {
        s_scan.dots_timer = lv_timer_create(dots_cb, 400, NULL);
    }
}

void wifi_scan_page_open(void)
{
    pm_push(&page_wifi_scan);
}

const page_t page_wifi_scan = {
    .name = "WiFi扫描",
    .create = wifi_scan_page_create,
    .destroy = wifi_scan_page_destroy,
    /* 事件订阅随顶层状态挂/撤：离开页面时连接结果自动交全局兜底，
     * 消灭跨线程 alive 守卫的存在必要 */
    .on_pause = wifi_scan_on_pause,
    .on_resume = wifi_scan_on_resume,
    .user_data = NULL,
};

/* Console diagnostics exercise the normal page and refresh handler on LVGL. */
void wifi_scan_page_test(void *arg)
{
    lv_display_trigger_activity(NULL);
    if ((intptr_t)arg == 1) {
        if (pm_page_is_top(&page_wifi_scan)) pm_back();
    } else if (pm_page_is_top(&page_wifi_scan)) {
        on_refresh(NULL);
    } else if (!s_scan.alive) {
        wifi_scan_page_open();
    }
}
