#include <assert.h>
#include <stdio.h>

enum { VIDEO_CODEC_FORMAT_H264=1 };
static int secure, normal, panel;
static int *SecureMemAdapterGetOpsS(void) {return &secure;}
static int *MemAdapterGetOpsS(void) {return &normal;}
static unsigned reserved;
static unsigned panel_tile_capacity(const void *ops) {return ops==&panel ? reserved : 0;}

static int *choose(int *adapter, int thumbnail, int codec, int protected_content)
{
    struct { int *memops; int bThumbnailMode,bSecureosEn; } cfg={adapter,thumbnail,protected_content}, *pVconfig=&cfg;
    struct { int eCodecFormat; } info={codec}, *pVideoInfo=&info;
    struct { int *memops; } dec={0}, *p=&dec;
#include "ops.inc"
    return p->memops;
}

int main(void)
{
    assert(choose(&panel,1,1,0)==&normal);
    reserved=3134464;
    assert(choose(&panel,1,1,0)==&panel);
    assert(choose(&panel,1,1,1)==&secure);
    assert(choose(&panel,0,1,0)==&normal);
    assert(choose(&panel,1,0,0)==&normal);
    assert(choose(NULL,1,1,0)==&normal);
    assert(choose(&normal,1,1,0)==&normal);
    puts("PASS reserved H.264 adapter, secure and ordinary paths");
}
