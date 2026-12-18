"""Exercise the firmware parser and view model with ordered MQTT patches."""
import tempfile,subprocess
from pathlib import Path
root=Path(__file__).resolve().parents[1]/'src/bambu_panel'
with tempfile.TemporaryDirectory(prefix='f101-filament-') as tmp:
    p=Path(tmp)
    (p/'test.c').write_text(r'''
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "bambu_status.h"
static bambu_status_t s;
static bambu_filament_view_t v;
static void feed(const char *patch){
    char json[2048];
    int len=snprintf(json,sizeof(json),"{\"print\":{%s}}",patch);
    assert(len>0 && len<(int)sizeof(json));
    assert(bambu_status_apply_report_json(&s,json,len));
    bambu_filament_view(&s,&v);
}
#define PATCH(...) feed(#__VA_ARGS__)
int main(void){
    char line[112];uint32_t color;
    for(int cycle=0;cycle<1000;cycle++){
        bambu_status_reset(&s);
        PATCH("mc_percent":35);
        assert(!bb_camera_wait(&s.camera) && bb_next_camera(&s.camera)==-1);
        PATCH("ipcam":{"ipcam_dev":"2","support_liveview_cams":[4,5,5,null,-2,300],"current_liveview":4});
        assert(s.camera.ready==BB_CAM_RELEASED && bb_camera_wait(&s.camera) && s.camera.count==2);
        PATCH("ipcam":{"ipcam_dev":"1"});
        assert(!bb_camera_wait(&s.camera) && bb_next_camera(&s.camera)==5);
        PATCH("ipcam":{"current_liveview":5});
        assert(bb_next_camera(&s.camera)==4);
        PATCH("ipcam":{"current_liveview":7});
        assert(bb_camera_wait(&s.camera) && bb_next_camera(&s.camera)==4);
        PATCH("ipcam":{"ipcam_dev":"0","support_liveview_cams":[]});
        assert(bb_next_camera(&s.camera)==-1 && s.camera.ready==BB_CAM_ABSENT);
        PATCH("device":{"nozzle":{"exist":196611,"info":[{"id":0,"diameter":"0.4","temp":14418130},{"id":1,"snow":257},{"id":16,"diameter":0.6,"color_m":"ff00aaFF","snow":32768},{"id":17,"snow":65280},{"id":999}]},"extruder":{"state":18,"info":[{"id":0,"snow":0},{"id":1,"temp":13107395}]}},
              "ams":{"ams":[{"id":0,"tray":[{"id":0,"tray_type":"PLA","tray_color":"FA2032FF"}]},{"id":1,"tray":[{"id":1,"tray_type":"PETG","tray_color":"A00618FF"}]},{"id":128,"tray":[{"id":0,"tray_type":"PA"}]}]},
              "vir_slot":[{"id":65280,"tray_type":"ABS","tray_color":"000000FF"}]);
        assert(bb_nozzle_line(&s,0,line,sizeof(line),&color) && strstr(line,"A1 PLA") && strstr(line,"0.40") && strstr(line,"210/220") && color==0xfa2032);
        assert(bb_nozzle_line(&s,1,line,sizeof(line),&color) && strstr(line,"B2 PETG") && strstr(line,"使用中") && strstr(line,"195/200") && color==0xa00618);
        assert(bb_nozzle_line(&s,2,line,sizeof(line),&color) && strstr(line,"HT1 PA") && strstr(line,"0.60") && color==0xff00aa);
        assert(bb_nozzle_line(&s,3,line,sizeof(line),&color) && strstr(line,"外置1 ABS") && color==0);
        PATCH("device":{"nozzle":{"exist":3,"info":[{"id":1,"snow":65535}]}});
        assert(bb_nozzle_line(&s,1,line,sizeof(line),&color) && strstr(line,"空") && color==UINT32_MAX);
        assert(!bb_nozzle_line(&s,2,line,sizeof(line),&color));
        bambu_status_reset(&s);
        assert(!bb_nozzle_line(&s,0,line,sizeof(line),&color) && !s.camera.count);
    }
    puts("PASS 1000 liveview and multi-nozzle patch cycles, active tool, rack, HT, external, empty and reset");
    PATCH("hms":[{"attr":1,"code":2},{"attr":83887360,"code":65543}]);
    assert(s.mqtt_verify_failed);
    PATCH("mc_percent":15);
    assert(s.mqtt_verify_failed);
    PATCH("hms":[]);
    assert(!s.mqtt_verify_failed);
    PATCH("hms":[{"attr":83887360,"code":65542}]);
    assert(!s.mqtt_verify_failed);
    bambu_status_reset(&s);
    puts("PASS: MQTT HMS in second position, delta retention, clearing, unrelated warning");
    bambu_status_reset(&s);
    PATCH("gcode_state":"RUNNING","mc_percent":42,"ams":{"tray_now":"2","tray_tar":"5","ams":[{"id":"0","tray":[{"id":"2","tray_type":"PLA","tray_color":"ED001AFF"}]},{"id":"1","tray":[{"id":"1","tray_type":"ABS","cols":["2233DDFF"]}]}]});
    assert(!v.busy && v.now==2 && v.target==-1);
    PATCH("ams_status":"258","stg_cur":4);
    assert(v.busy && v.step==2 && v.now==2 && v.target==5);
    assert(!strcmp(v.color[0],"ED001AFF") && !strcmp(v.color[1],"2233DDFF"));
    PATCH("nozzle_temper":193.5);
    assert(v.step==2 && v.now==2 && v.target==5 && s.progress_percent==42);
    PATCH("ams_status":259);assert(v.step==3);
    PATCH("ams_status":260);assert(v.step==4);
    PATCH("ams_status":261,"ams":{"tray_now":255});assert(v.step==5 && v.now==-2 && !v.color[0][0]);
    PATCH("ams_status":263,"ams":{"tray_now":5});assert(v.step==7 && v.now==5 && v.target==5);
    PATCH("ams_status":264);assert(v.step==8);
    PATCH("ams_status":0);assert(!v.busy && v.target==-1 && v.now==5);
    PATCH("stg_cur":4);assert(v.busy && !v.step && v.target==-1);
    PATCH("stg_cur":0);assert(!v.busy);
    PATCH("ams_status":1794);assert(!v.busy);
    PATCH("gcode_state":"IDLE","ams_status":260,"ams":{"tray_tar":"255"});
    assert(v.busy && v.step==4 && v.target==-2);
    PATCH("ams_status":262,"ams":{"tray_tar":254},"vt_tray":{"tray_color":"FFD700FF"});
    assert(v.step==8 && v.target==255 && !strcmp(v.color[1],"FFD700FF"));
    PATCH("ams_status":0);
    puts("PASS legacy, cross-AMS, unload, external spool, stage-only, cold pull and partial updates");
    bambu_status_reset(&s);
    PATCH("device":{"extruder":{"state":557058,"info":[{"id":1,"stat":65538,"snow":256,"star":32768},{"id":0,"stat":0,"snow":1,"star":1}]}},
          "ams":{"ams":[{"id":128,"tray":[{"id":0,"tray_type":"PLA","tray_color":"11AA44FF"}]},{"id":1,"tray":[{"id":0,"tray_type":"PLA","tray_color":"FFFFFF"}]}],"cfs":[2,3,4,5,6,7]});
    assert(v.busy && v.step==2 && v.now==4 && v.target==128 && v.index==1 && v.total==6);
    assert(!strcmp(v.color[1],"11AA44FF") && !strcmp(v.color[0],"FFFFFF"));
    for(int i=1;i<=18;i++){
        char buf[140];snprintf(buf,sizeof(buf),"\"device\":{\"extruder\":{\"info\":[{\"id\":1,\"stat\":%d}]}}",i);
        feed(buf);assert(v.step==i && v.busy && v.now==4 && v.target==128);
    }
    PATCH("device":{"extruder":{"info":[{"id":1,"stat":254}]}});assert(!v.step && v.busy);
    PATCH("device":{"extruder":{"state":2}});assert(!v.busy && v.now==1 && v.target==-1);
    PATCH("device":{"extruder":{"state":524290,"info":[{"id":0,"stat":5,"snow":65280,"star":257}]}},
          "vir_slot":[{"id":"65280","tray_color":"AABBCCFF"}]);
    assert(v.busy && v.now==255 && !strcmp(v.color[0],"AABBCCFF") && v.target==5);
    PATCH("mc_task":{"id":1,"step":258},"ams":{"csl":[0,259],"cfs_m":[[2,3],[3,5,7]]});
    assert(v.target==7 && v.index==2 && v.total==3);
    PATCH("mc_task":{"step":2});assert(v.target==0 && !v.total);
    PATCH("device":{"extruder":{"state":2}});assert(!v.busy);
    puts("PASS dual extruder, 18 steps, HT, encoded virtual, multi-target, switching tools, sequence and idle");
    bambu_status_reset(&s);
    PATCH("stg_cur":4,"ams":{"tray_now":0,"tray_tar":1,"ams":[{"id":0,"tray":[{"id":1,"tray_type":"ABS","tray_color":"FFFFFFEE"}]}]});
    assert(v.busy && v.target==1 && v.color[1][0]);
    PATCH("ams":{"ams":[{"id":0,"tray":[{"id":1,"tray_color":"GG1234"}]}]});
    assert(!v.color[1][0]);
    PATCH("ams":{"tray_tar":999});assert(v.target==-1);
    PATCH("gcode_state":"FINISH");assert(!v.busy);
    for(int i=0;i<1000;i++){
        PATCH("stg_cur":4,"ams_status":259,"ams":{"tray_now":"0","tray_tar":"1"});
        assert(v.busy && v.now==0 && v.target==1 && v.step==3);
        PATCH("stg_cur":0);assert(!v.busy);
    }
    PATCH("device":{"extruder":{"state":524289,"info":[{"id":0,"stat":7,"snow":0,"star":1}]}});assert(v.busy);
    bambu_filament_reset(&s);bambu_filament_view(&s,&v);
    assert(!v.busy && v.target==-1 && v.now==-1 && !v.color[1][0]);
    printf("PASS missing/invalid data, disconnect, completion and 1000 cycles; status bytes %zu\n",sizeof(s));
}
''')
    subprocess.run(['gcc','-std=c11','-Wall','-Wextra','-Werror','-g','-O1','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I'+str(root/'bambu/include'),'-I'+str(root/'port'),p/'test.c',root/'bambu/src/bambu_status.c',root/'port/cJSON.c','-lm','-o',p/'test'],check=True)
    subprocess.run([p/'test'],check=True)
