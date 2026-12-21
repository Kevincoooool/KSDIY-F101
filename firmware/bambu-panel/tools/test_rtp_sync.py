"""Compile the firmware's actual RTP assembly path and check decoder submissions."""
from pathlib import Path
import tempfile, subprocess
root = Path(__file__).resolve().parents[1] / "src/bambu_panel/bambu"
src = (root / "src/panel_rtsp.c").read_text()
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / "sync.c"
    c.write_text(r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "panel_rtsp.h"
''' + src[src.index("typedef struct {"):src.index("static int take(")]
    + src[src.index("static bool append("):src.index("static int play(")] + r'''
static unsigned frames;
static uint32_t clock_ms(void) { return frames; }
static bool submit(void *ctx, uint8_t *data, size_t len) {
    (void)ctx;
    assert(len >= 6 && (data[4] == 0x67 || data[4] == 0x41));
    ++frames;
    return true;
}
static void packet(client *c, unsigned seq, uint8_t stamp, int end, uint8_t nal, uint8_t part) {
    uint8_t p[]={0x80,96 | (end ? 128 : 0),seq>>8,seq,0,0,0,stamp,0,0,0,1,nal,part,0x77};
    assert(!rtp(c,p,sizeof p));
}
int main(void) {
    static uint8_t au[AU_MAX];
    panel_io io={.decode=submit,.millis=clock_ms};
    client c={.io=&io,.playing=true,.pt=96,.au=au,.sps={0x67},.pps={0x68},.ns=1,.np=1};
    packet(&c,65535,1,1,0x65,0);
    packet(&c,0,2,1,0x41,0);
    assert(frames==2 && c.synced && !c.gaps);
    // Missing first and final fragments, then a new timestamp.
    packet(&c,2,3,0,0x5c,1);
    packet(&c,3,4,1,0x41,0);
    assert(frames==2 && !c.synced && c.gaps==1);
    packet(&c,4,5,1,0x65,0);
    packet(&c,5,6,0,0x5c,0x81);
    packet(&c,6,6,1,0x5c,0x41);
    assert(frames==4 && c.synced);
    // Orphan fragment without sequence gap.
    packet(&c,7,7,0,0x5c,1);
    packet(&c,8,8,1,0x41,0);
    assert(frames==4 && !c.synced);
    packet(&c,9,9,1,0x65,0);
    packet(&c,10,10,0,0x5c,0x81);
    packet(&c,11,11,1,0x41,0);
    assert(frames==5 && !c.synced);
    packet(&c,12,12,1,0x65,0);
    io.keyframes_only=true;
    packet(&c,13,13,1,0x41,0);
    assert(frames==6 && c.synced);
    puts("PASS RTP wrap, gaps, orphan and partial FU, IDR recovery, keyframe-only mode");
}
''')
    subprocess.run(["cc","-std=c11","-Wall","-Wextra","-Werror","-fsanitize=address,undefined",
                    "-I",root/"include",c,"-o",Path(tmp)/"sync"],check=True)
    subprocess.run([Path(tmp)/"sync"],cwd=tmp,check=True)
