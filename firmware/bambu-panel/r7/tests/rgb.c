#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum { RGB_BYTES=320*180*2, portMAX_DELAY=-1, BAMBU_CAM_STREAMING=2 };
typedef int StaticSemaphore_t;
typedef int *SemaphoreHandle_t;
static int mutex=1;
static SemaphoreHandle_t s_lock=&mutex;
static uint32_t s_frame_seq, seq;
static uint8_t source[RGB_BYTES],dest[RGB_BYTES];
static bool consume;
static void set_status(int state, const char *msg)
{
    assert(state==BAMBU_CAM_STREAMING && msg);
}
#define pdMS_TO_TICKS(ms) (ms)
static int xSemaphoreTake(int *s,int timeout);
static void xSemaphoreGive(int *s) {assert(!*s); *s=1;}
#include "rgb.inc"

/* Simulate the UI's size query, then the copy, while the producer waits. */
static int xSemaphoreTake(int *s,int timeout)
{
    if (s==rgb_taken && timeout>0 && consume) {
        size_t len=0;
        assert(timeout==180 && mutex);
        assert(!panel_read_rgb(NULL,0,&len,&seq) && len==RGB_BYTES);
        assert(!panel_read_rgb(dest,RGB_BYTES-1,&len,&seq));
        assert(panel_read_rgb(dest,sizeof dest,&len,&seq));
        assert(!panel_read_rgb(dest,sizeof dest,&len,&seq));
    }
    if (!*s) {assert(timeout!=portMAX_DELAY);return 0;}
    *s=0;
    return 1;
}

int main(void)
{
    rgb_taken=&rgb_taken_storage;
    for (int i=1;i<=1000;i++) {
        memset(source,i,sizeof source);
        consume=i%3!=0;
        uint32_t old=seq;
        publish_rgb(source);
        assert(!s_rgb && mutex && !*rgb_taken);
        if (consume) {
            assert(seq==(uint32_t)i && !memcmp(dest,source,sizeof dest));
        } else assert(seq==old);
        size_t len;
        assert(!panel_read_rgb(dest,sizeof dest,&len,&seq));
    }
    puts("PASS RGB handoff, delayed UI, timeout and stale frame rejection");
}
