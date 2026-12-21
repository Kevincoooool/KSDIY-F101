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
    run('session', '''#include <assert.h>
#include <stdio.h>
#include <stdbool.h>
static struct {unsigned gen;} s_worker_sess;
static unsigned s_gen;
''' + extract(b/'bambu_camera.c','static bool frame_permitted(') + '''
int main(void) {
  bool cancelled=true;
  assert(frame_permitted(true,&cancelled) && !cancelled);
  assert(!frame_permitted(false,&cancelled) && !cancelled);
  ++s_gen;
  assert(!frame_permitted(true,&cancelled) && cancelled);
  assert(!frame_permitted(false,&cancelled) && !cancelled);
  puts("PASS stopped session cancels valid frame only, invalid destination stays an error");
}
''')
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
    (d/'tile.inc').write_text(pool[pool.index('static void *tile;'):pool.index('static struct { uint8_t *end;')]+
        extract(adapter,'void *panel_tile_buffer(')+extract(adapter,'static void pool_detach('))
    (d/'decoder.inc').write_text(extract(video,'static void close_decoder(')+
        vs[vs.index('static bool birdseye_geometry'):vs.index('    info.eCodecFormat')])
    (d/'input.inc').write_text(vs[vs.index('    if ((!v->dec'):vs.index('    char *buf=NULL')])
    for test in ('receive','tile','switch'):
        run(test,(h3c/(test+'.c')).read_text())
    (d/'convert.inc').write_text(extract(video,'static bool birdseye_geometry')+
        vs[vs.index('volatile unsigned hd_hist'):vs.index('int bb_video_input')])
    (d/'pace.inc').write_text(vs[vs.index('            unsigned interval=100000;'):
        vs.index('\n            if (ReturnPicture(v->dec,pic)')])
    run('convert',(h3c/'convert.c').read_text(),'-I',app/'port')
    run('equal',(h3c/'equal.c').read_text(),'-O2','-I',app/'port')
    a=(app/'port/app_jpeg_f101.c').read_text()
    alloc=a[a.index('static void *snapshot_get('):a.index('unsigned bb_reserved_video_bytes(')]
    run('reserve', '''#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdio.h>
#include "bb_rgb_slot.h"
static bool native_rgb;
static unsigned hd_active;
enum { VIDEO_RESERVE=2*3084288 + 266240 + 135168 + 28672 + 16384, VBV_BYTES=224*1024, R9_MV_RESERVE=512*1024 };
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
static void native_layout(unsigned tile,unsigned mv){
    memset(blocks,0,sizeof blocks);
    native_rgb=true;
    live_blocks=0;
    unsigned sizes[]={260*1024,0x20800,49152,tile+64,mv,mv,28672,16384};
    for(unsigned i=0;i<sizeof sizes/sizeof *sizes;i++){
        uintptr_t p=(uintptr_t)snapshot_get(sizes[i]);
        assert(p && !(p%4096));
        uintptr_t end=p+blocks[i].bytes;
        assert((p>=(uintptr_t)bank+409600 && end<=(uintptr_t)bank+1433600) ||
            (p>=(uintptr_t)s_camera_workspace && end<=(uintptr_t)s_camera_workspace+VIDEO_RESERVE));
        for(unsigned j=0;j<i;j++){
            uintptr_t prev=(uintptr_t)blocks[j].p;
            assert(prev+blocks[j].bytes<=p || end<=prev);
        }
    }
    assert(BB_RGB_BYTES<=BB_RGB_PREFIX+BB_RGB_EXTRA);
}
int main(void){
    /* Two raw references and two MV buffers. */
    for(unsigned bird=0;bird<2;bird++){
    hd_active=1;
    native_rgb=true;
    unsigned req[]={266240,135168,49152,2767936,2767936,458752,458752,28672,16384};
    if(bird){req[3]=req[4]=3081216+64; req[5]=req[6]=512000;}
    for(unsigned j=0;j<sizeof req/sizeof *req;j++){
        uintptr_t p=(uintptr_t)snapshot_get(req[j]);
        assert(p && !(p%4096));
        if(j==2) assert(p==(uintptr_t)bank+356352 && p+req[j]<=(uintptr_t)bank+409600 && 360448+356352>8+746*480*2);
        else if(j!=5 && j!=6) assert(p>=(uintptr_t)s_camera_workspace &&
            p+req[j]<=(uintptr_t)s_camera_workspace+VIDEO_RESERVE);
        else assert(p>=(uintptr_t)bank+409600 && p+req[j]<=(uintptr_t)bank+1433600);
        for(unsigned k=0;k<j;k++){
            uintptr_t q=(uintptr_t)blocks[k].p;
            assert(q+blocks[k].bytes<=p || p+blocks[j].bytes<=q);
        }
    }
    assert(!snapshot_get(1048576));
    live_blocks=bb_miss=0;memset(blocks,0,sizeof blocks);
    }
    puts("PASS raw pool, two independent guarded references and two MV vectors");
    hd_active=native_rgb=false;
    live_blocks=bb_miss=0;memset(blocks,0,sizeof blocks);
    layout(3133440);
    memset(blocks,0,sizeof blocks);
    live_blocks=0;
    layout(3081216);
    native_layout(2767872,458752);
    native_layout(3081216,512000);
    native_layout(3133440,522240);
    puts("PASS native RGB, dual camera DMA bounds, two MV buffers and AU separation");
    puts("PASS 1080p and H3C reserve, independent DMA slots, AU separation");
}''','-I',app/'port')
