"""Check the firmware input boundary with Annex B bytes shipped in the SDK."""
import os, re, subprocess, tempfile
from pathlib import Path
sdk=Path(os.environ["F101_SDK"])/"lichee"
sample=(sdk/"rtos-components/thirdparty/cherry_usb/demo/CherryUSB.h264").read_bytes()
nals=list(re.finditer(b"\x00\x00\x00?\x01",sample))
pframe=next(i for i,m in enumerate(nals) if sample[m.end()] & 31 == 1)
assert pframe>0 and sample[nals[pframe-1].end()] & 31 == 5
first=sample[:nals[pframe].start()]
delta=sample[len(first):nals[pframe+1].start()]
app=Path(__file__).resolve().parents[1]/"src/bambu_panel"
source=(app/"port/bambu_h264.c").read_text()
boundary=source[source.index("static int classify_annexb("):source.index("static bool r8_frame(")]
with tempfile.TemporaryDirectory() as tmp:
    t=Path(tmp)
    (t/"key").write_bytes(first)
    (t/"delta").write_bytes(delta)
    (t/"video.c").write_text(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "panel_rtsp.h"
#include "osmo_h264_sps.h"
static int calls,width,height;
static unsigned refs;
static bool stop;
typedef struct { bool r8; } bb_video_t;
static bool bb_r8_cancelled(void){return stop;}
static int bb_video_input(void *ctx,const uint8_t *data,size_t n,bool idr){
    assert(ctx && idr);
    ++calls;
    return osmo_h264_sps(data,n,&width,&height,&refs)?0:-1;
}
''' +boundary+ r'''
int main(void){
    static uint8_t buf[AU_MAX+1];
    bb_video_t v={true};
    FILE *f=fopen("key","rb");
    assert(f);
    size_t n=fread(buf,1,sizeof(buf),f);
    fclose(f);
    assert(n && n<=AU_MAX);
    assert(bb_keyframe_push(&v,buf,n)==1 && calls==1);
    assert(width>0 && height>0);
    printf("PASS SDK H.264 access unit %zu bytes, SPS %dx%d, refs %u\n",n,width,height,refs);
    stop=true;assert(bb_keyframe_push(&v,buf,n)<0);stop=false;
    assert(bb_keyframe_push(&v,buf,AU_MAX+1)<0);
    assert(bb_keyframe_push(&v,buf,3)<0);
    assert(bb_keyframe_push(&v,NULL,n)<0);
    f=fopen("delta","rb");assert(f);n=fread(buf,1,sizeof(buf),f);fclose(f);
    assert(bb_keyframe_push(&v,buf,n)==0);
    const uint8_t no_ps[]={0,0,1,0x65,0x88,0x41};
    const uint8_t bad[]={0,0,0,1,0xe7,0x64};
    const uint8_t incomplete[]={0,0,0,1,0x67,0x64,0,0,1,0x68,1,0,0,1,0x65};
    assert(bb_keyframe_push(&v,no_ps,sizeof(no_ps))==0);
    assert(bb_keyframe_push(&v,bad,sizeof(bad))<0);
    assert(bb_keyframe_push(&v,incomplete,sizeof(incomplete))<0);
    assert(calls==1);
    puts("PASS no submission for P frames, missing parameter sets, invalid length, invalid NAL and cancellation");
}
''')
    subprocess.run(["gcc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=address,undefined","-no-pie",
        "-I",app/"bambu/include","-I",sdk/"rtos/projects/f101s3/ksdiy_f101s3/src/app/Model",
        t/"video.c","-o",t/"video"],check=True)
    subprocess.run([t/"video"],cwd=t,check=True)
