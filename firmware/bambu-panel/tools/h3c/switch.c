#include <stdbool.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "bambu_model.h"
typedef struct {void *dec; unsigned empty; bool r8,thumbnail,birdseye;} bb_video_t;
typedef struct {int nWidth,nHeight;} VideoStreamInfo;
unsigned hd_enable,hd_active;
unsigned bb_width,bb_height,bb_refs,bb_error,closed;
void *ippp_720;
void DestroyVideoDecoder(void *d){assert(d && !ippp_720);closed++;}
unsigned detached;
void pool_detach(void){detached++;}
bool osmo_h264_sps(const uint8_t *au,size_t len,int *w,int *h,unsigned *refs){
 if(!len)return false;
 static const int sizes[][2]={{1680,1080},{1632,1224},{1920,1080},{3264,2448},{1920,1224}};
 assert(*au < sizeof(sizes)/sizeof(sizes[0]));
 *w=sizes[*au][0];*h=sizes[*au][1];*refs=len;
 return true;
}
#include "decoder.inc"

 assert(!v->dec);
 ippp_720=v->dec=v;bb_error=0;return true;
}
int input(bb_video_t *v,bool idr,uint8_t side,size_t n){
 const uint8_t *au=&side;
#include "input.inc"

 return 1;
}
int main(void){
 bb_video_t v={.r8=true,.thumbnail=true,.birdseye=bambu_model_supports_birdseye(BAMBU_MODEL_H3C)};
 bb_video_t x2d={.r8=true,.thumbnail=true,.birdseye=bambu_model_supports_birdseye(BAMBU_MODEL_X2D)};
 assert(input(&x2d,true,1,1)==-1 && bb_error==2);
 for(unsigned i=0;i<100;i++){
   assert(input(&x2d,true,0,1)==1);
   close_decoder(&x2d);
   assert(detached==i+1 && !x2d.dec && !ippp_720);
 }
 closed=0;
 assert(input(&v,true,0,1)==1);
 for(unsigned i=1;i<=100;i++){
   assert(input(&v,false,i%2,1)==0 && closed==i-1);
   assert(input(&v,true,i%2,1)==1 && closed==i && !bb_error);
   assert(bb_height==(i%2?1224:1080));
   assert(input(&v,true,i%2,1)==1 && closed==i);
 }
 assert(input(&v,true,0,2)==1 && closed==101);
 assert(input(&v,true,0,0)==-1 && bb_error==1);
 close_decoder(&v);
 bb_video_t p3c={.r8=true,.thumbnail=true,.birdseye=bambu_model_supports_birdseye(BAMBU_MODEL_P3C)};
 assert(input(&p3c,true,2,1)==1 && bb_width==1920 && bb_height==1080);
 assert(input(&p3c,true,1,1)==1 && bb_width==1632 && bb_height==1224);
 assert(input(&p3c,true,2,1)==1 && bb_width==1920 && bb_height==1080);
 assert(input(&p3c,true,3,1)==-1 && bb_error==2 && !p3c.dec);
 assert(input(&p3c,true,4,1)==-1 && bb_error==2 && !p3c.dec);
 assert(input(&p3c,true,2,1)==1 && !bb_error);
 close_decoder(&p3c);
 puts("PASS P3C synthetic SPS switch, reject oversized and unsupported geometry, recover");
}
