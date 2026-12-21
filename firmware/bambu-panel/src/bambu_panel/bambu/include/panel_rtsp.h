#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#define AU_MAX (256u*1024)
#define RGB_W 320
#define RGB_H 180
#define RGB_BYTES (RGB_W*RGB_H*2)
typedef struct {
    void *conn;
    int (*read)(void *,void *,size_t);
    int (*write)(void *,const void *,size_t);
    uint32_t (*millis)(void);
    void *decoder;
    bool (*decode)(void *,uint8_t *,size_t);
    bool keyframes_only;
    uint32_t media_stamp;
    uint8_t *staging; /* optional caller-owned AU_MAX bytes */
    bool allow_probe, probe_ok;
    uint32_t probe_ack;
} panel_io;
/* Private read result, only possible between interleaved records. */
#define PANEL_IDLE (-200001)
enum { PANEL_VIDEO_MEMORY = -8, PANEL_VIDEO_DECODE = -10 };
void panel_video_stats(void);
int panel_stream(panel_io *,const char *ip,const char *code);
int panel_play(void *tls,const char *ip,const char *code,void (*publish)(const void *));
bool panel_read_rgb(uint8_t *,size_t,size_t *,uint32_t *);
