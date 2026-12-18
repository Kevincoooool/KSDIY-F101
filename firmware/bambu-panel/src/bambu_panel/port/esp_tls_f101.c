/* F101 native TLS; all contexts are connection-local. No simulator backend. */
#include "esp_tls.h"
#include "camera_intermediates.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

extern const char mi_http_ca_pem[];
extern const size_t mi_http_ca_pem_len;
static const unsigned char printer_ca_pem[] =
#include "bambu_printer_ca.inc"
;

esp_tls_t *esp_tls_init(void)
{
    esp_tls_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;
    mbedtls_ssl_init(&t->ssl);
    mbedtls_ssl_config_init(&t->config);
    mbedtls_net_init(&t->net);
    mbedtls_ctr_drbg_init(&t->rng);
    mbedtls_entropy_init(&t->entropy);
    mbedtls_x509_crt_init(&t->ca);
    return t;
}

enum { TLS_CANCEL_POLL_MS = 150 };

bool f101_tls_cancelled(const esp_tls_t *tls)
{
    return tls->cancelled && tls->cancelled(tls->cancel_arg);
}

static int wait_for_connect(esp_tls_t *tls, int fd, int timeout_ms)
{
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (!f101_tls_cancelled(tls)) {
        int64_t left_us = deadline - esp_timer_get_time();
        if (left_us <= 0) return 0;
        if (tls->cancelled && left_us > TLS_CANCEL_POLL_MS * 1000)
            left_us = TLS_CANCEL_POLL_MS * 1000;
        fd_set writable, exception;
        FD_ZERO(&writable);
        FD_ZERO(&exception);
        FD_SET(fd, &writable);
        FD_SET(fd, &exception);
        struct timeval timeout = {left_us / 1000000, left_us % 1000000};
        int ready = lwip_select(fd + 1, NULL, &writable, &exception, &timeout);
        if (ready != 0 || !tls->cancelled) return ready;
    }
    return -1;
}

static int cancellable_recv(void *arg, unsigned char *buf, size_t length, uint32_t timeout_ms)
{
    esp_tls_t *tls = arg;
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (!f101_tls_cancelled(tls)) {
        uint32_t wait = TLS_CANCEL_POLL_MS;
        if (timeout_ms) {
            int64_t left_us = deadline - esp_timer_get_time();
            if (left_us <= 0) return MBEDTLS_ERR_SSL_TIMEOUT;
            uint32_t left_ms = (uint32_t)((left_us + 999) / 1000);
            if (left_ms < wait) wait = left_ms;
        }
        int result = mbedtls_net_recv_timeout(&tls->net, buf, length, wait);
        if (result != MBEDTLS_ERR_SSL_TIMEOUT && result != MBEDTLS_ERR_SSL_WANT_READ)
            return result;
    }
    return MBEDTLS_ERR_NET_CONN_RESET;
}

static int cancellable_send(void *arg, const unsigned char *buf, size_t length)
{
    esp_tls_t *tls = arg;
    if (f101_tls_cancelled(tls)) return MBEDTLS_ERR_NET_CONN_RESET;
    return mbedtls_net_send(&tls->net, buf, length);
}

/* Keep just the initial record prefix for classifying a pre-TLS FTP refusal.
 * Never log packet contents or send a plaintext login. */
static int ftps_control_recv(void *arg,unsigned char *buf,size_t n,uint32_t wait)
{
    esp_tls_t *t=arg;
    int r=t->cancelled ? cancellable_recv(arg,buf,n,wait) :
                         mbedtls_net_recv_timeout(&t->net,buf,n,wait);
    if (r>0 && t->record_used<sizeof(t->first_record)) {
        size_t left=sizeof(t->first_record)-t->record_used;
        size_t take=(size_t)r<left?(size_t)r:left;
        memcpy(t->first_record+t->record_used,buf,take);
        t->record_used+=take;
    }
    return r;
}

static int tcp_connect(esp_tls_t *t, const char *host, int port, int timeout_ms)
{
    struct addrinfo hints = {0}, *addresses = NULL, *a;
    char port_text[8];
    snprintf(port_text, sizeof(port_text), "%d", port);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct sockaddr_in ip={0};struct addrinfo direct={0};int resolved=0;
    if(inet_aton(host,&ip.sin_addr)){
        ip.sin_family=AF_INET;ip.sin_port=htons(port);
        direct.ai_family=AF_INET;direct.ai_socktype=SOCK_STREAM;
        direct.ai_addr=(struct sockaddr*)&ip;direct.ai_addrlen=sizeof(ip);
        addresses=&direct;
    } else resolved=lwip_getaddrinfo(host,port_text,&hints,&addresses);
    if(resolved){t->connect_error=resolved;ESP_LOGW("tls","resolve failed rc=%d",resolved);return -1;}
    int result=-1;
    for(a=addresses;a && !f101_tls_cancelled(t);a=a->ai_next){
        int fd=lwip_socket(a->ai_family,a->ai_socktype,a->ai_protocol);
        if(fd<0){t->connect_error=errno;ESP_LOGW("tls","socket failed errno=%d",errno);continue;}
        int nonblocking=1;
        if(ioctlsocket(fd,FIONBIO,&nonblocking)!=0){
            t->connect_error=errno;
            ESP_LOGW("tls","socket nonblocking failed errno=%d",errno);lwip_close(fd);continue;
        }
        t->connect_attempted = true;
        int rc=lwip_connect(fd,a->ai_addr,a->ai_addrlen);
        int connect_errno=errno;
        if(rc!=0){
            if (connect_errno != EINPROGRESS && connect_errno != 115) {
                t->connect_error = connect_errno;
                lwip_close(fd);
                continue;
            }
            int selected = wait_for_connect(t, fd, timeout_ms);
            if(selected>0){
                int error=0;socklen_t n=sizeof(error);
                rc=lwip_getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&n);
                if(rc!=0 || error){t->connect_error=rc!=0 ? errno : error;ESP_LOGW("tls","connect completion rc=%d socket_error=%d errno=%d",rc,error,errno);rc=-1;}
            } else {
                t->connect_error=selected==0 ? ETIMEDOUT : errno;
                if (!f101_tls_cancelled(t)) ESP_LOGW("tls","connect select rc=%d errno=%d",selected,errno);
                rc = -1;
            }
        }
        if(rc==0){
            nonblocking=0;
            if(!t->cancelled && ioctlsocket(fd,FIONBIO,&nonblocking)!=0){lwip_close(fd);continue;}
            t->net.fd=fd;result=0;break;
        }
        lwip_close(fd);
    }
    if(addresses!=&direct) lwip_freeaddrinfo(addresses);
    return result;
}

int esp_tls_conn_new_sync(const char *host, int host_len, int port,
                          const esp_tls_cfg_t *cfg, esp_tls_t *t)
{
    if (!host || host_len < 1 || host_len >= 96 || port < 1 || port > 65535 || !t) return -1;
    char name[96]; memcpy(name, host, host_len); name[host_len] = 0;
    t->timeout_ms = cfg && cfg->timeout_ms > 0 ? cfg->timeout_ms : 15000;
    t->cancelled = cfg ? cfg->cancelled : NULL;
    t->cancel_arg = cfg ? cfg->cancel_arg : NULL;
    if (f101_tls_cancelled(t)) return -1;
    if (cfg && cfg->plain_tcp) {
        /* Plain HTTP: the same socket handling, no handshake and no certificate. */
        t->plain_tcp = true;
        t->plain_read_ms = (unsigned)t->timeout_ms;
        if (tcp_connect(t, name, port, t->timeout_ms)) {
            ESP_LOGW("tls", "connect %s:%d stage=tcp failed (plain)", name, port);
            return -1;
        }
        return 1;
    }
    const char *serial = cfg ? cfg->printer_serial : NULL;
    if (serial && (!*serial || strlen(serial) >= sizeof(t->lan_serial) ||
                   (size_t)host_len >= sizeof(t->lan_host))) return -1;
    const bool verify = serial || !cfg || !cfg->skip_common_name;
    if (verify && time(NULL) < 1700000000L) { t->clock_invalid = true; return -1; }
    static const unsigned char personalization[] = "F101S3 Bambu TLS";
    const char *stage="entropy";
    int rc = mbedtls_ctr_drbg_seed(&t->rng, mbedtls_entropy_func, &t->entropy,
                                  personalization, sizeof(personalization) - 1);
    if (rc) goto fail;
    stage="defaults";
    rc = mbedtls_ssl_config_defaults(&t->config, MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc) goto fail;
    mbedtls_ssl_conf_min_version(&t->config, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
    if (verify) {
        stage = "trust anchors";
        const unsigned char *roots = serial ? printer_ca_pem : (const unsigned char *)mi_http_ca_pem;
        size_t root_len = serial ? sizeof(printer_ca_pem) : mi_http_ca_pem_len;
        rc = mbedtls_x509_crt_parse(&t->ca, roots, root_len);
        if (rc < 0 || !t->ca.raw.p) goto fail;
        if (serial && (port == 322 || port == 990 || (cfg && cfg->ftp_control))) {
            stage = "camera intermediates";
            rc = add_camera_intermediates(&t->ca);
            if (rc != 0) goto fail;
        }
        mbedtls_ssl_conf_ca_chain(&t->config, &t->ca, NULL);
        mbedtls_ssl_conf_authmode(&t->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    } else {
        mbedtls_ssl_conf_authmode(&t->config, MBEDTLS_SSL_VERIFY_NONE);
    }
    mbedtls_ssl_conf_rng(&t->config, mbedtls_ctr_drbg_random, &t->rng);
    mbedtls_ssl_conf_read_timeout(&t->config, t->timeout_ms);
    stage="setup";
    if ((rc = mbedtls_ssl_setup(&t->ssl, &t->config))) goto fail;
    stage="hostname";
    struct in_addr numeric;
    /* Numeric LAN targets are not DNS names. Serial verification still sets its hostname. */
    if (verify || !(port==990 || port==322 || port==6000 || (cfg && cfg->ftp_control)) || !inet_aton(name,&numeric)) {
        if ((rc = mbedtls_ssl_set_hostname(&t->ssl, serial ? serial : name))) goto fail;
    }
    if (cfg && cfg->ftp_control) {
        stage="FTPS session";
        mbedtls_ssl_session session;
        mbedtls_ssl_session_init(&session);
        rc = mbedtls_ssl_get_session(cfg->ftp_control, &session);
        if (!rc) rc = mbedtls_ssl_set_session(&t->ssl, &session);
        mbedtls_ssl_session_free(&session);
        if (rc) goto fail;
    }
    stage="tcp";
    if ((rc = tcp_connect(t, name, port, t->timeout_ms))) goto fail;
    if (port==990) {
        mbedtls_ssl_set_bio(&t->ssl,t,cancellable_send,NULL,ftps_control_recv);
    } else if (t->cancelled) {
        mbedtls_ssl_set_bio(&t->ssl, t, cancellable_send, NULL, cancellable_recv);
    } else {
        mbedtls_ssl_set_bio(&t->ssl, &t->net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);
    }
    t->tcp_connected = true;
    if (strlen(name) < sizeof(t->lan_host)) strcpy(t->lan_host, name);
    if (serial) strcpy(t->lan_serial, serial);
    if (cfg && cfg->ftp_control) return 1;
    return f101_tls_handshake(t);
fail:
    t->last_error = rc;
    if (!f101_tls_cancelled(t))
        ESP_LOGW("tls", "connect %s:%d stage=%s failed: -0x%04x", name, port, stage, (unsigned)-rc);
    return -1;
}

int f101_tls_handshake(esp_tls_t *t)
{
    if (!t || !t->tcp_connected || f101_tls_cancelled(t)) return -1;
    int rc;
    int64_t deadline = esp_timer_get_time() + (int64_t)t->timeout_ms * 1000;
    do {
        rc = mbedtls_ssl_handshake(&t->ssl);
        if (rc == 0) return 1;
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) break;
        vTaskDelay(pdMS_TO_TICKS(1));
    } while (!f101_tls_cancelled(t) && esp_timer_get_time() < deadline);
    t->last_error = rc;
    if (!f101_tls_cancelled(t))
        ESP_LOGW("tls", "handshake failed: -0x%04x verify=0x%lx", (unsigned)-rc,
                 (unsigned long)mbedtls_ssl_get_verify_result(&t->ssl));
    return -1;
}

void f101_tls_read_timeout(esp_tls_t *t, unsigned ms)
{
    if (t && t->plain_tcp) t->plain_read_ms = ms;
    else if (t) mbedtls_ssl_conf_read_timeout(&t->config, ms);
}
ssize_t esp_tls_conn_read(esp_tls_t *t, void *data, size_t length)
{
    if (!t || !data || f101_tls_cancelled(t)) return -1;
    if (t->plain_tcp) {
        int rc = mbedtls_net_recv_timeout(&t->net, data, length, t->plain_read_ms);
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT || rc == MBEDTLS_ERR_SSL_WANT_READ) return MBEDTLS_ERR_SSL_WANT_READ;
        t->last_error = rc < 0 ? rc : 0;
        return rc;
    }
    int rc = mbedtls_ssl_read(&t->ssl, data, length);
    if (rc == MBEDTLS_ERR_SSL_TIMEOUT) return MBEDTLS_ERR_SSL_WANT_READ;
    t->last_error = rc < 0 ? rc : 0;
    return rc;
}
ssize_t esp_tls_conn_write(esp_tls_t *t, const void *data, size_t length)
{
    if (!t || (!data && length)) return -1;
    size_t done = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)t->timeout_ms * 1000;
    while (done < length) {
        if (f101_tls_cancelled(t)) return -1;
        int rc = t->plain_tcp ?
            mbedtls_net_send(&t->net, (const unsigned char *)data + done, length - done) :
            mbedtls_ssl_write(&t->ssl, (const unsigned char *)data + done, length - done);
        if (rc > 0) { done += rc; continue; }
        if ((rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) &&
            esp_timer_get_time() < deadline) { vTaskDelay(pdMS_TO_TICKS(1)); continue; }
        t->last_error = rc;
        return -1;
    }
    return (ssize_t)done;
}
void esp_tls_conn_destroy(esp_tls_t *t)
{
    if (!t) return;
    mbedtls_net_free(&t->net);
    mbedtls_ssl_free(&t->ssl);
    mbedtls_ssl_config_free(&t->config);
    mbedtls_ctr_drbg_free(&t->rng);
    mbedtls_entropy_free(&t->entropy);
    mbedtls_x509_crt_free(&t->ca);
    free(t);
}

/* With no pipelining, unsolicited readability means a peer close/alert or
 * unexpected data. Reconnect before transmitting another request. */
bool f101_tls_reusable(esp_tls_t *t)
{
    if (!t || t->net.fd < 0 || f101_tls_cancelled(t)) return false;
    if (!t->plain_tcp && mbedtls_ssl_get_bytes_avail(&t->ssl)) return false;
    fd_set readfds;
    FD_ZERO(&readfds);
    FD_SET(t->net.fd, &readfds);
    struct timeval tv = {0};
    return lwip_select(t->net.fd + 1, &readfds, NULL, NULL, &tv) == 0;
}

int f101_tls_close_notify(esp_tls_t *t)
{
    if(!t)return -1;
    int rc;int64_t deadline=esp_timer_get_time()+2000000;
    do{
        rc=mbedtls_ssl_close_notify(&t->ssl);
        if(rc!=MBEDTLS_ERR_SSL_WANT_READ && rc!=MBEDTLS_ERR_SSL_WANT_WRITE)return rc;
        vTaskDelay(pdMS_TO_TICKS(1)?pdMS_TO_TICKS(1):1);
    }while(esp_timer_get_time()<deadline);
    return rc;
}
