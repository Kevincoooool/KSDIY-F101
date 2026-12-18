#include <stdbool.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct {void *dec; unsigned empty; bool r8,thumbnail,h3c;} bb_video_t;
typedef struct {int nWidth,nHeight;} VideoStreamInfo;
unsigned bb_width,bb_height,bb_refs,bb_error,closed;
void *ippp_720;
void DestroyVideoDecoder(void *d){assert(d && !ippp_720);closed++;}
unsigned detached;
void pool_detach(void){detached++;}
bool osmo_h264_sps(const uint8_t *au,size_t len,int *w,int *h,unsigned *refs){
 if(!len)return false;
 *w=*au?1632:1680;*h=*au?1224:1080;*refs=len;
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
 bb_video_t v={.r8=true,.thumbnail=true,.h3c=true};
 bb_video_t x2d={.r8=true,.thumbnail=true};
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
}
