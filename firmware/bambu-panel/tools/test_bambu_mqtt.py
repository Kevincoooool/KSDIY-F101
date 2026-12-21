#!/usr/bin/env python3
"""Exercise the actual native MQTT adapter with ASan/UBSan."""
from pathlib import Path
import os, subprocess,tempfile,shutil
P=Path(__file__).resolve().parent.parent;A=P/'src/bambu_panel';SDK=Path(os.environ['F101_SDK'])
M=SDK/'lichee/rtos-components/thirdparty/network/mqtt'
def run(cmd):subprocess.run([str(x) for x in cmd],check=True)
with tempfile.TemporaryDirectory(prefix='bambu-test-') as temp:
 d=Path(temp)
 flags=['gcc','-std=c11','-g','-O1','-Wall','-Wextra','-Werror','-Wno-unused-parameter','-fsanitize=address,undefined','-fno-omit-frame-pointer','-ffunction-sections','-fdata-sections']
 shutil.copy2(A/'port/mqtt_client.h',d/'mqtt_client.h');shutil.copy2(A/'port/mqtt_client_f101.c',d/'mqtt_client_f101.c');(d/'freertos').mkdir()
 (d/'freertos/FreeRTOS.h').write_text('#pragma once\n#include <stdint.h>\n#include <stddef.h>\ntypedef int BaseType_t;typedef unsigned TickType_t;typedef void *TaskHandle_t;typedef void *SemaphoreHandle_t;typedef void *QueueHandle_t;\n#define pdTRUE 1\n#define pdPASS 1\n#define portMAX_DELAY UINT32_MAX\n#define pdMS_TO_TICKS(x) (x)\n')
 (d/'freertos/task.h').write_text('#include "FreeRTOS.h"\nBaseType_t xTaskCreate(void (*)(void *),const char *,unsigned,void *,unsigned,TaskHandle_t *);void vTaskDelete(TaskHandle_t);void vTaskDelay(TickType_t);\n')
 (d/'freertos/semphr.h').write_text('#include "FreeRTOS.h"\nSemaphoreHandle_t xSemaphoreCreateBinary(void);SemaphoreHandle_t xSemaphoreCreateMutex(void);int xSemaphoreTake(SemaphoreHandle_t,unsigned);int xSemaphoreGive(SemaphoreHandle_t);void vSemaphoreDelete(SemaphoreHandle_t);\n')
 (d/'freertos/queue.h').write_text('#include "FreeRTOS.h"\nQueueHandle_t xQueueCreate(unsigned,unsigned);int xQueueReceive(QueueHandle_t,void *,unsigned);int xQueueSend(QueueHandle_t,const void *,unsigned);void vQueueDelete(QueueHandle_t);\n')
 (d/'esp_err.h').write_text('#pragma once\ntypedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_NO_MEM 1\n#define ESP_ERR_INVALID_STATE 2\n#define ESP_ERR_INVALID_ARG 3\n')
 (d/'esp_log.h').write_text('#pragma once\n');(d/'esp_timer.h').write_text('#include <stdint.h>\nint64_t esp_timer_get_time(void);\n')
 (d/'esp_tls.h').write_text('''#pragma once
#include <sys/types.h>
#include <stddef.h>
#include <stdbool.h>
typedef struct {int unused;} esp_tls_t;
typedef struct {bool skip_common_name;int timeout_ms;} esp_tls_cfg_t;
#define MBEDTLS_ERR_SSL_WANT_READ (-123)
#define MBEDTLS_ERR_SSL_WANT_WRITE (-124)
esp_tls_t *esp_tls_init(void);void esp_tls_conn_destroy(esp_tls_t *);
int esp_tls_conn_new_sync(const char *,int,int,const esp_tls_cfg_t *,esp_tls_t *);
ssize_t esp_tls_conn_read(esp_tls_t *,void *,size_t);ssize_t esp_tls_conn_write(esp_tls_t *,const void *,size_t);
void f101_tls_read_timeout(esp_tls_t *,unsigned);
''')
 (d/'mqtt_test.c').write_text(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "mqtt_client_f101.c"
static unsigned char *input;static size_t input_n,input_pos,chunk;
static mqtt_tx_t captured;static int queue_ready=1;
int64_t esp_timer_get_time(void){static int64_t n;n+=1000;return n;}
ssize_t esp_tls_conn_read(esp_tls_t *t,void *p,size_t n){(void)t;if(input_pos==input_n)return 0;if(n>chunk)n=chunk;if(n>input_n-input_pos)n=input_n-input_pos;memcpy(p,input+input_pos,n);input_pos+=n;return n;}
int xSemaphoreTake(SemaphoreHandle_t s,unsigned n){(void)s;(void)n;return 1;}
int xSemaphoreGive(SemaphoreHandle_t s){(void)s;return 1;}
int xQueueSend(QueueHandle_t q,const void *p,unsigned t){(void)q;(void)t;if(!queue_ready)return 0;captured=*(const mqtt_tx_t *)p;return 1;}
static int frame(struct f101_mqtt_client *c,unsigned char *b,size_t n,unsigned char *out){input=b;input_n=n;input_pos=0;return read_packet(c,out);}
int main(void){
 struct f101_mqtt_client c={.capacity=1024,.timeout_ms=1000,.connected=true};
 unsigned char wire[1024],out[1024];MQTTString topic=MQTTString_initializer;topic.cstring="device/TEST/report";
 const char *json="{\"print\":{\"mc_percent\":42}}";
 int n=MQTTSerialize_publish(wire,sizeof(wire),0,0,0,0,topic,(unsigned char *)json,strlen(json));assert(n>0);
 assert(valid_publish(wire,n));
 unsigned char bad_topic[]={0x30,3,0xff,0xff,0};assert(!valid_publish(bad_topic,sizeof(bad_topic)));
 unsigned char bad_qos[]={0x32,3,0,1,'t'};assert(!valid_publish(bad_qos,sizeof(bad_qos)));
 for(chunk=1;chunk<40;chunk++){assert(frame(&c,wire,n,out)==n);assert(!memcmp(wire,out,n));}
 unsigned char large[]={0x30,0xff,0x7f};assert(frame(&c,large,sizeof(large),out)<0);assert(!strcmp(c.failure,"MQTT 消息过大"));
 unsigned char overlong[]={0x30,0x80,0x80,0x80,0x80};assert(frame(&c,overlong,sizeof(overlong),out)<0);
 unsigned char short_frame[]={0x30,2,0};assert(frame(&c,short_frame,sizeof(short_frame),out)<0);assert(!strcmp(c.failure,"MQTT 对端关闭"));
 assert(esp_mqtt_client_publish(&c,"device/TEST/request",json,0,0,0)>0);
 unsigned char dup,retained,*payload;int qos,length;unsigned short id;MQTTString name=MQTTString_initializer;
 assert(MQTTDeserialize_publish(&dup,&qos,&retained,&id,&name,&payload,&length,captured.bytes,captured.length));
 assert(qos==0&&length==(int)strlen(json)&&!memcmp(payload,json,length));free(captured.bytes);
 assert(esp_mqtt_client_subscribe(&c,"device/TEST/report",0)>0);assert(captured.bytes[0]==0x82);free(captured.bytes);

 c.read_only=true;
 assert(esp_mqtt_client_publish(&c,"device/TEST/request",json,0,0,0)<0);
 assert(f101_mqtt_request_bambu_snapshot(&c,"TEST")<0);
 strcpy(c.host,"cn.mqtt.bambulab.com"); c.port=8883;
 assert(f101_mqtt_request_bambu_snapshot(&c,"TEST/#")<0);
 assert(f101_mqtt_request_bambu_snapshot(&c,"TEST")>0);
 assert(MQTTDeserialize_publish(&dup,&qos,&retained,&id,&name,&payload,&length,captured.bytes,captured.length));
 const char *expected_topic="device/TEST/request";
 const char *expected_query="{\"pushing\":{\"sequence_id\":\"1\",\"command\":\"pushall\",\"version\":1,\"push_target\":1}}";
 assert(qos==0&&!retained&&length==(int)strlen(expected_query)&&!memcmp(payload,expected_query,length));
 assert(name.lenstring.len==(int)strlen(expected_topic) && !memcmp(name.lenstring.data,expected_topic,name.lenstring.len));
 free(captured.bytes);
 const char *sn="32X000000000001";
 assert(f101_mqtt_switch_lens(&c,sn,3,41)<0);
 assert(f101_mqtt_switch_lens(&c,sn,6,41)<0);
 assert(f101_mqtt_switch_lens(&c,"32X0000000000/#",4,41)<0);
 assert(f101_mqtt_switch_lens(&c,"20P000000000001",4,41)<0);
 c.insecure=true;assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);c.insecure=false;
 c.port=1883;assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);c.port=8883;
 strcpy(c.host,"127.0.0.1");assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);strcpy(c.host,"cn.mqtt.bambulab.com");
 assert(f101_mqtt_switch_lens(&c,"32X0000000000000/#",4,41)<0);
 assert(f101_mqtt_switch_lens(&c,"32X00000000000001",4,41)<0);
 assert(f101_mqtt_switch_lens(&c,"32X0000000000000001",4,41)<0);
 assert(f101_mqtt_switch_lens(&c,"20P000000000000001",4,41)<0);
 assert(f101_mqtt_switch_lens(&c,"3310000000000000/#",4,41)<0);
 const char *serials[]={"32X000000000001","32X000000000000001","331000000000001","331000000000000001"};
 for(size_t i=0;i<sizeof(serials)/sizeof(serials[0]);i++){
   sn=serials[i];
   assert(f101_mqtt_switch_lens(&c,sn,3,41)<0);
   assert(f101_mqtt_switch_lens(&c,sn,6,41)<0);
   for(int target=5;target>=4;--target){
     assert(f101_mqtt_switch_lens(&c,sn,target,41)>0);
     assert(MQTTDeserialize_publish(&dup,&qos,&retained,&id,&name,&payload,&length,captured.bytes,captured.length));
     char route[64]; snprintf(route,sizeof(route),"device/%s/request",sn);
     assert(name.lenstring.len==(int)strlen(route)&&!memcmp(name.lenstring.data,route,strlen(route)));
     char msg[180];
     int len=snprintf(msg,sizeof(msg),"{\"camera\":{\"command\":\"change_liveview_cam_idx\",\"sequence_id\":\"41\",\"camera_id\":%d,\"peer_name\":\"studio\",\"version\":1}}",target);
     assert(!dup&&!qos&&!retained&&len==length&&!memcmp(payload,msg,len));
     free(captured.bytes);
   }
 }
 queue_ready=0;assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);queue_ready=1;
 c.connected=false;assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);c.connected=true;
 c.read_only=false;assert(f101_mqtt_switch_lens(&c,sn,4,41)<0);
 puts("PASS P3C/H3C cloud MQTT camera-only publish, both directions and transport guards");
 assert(f101_mqtt_request_bambu_snapshot(&c,"TEST")<0);
 puts("PASS: cloud snapshot encodes only fixed pushall on the exact non-retained topic; generic cloud publish denied");
 queue_ready=0;assert(esp_mqtt_client_publish(&c,"t","x",1,0,0)<0);c.connected=false;assert(esp_mqtt_client_publish(&c,"t","x",1,0,0)<0);
 puts("PASS: native MQTT framing handles fragmented TLS reads, rejects truncation/oversize; real Paho publish/subscribe and queue failure semantics pass");return 0;
}
''')
 sources=[A/'codec'/(n+'.c') for n in ['MQTTConnectClient','MQTTDeserializePublish','MQTTSerializePublish','MQTTSubscribeClient','MQTTPacket']]
 run(flags+['-I'+str(A/'bambu/include'),A/'bambu/src/bambu_model.c','-I'+str(d),'-I'+str(A/'port'),'-I'+str(M/'include/MQTTPacket'),'-I'+str(M/'MQTTPacket'),d/'mqtt_test.c']+sources+['-Wl,--gc-sections','-o',d/'mqtt_test']);run([d/'mqtt_test'])
