/* Host-only protocol compatibility check. Real DTLS, local test data only.
 * This does not implement IOTC login, server discovery or the IOTC envelope. */
#include "framed.h"
#include <assert.h>
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <openssl/rand.h>
#include "mbedtls/ssl.h"
#include "osmo_h264_sps.h"
#include "classifier.inc"

static unsigned char key[32], sample[AU_MAX], au[AU_MAX];
static size_t bytes;
static const unsigned char identity[] = "offline-only";
static unsigned provide(SSL *ssl, const char *id, unsigned char *out, unsigned cap)
{
    (void)ssl;
    if (cap < sizeof(key) || !id || strcmp(id, (const char *)identity)) return 0;
    memcpy(out, key, sizeof(key));
    return sizeof(key);
}
static int rng(void *ctx, unsigned char *buf, size_t n)
{
    (void)ctx;
    return RAND_bytes(buf, (int)n) == 1 ? 0 : -1;
}
static int tx(void *ctx, const unsigned char *p, size_t n)
{
    return send(*(int *)ctx, p, n, 0);
}
static int rx(void *ctx, unsigned char *p, size_t n)
{
    return recv(*(int *)ctx, p, n, 0);
}
static uint64_t ms(void)
{
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
typedef struct { uint64_t first, last; } timer;
static void set_timer(void *p, uint32_t a, uint32_t b)
{
    timer *t = p;
    t->first = ms() + a;
    t->last = b ? ms() + b : 0;
}
static int get_timer(void *p)
{
    timer *t = p;
    return !t->last ? -1 : ms() >= t->last ? 2 : ms() >= t->first;
}
static void put16(unsigned char *p, unsigned n) { p[0] = n; p[1] = n >> 8; }
enum { CHUNK = 900 };
static void transmit(int fd, const struct sockaddr_in *peer)
{
    SSL_CTX *c = SSL_CTX_new(DTLS_server_method());
    assert(c && SSL_CTX_set_min_proto_version(c, DTLS1_2_VERSION));
    assert(SSL_CTX_set_cipher_list(c, "ECDHE-PSK-AES256-CBC-SHA384"));
    SSL_CTX_set_psk_server_callback(c, provide);
    SSL *s = SSL_new(c);
    BIO *bio = BIO_new_dgram(fd, BIO_NOCLOSE);
    assert(bio && BIO_ctrl_set_connected(bio, peer));
    SSL_set_bio(s, bio, bio);
    if (SSL_accept(s) != 1) { ERR_print_errors_fp(stderr); _exit(3); }
    unsigned count = (bytes + CHUNK - 1) / CHUNK;
    for (unsigned j = 0; j < count; ++j) {
        unsigned i = count - j - 1;
        unsigned char pkt[CHUNK + 64] = {0x0c, 8};
        pkt[19] = 1;
        put16(pkt + 16, j);
        unsigned char *h = pkt + 24;
        h[0] = 5;
        h[1] = i == count - 1;
        put16(h + 4, count);
        put16(h + 6, h[1] ? 16 : i);
        unsigned used = h[1] ? bytes - CHUNK * i : CHUNK;
        put16(h + 8, used + (h[1] ? 16 : 0));
        h[12] = 7;
        memcpy(h + 20, sample + CHUNK * i, used);
        int size = 44 + used + (h[1] ? 16 : 0);
        assert(SSL_write(s, pkt, size) == size);
    }
    SSL_free(s);
    SSL_CTX_free(c);
}
int main(void)
{
    alarm(15);
    FILE *f = fopen("keyframe.h264", "rb");
    assert(f);
    bytes = fread(sample, 1, sizeof(sample), f);
    assert(bytes > CHUNK && feof(f));
    fclose(f);
    struct sockaddr_in addr[2] = {0};
    int fd[2];
    for (int i = 0; i < 2; ++i) {
        fd[i] = socket(AF_INET, SOCK_DGRAM, 0);
        addr[i].sin_family = AF_INET;
        addr[i].sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t len = sizeof(addr[i]);
        assert(!bind(fd[i], (struct sockaddr *)&addr[i], len));
        assert(!getsockname(fd[i], (struct sockaddr *)&addr[i], &len));
    }
    for (int i = 0; i < 2; ++i)
        assert(!connect(fd[i], (struct sockaddr *)&addr[1-i], sizeof(addr[i])));
    assert(RAND_bytes(key, sizeof(key)) == 1);
    pid_t child = fork();
    assert(child >= 0);
    if (!child) { alarm(12); close(fd[0]); transmit(fd[1], &addr[0]); _exit(0); }
    close(fd[1]);
    mbedtls_ssl_config cfg;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config_init(&cfg);
    mbedtls_ssl_init(&ssl);
    assert(!mbedtls_ssl_config_defaults(&cfg, MBEDTLS_SSL_IS_CLIENT,
           MBEDTLS_SSL_TRANSPORT_DATAGRAM, MBEDTLS_SSL_PRESET_DEFAULT));
    const int suites[] = {MBEDTLS_TLS_ECDHE_PSK_WITH_AES_256_CBC_SHA384, 0};
    mbedtls_ssl_conf_ciphersuites(&cfg, suites);
    mbedtls_ssl_conf_min_version(&cfg, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_rng(&cfg, rng, NULL);
    assert(!mbedtls_ssl_conf_psk(&cfg, key, sizeof(key), identity, sizeof(identity)-1));
    assert(!mbedtls_ssl_setup(&ssl, &cfg));
    timer t = {0};
    mbedtls_ssl_set_timer_cb(&ssl, &t, set_timer, get_timer);
    mbedtls_ssl_set_bio(&ssl, &fd[0], tx, rx, NULL);
    int ret = mbedtls_ssl_handshake(&ssl);
    if (ret) fprintf(stderr, "DTLS failed -0x%x\n", -ret);
    assert(!ret);
    printf("PASS loopback %s %s\n", mbedtls_ssl_get_version(&ssl), mbedtls_ssl_get_ciphersuite(&ssl));
    bb_framed_rx state = {0};
    int size = 0;
    unsigned packets = 0;
    while (!size) {
        unsigned char packet[1500];
        int n = mbedtls_ssl_read(&ssl, packet, sizeof(packet));
        assert(n > 0);
        size = bb_framed_receive(&state, au, packet, n);
        assert(size >= 0);
        ++packets;
    }
    assert((size_t)size == bytes && !memcmp(sample, au, bytes));
    assert(classify_annexb(au, size) == 1);
    int w,h;
    unsigned refs;
    assert(osmo_h264_sps(au, size, &w, &h, &refs));
    printf("PASS %u reverse-order slices, %d identical bytes, CR2 IDR, SDK SPS %dx%d\n", packets,size,w,h);
    int status;
    assert(waitpid(child, &status, 0)==child && WIFEXITED(status) && !WEXITSTATUS(status));
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&cfg);
    close(fd[0]);
}
