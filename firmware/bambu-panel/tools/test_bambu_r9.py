#!/usr/bin/env python3
"""Run host checks for 0.4.26 against the integrated implementation and R9 fixtures."""
import subprocess as sp, tempfile, pathlib, os
P=pathlib.Path
base=P(__file__).resolve().parents[1]
fixtures=P(os.environ.get('R9_TESTS',base/'r9/tests'))
app=base/'src/bambu_panel'
b=app/'bambu/src'
def extract(f,tag):
    t=f.read_text()
    i=t.index(tag)
    return t[i:t.index('\n}',i)+2]+'\n'
with tempfile.TemporaryDirectory() as tmp:
    d=P(tmp)
    def run(name,source,*args):
        file=d/(name+'.c')
        file.write_text(source)
        sp.run(['gcc','-std=gnu11','-Wall','-Wextra','-Werror','-no-pie','-fsanitize=address,undefined','-I',b.parent/'include',file,*args,'-o',d/name],check=True)
        sp.run([d/name],check=True)
    run('job_name',(fixtures/'job_name.c').read_text(),b/'bambu_status_stream.c')
    (d/'frames.inc').write_text(extract(b/'bambuddy.c','bool bambuddy_camera_take(')+
        extract(b/'worker.inc','static bool stream_current_locked(')+extract(b/'worker.inc','static void stream_publish('))
    run('frames',(fixtures/'frames.c').read_text())
    h3c=base/'tools/h3c'
    video=app/'port/bambu_h264.c'
    adapter=app/'port/cedar_r9.inc'
    vs=video.read_text()
    assert "if(v->r8)pool_attach(&cfg);" in video.read_text()
    assert "if(v->r8 && !tile_intact())" in video.read_text()
    pool=adapter.read_text()
    (d/'receive.inc').write_text(extract(video,'static int r8_rx('))
    (d/'tile.inc').write_text(pool[pool.index('static void *tile;'):pool.index('static void *pool_alloc')]+
        extract(adapter,'void *panel_tile_buffer(')+extract(adapter,'static void pool_detach('))
    (d/'decoder.inc').write_text(extract(video,'static void close_decoder(')+
        vs[vs.index('static bool birdseye_geometry'):vs.index('    info.eCodecFormat')])
    (d/'input.inc').write_text(vs[vs.index('    if ((!v->dec'):vs.index('    char *buf=NULL')])
    for test in ('receive','tile','switch'):
        run(test,(h3c/(test+'.c')).read_text())
    a=(app/'port/app_jpeg_f101.c').read_text()
    alloc=a[a.index('static void *snapshot_get('):a.index('unsigned bb_reserved_video_bytes(')]
    run('reserve', '''#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
enum { VIDEO_RESERVE=3993600, VBV_BYTES=224*1024, R9_MV_RESERVE=512*1024 };
static unsigned bb_miss,live_blocks,bb_peak;
static struct { void *p; unsigned bytes; } blocks[24];
static unsigned char s_camera_workspace[VIDEO_RESERVE] __attribute__((aligned(4096)));
static unsigned char bank[1717684] __attribute__((aligned(4096)));
static void *bb_font_scratch(void){return bank;}
''' + alloc + '''
static void layout(unsigned tile){
    unsigned sizes[]={260*1024,0x20800,49152,tile+64,522240,522240,522240};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(*sizes);i++){
        uintptr_t cur=(uintptr_t)snapshot_get(sizes[i]);
        assert(cur && cur%4096==0);
        if(i==4)assert(cur==(uintptr_t)bank);
        assert(cur+sizes[i]<=(uintptr_t)bank || cur>=(uintptr_t)bank+sizeof(bank) ||
               cur+sizes[i]<=(uintptr_t)bank+1433600);
        for(unsigned j=0;j<i;j++){
            uintptr_t prev=(uintptr_t)blocks[j].p;
            assert(prev+blocks[j].bytes<=cur || cur+sizes[i]<=prev);
        }
    }
}
int main(void){
    layout(3133440);
    memset(blocks,0,sizeof blocks);
    live_blocks=0;
    layout(3081216);
    puts("PASS 1080p and H3C reserve, independent DMA slots, AU separation");
}''')
