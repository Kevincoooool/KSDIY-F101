#include "ui_bambu_command.h"
#include "bambu_command_feedback.h"
#include "bambu_service.h"
#include "ui_common.h"
#include "page_manager.h"
#include "i18n.h"
#include "ui_theme.h"
#include "data_bridge.h"
#include "esp_timer.h"
#include "ui_modal.h"
#include "Remote.h"
#include <string.h>
#include <stdio.h>

static bambu_feedback_t s_feedback;

static void notify(const char *action, bambu_feedback_state_t state, const char *reason)
{
    char text[192];
    const char *format = state == BCF_PENDING ? tr("%s：已发送，等待打印机确认") :
                         state == BCF_ACCEPTED ? tr("%s：打印机已接受指令") :
                         state == BCF_REJECTED ? tr("%s：打印机拒绝了指令") :
                                                tr("%s：结果未确认，请查看实际状态");
    snprintf(text, sizeof(text), format, tr(action));
    ui_toast(text, state == BCF_REJECTED ? UI_TOAST_ERROR : UI_TOAST_INFO);
    if (state != BCF_PENDING)
        bridge_add_log("[Bambu] %s (%s)", text, reason ? reason : "");
}

static bambu_feedback_state_t query(uint32_t sequence, char *reason, size_t cap)
{
    switch (bambu_service_ack_query(sequence, reason, cap)) {
    case BAMBU_ACK_PENDING: return BCF_PENDING;
    case BAMBU_ACK_OK: return BCF_ACCEPTED;
    case BAMBU_ACK_FAIL: return BCF_REJECTED;
    default: return BCF_UNKNOWN;
    }
}

static void confirm_mode(void *ctx)
{
    bool ok = bambu_confirm_mode((uint32_t)(uintptr_t)ctx);
    ui_toast(ok ? tr("请重新操作") : tr("连接已变化，请重试"), UI_TOAST_INFO);
}

void ui_bambu_command_result(esp_err_t rc, const char *action)
{
    if (rc == BAMBU_ERR_MQTT_REJECTED) {
        ui_toast(tr("MQTT 校验失败，请检查开发者模式并清除打印机告警"), UI_TOAST_ERROR);
        return;
    }
    if (rc == BAMBU_ERR_CONFIRM_MODE) {
        uint32_t session = bambu_control_session();
        if (session && !ui_modal_is_open())
            ui_confirm_dialog(tr("P2S 控制未发送"),
                tr("请先在打印机设置中开启仅局域网和开发者模式。确认后请重新操作。"),
                tr("已开启"), confirm_mode, (void *)(uintptr_t)session);
        else ui_toast(tr("控制需仅局域网 + 开发者模式"), UI_TOAST_INFO);
        return;
    }
    if (rc != ESP_OK) {
        char text[192];
        snprintf(text, sizeof(text), tr("%s：未发送，请检查连接和当前状态"), tr(action));
        ui_toast(text, UI_TOAST_ERROR);
        bridge_add_log("[Bambu] %s (%d)", text, (int)rc);
        return;
    }
    uint32_t seq = bambu_service_last_seq();
    if (!seq) { notify(action, BCF_UNKNOWN, "no_sequence"); return; }
    bambu_feedback_begin(&s_feedback, seq, action, esp_timer_get_time(), notify);
}

static struct {
    char serial[sizeof(((bambu_svc_snapshot_t *)0)->serial)];
    char task[sizeof(((bambu_status_t *)0)->task_name)];
    char gcode[sizeof(((bambu_status_t *)0)->gcode_file)];
    int plate;
} stop_target;

static bool print_can_stop(const bambu_svc_snapshot_t *snapshot)
{
    bambu_print_state_t state = snapshot->printer.state;
    return snapshot->connected && snapshot->printer.has_data &&
           (state == BAMBU_PRINT_RUNNING || state == BAMBU_PRINT_PAUSED ||
            state == BAMBU_PRINT_PREPARE);
}

static void confirm_stop(void *arg)
{
    (void)arg;
    bambu_svc_snapshot_t snapshot;
    bambu_service_snapshot(&snapshot);
    if (!print_can_stop(&snapshot) || strcmp(stop_target.serial, snapshot.serial) ||
        strcmp(stop_target.task, snapshot.printer.task_name) ||
        strcmp(stop_target.gcode, snapshot.printer.gcode_file) ||
        stop_target.plate != snapshot.printer.plate_idx) {
        ui_toast(tr("打印任务已变化，请重新确认"), UI_TOAST_INFO);
        return;
    }
    ui_bambu_command_result(bambu_service_stop_print(), "停止打印");
}

void ui_bambu_confirm_stop_print(void)
{
    if (ui_modal_is_open()) return;
    bambu_svc_snapshot_t snapshot;
    bambu_service_snapshot(&snapshot);
    if (!print_can_stop(&snapshot)) {
        ui_bambu_command_result(ESP_ERR_INVALID_STATE, "停止打印");
        return;
    }
    if (bambu_control_session()) {
        ui_bambu_command_result(BAMBU_ERR_CONFIRM_MODE, "停止打印");
        return;
    }
    strlcpy(stop_target.serial, snapshot.serial, sizeof(stop_target.serial));
    strlcpy(stop_target.task, snapshot.printer.task_name, sizeof(stop_target.task));
    strlcpy(stop_target.gcode, snapshot.printer.gcode_file, sizeof(stop_target.gcode));
    stop_target.plate = snapshot.printer.plate_idx;
    ui_confirm_dialog(tr("停止打印"), tr("确定停止当前打印任务？"),
                      tr("停止打印"), confirm_stop, NULL);
}

void ui_bambu_commands_poll(void)
{
    remote_feedback_poll();
    bambu_svc_snapshot_t snap;
    bambu_service_snapshot(&snap);
    bambu_feedback_poll(&s_feedback, esp_timer_get_time(), snap.connected, query, notify);
}
