#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t TickType_t;
enum {BAMBUDDY_URL_MAX=128,BAMBUDDY_KEY_MAX=96,TOKEN_MAX=64,CAMERA_LEASE_MS=6000,
      BAMBUDDY_CAMERA_MAX=384*1024,BAMBUDDY_CAM_IDLE,BAMBUDDY_CAM_ERROR,
      BAMBUDDY_CAM_LOADING,BAMBUDDY_CAM_LIVE,pdPASS=1,portTICK_PERIOD_MS=1};
#define pdMS_TO_TICKS(n) (n)
#define xPortGetFreeHeapSize() 0
#define vTaskDelete(t) ((void)0)
#define wipe(p,n) memset(p,0,n)
static TickType_t tick,cam_frame_at,cam_done_at;
static char cam_token[TOKEN_MAX];
static struct {char url[128],key[96];int printer_id;} cfg={"https://example.invalid","",1};
static struct {
    unsigned interval_ms,lease,seq,generation,failures,state;
    bool renew,running;
    size_t len;
    uint8_t *jpeg;
    char message[64];
} cam;
static bool held,fail_create;
static unsigned snapshots;
static void locked(void){assert(!held);held=true;}
static void unlocked(void){assert(held);held=false;}
static TickType_t xTaskGetTickCount(void){return tick;}
static int camera_token(char *why,size_t n){(void)why;(void)n;return 1;}
static void fetch_snapshot(uint32_t generation){assert(generation==cam.generation);snapshots++;}
static void (*task)(void *);
static void *arg;
static int launch(void (*f)(void *),void *job)
{
    assert(!arg);
    if(fail_create)return 0;
    task=f;arg=job;return pdPASS;
}
#define xTaskCreate(f,name,stack,job,priority,out) launch(f,job)
static int code;
static int bambu_mjpeg(const char *url,const char *path,const char *key,size_t limit,
                       bool (*cancel)(void *),void *ctx,void (*publish)(void *,uint8_t *,size_t))
{
    assert(!strcmp(url,cfg.url) && strstr(path,"fps=2") && !*key && limit==384*1024);
    if(code==200){
        assert(!cancel(ctx));
        publish(ctx,malloc(32),32);
        assert(cam.jpeg && cam.len==32 && cam.state==BAMBUDDY_CAM_LIVE);
        cam.generation++;
        assert(cancel(ctx));
        uint8_t *old=cam.jpeg;
        publish(ctx,malloc(64),64);
        assert(cam.jpeg==old && cam.len==32);
    }
    return -code;
}
#include "../worker.inc"
#include "camera.inc"
static void finish(int status)
{
    assert(task && arg && cam.running);
    code=status;
    task(arg);
    arg=NULL;
    assert(!cam.running && !held);
}
int main(void)
{
    tick=50;
    cam.interval_ms=1500;
    cam.lease=tick;
    camera_step();
    camera_step();
    finish(200);
    assert(cam.seq==1 && cam.failures==0);
    camera_reset_locked();
    camera_step();
    finish(401);
    assert(cam.renew && cam.failures==1);
    camera_step();
    assert(!cam.renew);
    finish(408);
    camera_step();
    assert(!arg && snapshots==1);
    camera_reset_locked();
    camera_step();
    tick+=CAMERA_LEASE_MS;
    assert(stream_cancel(arg));
    finish(408);
    camera_step();
    assert(!arg && !cam.interval_ms && !cam.failures);
    cam.lease=tick;
    cam.interval_ms=4000;
    camera_step();
    assert(!arg && snapshots==2);
    tick+=2000;
    cam.interval_ms=1500;
    fail_create=true;
    camera_step();
    assert(!arg && snapshots==3 && !cam.running);
    puts("PASS selection, stale frame rejection, renewal, timeout, fallback, lease and task allocation failure");
}
