#include "HomeModel.h"

#include "i18n.h"
#include "bambu_cloud.h"
#include "bambu_profile.h"
#include "bambu_service.h"
#include "bambuddy.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static bool prefer_cloud;
static bool prefer_lan;

void HomeModel_SetCloudPreferred(bool preferred)
{
    prefer_cloud = preferred;
    prefer_lan = !preferred;
}

void HomeModel_SetLanPreferred(void)
{
    HomeModel_SetCloudPreferred(false);
}

static const char *print_state_text(bambu_print_state_t state)
{
    switch (state) {
    case BAMBU_PRINT_RUNNING:  return "打印中";
    case BAMBU_PRINT_PAUSED:   return "已暂停";
    case BAMBU_PRINT_PREPARE:  return "准备中";
    case BAMBU_PRINT_FINISHED: return "已完成";
    case BAMBU_PRINT_FAILED:   return "失败";
    case BAMBU_PRINT_IDLE:     return "空闲中";
    default:                   return "--";
    }
}

static void fmt_temp(char *val, size_t val_cap, char *tgt, size_t tgt_cap, float cur, float target)
{
    if (isfinite(cur)) snprintf(val, val_cap, "%.0f°C", cur);
    else strlcpy(val, "--", val_cap);
    if (isfinite(target) && target >= 1.0f) snprintf(tgt, tgt_cap, tr("目标 %.0f°C"), target);
    else if (isfinite(target)) strlcpy(tgt, tr("未加热"), tgt_cap);
    else strlcpy(tgt, tr("目标 --"), tgt_cap);
}

static void identify(HomeModel_t *out, const char *name, bambu_model_t model)
{
    out->model = model;
    out->show_chamber = bambu_model_supports_chamber(model);
    snprintf(out->printer_name, sizeof(out->printer_name), "%s",
             name[0] ? name : bambu_model_short_name(model));
    snprintf(out->identity_text, sizeof(out->identity_text), "%s  |  %s",
             bambu_model_short_name(model), out->cloud ? tr("公网只读") : "LAN");
}

static void apply_status(HomeModel_t *out, const bambu_status_t *p)
{
    if(out->connected && !out->refreshing)bambu_filament_view(p,&out->filament);
    strlcpy(out->idle_sub, tr(out->filament.busy && p->state!=BAMBU_PRINT_PAUSED ?
                              "换料中" : print_state_text(p->state)), sizeof(out->idle_sub));
    strlcpy(out->state_text, out->idle_sub, sizeof(out->state_text));
    if (out->connected || out->refreshing) {
        if (p->state == BAMBU_PRINT_FAILED) out->card_level = HOME_CARD_ERROR;
        else if (p->state == BAMBU_PRINT_PAUSED) out->card_level = HOME_CARD_WARN;
        else out->card_level = HOME_CARD_OK;
    }

    out->has_job_detail = p->state == BAMBU_PRINT_RUNNING || p->state == BAMBU_PRINT_PAUSED ||
                          p->state == BAMBU_PRINT_PREPARE;
    out->job_active = out->has_job_detail;
    out->can_pause = p->state == BAMBU_PRINT_RUNNING || p->state == BAMBU_PRINT_PREPARE;
    out->can_resume = p->state == BAMBU_PRINT_PAUSED;
    strlcpy(out->gcode_file, p->gcode_file, sizeof(out->gcode_file));
    out->plate_idx = p->plate_idx;
    /* Only an explicitly idle printer has no job; partial (cloud) reports keep what they carry. */
    const bool idle = p->state == BAMBU_PRINT_IDLE;
    if (p->task_name[0] && !idle) strlcpy(out->file_text, p->task_name, sizeof(out->file_text));
    else if (!out->has_job_detail) strlcpy(out->file_text, tr("暂无任务"), sizeof(out->file_text));

    if (idle) {
        /* The job card becomes a hint instead of "0%". */
        out->progress_text[0] = 0;
        out->progress_pct = 0;
    } else if (p->progress_percent >= 0) {
        out->progress_pct = p->progress_percent > 100 ? 100 : p->progress_percent;
        snprintf(out->progress_text, sizeof(out->progress_text), "%d%%", out->progress_pct);
    }
    if (p->state == BAMBU_PRINT_FINISHED) {
        strlcpy(out->remain_text, tr("打印完成"), sizeof(out->remain_text));
    } else if (p->state == BAMBU_PRINT_FAILED) {
        strlcpy(out->remain_text, tr("打印失败"), sizeof(out->remain_text));
    } else if (idle && (out->connected || out->refreshing) && !out->cloud) {
        strlcpy(out->remain_text, tr("可在设备存储中选择文件打印"), sizeof(out->remain_text));
    } else if (p->remaining_minutes > 0 || (out->cloud && p->remaining_minutes == 0)) {
        if (p->remaining_minutes >= 60)
            snprintf(out->remain_text, sizeof(out->remain_text), tr("剩余 %d 小时 %d 分"),
                     p->remaining_minutes / 60, p->remaining_minutes % 60);
        else
            snprintf(out->remain_text, sizeof(out->remain_text), tr("剩余 %d 分钟"), p->remaining_minutes);
    }
    if (p->hms_count > 0 && p->hms_summary[0]) {
        strlcpy(out->alert_text, p->hms_summary, sizeof(out->alert_text));
    } else if (p->state == BAMBU_PRINT_FAILED && p->print_error) {
        snprintf(out->alert_text, sizeof(out->alert_text), tr("打印机报错 %08X，请在打印机屏幕查看"),
                 (unsigned)p->print_error);
    }

    if (out->has_job_detail && p->layer_total > 0 && p->layer_current >= 0) {
        snprintf(out->layer_text, sizeof(out->layer_text), tr("第 %d / %d 层"),
                 p->layer_current, p->layer_total);
    }

    fmt_temp(out->nozzle_val, sizeof(out->nozzle_val), out->nozzle_tgt, sizeof(out->nozzle_tgt),
             p->nozzle_temp, p->nozzle_target);
    fmt_temp(out->bed_val, sizeof(out->bed_val), out->bed_tgt, sizeof(out->bed_tgt),
             p->bed_temp, p->bed_target);
    if (out->show_chamber) {
        fmt_temp(out->chamber_val, sizeof(out->chamber_val), out->chamber_tgt, sizeof(out->chamber_tgt),
                 p->chamber_temp, NAN);
    }
}

/* LAN unreachable (away from home) but Bambuddy is: full status and control over the internet. */
static bool show_remote(HomeModel_t *out)
{
    static bambuddy_view_t remote;   /* LVGL task only; large */
    bambuddy_snapshot(&remote);
    if (!remote.configured || remote.link != BAMBUDDY_ONLINE || !remote.has_status) return false;
    out->remote = true;
    out->configured = true;
    strlcpy(out->serial, remote.serial, sizeof(out->serial));
    bambu_model_t model = bambu_model_from_devmodel(remote.model);
    out->model = model == BAMBU_MODEL_UNKNOWN ? BAMBU_MODEL_P1P : model;
    out->show_chamber = bambu_model_supports_chamber(model);
    snprintf(out->printer_name, sizeof(out->printer_name), "%s",
             remote.printer_name[0] ? remote.printer_name : bambu_model_short_name(model));
    snprintf(out->identity_text, sizeof(out->identity_text), "%s  |  Bambuddy",
             remote.model[0] ? remote.model : bambu_model_short_name(model));
    out->connected = remote.printer_connected;
    strlcpy(out->cloud_line, tr("远程打印"), sizeof(out->cloud_line));
    strlcpy(out->online_line, tr(out->connected ? "在线" : "离线"), sizeof(out->online_line));
    out->card_level = out->connected ? HOME_CARD_OK : HOME_CARD_DISCONNECTED;
    apply_status(out, &remote.status);
    if (out->connected && remote.plate_clear_needed && !out->has_job_detail)
        strlcpy(out->remain_text, tr("确认打印板已清空后才能开始下一个任务"), sizeof(out->remain_text));
    if (!out->connected) strlcpy(out->idle_sub, tr("Bambuddy 联系不上打印机"), sizeof(out->idle_sub));
    if (!remote.can_control) out->can_pause = out->can_resume = false;
    return true;
}

static bool show_cloud(HomeModel_t *out)
{
    bambu_cloud_view_t cloud;
    bambu_cloud_device_t selected;
    bambu_cloud_selected_snapshot(&cloud, &selected);
    if (!cloud.signed_in) return false;

    out->cloud = true;
    out->configured = true;
    strlcpy(out->serial, selected.serial, sizeof(out->serial));
    const char *name = selected.name[0] ? selected.name : selected.serial;
    bambu_model_t model = bambu_model_from_devmodel(selected.model);
    identify(out, name[0] ? name : tr("拓竹云监控"), model);
    strlcpy(out->cloud_line, tr("拓竹云监控"), sizeof(out->cloud_line));

    /* Live telemetry is fresher than the online flag from the device list. */
    bool offline = selected.online_known && !selected.online;
    out->connected = cloud.live || (!cloud.status.has_data && selected.online_known && selected.online);
    out->card_level = out->connected ? HOME_CARD_OK : offline ? HOME_CARD_DISCONNECTED : HOME_CARD_WARN;
    strlcpy(out->online_line, tr(out->connected ? "在线" : offline ? "离线" : "同步中"),
            sizeof(out->online_line));
    if (cloud.status.has_data) apply_status(out, &cloud.status);
    if (!cloud.live) {
        out->filament.busy=false;
        const char *hint = cloud.status.has_data ? "状态待更新" :
                           cloud.count ? "等待打印机上报" : "正在连接拓竹云";
        strlcpy(out->idle_sub, tr(hint), sizeof(out->idle_sub));
    }
    return true;
}

void HomeModel_GetSnapshot(HomeModel_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    strlcpy(out->file_text, "--", sizeof(out->file_text));
    strlcpy(out->progress_text, "--", sizeof(out->progress_text));
    strlcpy(out->remain_text, tr("剩余 --"), sizeof(out->remain_text));
    strlcpy(out->nozzle_val, "--", sizeof(out->nozzle_val));
    strlcpy(out->bed_val, "--", sizeof(out->bed_val));
    strlcpy(out->chamber_val, "--", sizeof(out->chamber_val));

    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    /* A session reopening after deep standby keeps the LAN view: no remote or cloud flicker. */
    bool lan_up = snap.connected || snap.state == BAMBU_SVC_CONNECTED || snap.resuming;
    if (!lan_up && !prefer_cloud && show_remote(out)) return;
    if ((prefer_cloud || (!prefer_lan && !lan_up)) && show_cloud(out)) return;
    if (prefer_cloud) {
        out->cloud = true;
        identify(out, tr("拓竹云监控"), BAMBU_MODEL_UNKNOWN);
        strlcpy(out->cloud_line, tr("拓竹云监控"), sizeof(out->cloud_line));
        strlcpy(out->online_line, tr("离线"), sizeof(out->online_line));
        strlcpy(out->idle_sub, tr("请重新登录"), sizeof(out->idle_sub));
        strlcpy(out->state_text, out->idle_sub, sizeof(out->state_text));
        return;
    }

    bambu_lan_config_t prof = {0};
    if (bambu_service_copy_lan_config(&prof) != ESP_OK) bambu_profile_load(&prof);
    /* The LAN service can select a new printer between the two snapshots. */
    if (snap.serial[0] && strcasecmp(snap.serial, prof.serial)) {
        lan_up = false;
        snap.state = BAMBU_SVC_CONNECTING;
        strlcpy(snap.message, tr("正在同步打印机状态…"), sizeof(snap.message));
    }
    if (!prof.serial[0] && !lan_up) {
        /* First run: nothing saved yet, so say so instead of showing a fake offline P1P. */
        out->model = BAMBU_MODEL_UNKNOWN;
        strlcpy(out->printer_name, tr("未添加打印机"), sizeof(out->printer_name));
        strlcpy(out->identity_text, tr("局域网直连或拓竹云"), sizeof(out->identity_text));
        strlcpy(out->cloud_line, tr("添加打印机"), sizeof(out->cloud_line));
        strlcpy(out->online_line, tr("未连接"), sizeof(out->online_line));
        strlcpy(out->idle_sub, tr("尚未添加"), sizeof(out->idle_sub));
        strlcpy(out->state_text, out->idle_sub, sizeof(out->state_text));
        strlcpy(out->file_text, tr("添加打印机后显示打印进度"), sizeof(out->file_text));
        out->remain_text[0] = 0;
        return;
    }
    out->configured = true;
    if (prof.model == BAMBU_MODEL_UNKNOWN) prof.model = bambu_model_from_serial(prof.serial);
    strlcpy(out->serial, prof.serial, sizeof(out->serial));
    identify(out, prof.nickname[0] ? prof.nickname : prof.serial, prof.model);
    out->refreshing = snap.resuming && !snap.connected;
    out->connected = lan_up && !out->refreshing;
    const bool connecting = !lan_up && snap.state == BAMBU_SVC_CONNECTING;
    out->connecting = connecting;
    strlcpy(out->cloud_line, tr(lan_up ? "连接设置" : "检查连接"), sizeof(out->cloud_line));
    strlcpy(out->online_line, tr(out->refreshing ? "正在刷新" : lan_up ? "在线" :
                                 connecting ? "连接中" : "离线"),
            sizeof(out->online_line));
    if (!lan_up) {
        bool auth = snap.state == BAMBU_SVC_AUTH_ERROR;
        strlcpy(out->file_text, tr(connecting ? "正在连接打印机" :
                                   auth ? "打印机认证失败" : "打印机未连接"), sizeof(out->file_text));
        strlcpy(out->remain_text, tr(connecting ? "正在等待打印机响应" :
                                     auth ? "请核对访问码与开发者模式" : "请检查打印机电源和网络"),
                sizeof(out->remain_text));   /* progress_text stays "--": unknown, which the card hides */
    }
    if (lan_up) {
        out->card_level = HOME_CARD_WARN;
        if (snap.printer.has_data) {
            apply_status(out, &snap.printer);
            return;
        }
    } else if (snap.state == BAMBU_SVC_AUTH_ERROR || snap.state == BAMBU_SVC_NETWORK_ERROR) {
        out->card_level = HOME_CARD_ERROR;
    }
    strlcpy(out->idle_sub, snap.message[0] ? snap.message :
            tr(lan_up ? "正在同步打印机状态…" : "未连接"), sizeof(out->idle_sub));
    strlcpy(out->state_text, out->idle_sub, sizeof(out->state_text));
}
