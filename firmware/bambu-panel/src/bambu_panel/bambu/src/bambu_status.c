#include "bambu_status.h"
#include "bambu_cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <math.h>

static cJSON *field(cJSON *obj, const char *name)
{
    return cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, name) : NULL;
}

static bool merge_number(cJSON *obj, const char *name, float *value)
{
    cJSON *v = field(obj, name);
    if (!cJSON_IsNumber(v)) return false;
    *value = (float)v->valuedouble;
    return true;
}

static bool merge_int(cJSON *obj, const char *name, int *value)
{
    cJSON *v = field(obj, name);
    if (!cJSON_IsNumber(v)) return false;
    *value = (int)v->valuedouble;
    return true;
}

static bambu_print_state_t parse_state(const char *value)
{
    if (!value) return BAMBU_PRINT_UNKNOWN;
    if (strcmp(value, "RUNNING") == 0 || strcmp(value, "PRINTING") == 0) {
        return BAMBU_PRINT_RUNNING;
    }
    if (strcmp(value, "PAUSE") == 0 || strcmp(value, "PAUSING") == 0) {
        return BAMBU_PRINT_PAUSED;
    }
    if (strcmp(value, "PREPARE") == 0) return BAMBU_PRINT_PREPARE;
    if (strcmp(value, "FINISH") == 0) return BAMBU_PRINT_FINISHED;
    if (strcmp(value, "FAILED") == 0) return BAMBU_PRINT_FAILED;
    if (strcmp(value, "IDLE") == 0) return BAMBU_PRINT_IDLE;
    return BAMBU_PRINT_UNKNOWN;
}

static int fun_hex_bit(const char *fun,int start,int count)
{
    if(!fun || start<0 || count<1 || count>30)return 0;
    size_t n=strlen(fun);unsigned result=0;
    for(int bit=0;bit<count;++bit){
        size_t nibble=(unsigned)(start+bit)/4;
        if(nibble>=n)continue;
        unsigned char c=fun[n-1-nibble];
        int v=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
        if(v<0)continue;
        if(v&(1u<<((start+bit)%4)))result|=1u<<bit;
    }
    return (int)result;
}

static bool json_int(cJSON *v,int *out)
{
    if(cJSON_IsNumber(v) && isfinite(v->valuedouble) && v->valuedouble>=-2147483647.0 && v->valuedouble<=2147483647.0){*out=(int)v->valuedouble;return true;}
    if(cJSON_IsString(v) && v->valuestring){
        char *end=NULL;long value=strtol(v->valuestring,&end,10);
        if(end!=v->valuestring && (!*end || strcmp(end,"dBm")==0) && value>=-2147483647L && value<=2147483647L){*out=(int)value;return true;}
    }
    return false;
}

static void merge_fun_caps(cJSON *print, bambu_status_t *status, bool *changed)
{
    cJSON *fun = field(print, "fun");
    if (!cJSON_IsString(fun) || !fun->valuestring || !fun->valuestring[0]) {
        return;
    }
    strncpy(status->fun_hex, fun->valuestring, sizeof(status->fun_hex) - 1);
    status->fun_hex[sizeof(status->fun_hex) - 1] = 0;
    status->cap_mqtt_homing = fun_hex_bit(status->fun_hex, 32, 1) != 0;
    status->cap_mqtt_axis = fun_hex_bit(status->fun_hex, 38, 1) != 0;
    status->cap_mqtt_bed_temp = fun_hex_bit(status->fun_hex, 39, 1) != 0;
    *changed = true;
}

void bambu_status_reset(bambu_status_t *status)
{
    if (!status) return;
    memset(status, 0, sizeof(*status));
    status->state = BAMBU_PRINT_UNKNOWN;
    status->remaining_minutes = -1;
    bambu_filament_reset(status);
}

static bool merge_base(bambu_status_t *status,cJSON *print)
{
    if(!cJSON_IsObject(print))return false;

    bool changed = false;
    cJSON *v = field(print, "gcode_state");
    if (cJSON_IsString(v) && v->valuestring) {
        bambu_print_state_t next = parse_state(v->valuestring);
        if (next != BAMBU_PRINT_UNKNOWN) status->state = next;
        changed = true;
    }
    changed |= merge_number(print, "nozzle_temper", &status->nozzle_temp);
    changed |= merge_number(print, "nozzle_target_temper", &status->nozzle_target);
    changed |= merge_number(print, "bed_temper", &status->bed_temp);
    changed |= merge_number(print, "bed_target_temper", &status->bed_target);
    changed |= merge_number(print, "chamber_temper", &status->chamber_temp);
    changed |= merge_int(print, "mc_percent", &status->progress_percent);
    changed |= merge_int(print, "mc_remaining_time", &status->remaining_minutes);
    changed |= merge_int(print, "layer_num", &status->layer_current);
    changed |= merge_int(print, "total_layer_num", &status->layer_total);

    v = field(print, "subtask_name");
    if (cJSON_IsString(v) && v->valuestring) {
        strncpy(status->task_name, v->valuestring, sizeof(status->task_name) - 1);
        status->task_name[sizeof(status->task_name) - 1] = 0;
        changed = true;
    } else {
        v = field(print, "gcode_file");
        if (cJSON_IsString(v) && v->valuestring) {
            strncpy(status->task_name, v->valuestring, sizeof(status->task_name) - 1);
            status->task_name[sizeof(status->task_name) - 1] = 0;
            changed = true;
        }
    }

    /* gcode_file 原文单独留存（封面候选路径用），与 task_name 的优先级合并解耦 */
    v = field(print, "gcode_file");
    if (cJSON_IsString(v) && v->valuestring) {
        strncpy(status->gcode_file, v->valuestring, sizeof(status->gcode_file) - 1);
        status->gcode_file[sizeof(status->gcode_file) - 1] = 0;
        changed = true;
    }
    {
        int plate = 0;
        if (merge_int(print, "plate_idx", &plate) && plate > 0) {
            status->plate_idx = plate;
            changed = true;
        }
    }

    if (status->progress_percent < 0) status->progress_percent = 0;
    if (status->progress_percent > 100) status->progress_percent = 100;
    if (changed) status->has_data = true;
    return changed;
}

bool bambu_status_apply_json(bambu_status_t *status,const char *json,size_t json_len)
{
    if(!status || !json || !json_len)return false;
    cJSON *root=cJSON_ParseWithLength(json,json_len);
    bool changed=merge_base(status,field(root,"print"));
    cJSON_Delete(root);
    return changed;
}

static bool merge_fan_pct(cJSON *print,const char *name,int *pct)
{
    int raw;if(!json_int(field(print,name),&raw) || raw<0 || raw>15)return false;
    *pct=(raw*100+7)/15;return true;
}

static void merge_lights(cJSON *print, bambu_status_t *status, bool *changed)
{
    cJSON *arr = field(print, "lights_report");
    if (!cJSON_IsArray(arr)) {
        return;
    }
    cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsObject(it)) {
            continue;
        }
        cJSON *node = field(it, "node");
        cJSON *mode = field(it, "mode");
        if (!cJSON_IsString(node) || !cJSON_IsString(mode)) {
            continue;
        }
        bool on = strcmp(mode->valuestring, "on") == 0;
        if (strcmp(node->valuestring, "chamber_light") == 0) {
            status->chamber_light_on = on;
            *changed = true;
        } else if (strcmp(node->valuestring, "work_light") == 0) {
            status->work_light_on = on;
            *changed = true;
        }
    }
}

static void merge_hms(cJSON *print, bambu_status_t *status, bool *changed)
{
    cJSON *arr = field(print, "hms");
    if (!cJSON_IsArray(arr)) {
        return;
    }
    status->mqtt_verify_failed = false;
    cJSON *item;
    cJSON_ArrayForEach(item, arr) {
        cJSON *a = field(item, "attr"), *c = field(item, "code");
        if (cJSON_IsNumber(a) && cJSON_IsNumber(c) &&
            a->valuedouble == 0x05000500 && c->valuedouble == 0x00010007) {
            status->mqtt_verify_failed = true;
            break;
        }
    }
    int n = cJSON_GetArraySize(arr);
    if (n <= 0) {
        status->hms_count = 0;
        status->hms_summary[0] = 0;
        *changed=true;
        return;
    }
    status->hms_count = n;
    cJSON *first = cJSON_GetArrayItem(arr, 0);
    if (cJSON_IsObject(first)) {
        cJSON *attr = field(first, "attr");
        cJSON *code = field(first, "code");
        unsigned a = cJSON_IsNumber(attr) ? (unsigned)attr->valuedouble : 0;
        unsigned c = cJSON_IsNumber(code) ? (unsigned)code->valuedouble : 0;
        snprintf(status->hms_summary, sizeof(status->hms_summary),
                 "HMS %u:%u%s", a, c, n > 1 ? " …" : "");
    } else {
        snprintf(status->hms_summary, sizeof(status->hms_summary), "HMS ×%d", n);
    }
    *changed = true;
}

static void merge_color(char dst[9], cJSON *tray)
{
    cJSON *v=field(tray,"tray_color");
    if(!v || (cJSON_IsString(v) && !v->valuestring[0])){
        cJSON *alt=cJSON_GetArrayItem(field(tray,"cols"),0);
        if(alt)v=alt;
    }
    if(!v)return;
    const char *s=cJSON_IsString(v)?v->valuestring:"";
    size_t len=strlen(s);
    dst[0]=0;
    if(len!=6 && len!=8)return;
    for(size_t i=0;i<len;i++)if(!isxdigit((unsigned char)s[i]))return;
    memcpy(dst,s,len+1);
}

void bambu_filament_reset(bambu_status_t *s)
{
    bambu_filament_report_t *r=&s->filament;
    memset(r,0,sizeof(*r));
    memset(&s->nozzles,0,sizeof(s->nozzles));
    for(unsigned i=0;i<BB_NOZZLES;i++)s->nozzles.items[i].slot=BAMBU_SLOT_UNKNOWN;
    s->ams_tray_count=0;s->ams_installed=false;
    memset(s->ams_trays,0,sizeof(s->ams_trays));
    for(unsigned i=0;i<BAMBU_AMS_TRAYS;i++)
        s->ams_trays[i].unit_id=s->ams_trays[i].slot_id=s->ams_trays[i].remain_percent=-1;
    s->ams_active_tray=r->legacy_now=r->legacy_target=r->legacy_stat=-1;
    for(int i=0;i<2;i++)r->tool[i]=(bambu_extruder_report_t){-1,-1,-1};
}

/* Studio DevExtruderSystem.cpp ParseV1_0 / ParseV2_0. 255 is unload
 * in V1, but (255,0) selects the external spool in V2. */
static int slot_key(int raw,bool packed)
{
    if(raw<0 || raw>(packed?65535:255))return BAMBU_SLOT_UNKNOWN;
    if(!packed){
        if(raw==255)return BAMBU_SLOT_EMPTY;
        if(raw==254)return 255;
        return raw<64 || (raw>=128 && raw<=135)?raw:BAMBU_SLOT_UNKNOWN;
    }
    int unit=raw>>8,slot=raw&255;
    if(slot>=254)return BAMBU_SLOT_EMPTY;
    if(unit>=254 || (unit>=128 && unit<=135))return unit;
    return unit<16 && slot<4?unit*4+slot:BAMBU_SLOT_UNKNOWN;
}

static const char *slot_color(const bambu_status_t *s,int key)
{
    if(key==254 || key==255)return s->filament.ext_color[255-key];
    if(key>=128 && key<=135)return s->filament.ht_color[key-128];
    for(int i=0;key>=0 && i<BAMBU_AMS_TRAYS;i++){
        const bambu_ams_tray_t *t=&s->ams_trays[i];
        if(t->unit_id==key/4 && t->slot_id==key%4)return t->color_hex;
    }
    return "";
}

void bambu_filament_view(const bambu_status_t *s,bambu_filament_view_t *v)
{
    const bambu_filament_report_t *r=&s->filament;
    bool legacy=(r->legacy_stat>>8)==1;
    /* state[19] is busy, [18:15] selects the loading extruder (not
     * necessarily the printing one at [7:4]). Keep tools separate. */
    bool busy=r->have_state && ((r->tool_state>>19)&1);
    unsigned id=(r->tool_state>>(busy?15:4))&15;
    if(!r->have_state && r->tools_seen==2)id=1;
    if(id>=2 && (r->tool_state&15)==1)id=0;
    if(!r->have_state)for(int i=0;i<2;i++)
        if((r->tool[i].stat>>8)==1){id=i;busy=true;break;}
    bool changing=busy || legacy || r->stage_change;
    if((r->legacy_stat>>8)==7)changing=false;
    const bambu_extruder_report_t *ex=id<2 && (r->tools_seen&(1u<<id))?&r->tool[id]:NULL;
    int now=ex && ex->now!=-1?ex->now:r->legacy_now;
    int target=ex && ex->target!=-1?ex->target:r->legacy_target;
    if(r->substep<r->target_count && (r->multi || target==BAMBU_SLOT_UNKNOWN)
       && r->targets[r->substep]!=BAMBU_SLOT_UNKNOWN && target!=BAMBU_SLOT_EMPTY)
        target=r->targets[r->substep];
    unsigned step=legacy?(r->legacy_stat&255):0;
    if(legacy && step==6)step=target>=254?8:5;
    if(legacy && step==11)step=8;
    if(ex && ex->stat>=0 && (busy || (ex->stat>>8)==1 || (changing && ex->stat<256)) && (ex->stat&255))
        step=ex->stat&255;
    *v=(bambu_filament_view_t){.busy=changing,.step=changing && step<=18?step:0,
                              .now=now,.target=changing?target:BAMBU_SLOT_UNKNOWN};
    if(v->step)for(int i=0;i<r->count;i++){
        if(v->step!=r->sequence[i])continue;
        if(v->index){v->index=v->total=0;break;} /* repeated steps are ambiguous */
        v->index=i+1;v->total=r->count;
    }
    snprintf(v->color[0],9,"%s",slot_color(s,now));
    snprintf(v->color[1],9,"%s",slot_color(s,v->target));
}

static bool merge_slot(cJSON *obj,const char *name,int16_t *dst,bool packed)
{
    int v;
    cJSON *j=field(obj,name);
    if(!j)return false;
    if(json_int(j,&v))*dst=slot_key(v,packed);
    else *dst=BAMBU_SLOT_UNKNOWN;
    return true;
}

/* BambuStudio DevCamera and MediaPlayCtrl. Missing keys are patches,
 * never infer support from a model name or a default camera number. */
static int camera_index(const bb_liveview_t *cam, unsigned id)
{
    for(unsigned i=0;i<cam->count;i++)if(cam->ids[i]==id)return (int)i;
    return -1;
}

int bb_next_camera(const bb_liveview_t *cam)
{
    if(cam->count<2)return -1;
    int at=cam->have_current?camera_index(cam,cam->current):-1;
    return cam->ids[(at+1)%cam->count];
}

const char *bb_camera_wait(const bb_liveview_t *cam)
{
    if(cam->ready==BB_CAM_RELEASED)return "相机准备中，自动重连";
    if(cam->ready==BB_CAM_ABSENT)return "打印机相机不可用";
    if(cam->count>=2 && cam->have_current && camera_index(cam,cam->current)<0)
        return "当前镜头不可用，请切换";
    return NULL;
}

static bool merge_camera(bb_liveview_t *cam,cJSON *ip)
{
    bool changed=false;
    int v;
    cJSON *dev=field(ip,"ipcam_dev");
    if(json_int(dev,&v) && v>=0 && v<=255){
        cam->ready=v==1?BB_CAM_READY:v==2?BB_CAM_RELEASED:BB_CAM_ABSENT;
        changed=true;
    }
    if(json_int(field(ip,"current_liveview"),&v) && v>=-1 && v<=255){
        cam->have_current=v>=0;
        cam->current=v<0?0:v;
        changed=true;
    }
    cJSON *cams=field(ip,"support_liveview_cams"),*item;
    if(cJSON_IsArray(cams)){
        cam->count=0;
        cJSON_ArrayForEach(item,cams){
            if(json_int(item,&v) && v>=0 && v<=255 && camera_index(cam,v)<0)
                cam->ids[cam->count++]=v;
            if(cam->count==sizeof(cam->ids))break;
        }
        changed=true;
    }
    return changed;
}

static bool rgb24(const char *hex,uint32_t *rgb)
{
    if(!hex || (strlen(hex)!=6 && strlen(hex)!=8))return false;
    uint32_t value=0;
    for(unsigned i=0;i<6;i++){
        unsigned char c=hex[i];
        if(!isxdigit(c))return false;
        value=(value<<4)+(isdigit(c)?c-'0':tolower(c)-'a'+10);
    }
    *rgb=value;
    return true;
}

static int nozzle_id(unsigned index){return index<2?(int)index:(int)index+14;}

static void merge_heat(bb_nozzle_t *n,cJSON *temp)
{
    if(!cJSON_IsNumber(temp) || temp->valuedouble<0 || temp->valuedouble>4294967295.0)return;
    uint32_t packed=(uint32_t)temp->valuedouble;
    n->temp=packed&65535;
    n->target=packed>>16;
    n->has_temp=n->temp<1000 && n->target<1000;
}

static void merge_spool(char color[9],char type[12],cJSON *tray)
{
    merge_color(color,tray);
    cJSON *v=field(tray,"tray_type");
    if(cJSON_IsString(v))snprintf(type,12,"%s",v->valuestring);
}

static bool merge_nozzles(bb_nozzles_t *all,cJSON *obj)
{
    bool changed=false;
    cJSON *list=field(obj,"info"),*it;
    if(cJSON_IsArray(list) && !cJSON_GetArraySize(list)){
        memset(all,0,sizeof(*all));
        changed=true;
    }
    cJSON *mask=field(obj,"exist");
    if(cJSON_IsNumber(mask) && mask->valuedouble>=0 && mask->valuedouble<=4294967295.0){
        all->exist=(uint32_t)mask->valuedouble;
        all->have_exist=true;
        for(unsigned i=0;i<BB_NOZZLES;i++)if(!(all->exist&(1u<<nozzle_id(i))))
            all->items[i]=(bb_nozzle_t){.slot=BAMBU_SLOT_UNKNOWN};
        changed=true;
    }
    if(!cJSON_IsArray(list))return changed;
    cJSON_ArrayForEach(it,list){
        int id;
        if(!json_int(field(it,"id"),&id) || id<0 || (id>=2 && id<16) || id>=16+BB_NOZZLES-2)continue;
        if(all->have_exist && !(all->exist&(1u<<id)))continue;
        bb_nozzle_t *n=&all->items[id<2?id:id-14];
        if(!n->seen)n->slot=BAMBU_SLOT_UNKNOWN;
        n->seen=changed=true;
        merge_slot(it,"snow",&n->slot,true);
        cJSON *dia=field(it,"diameter"),*temp=field(it,"temp"),*color=field(it,"color_m");
        if(dia){
            double mm=cJSON_IsNumber(dia)?dia->valuedouble:cJSON_IsString(dia)?atof(dia->valuestring):0;
            n->diameter_um=mm>0 && mm<=5?(uint16_t)(mm*1000+0.5):0;
        }
        merge_heat(n,temp);
        if(color){
            uint32_t rgb;
            n->has_color=cJSON_IsString(color) && rgb24(color->valuestring,&rgb);
            if(n->has_color){n->rgb[0]=rgb>>16;n->rgb[1]=rgb>>8;n->rgb[2]=rgb;}
        }
    }
    return changed;
}

bool bb_nozzle_line(const bambu_status_t *s,unsigned i,char *line,size_t size,uint32_t *color)
{
    if(i>=BB_NOZZLES)return false;
    const bb_nozzle_t *n=&s->nozzles.items[i];
    const bambu_filament_report_t *f=&s->filament;
    bool tool=i<2 && (f->tools_seen&(1u<<i));
    if(s->nozzles.have_exist && !(s->nozzles.exist&(1u<<nozzle_id(i))))return false;
    if(!n->seen && !tool && !s->nozzles.have_exist)return false;
    bool active=i<2 && f->have_state && ((f->tool_state>>4)&15)==i;
    int slot=n->slot;
    if(tool && f->tool[i].now!=BAMBU_SLOT_UNKNOWN)slot=f->tool[i].now;
    char name[24],heat[32]="",dia[22]="",feed[24]="--";
    snprintf(name,sizeof(name),i<2?"喷嘴 %u":"喷嘴架 %u",i<2?i+1:i-1);
    if(n->has_temp)snprintf(heat,sizeof(heat)," %u/%u°C",n->temp,n->target);
    if(n->diameter_um)snprintf(dia,sizeof(dia)," %u.%02u mm",n->diameter_um/1000,(n->diameter_um%1000)/10);
    const char *type="";
    if(slot>=0 && slot<64){
        snprintf(feed,sizeof(feed),"%c%d",'A'+slot/4,1+slot%4);
        for(int k=0;k<BAMBU_AMS_TRAYS;k++){
            const bambu_ams_tray_t *t=&s->ams_trays[k];
            if(t->present && t->unit_id==slot/4 && t->slot_id==slot%4){type=t->type;break;}
        }
    }else if(slot>=128 && slot<=135){
        snprintf(feed,sizeof(feed),"HT%d",slot-127);
        type=f->ht_type[slot-128];
    }else if(slot==254 || slot==255){
        snprintf(feed,sizeof(feed),"外置%d",256-slot);
        type=f->ext_type[255-slot];
    }
    else if(slot==BAMBU_SLOT_EMPTY)snprintf(feed,sizeof(feed),"空");
    *color=UINT32_MAX;
    if(!rgb24(slot_color(s,slot),color) && n->has_color && slot!=BAMBU_SLOT_EMPTY)
        *color=((uint32_t)n->rgb[0]<<16)|(n->rgb[1]<<8)|n->rgb[2];
    snprintf(line,size,"%s%s%s%s  %s %s",active?"使用中 ":"",name,dia,heat,feed,type);
    return true;
}

bool bambu_merge_filament(bambu_status_t *s,cJSON *print)
{
    bambu_filament_report_t *r=&s->filament;
    cJSON *ams=field(print,"ams");
    /* Bambuddy flattens tray_now/tray_tar into the status object. */
    if(!cJSON_IsObject(ams))ams=print;
    bool changed=false;
    int n;
    changed|=merge_nozzles(&s->nozzles,field(field(print,"device"),"nozzle"));
    changed|=merge_camera(&s->camera,field(print,"ipcam"));
    bool was_stage=r->stage_change;
    bool has_stage=json_int(field(print,"stg_cur"),&n);
    if(has_stage){r->stage_change=n==4;changed=true;}
    bool has_legacy=json_int(field(print,"ams_status"),&n);
    if(has_legacy){r->legacy_stat=n&0x7fff;changed=true;}
    changed|=merge_slot(ams,"tray_now",&r->legacy_now,false);
    changed|=merge_slot(ams,"tray_tar",&r->legacy_target,false);
    cJSON *virt=field(print,"vir_slot"),*it;
    if(cJSON_IsArray(virt)){
        if(!cJSON_GetArraySize(virt)){
            memset(r->ext_color,0,sizeof(r->ext_color));
            memset(r->ext_type,0,sizeof(r->ext_type));
        }
        cJSON_ArrayForEach(it,virt){
            if(!json_int(field(it,"id"),&n) || n<0 || n>65535)continue;
            n=(n>>8)+(n&255);
            if(n==255)merge_spool(r->ext_color[0],r->ext_type[0],it);
            else if(n==254)merge_spool(r->ext_color[1],r->ext_type[1],it);
        }
        changed=true;
    }else if(field(print,"vt_tray")){
        merge_spool(r->ext_color[0],r->ext_type[0],field(print,"vt_tray"));changed=true;
    }
    /* DevMcTask + DevFilaSystem: slots are per subtask. Use a sequence
     * only when the printer supplied it, never invent a progress %. */
    cJSON *task=field(print,"mc_task");
    if(json_int(field(task,"id"),&n)){
        r->multi=n==1;
        if(!r->multi)r->substep=0;
        changed=true;
    }
    if(json_int(field(task,"step"),&n)){
        unsigned sub=(n>>8)&255;
        if(sub!=r->substep)r->count=0;
        r->substep=sub;changed=true;
    }
    cJSON *slots=field(ams,"csl");
    if(!slots)slots=field(ams,"cs");
    if(cJSON_IsArray(slots)){
        r->target_count=0;
        cJSON_ArrayForEach(it,slots){
            if(r->target_count>=16)break;
            r->targets[r->target_count++]=json_int(it,&n)?slot_key(n,true):BAMBU_SLOT_UNKNOWN;
        }
        changed=true;
    }
    cJSON *seq=r->multi?cJSON_GetArrayItem(field(ams,"cfs_m"),r->substep):NULL;
    if(!seq)seq=field(ams,"cfs");
    if(cJSON_IsArray(seq)){
        r->count=0;
        cJSON_ArrayForEach(it,seq){
            if(!json_int(it,&n) || n<1 || n>18 || r->count>=sizeof(r->sequence)){r->count=0;break;}
            r->sequence[r->count++]=n;
        }
        changed=true;
    }
    cJSON *ex=field(field(print,"device"),"extruder");
    bool has_state=json_int(field(ex,"state"),&n) && n>=0;
    if(has_state){
        r->tool_state=(uint32_t)n;r->have_state=true;changed=true;
        if((n&15)==1){
            r->tools_seen&=1;
            r->tool[1]=(bambu_extruder_report_t){-1,-1,-1};
        }
    }
    cJSON *list=field(ex,"info");
    if(cJSON_IsArray(list) && !cJSON_GetArraySize(list)){
        r->tools_seen=0;
        for(int i=0;i<2;i++)r->tool[i]=(bambu_extruder_report_t){-1,-1,-1};
        changed=true;
    }
    cJSON_ArrayForEach(it,list){
        int id;
        if(!json_int(field(it,"id"),&id) || id<0 || id>1)continue;
        r->tools_seen|=1u<<id;
        merge_heat(&s->nozzles.items[id],field(it,"temp"));
        bambu_extruder_report_t *tool=&r->tool[id];
        changed|=merge_slot(it,"snow",&tool->now,true);
        changed|=merge_slot(it,"star",&tool->target,true);
        if(json_int(field(it,"stat"),&n)){tool->stat=n&0x7fff;changed=true;}
    }
    /* A completed transition must not reappear on the next temperature
     * patch. Preserve the loaded slot, clear only transient information. */
    bool ended=has_state && !(r->tool_state&(1u<<19));
    bool explicit_busy=(has_state && !ended) || (has_legacy && (r->legacy_stat>>8)==1);
    cJSON *state=field(print,"gcode_state");
    bool terminal=cJSON_IsString(state) && (s->state==BAMBU_PRINT_FINISHED || s->state==BAMBU_PRINT_FAILED ||
                   (s->state==BAMBU_PRINT_IDLE && r->stage_change));
    if(terminal && !has_state && !has_legacy)r->stage_change=false;
    if(!explicit_busy && (ended || (has_legacy && !(r->tool_state&(1u<<19))) || terminal ||
                          (has_stage && was_stage && !r->stage_change))){
        if(!has_stage || terminal)r->stage_change=false;
        if(!has_legacy)r->legacy_stat=-1;
        r->tool_state&=~(1u<<19);
        for(int i=0;i<2;i++)r->tool[i].stat=-1;
        changed=true;
    }
    if(changed){
        bambu_filament_view_t view;
        bambu_filament_view(s,&view);
        s->ams_active_tray=view.now;
        if(!view.busy && (ended || has_legacy || has_stage || terminal)){
            for(int i=0;i<2;i++)r->tool[i].stat=-1;
            r->legacy_target=-1;
            r->count=r->target_count=r->substep=0;r->multi=false;
            for(int i=0;i<2;i++)r->tool[i].target=-1;
        }
    }
    return changed;
}

static void merge_ams(cJSON *print,bambu_status_t *status,bool *changed)
{
    cJSON *ams=field(print,"ams");if(!cJSON_IsObject(ams))return;

    cJSON *units=field(ams,"ams");if(!cJSON_IsArray(units))return;
    if(!cJSON_GetArraySize(units)){
        memset(status->filament.ht_color,0,sizeof(status->filament.ht_color));
        memset(status->filament.ht_type,0,sizeof(status->filament.ht_type));
        memset(status->ams_trays,0,sizeof(status->ams_trays));
        for(unsigned i=0;i<BAMBU_AMS_TRAYS;++i){status->ams_trays[i].unit_id=-1;status->ams_trays[i].slot_id=-1;status->ams_trays[i].remain_percent=-1;}
        status->ams_installed=false;status->ams_tray_count=0;*changed=true;return;
    }
    status->ams_installed=true;
    cJSON *unit;
    cJSON_ArrayForEach(unit,units){
        int uid;if(!json_int(field(unit,"id"),&uid) || uid<0)continue;
        if(uid>=128 && uid<=135){
            cJSON *first=cJSON_GetArrayItem(field(unit,"tray"),0);
            if(!first || !first->child || !first->child->next){
                status->filament.ht_color[uid-128][0]=0;
                status->filament.ht_type[uid-128][0]=0;
            }else merge_spool(status->filament.ht_color[uid-128],status->filament.ht_type[uid-128],first);
            continue;
        }
        if(uid>15)continue;
        cJSON *trays=field(unit,"tray"),*tr;
        if(!cJSON_IsArray(trays))continue;
        cJSON_ArrayForEach(tr,trays){
            int sid;if(!json_int(field(tr,"id"),&sid) || sid<0 || sid>3)continue;
            bambu_ams_tray_t *target=NULL;
            for(unsigned i=0;i<BAMBU_AMS_TRAYS;++i)if(status->ams_trays[i].unit_id==uid && status->ams_trays[i].slot_id==sid){target=&status->ams_trays[i];break;}
            if(!target)for(unsigned i=0;i<BAMBU_AMS_TRAYS;++i)if(status->ams_trays[i].unit_id<0){target=&status->ams_trays[i];break;}
            if(!target)continue;
            target->unit_id=uid;target->slot_id=sid;snprintf(target->tray_id,sizeof(target->tray_id),"%d",sid);
            cJSON *type=field(tr,"tray_type");
            if(cJSON_IsString(type) && type->valuestring){snprintf(target->type,sizeof(target->type),"%s",type->valuestring);target->present=type->valuestring[0]!=0;}
            merge_color(target->color_hex,tr);
            if((cJSON_IsString(type) && !target->present) || !tr->child->next){
                target->present=false;target->type[0]=target->color_hex[0]=0;target->remain_percent=-1;
            }
            int remain;if(json_int(field(tr,"remain"),&remain))target->remain_percent=remain>=0&&remain<=100?remain:-1;
        }
    }
    status->ams_tray_count=0;
    for(unsigned i=0;i<BAMBU_AMS_TRAYS;++i)if(status->ams_trays[i].present)++status->ams_tray_count;
    *changed=true;
}

bool bambu_status_apply_report_json(bambu_status_t *status,
                                    const char *json, size_t json_len)
{
    if (!status || !json || json_len == 0) {
        return false;
    }

    bool changed = false;

    cJSON *root = cJSON_ParseWithLength(json, json_len);
    if (!root) {
        return changed;
    }

    cJSON *print = field(root, "print");
    if (cJSON_IsObject(print)) {
        changed=merge_base(status,print);
        merge_fun_caps(print, status, &changed);
        changed |= merge_int(print, "spd_lvl", &status->speed_level);
        changed |= merge_int(print, "spd_mag", &status->speed_mag);
        changed |= json_int(field(print,"wifi_signal"),&status->wifi_signal);
        cJSON *pe = field(print, "print_error");
        if (cJSON_IsNumber(pe)) {
            status->print_error = (uint32_t)pe->valuedouble;
            changed = true;
        }
        changed |= merge_fan_pct(print, "cooling_fan_speed", &status->cooling_fan_pct);
        changed |= merge_fan_pct(print, "heatbreak_fan_speed", &status->heatbreak_fan_pct);
        changed |= merge_fan_pct(print, "big_fan1_speed", &status->big_fan1_pct);
        changed |= merge_fan_pct(print, "big_fan2_speed", &status->big_fan2_pct);
        merge_lights(print, status, &changed);
        merge_hms(print, status, &changed);
        merge_ams(print, status, &changed);
        changed |= bambu_merge_filament(status,print);
    }

    bool printer_changed=changed;
    cJSON *info = field(root, "info");
    if (cJSON_IsObject(info)) {
        cJSON *modules=field(info,"module"),*module;
        cJSON_ArrayForEach(module,modules){
            cJSON *name=field(module,"name"),*version=field(module,"sw_ver"),*product=field(module,"product_name");
            if(cJSON_IsString(name) && name->valuestring && strcmp(name->valuestring,"ota")==0){
                if(cJSON_IsString(version) && version->valuestring){snprintf(status->fw_version,sizeof(status->fw_version),"%s",version->valuestring);changed=true;}
                if(cJSON_IsString(product) && product->valuestring){snprintf(status->fw_machine,sizeof(status->fw_machine),"%s",product->valuestring);changed=true;}
            }
        }
        cJSON *ver = field(info, "version");
        if (cJSON_IsString(ver) && ver->valuestring) {
            strncpy(status->fw_version, ver->valuestring, sizeof(status->fw_version) - 1);
            changed = true;
        }
        cJSON *mach = field(info, "machine");
        if (cJSON_IsString(mach) && mach->valuestring) {
            strncpy(status->fw_machine, mach->valuestring, sizeof(status->fw_machine) - 1);
            changed = true;
        }
    }

    if (printer_changed) status->has_data=true;
    cJSON_Delete(root);
    return changed;
}
