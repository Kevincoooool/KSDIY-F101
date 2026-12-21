"""Exercise the actual lock-protected publish path with a counting MQTT sink."""
from pathlib import Path
import subprocess,tempfile
app=Path(__file__).resolve().parents[1]/'src/bambu_panel/bambu'
src=(app/'src/bambu_service.c').read_text()
header=(app/'include/bambu_service.h').read_text()
code=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "bambu_model.h"
#include "bambu_status.h"
#include <string.h>
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 2
static uint32_t s_seq;

typedef int esp_err_t;
#define ESP_OK 0
#define xSemaphoreTake(a,b) ((void)0)
#define xSemaphoreGive(a) ((void)0)
static int s_lock=1,s_transport_lock=1,s_mqtt=1,s_requested_running=1;
static unsigned s_gen=1,s_active_gen=1, sent;
static struct {bambu_model_t model; char serial[32];} s_cfg={BAMBU_MODEL_P2S,"22E000000000001"};
static struct {bool connected;bambu_status_t printer;char serial[32];} s_snap={.connected=true,.serial="22E000000000001"};
#define sd_print_ready(g) ((g)==s_gen)
#define job_command_allowed(c) (true)
static char last[200];
static int esp_mqtt_client_publish(int client,const char *topic,const char *json,int length,int qos,int retain){
    const char *expected=s_cfg.model==BAMBU_MODEL_P3C ?
        "device/331000000000000001/request" : "device/22E000000000001/request";
    assert(!strcmp(topic,expected));
    snprintf(last,sizeof(last),"%s",json);
    return ++sent;
}
'''
code+=header[header.index('#define BAMBU_ERR_CONFIRM_MODE'):header.index('typedef enum {')]
code+=src[src.index('static bool model_is_core_xy'):src.index('static void read_motion_caps')]
code+=src[src.index('static uint32_t control_session;'):src.index('static void trim_inplace')]
code+=r'''
'''
code+=src[src.index('static bool serial_eq_i'):src.index('/** topic: device/')]
code+=src[src.index('static uint32_t reserve_sequence'):src.index('esp_err_t bambu_mqtt_publish_root')]
code+=src[src.index('static bool liveview_matches_locked'):src.index('void bambu_service_snapshot')]
code+=r'''
int main(void) {
 assert(model_is_core_xy(BAMBU_MODEL_P2S) && !model_is_core_xy(BAMBU_MODEL_A1));
 for(int i=0;i<1000;++i) {
    s_cfg.model=BAMBU_MODEL_P2S;
    unsigned n=sent;
    new_control_session();
    uint32_t old=bambu_control_session();
    assert(old && transport_publish("{}",true,NULL,NULL)<0 && sent==n);
    assert(publish_request_json("{}")>0 && sent==n+1);
    new_control_session();
    assert(!bambu_confirm_mode(old));
    assert(bambu_confirm_mode(bambu_control_session()) && sent==n+1);
    assert(transport_publish("{}",true,NULL,NULL)>0 && sent==n+2);
    s_snap.printer.mqtt_verify_failed=true;new_control_session();
    assert(!bambu_control_session() && control_policy_locked()==BAMBU_ERR_MQTT_REJECTED);
    assert(transport_publish("{}",true,NULL,NULL)<0 && sent==n+2);
    s_snap.printer.mqtt_verify_failed=false;
    assert(transport_publish("{}",true,NULL,NULL)<0);
    old=bambu_control_session();++s_gen;
    assert(!bambu_confirm_mode(old));
    s_cfg.model=BAMBU_MODEL_A1;
    assert(transport_publish("{}",true,NULL,NULL)<0);
    s_active_gen=s_gen;new_control_session();
    assert(!bambu_confirm_mode(old));
    assert(transport_publish("{}",true,NULL,NULL)>0 && sent==n+3);
 }
 assert(sent==3000);
 for(int i=0;i<1000;i++){
    bb_liveview_t *c=&s_snap.printer.camera;
    *c=(bb_liveview_t){.count=2,.ids={4,5},.have_current=true,.current=4};
    unsigned n=sent;
    s_cfg.model=BAMBU_MODEL_P2S;new_control_session();
    assert(bambu_service_switch_view(s_cfg.serial,5)==BAMBU_ERR_CONFIRM_MODE);
    assert(bambu_confirm_mode(bambu_control_session()));
    assert(bambu_service_switch_view("OTHER",5)!=ESP_OK);
    assert(bambu_service_switch_view(s_cfg.serial,4)!=ESP_OK);
    c->ready=BB_CAM_RELEASED;
    assert(bambu_service_switch_view(s_cfg.serial,5)!=ESP_OK);
    c->ready=BB_CAM_READY;
    ++s_gen;
    assert(bambu_service_switch_view(s_cfg.serial,5)!=ESP_OK && sent==n);
    s_active_gen=s_gen;
    assert(bambu_service_switch_view(s_cfg.serial,5)==ESP_OK && sent==n+1);
    char expected[200];
    snprintf(expected,sizeof(expected),"{\"camera\":{\"command\":\"change_liveview_cam_idx\",\"sequence_id\":\"%u\",\"camera_id\":5,\"peer_name\":\"studio\",\"version\":1}}",s_seq);
    assert(!strcmp(last,expected));
    c->current=5;
    assert(bambu_service_switch_view(s_cfg.serial,4)==ESP_OK && sent==n+2);
    assert(strstr(last,"\"camera_id\":4,"));
 }
 puts("PASS 1000 camera command cycles: LAN serial, order, readiness, generation and control policy");
 printf("PASS 1000 cycles, 1000 reads + 1000 confirmed P2S + 1000 A1, total=%u\n",sent);
 unsigned prior=sent;
 s_cfg.model=BAMBU_MODEL_P3C;
 strcpy(s_cfg.serial,"331000000000000001");
 strcpy(s_snap.serial,s_cfg.serial);
 new_control_session();
 bb_liveview_t *cam=&s_snap.printer.camera;
 *cam=(bb_liveview_t){.count=1,.ids={4},.have_current=true,.current=4};
 assert(bambu_service_switch_view(s_cfg.serial,5)!=ESP_OK && sent==prior);
 cam->count=2;cam->ids[1]=5;
 assert(bambu_service_switch_view(s_cfg.serial,5)==ESP_OK && sent==prior+1);
 assert(strstr(last,"\"camera_id\":5,"));
 cam->current=5;
 assert(bambu_service_switch_view(s_cfg.serial,4)==ESP_OK && sent==prior+2);
 assert(strstr(last,"\"camera_id\":4,"));
 puts("PASS P3C LAN single-camera rejection and dual-camera commands");
}
'''
with tempfile.TemporaryDirectory(prefix='f101-p2s-') as d:
 p=Path(d)
 (p/'test.c').write_text(code)
 subprocess.run(['gcc','-std=gnu11','-I',app/'include','-fsanitize=address,undefined',p/'test.c','-I',app.parent/'port',app/'src/bambu_status.c',app.parent/'port/cJSON.c','-lm','-o',p/'test'],check=True)
 subprocess.run([p/'test'],check=True)
