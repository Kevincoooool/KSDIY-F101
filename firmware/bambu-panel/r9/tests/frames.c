#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdio.h>

typedef unsigned TickType_t;
typedef struct { unsigned generation, last, frames; } stream_job_t;
enum { CAMERA_LEASE_MS=5000, BAMBUDDY_CAM_LIVE=2, portTICK_PERIOD_MS=1 };
#define pdMS_TO_TICKS(ms) (ms)
static struct {
    unsigned generation, lease, interval_ms, seq, state, failures;
    bool running;
    uint8_t *jpeg;
    size_t capacity, len;
    char message[8];
} cam = {.running=true, .interval_ms=1500};
static unsigned tick, cam_frame_at, depth, lock=1, mode;
static void locked(void) { assert(!depth++); }
static void unlocked(void) { assert(!--depth); }
static unsigned xTaskGetTickCount(void) { return tick; }
static unsigned xPortGetFreeHeapSize(void) { return 0; }
static void vTaskDelay(unsigned n);
#include "frames.inc"

static uint8_t *display;
static size_t size, len;
static uint32_t seq;
static void vTaskDelay(unsigned n)
{
    assert(!depth);
    tick += n;
    if (mode==1) assert(bambuddy_camera_take(&display,&size,&len,&seq));
    if (mode==2) ++cam.generation;
}
int main(void)
{
    stream_job_t job={0};
    uint8_t *a=malloc(100), *b=malloc(200), *next=a;
    size_t cap=100;
    mode=1;
    stream_publish(&job,&next,&cap,90);
    assert(!next && !cap && display==a && len==90);
    next=b;
    cap=200;
    stream_publish(&job,&next,&cap,180);
    assert(next==a && cap==100 && display==b && len==180);
    mode=0;
    stream_publish(&job,&next,&cap,88);
    assert(tick==252 && next==a && !cam.jpeg && display==b);
    mode=2;
    stream_publish(&job,&next,&cap,85);
    assert(!depth && !next && cam.jpeg==a && display==b);
    free(cam.jpeg);
    free(display);
    puts("PASS frame exchange, slow UI and cancellation");
}
