/* Offline exchange: fresh P-256 key per request, AES-GCM, public keys as AAD. */
#include "bb_pair.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mbedtls/ecdh.h"
#include "mbedtls/entropy.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/gcm.h"
#include "mbedtls/sha256.h"
#include "mbedtls/platform_util.h"
#ifndef PAIR_TEST
#include "FreeRTOS.h"
#include "task.h"
#endif

typedef struct {
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context rng;
    mbedtls_ecp_group group;
    mbedtls_mpi secret;
    mbedtls_ecp_point point;
    unsigned char aad[130];
    unsigned char wire[65+12+224+16];
    unsigned char plain[225];
} exchange;

static void finish(exchange *x){
    mbedtls_ecp_point_free(&x->point);
    mbedtls_mpi_free(&x->secret);
    mbedtls_ecp_group_free(&x->group);
    mbedtls_ctr_drbg_free(&x->rng);
    mbedtls_entropy_free(&x->entropy);
    mbedtls_platform_zeroize(x,sizeof *x);
    free(x);
}
static int generate(exchange *x){
    size_t n=0;
    mbedtls_entropy_init(&x->entropy);
    mbedtls_ctr_drbg_init(&x->rng);
    mbedtls_ecp_group_init(&x->group);
    mbedtls_ecp_point_init(&x->point);
    mbedtls_mpi_init(&x->secret);
    return !mbedtls_ctr_drbg_seed(&x->rng,mbedtls_entropy_func,&x->entropy,(const unsigned char*)"F101-BB1",8)
        && !mbedtls_ecp_group_load(&x->group,MBEDTLS_ECP_DP_SECP256R1)
        && !mbedtls_ecdh_gen_public(&x->group,&x->secret,&x->point,mbedtls_ctr_drbg_random,&x->rng)
        && !mbedtls_ecp_point_write_binary(&x->group,&x->point,MBEDTLS_ECP_PF_UNCOMPRESSED,&n,x->aad,65)
        && n==65;
}
static int decrypt_pair(exchange *x,size_t len,bb_pair_value *out){
    if(len<=93 || len>sizeof x->wire || x->wire[0]!=4)return 0;
    unsigned char key[32]={0},shared[32]={0};
    mbedtls_mpi z;
    mbedtls_mpi_init(&z);
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    memcpy(x->aad+65,x->wire,65);
    size_t n=len-93;
    int ok=!mbedtls_ecp_point_read_binary(&x->group,&x->point,x->wire,65)
        && !mbedtls_ecp_check_pubkey(&x->group,&x->point)
        && !mbedtls_ecdh_compute_shared(&x->group,&z,&x->point,&x->secret,mbedtls_ctr_drbg_random,&x->rng)
        && !mbedtls_mpi_write_binary(&z,shared,32)
        && !mbedtls_sha256_ret(shared,32,key,0)
        && !mbedtls_gcm_setkey(&g,MBEDTLS_CIPHER_ID_AES,key,256)
        && !mbedtls_gcm_auth_decrypt(&g,n,x->wire+65,12,x->aad,130,x->wire+77+n,16,x->wire+77,x->plain);
    mbedtls_gcm_free(&g);
    mbedtls_mpi_free(&z);
    mbedtls_platform_zeroize(shared,32);
    mbedtls_platform_zeroize(key,32);
    if(!ok)return 0;
    char *url=(char *)x->plain;
    url[n]=0;
    char *sep=memchr(url,'\n',n);
    if(!sep || sep-url>=sizeof out->url || n-(sep-url)-1>=sizeof out->key || sep==url+n-1)return 0;
    for(size_t i=0;i<n;i++)if(url+i!=sep && (url[i]<33 || url[i]>126))return 0;
    *sep=0;
    int k=!strncmp(url,"https://",8)?8:!strncmp(url,"http://",7)?7:0;
    if(!k || !url[k] || url[k]=='/' || strpbrk(url,"@?#\\"))return 0;
    strcpy(out->url,url);
    strcpy(out->key,sep+1);
    return 1;
}

#ifndef PAIR_TEST
static volatile int state;
static bb_pair_value pending;
static void pair_task(void *arg){
    const char *pub=arg?"/sdcard/F101.PUB":"/data/F101.PUB";
    const char *box=arg?"/sdcard/F101.BBX":"/data/F101.BBX";
    int result=-1;
    exchange *x=calloc(1,sizeof *x);
    if(x && generate(x) && state==1){
        FILE *f=fopen(pub,"wb");
        if(f){
            int written=fwrite(x->aad,1,65,f)==65;
            if(!fclose(f) && written){
                taskENTER_CRITICAL();
                if(state==1)state=2;
                taskEXIT_CRITICAL();
                TickType_t start=xTaskGetTickCount();
                while(state==2 && xTaskGetTickCount()-start<pdMS_TO_TICKS(180000)){
                    vTaskDelay(pdMS_TO_TICKS(800));
                    if(state!=2)break;
                    FILE *in=fopen(box,"rb");
                    if(!in)continue;
                    unsigned char buf[sizeof x->wire+66];
                    size_t n=fread(buf,1,sizeof buf,in);
                    fclose(in);
                    if(n<=65 || n>65+sizeof x->wire || memcmp(buf,x->aad,65))continue;
                    memcpy(x->wire,buf+65,n-65);
                    if(decrypt_pair(x,n-65,&pending)){
                        result=3;
                        remove(box);
                        break;
                    }
                }
            }
            remove(pub);
        }
    }
    if(x)finish(x);
    taskENTER_CRITICAL();
    if(state==4){mbedtls_platform_zeroize(&pending,sizeof pending);state=0;}
    else state=result;
    taskEXIT_CRITICAL();
    vTaskDelete(NULL);
}
int bb_pair_begin(int tf){
    if(state)return 0;
    state=1;
    if(xTaskCreate(pair_task,"bb_pair",12288,(void *)(uintptr_t)tf,2,NULL)!=pdPASS)state=0;
    return state!=0;
}
void bb_pair_stop(void){
    taskENTER_CRITICAL();
    if(state==1 || state==2)state=4;
    else if(state!=4){mbedtls_platform_zeroize(&pending,sizeof pending);state=0;}
    taskEXIT_CRITICAL();
}
int bb_pair_get(bb_pair_value *out){
    taskENTER_CRITICAL();
    int rc=state;
    if(rc==3){
        *out=pending;
        mbedtls_platform_zeroize(&pending,sizeof pending);
        state=0;
    }else if(rc<0)state=0;
    taskEXIT_CRITICAL();
    return rc;
}
#endif
