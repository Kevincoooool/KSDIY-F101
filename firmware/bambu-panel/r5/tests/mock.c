#include "panel_rtsp.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static unsigned char input[8192];
static char output[8192];
static size_t n,pos,sent;
static int frames;
static void add(const void *data,size_t size)
{
    assert(n+size<sizeof input);
    memcpy(input+n,data,size);
    n+=size;
}
static void line(const char *s){add(s,strlen(s));}
static int read_mock(void *ctx,void *p,size_t len)
{
    (void)ctx;
    if(len>7)len=7;
    if(len>n-pos)len=n-pos;
    memcpy(p,input+pos,len);pos+=len;
    return (int)len;
}
static int write_mock(void *ctx,const void *p,size_t len)
{
    (void)ctx;
    if(len>11)len=11;
    assert(sent+len<sizeof output);
    memcpy(output+sent,p,len);sent+=len;
    return (int)len;
}
static uint32_t now(void){return frames==3?21000:0;}
static void packet(int seq,int stamp,bool marker,const uint8_t *data,size_t len)
{
    uint8_t header[]={'$',0,0,12+len,128,96+(marker?128:0),seq>>8,seq,0,0,0,stamp,0,0,0,1};
    add(header,sizeof header);add(data,len);
}
static bool decode(void *ctx,uint8_t *p,size_t len)
{
    (void)ctx;
    const uint8_t idr[]={0,0,0,1,103,1,0,0,0,1,104,2,0,0,0,1,101,3,4};
    const uint8_t pred[]={0,0,0,1,65,5};
    if(frames==1)assert(len==sizeof pred && !memcmp(p,pred,len));
    else assert(len==sizeof idr && !memcmp(p,idr,len));
    frames++;
    return true;
}
int main(void)
{
    panel_io io={NULL,read_mock,write_mock,now,NULL,decode,false};
    line("RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\nWWW-Authenticate: Digest realm=\"test\", nonce=\"xyz\"\r\n\r\n");
    char header[256];
    const char *body="v=0\r\nm=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=control:track1\r\n";
    snprintf(header,sizeof header,"RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Length: %zu\r\n\r\n",strlen(body));
    line(header);line(body);
    line("RTSP/1.0 200 OK\r\nCSeq: 3\r\nSession: ABC;timeout=60\r\n\r\n");
    line("RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n");
    uint8_t stap[]={24,0,2,103,1,0,2,104,2},start[]={124,133,3},end[]={124,69,4},pred[]={65,5},idr[]={101,3,4};
    packet(65534,1,false,stap,sizeof stap);
    packet(65535,1,false,start,sizeof start);
    packet(0,1,true,end,sizeof end);
    packet(1,2,true,pred,sizeof pred);
    packet(2,3,false,start,sizeof start);
    packet(4,3,true,end,sizeof end);
    packet(5,4,true,pred,sizeof pred);
    packet(6,5,true,idr,sizeof idr);
    line("RTSP/1.0 200 OK\r\nCSeq: 5\r\n\r\n");
    assert(panel_stream(&io,"127.0.0.1","fixture")==-5);
    assert(strstr(output,"OPTIONS rtsps://"));
    assert(frames==3 && pos==n);
    assert(strstr(output,"response=\"47ad7f63cae3c1122bdeae3b6c970855\""));
    assert(strstr(output,"SETUP rtsps://127.0.0.1:322/streaming/live/1/track1 "));
    assert(strstr(output,"Session: ABC\r\n") && !strstr(output,"fixture"));
    n=pos=sent=frames=0;
    line("RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 4096\r\n\r\n");
    assert(panel_stream(&io,"127.0.0.1","fixture")==-1);
    n=pos=sent=0;
    body="m=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=fmtp:96 sprop-parameter-sets=ZwE=,aAI=;\r\na=control:track1\r\n";
    snprintf(header,sizeof header,"RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: %zu\r\n\r\n",strlen(body));
    line(header);line(body);
    line("RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: ABC\r\n\r\n");
    line("RTSP/1.0 200 OK\r\nCSeq: 3\r\n\r\n");
    io.keyframes_only=true;
    packet(1,1,true,idr,sizeof idr);
    packet(2,2,true,pred,sizeof pred);
    assert(panel_stream(&io,"127.0.0.1","fixture")==-5 && frames==1 && pos==n);
    io.keyframes_only=false;
    for(int i=0;i<4;i++){
        n=pos=sent=frames=0;
        memset(output,0,sizeof output);
        line(header);line(body);
        line("RTSP/1.0 200 OK\r\nCSeq: 2\r\nSession: ABC\r\n\r\n");
        if(i==0){
            packet(1,1,true,pred,sizeof pred);
            line("RTSP/1.0 200 OK\r\nCSeq: 3\r\n\r\n");
            packet(2,2,true,idr,sizeof idr);
        }
        if(i==1)line("RTSP/1.0 454 Session Not Found\r\nCSeq: 3\r\n\r\n");
        if(i==2)line("RTSP/1.0 200 OK\r\nCSeq: 99\r\n\r\n");
        if(i==3){
            line("RTSP/1.0 457 Invalid Range\r\nCSeq: 3\r\n\r\n");
            line("RTSP/1.0 200 OK\r\nCSeq: 4\r\n\r\n");
            packet(1,1,true,idr,sizeof idr);
        }
        int result=panel_stream(&io,"127.0.0.1","fixture");
        if(i==0 || i==3)assert(result==-5 && frames==1);
        else assert(result==-4 && !frames);
    }
    puts("PASS early RTP, PLAY reject, bad CSeq, range retry");
    puts("PASS SDP parameter sets, bounds and keepalive");
    puts("PASS Digest, partial I/O, SETUP/PLAY, STAP-A, FU-A, sequence wrap, loss and IDR recovery");
}
