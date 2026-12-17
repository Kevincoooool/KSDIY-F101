#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef struct { unsigned frames; uint32_t last; unsigned *tls; } video;
static uint32_t now;
static unsigned calls, timeout;
static uint32_t millis(void) { return now; }
static void f101_tls_read_timeout(unsigned *tls, unsigned ms)
{
    assert(tls == &timeout);
    *tls = ms;
}
static int esp_tls_conn_read(unsigned *tls, void *p, size_t n)
{
    assert(tls == &timeout && p == &calls && n == sizeof calls);
    ++calls;
    return 4;
}
#include "receive.inc"

int main(void)
{
    video v = {.tls = &timeout};
    now = 10000;
    assert(receive(&v, &calls, sizeof calls) == 4 && !timeout);
    v.frames = 1;
    v.last = now;
    assert(receive(&v, &calls, sizeof calls) == 4 && timeout == 3000);
    now += 2900;
    assert(receive(&v, &calls, sizeof calls) == 4 && timeout == 100);
    now += 100;
    assert(receive(&v, &calls, sizeof calls) == -1 && calls == 3);
    v.last = UINT32_MAX - 9;
    now = 10;
    assert(receive(&v, &calls, sizeof calls) == 4 && timeout == 2980);
    puts("PASS startup, control-only traffic, frame deadline and tick wrap");
}
