/* F101S3 4.3 V2. All flash and network operations run outside LVGL. */
#include "panel_ota.h"
#if !defined(KSDIY_DUAL_PANEL) && defined(CONFIG_PROJECT_F101S3_KSDIY_F101S3) && !defined(CONFIG_BAMBU_FACTORY_GATE)
#include "App.h"
#include "HAL_WiFi.h"
#include "esp_tls.h"
#include "FreeRTOS.h"
#include "task.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include <blkpart.h>
#include <env.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <time.h>
extern ssize_t blkpart_read(struct part *, uint32_t, uint32_t, void *);
extern int cmd_reboot(int, char **);

#define PREFIX "/f101/ota/v1/bambu43/"
#define SLOT_SIZE 0x700000U
#define BLOCK 16384U
static const unsigned char pub[] = {
#include "ota_pub.inc"
};
static ota_view_t view;
static bool busy;
static unsigned char manifest[512];

void panel_ota_snapshot(ota_view_t *out)
{
    taskENTER_CRITICAL();
    *out = view;
    taskEXIT_CRITICAL();
}

static void progress(ota_step_t step, unsigned percent)
{
    taskENTER_CRITICAL();
    view.step = step;
    view.percent = percent;
    taskEXIT_CRITICAL();
}

static uint32_t le32(const unsigned char *p)
{
    return p[0] | p[1]<<8 | p[2]<<16 | (uint32_t)p[3]<<24;
}

static unsigned version_code(const char *s)
{
    unsigned a,b,c;
    char tail;
    if (sscanf(s,"%3u.%3u.%3u%c",&a,&b,&c,&tail)!=3 || a>999 || b>999 || c>999) return 0;
    return 1000000*a + 1000*b + c;
}

/* The first 432 bytes cover target, monotonic version, TOC length, digest and notes. */
static bool valid_header(const unsigned char *m)
{
    static const char target[32] = "f101s3-43v2-bambu-ab1";
    unsigned n = m[432] | m[433]<<8;
    unsigned size = le32(m+44);
    if (memcmp(m,"KSDOTA1",8) || memcmp(m+8,target,32) || n<8 || n>72 ||
        size < BLOCK || size > SLOT_SIZE || size%4096 || m[103] || m[431] ||
        !le32(m+40) || le32(m+40)!=version_code((const char *)m+80)) return false;
    unsigned char digest[32];
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    bool ok = !mbedtls_sha256_ret(m,432,digest,0) &&
        !mbedtls_pk_parse_public_key(&pk,pub,sizeof(pub)) &&
        !mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,digest,32,m+434,n);
    mbedtls_pk_free(&pk);
    return ok;
}

static int read_all(esp_tls_t *tls, unsigned char *p, unsigned n, TickType_t start)
{
    while (n) {
        if (xTaskGetTickCount()-start > pdMS_TO_TICKS(480000)) return -1;
        ssize_t r = esp_tls_conn_read(tls,p,n);
        if (r<=0 || (size_t)r>n) return -1;
        n -= r;
        p += r;
    }
    return 0;
}

/* No redirects, decompression or chunked transfers. Firmware bodies have exact sizes. */
static int request(esp_tls_t *tls, const char *path, unsigned expected, TickType_t start)
{
    esp_tls_cfg_t cfg = {.timeout_ms=15000};
    const char host[]="ksdiy.top";
    if (esp_tls_conn_new_sync(host,sizeof(host)-1,443,&cfg,tls)!=1) return -1;
    char buf[2048];
    int n=snprintf(buf,sizeof(buf),"GET " PREFIX "%s HTTP/1.1\r\nHost: ksdiy.top\r\nConnection: close\r\nAccept-Encoding: identity\r\n\r\n",path);
    if (n<=0 || n>=(int)sizeof(buf) || esp_tls_conn_write(tls,buf,n)!=n) return -1;
    unsigned i=0;
    do {
        if (i>=sizeof(buf)-1 || read_all(tls,(unsigned char *)buf+i,1,start) || !buf[i]) return -1;
        ++i;
    } while (i<4 || memcmp(buf+i-4,"\r\n\r\n",4));
    buf[i]=0;
    if (strncmp(buf,"HTTP/1.1 ",9) && strncmp(buf,"HTTP/1.0 ",9)) return -1;
    if (!strncmp(buf+9,"204 ",4)) return 204;
    if (strncmp(buf+9,"200 ",4)) return -1;
    bool found=false;
    for (char *p=strstr(buf,"\r\n")+2; *p!='\r';) {
        char *end=strstr(p,"\r\n");
        if (!end || !strncasecmp(p,"Transfer-Encoding:",18) || !strncasecmp(p,"Content-Encoding:",17)) return -1;
        if (!strncasecmp(p,"Content-Length:",15)) {
            char *next;
            unsigned long len=strtoul(p+15,&next,10);
            if (found || next!=end || len!=expected) return -1;
            found=true;
        }
        p=end+2;
    }
    return found ? 200 : -1;
}

static char active_slot(void)
{
    if (fw_env_open()) return 0;
    const char *v=fw_getenv("boot_partition");
    char active=v && !strcmp(v,"bootA") ? 'A' : v && !strcmp(v,"bootB") ? 'B' : 0;
    fw_env_close();
    return active;
}

static struct part *standby(char active)
{
    struct part *a=get_part_by_name("bootA"), *b=get_part_by_name("bootB");
    struct part *data=get_part_by_name("UDISK");
    if (!active || !a || !b || !data || !a->blk || a->blk!=b->blk || a->blk!=data->blk ||
        a->off!=0xe0000 || b->off!=0x820000 || data->off!=0xf20000 ||
        a->bytes!=SLOT_SIZE || b->bytes!=SLOT_SIZE ||
        !a->blk->blk_bytes || 4096%a->blk->blk_bytes) return NULL;
    return active=='A' ? b : a;
}

static ota_step_t transfer(esp_tls_t *tls, struct part *dest, unsigned char *buf, TickType_t start)
{
    unsigned total=le32(manifest+44);
    char path[72]="image/";
    for (int i=0;i<32;i++) snprintf(path+6+2*i,3,"%02x",manifest[48+i]);
    if (request(tls,path,total,start)!=200) return OT_NETWORK;
    for (unsigned off=0; off<total;) {
        unsigned n=total-off>BLOCK ? BLOCK : total-off;
        if (read_all(tls,buf,n,start)) return OT_NETWORK;
        if (!off && (memcmp(buf,"sunxi-package",13) || le32(buf+16)!=0x89119800U ||
                     le32(buf+32)!=2 || le32(buf+36)!=total || le32(buf+60)!=0x3b45494dU)) return OT_INVALID;
        if (blkpart_erase_write(dest,off,n,buf)!=(ssize_t)n) return OT_FLASH;
        off+=n;
        progress(OT_DOWNLOAD,90*off/total);
        vTaskDelay(1);
    }
    if (blkpart_sync(dest)) return OT_FLASH;
    unsigned char digest[32];
    mbedtls_sha256_context hash;
    mbedtls_sha256_init(&hash);
    int rc=mbedtls_sha256_starts_ret(&hash,0);
    for (unsigned off=0; !rc && off<total;) {
        unsigned n=total-off>BLOCK ? BLOCK : total-off;
        memset(buf,0,n);
        rc=blkpart_read(dest,off,n,buf)!=(ssize_t)n || mbedtls_sha256_update_ret(&hash,buf,n);
        off+=n;
        progress(OT_VERIFY,90+9*off/total);
        vTaskDelay(1);
    }
    if (!rc) rc=mbedtls_sha256_finish_ret(&hash,digest);
    mbedtls_sha256_free(&hash);
    if (rc || memcmp(digest,manifest+48,32)) return OT_FLASH;
    return OT_RESTART;
}

static ota_step_t run_update(bool install)
{
    printf("KSDIY:F101S3:43V2:BAMBU:AB1|" APP_VERSION_STR "\n");
    char active=active_slot();
    struct part *dest=standby(active);
    if (!dest) return OT_LAYOUT;
    if (!HAL_WiFi_IsConnected()) return OT_WIFI;
    if (time(NULL)<1700000000L) return OT_TIME;
    TickType_t start=xTaskGetTickCount();
    esp_tls_t *tls=esp_tls_init();
    if (!tls) return OT_MEMORY;
    unsigned char header[512];
    int code=request(tls,"latest",sizeof(header),start);
    if (code==200 && read_all(tls,header,sizeof(header),start)) code=-1;
    esp_tls_conn_destroy(tls);
    if (code==204) return OT_CURRENT;
    if (code!=200) return OT_NETWORK;
    if (!valid_header(header)) return OT_INVALID;
    if (le32(header+40)<=version_code(APP_VERSION_STR)) return OT_CURRENT;
    if (!install) {
        memcpy(manifest,header,sizeof(header));
        taskENTER_CRITICAL();
        memcpy(view.version,header+80,sizeof(view.version));
        memcpy(view.notes,header+104,sizeof(view.notes));
        taskEXIT_CRITICAL();
        return OT_AVAILABLE;
    }
    /* Re-check after user confirmation. A changed/withdrawn release is never substituted. */
    if (memcmp(header,manifest,sizeof(header))) return OT_INVALID;
    unsigned char *raw=malloc(BLOCK+63);
    if (!raw) return OT_MEMORY;
    tls=esp_tls_init();
    ota_step_t rc=tls ? transfer(tls,dest,(unsigned char *)(((uintptr_t)raw+63)&~(uintptr_t)63),start) : OT_MEMORY;
    if (tls) esp_tls_conn_destroy(tls);
    free(raw);
    if (rc!=OT_RESTART) return rc;
    if (active_slot()!=active || fw_env_open()) return OT_ENV;
    char *target=active=='A' ? "bootB" : "bootA";
    int failed=fw_env_write("boot_partition",target) || fw_env_flush();
    fw_env_close();
    if (failed || active_slot()!=target[4]) return OT_ENV;
    return OT_RESTART;
}

static void worker(void *arg)
{
    ota_step_t rc=run_update(arg!=NULL);
    taskENTER_CRITICAL();
    view.step=rc;
    view.percent=rc==OT_RESTART ? 100 : 0;
    busy=rc==OT_RESTART || rc==OT_ENV;
    taskEXIT_CRITICAL();
    if (rc==OT_RESTART) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        char *args[]={"reboot",NULL};
        cmd_reboot(1,args);
    }
    vTaskDelete(NULL);
}

void panel_ota_start(bool install)
{
    taskENTER_CRITICAL();
    bool launch=!busy && (!install || view.step==OT_AVAILABLE);
    if (launch) {
        busy=true;
        if (!install) memset(&view,0,sizeof(view));
        view.step=install ? OT_DOWNLOAD : OT_CHECK;
    }
    taskEXIT_CRITICAL();
    if (launch && xTaskCreate(worker,"bb_update",16384,install ? &view : NULL,3,NULL)!=pdPASS) {
        taskENTER_CRITICAL();
        view.step=OT_MEMORY;
        busy=false;
        taskEXIT_CRITICAL();
    }
}
#else
void panel_ota_snapshot(ota_view_t *out) { *out=(ota_view_t){.step=OT_LAYOUT}; }
void panel_ota_start(bool install) { (void)install; }
#endif
