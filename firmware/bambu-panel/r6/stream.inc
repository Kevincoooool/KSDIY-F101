/* Separate transport: never share the REST worker's s_keep or its deadline. */
#include "mjpeg.h"
static bool stream_read(void *ctx, void *dst, size_t n)
{
    input_t *in = ctx;
    unsigned char *p = dst;
    while (n) {
        if (in->pos == in->used && fill(in) <= 0) return false;
        size_t count = in->used - in->pos;
        if (count > n) count = n;
        memcpy(p, in->data + in->pos, count);
        p += count;
        n -= count;
        in->pos += count;
    }
    return true;
}

int bambu_mjpeg(const char *url, const char *path, const char *key, size_t limit,
                bool (*cancel)(void *), void *ctx, void (*publish)(void *,uint8_t *,size_t))
{
    char host[96], prefix[128];
    bool secure;
    int port;
    if (!bambu_base_url(url, &secure, host, sizeof(host), &port, prefix, sizeof(prefix)) ||
        !clean(key) || !clean(path)) return ESP_ERR_INVALID_ARG;
    int result = ESP_ERR_NO_MEM;
    esp_tls_t *tls = esp_tls_init();
    input_t *in = calloc(1, sizeof(*in));
    response_t *resp = calloc(1, sizeof(*resp));
    char *buf = malloc(URL_LIMIT);
    uint8_t *jpeg = NULL;
    if (!tls || !in || !resp || !buf) goto done;
    const esp_tls_cfg_t config = {.timeout_ms=6000, .plain_tcp=!secure,
                                  .cancelled=cancel, .cancel_arg=ctx};
    result = ESP_FAIL;
    if (esp_tls_conn_new_sync(host, strlen(host), port, &config, tls) != 1) goto done;
    in->tls = tls;
    in->deadline = esp_timer_get_time() + 8000000LL;
    int n = snprintf(buf, URL_LIMIT, "GET %s%s HTTP/1.1\r\nHost: %s:%d\r\n"
        "Accept: multipart/x-mixed-replace\r\nAccept-Encoding: identity\r\n"
        "Connection: close\r\n%s%s%s\r\n", prefix, path, host, port,
        *key ? "X-API-Key: " : "", key, *key ? "\r\n" : "");
    if (n <= 0 || n >= URL_LIMIT || send_all(tls,buf,n,in->deadline)) goto done;
    if (headers(in,resp,buf)) goto done;
    if (resp->status != 200) { result = -resp->status; goto done; }
    mjpeg_reader_t reader = {.ctx=in,.read=stream_read,.chunked=resp->chunked};
    free(resp);
    resp = NULL;
    while (!cancel(ctx)) {
        size_t len;
        result = ESP_ERR_INVALID_RESPONSE;
        if (!mjpeg_part(&reader,limit,&len)) break;
        jpeg = malloc(len);
        if (!jpeg) { result = ESP_ERR_NO_MEM; break; }
        if (!mjpeg_take(&reader,jpeg,len) || jpeg[0]!=255 || jpeg[1]!=216 ||
            jpeg[len-2]!=255 || jpeg[len-1]!=217) break;
        publish(ctx,jpeg,len);
        jpeg = NULL;
        in->deadline = esp_timer_get_time() + 4500000LL;
    }
    if (in->error) result = in->error;
done:
    free(jpeg);
    if (buf) {
        volatile char *p = buf;
        for (size_t i=0;i<URL_LIMIT;i++) p[i]=0;
    }
    free(buf);
    free(in);
    free(resp);
    esp_tls_conn_destroy(tls);
    return result;
}
