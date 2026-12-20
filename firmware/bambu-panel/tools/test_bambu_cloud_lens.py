"""Run the actual lens handlers, cloud guard and status parser without devices."""
from pathlib import Path
import subprocess, tempfile
app = Path(__file__).resolve().parents[1]/"src/bambu_panel"
cloud = (app/"bambu/src/bambu_cloud.c").read_text()
job = (app/"Pages/Job/Job.c").read_text()
def section(src,start,end):
    i=src.index(start)
    return src[i:src.index(end,i)]
def function(src,name):
    return section(src,name,"\n}")+"\n}\n"

with tempfile.TemporaryDirectory() as tmp:
    d=Path(tmp)
    (d/"esp_err.h").write_text("#pragma once\ntypedef int esp_err_t;\nenum {ESP_OK,ESP_FAIL,ESP_ERR_INVALID_STATE,ESP_ERR_INVALID_ARG};\n")
    code = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "bambu_cloud.h"
#define STATUS_FRESH_TIME 90000000LL
static int64_t now=100000000;
static int64_t esp_timer_get_time(void){return now;}
static uint32_t lv_tick_get(void){return now/1000;}
static uint32_t lv_tick_elaps(uint32_t t){return lv_tick_get()-t;}
static int lock=1, held, mqtt=1;
static bool mqtt_ready=true;
static bambu_cloud_view_t view;
static bambu_cloud_device_t devices[BAMBU_CLOUD_DEVICE_MAX];
#define xSemaphoreTake(m,t) do {assert(!held);held=1;} while(0)
#define xSemaphoreGive(m) do {assert(held);held=0;} while(0)
static const char *sn, *selection;
static int sent, target, failed, unconfirmed;
static uint32_t last_sequence;
static int f101_mqtt_switch_lens(int client,const char *serial,int id,uint32_t seq){
    assert(held && client && !strcmp(sn,serial) && seq!=last_sequence);
    last_sequence=seq;sent++;target=id;return 1;
}
''' + section(cloud,"typedef enum { SUB_NEW","static printer_report_t *pending_subscription") + function(cloud,"static printer_report_t *report_for(") + function(cloud,"static printer_report_t *selected_report(") + function(cloud,"static bool report_is_live(") + section(cloud,"static const bb_liveview_t *liveview_locked","void bambu_cloud_selected_snapshot") + r'''
typedef int lv_event_t,lv_obj_t,JobView_t,lv_timer_t,bambu_job_cover_t;
static bool enabled,hidden;
static void set_enabled(void *btn,bool state){enabled=state;}
static void lv_obj_set_flag(void *btn,int flag,bool hide){hidden=hide;}
#define LV_OBJ_FLAG_HIDDEN 1
#define tr(s) s
#define UI_TOAST_INFO 0
static void ui_toast(const char *msg,int mode){unconfirmed++;}
static const char *ui_bambu_media_cloud_serial(void){return selection;}
static void ui_bambu_command_result(int rc,const char *s){assert(rc!=ESP_OK);failed++;}
static bool ui_bambu_copy_media_config(const char *s,bambu_lan_config_t *c){abort();}
static bool bambu_service_liveview_trap(const char *s, bb_liveview_t *v){abort();}
#define bambu_service_liveview bambu_service_liveview_trap
esp_err_t bambu_service_switch_view(const char *s,int t){abort();}
#define strlcpy(dst,src,n) snprintf(dst,n,"%s",src)
#define lv_obj_get_child(btn,i) btn
static void update_label(void *btn,const char *s){assert(s);}
''' + section(job,"typedef struct {\n    JobView_t","extern void r7_preview_draw") + section(job,"static void on_switch_lens(","#define JOB_REMOTE_CAMERA_MS") + r'''
static void feed(const char *msg){
    assert(bambu_status_apply_report_json(&reports[0].status,msg,strlen(msg)));
    reports[0].last_report=now;
}
static void poll(void){now+=400000;job_lens(sn,NULL);}
int main(int argc, char **argv){
    assert(argc==3);sn=argv[1];
    bool p3c=!strncmp(sn,"331",3);
    bambu_model_t model=p3c?BAMBU_MODEL_P3C:BAMBU_MODEL_H3C;
    assert(bambu_model_from_serial(sn)==model);
    assert(bambu_model_from_devmodel(argv[2])==model);
    assert(bambu_model_camera_rtsp(model));
    assert(bambu_model_from_serial("3310000000000000/#")==BAMBU_MODEL_OTHER);
    assert(bambu_model_from_serial("33100000000000001")==BAMBU_MODEL_OTHER);
    assert(bambu_model_from_serial("3310000000000000001")==BAMBU_MODEL_OTHER);
    assert(bambu_model_from_serial("20P000000000000001")==BAMBU_MODEL_OTHER);
    assert(bambu_model_from_serial("32X0000000000000/#")==BAMBU_MODEL_OTHER);
    selection=sn;
    view.signed_in=true; view.count=2;
    strcpy(devices[0].serial,sn);strcpy(devices[0].model,argv[2]);
    strcpy(devices[1].serial,"20P000000000002");
    strcpy(reports[0].serial,sn); reports[0].fresh_session=true;reports[0].subscription=SUB_ACTIVE;
    feed("{\"print\":{\"ipcam\":{\"support_liveview_cams\":[4,5],\"current_liveview\":4,\"ipcam_dev\":\"1\"}}}");
    for(int i=0;i<1000;i++){
        poll();assert(!hidden && enabled && !s_job.switching);
        on_switch_lens(NULL);on_switch_lens(NULL);
        assert(s_job.switching && !enabled && target==5 && sent==2*i+1);
        feed("{\"print\":{\"mc_percent\":30}}");poll();assert(s_job.switching);
        feed("{\"print\":{\"ipcam\":{\"current_liveview\":5}}}");poll();
        assert(enabled && !s_job.switching);on_switch_lens(NULL);
        assert(target==4 && sent==2*i+2);
        feed("{\"print\":{\"ipcam\":{\"current_liveview\":4}}}");poll();
        assert(!s_job.switching && enabled && !held);
    }
    assert(!failed && !unconfirmed);
    selection=devices[1].serial;on_switch_lens(NULL);selection=sn;
    view.selected=1;on_switch_lens(NULL);view.selected=0;
    view.busy=true;on_switch_lens(NULL);view.busy=false;
    mqtt=0;on_switch_lens(NULL);mqtt=1;
    mqtt_ready=false;on_switch_lens(NULL);mqtt_ready=true;
    reports[0].subscription=SUB_DENIED;on_switch_lens(NULL);reports[0].subscription=SUB_ACTIVE;
    reports[0].fresh_session=false;on_switch_lens(NULL);reports[0].fresh_session=true;
    view.signed_in=false;on_switch_lens(NULL);view.signed_in=true;
    strcpy(devices[0].model,"X2D");on_switch_lens(NULL);strcpy(devices[0].model,argv[2]);
    strcpy(devices[0].model,p3c?"N10":"N11");on_switch_lens(NULL);strcpy(devices[0].model,argv[2]);
    now+=STATUS_FRESH_TIME+1;on_switch_lens(NULL);
    assert(failed==11 && sent==2000 && !held);
    feed("{\"print\":{\"ipcam\":{\"current_liveview\":5}}}");on_switch_lens(NULL);
    assert(sent==2000 && failed==12);
    feed("{\"print\":{\"ipcam\":{\"support_liveview_cams\":[4]}}}");poll();
    assert(hidden && bambu_cloud_switch_lens(sn,5)!=ESP_OK);
    feed("{\"print\":{\"ipcam\":{\"support_liveview_cams\":[4,6],\"current_liveview\":4}}}");poll();
    assert(!enabled && bambu_cloud_switch_lens(sn,5)!=ESP_OK);
    assert(sent==2000);
    feed("{\"print\":{\"ipcam\":{\"support_liveview_cams\":[5,4],\"ipcam_dev\":2}}}");poll();assert(!enabled);
    feed("{\"print\":{\"ipcam\":{\"ipcam_dev\":1,\"current_liveview\":-1}}}");poll();assert(!enabled);
    feed("{\"print\":{\"ipcam\":{\"current_liveview\":4}}}");poll();on_switch_lens(NULL);
    now+=8000000;poll();assert(!s_job.switching && unconfirmed==1 && sent==2001);
    feed("{\"print\":{\"ipcam\":{\"current_liveview\":5}}}");poll();
    assert(s_job.displayed_target==4 && !s_job.switching && sent==2001);
    on_switch_lens(NULL);mqtt_ready=false;poll();
    assert(hidden && !s_job.switching && unconfirmed==2 && sent==2002 && !held);
    printf("PASS %s (%zu chars) 1000 cloud button round trips, no LAN calls, selection, model, timeout and lens guards\n",argv[2],strlen(sn));
}
'''
    src=d/"cloud_test.c"
    src.write_text("#include <stdlib.h>\n"+code)
    subprocess.run(["gcc","-std=gnu11","-Wall","-Wextra","-Werror","-Wno-unused-parameter","-no-pie",
        "-fsanitize=address,undefined","-I",d,"-I",app/"bambu/include","-I",app/"port",
        src,app/"bambu/src/bambu_model.c",app/"bambu/src/bambu_status.c",app/"port/cJSON.c","-lm","-o",d/"cloud"],check=True)
    for serial,model in (("32X000000000001","H3C"),("32X000000000000001","N10"),
                         ("331000000000001","P3C"),("331000000000000001","3DPrinter-N11")):
        subprocess.run([d/"cloud",serial,model],check=True)
