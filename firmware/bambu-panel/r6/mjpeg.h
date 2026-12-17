#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Decode HTTP transfer chunks independently of multipart boundaries. The
 * transport must supply exactly n bytes, or return false on EOF/timeout. */
typedef struct {
    void *ctx;
    bool (*read)(void *, void *, size_t);
    bool chunked, trailer;
    size_t remaining;
} mjpeg_reader_t;

static bool mjpeg_number(const char *s, unsigned base, size_t limit, size_t *out)
{
    size_t value = 0;
    if (!*s) return false;
    for (; *s; s++) {
        unsigned digit;
        if (*s >= '0' && *s <= '9') digit = *s-'0';
        else if (*s >= 'a' && *s <= 'f') digit = *s-'a'+10;
        else if (*s >= 'A' && *s <= 'F') digit = *s-'A'+10;
        else return false;
        if (digit >= base || digit > limit || value > (limit-digit)/base) return false;
        value = value*base + digit;
    }
    *out = value;
    return value != 0;
}

static bool mjpeg_take(mjpeg_reader_t *r, void *dst, size_t n)
{
    if (!r->chunked) return r->read(r->ctx, dst, n);
    uint8_t *p = dst;
    while (n) {
        if (!r->remaining) {
            char line[32], crlf[2];
            if (r->trailer && (!r->read(r->ctx, crlf, 2) || memcmp(crlf, "\r\n", 2))) return false;
            size_t i = 0;
            do {
                if (i == sizeof(line) || !r->read(r->ctx, line+i, 1) || !line[i]) return false;
            } while (line[i++] != '\n');
            if (i < 3 || line[i-2] != '\r') return false;
            line[i-2] = 0;
            line[strcspn(line, ";")] = 0;
            if (!mjpeg_number(line, 16, 1024*1024, &r->remaining)) return false;
            r->trailer = true;
        }
        size_t count = n < r->remaining ? n : r->remaining;
        if (!r->read(r->ctx, p, count)) return false;
        r->remaining -= count;
        p += count;
        n -= count;
    }
    return true;
}

/* Bambuddy emits one Content-Length per JPEG, including SOI and EOI. */
static bool mjpeg_part(mjpeg_reader_t *r, size_t limit, size_t *length)
{
    char line[160];
    bool boundary = false, jpeg = false;
    *length = 0;
    for (int lines = 0; lines < 16; lines++) {
        size_t i = 0;
        do {
            if (i == sizeof(line) || !mjpeg_take(r, line+i, 1) || !line[i]) return false;
        } while (line[i++] != '\n');
        if (i < 2 || line[i-2] != '\r') return false;
        line[i-2] = 0;
        if (!boundary) {
            if (!*line) continue;
            if (strncmp(line, "--", 2) || !line[2]) return false;
            boundary = true;
            continue;
        }
        if (!*line) return jpeg && *length >= 4;
        char *value = strchr(line, ':');
        if (!value) return false;
        *value++ = 0;
        value += strspn(value, " \t");
        if (!strcasecmp(line, "Content-Length")) {
            if (*length || !mjpeg_number(value, 10, limit, length)) return false;
        } else if (!strcasecmp(line, "Content-Type")) {
            if (strcasecmp(value, "image/jpeg")) return false;
            jpeg = true;
        }
    }
    return false;
}
