#include <assert.h>
#include <stdio.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
typedef struct { int id; char serial[32]; } bambuddy_printer_t;
typedef int lv_obj_t;
static struct {int target;unsigned interval_ms,lease;} cam;
static struct {lv_obj_t *image;unsigned remote_ms,last_render;int target;int received;} preview;
static int lock=1,depth,reset_count;
static unsigned tick;
static void locked(void){assert(!depth++);}
static void unlocked(void){assert(!--depth);}
static void camera_reset_locked(void){assert(depth);reset_count++;}
static unsigned xTaskGetTickCount(void){return tick;}
static unsigned lv_tick_elaps(unsigned t){return tick-t;}
#include "route.inc"
int main(void)
{
    bambuddy_printer_t p[]={{12,"A01"},{23,"b02"},{34,"A01"}};
    assert(unique_camera(p,2,"a01")==12 && unique_camera(p,2,"B02")==23);
    assert(unique_camera(p,3,"A01")==-1 && unique_camera(p,2,"")==-1);
    assert(unique_camera(p,2,NULL)==-1 && unique_camera(p,2,"A0")==-1);
    bambuddy_camera_target(1500,12);
    tick=111;
    bambuddy_camera_target(1500,12);
    assert(reset_count==1 && cam.lease==111);
    bambuddy_camera_target(1500,23);
    assert(reset_count==2 && cam.target==23);
    bambuddy_camera_target(0,-1);
    assert(reset_count==3 && !depth);
    int image;
    preview.image=&image;preview.remote_ms=1500;preview.target=12;
    tick=7000;
    assert(!bambu_preview_stalled(&image,12));
    preview.received=1;
    assert(bambu_preview_stalled(&image,12) && !bambu_preview_stalled(&image,23));
    preview.last_render=tick;
    assert(!bambu_preview_stalled(&image,12));
    puts("PASS serial matching, duplicate rejection, subscription switch and stale frame deadline");
}
