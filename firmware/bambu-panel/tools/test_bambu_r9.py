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
    recv=(fixtures/'receive.c').read_text()
    recv=recv.replace('unsigned frames; uint32_t last; unsigned *tls;', 'unsigned published; int64_t last;')
    recv=recv.replace('#include "receive.inc"', '''
typedef struct { unsigned *tls; video *video; } r9_stream_t;
typedef video bb_video_t;
#define r8_clock millis
''' + extract(app/'port/bambu_h264.c','static int r8_rx('))
    recv=recv.replace('video v = {.tls = &timeout};','video v = {0}; r9_stream_t ctx={&timeout,&v};')
    recv=recv.replace('receive(&v,','r8_rx(&ctx,').replace('v.frames','v.published')
    recv=recv.replace('v.last = now;', 'v.last = now*1000LL;').replace('v.last = UINT32_MAX - 9;', 'v.last = (UINT32_MAX-9)*1000LL;')
    run('receive',recv)
    a=(app/'port/app_jpeg_f101.c').read_text()
    alloc=a[a.index('static void *snapshot_get('):a.index('unsigned bb_reserved_video_bytes(')]
    run('reserve', '''#include <stdint.h>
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
int main(void){
    unsigned sizes[]={260*1024,0x20800,49152,3133440,522240,522240,522240};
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
    puts("PASS 1080p reserve, independent DMA slots, AU separation");
}''')
