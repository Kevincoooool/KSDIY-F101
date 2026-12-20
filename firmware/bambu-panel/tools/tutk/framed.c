#include "framed.h"
#include <string.h>

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | ((uint32_t)le16(p + 2) << 16);
}

static int discard(bb_framed_rx *rx)
{
    rx->received = rx->count; /* Do not resurrect this frame on a late slice. */
    return -1;
}

int bb_framed_receive(bb_framed_rx *rx, uint8_t au[AU_MAX],
                      const uint8_t *packet, size_t size)
{
    if (!rx || !au || !packet || size < 8) return -1;
    if (packet[0] != 0x0c) return 0;
    const size_t base = (packet[1] & 8) ? 16 : 8;
    if (size < base + 8) return -1;
    const uint8_t *group = packet + base;
    unsigned index = group[2], data = group[3];
    if (!data) return 0; /* control */
    uint32_t parity = le32(group + 4);
    if (parity > 255u - data || index >= data + parity) return -1;
    if (index >= data) return 0;

    const uint8_t *s = group + 8;
    if (size < base + 8 + 20) return -1;
    if (s[0] != 5) return 0; /* Only candidate keyframes, never audio or deltas. */
    unsigned count = le16(s + 4), field = le16(s + 6), n = le16(s + 8);
    if (!count || count > sizeof(rx->lengths)/sizeof(rx->lengths[0]) ||
        !n || n > size - base - 28 || s[1] > 1) return -1;
    unsigned i = s[1] ? count - 1 : field;
    if (!s[1] && i >= count - 1) return -1;

    uint32_t number = le32(s + 12);
    if (!rx->count || number != rx->number) {
        if (rx->count && number - rx->number >= 0x80000000u) return 0;
        memset(rx, 0, sizeof(*rx));
        rx->number = number;
        rx->count = count;
    }
    if (rx->received == rx->count) return 0;
    if (count != rx->count) return discard(rx);

    /* Keep slices contiguous even when UDP reorders the last few packets.
     * The in-order case appends without moving any existing video bytes. */
    size_t offset = 0;
    for (unsigned j = 0; j < i; ++j) offset += rx->lengths[j];
    const uint8_t *body = s + 20;
    if (rx->lengths[i]) {
        if (rx->lengths[i] != n || (s[1] && rx->trailer != field) ||
            memcmp(au + offset, body, n)) return discard(rx);
        return 0;
    }
    if (n > AU_MAX - rx->used) return discard(rx);
    if (s[1]) rx->trailer = field;
    if (offset != rx->used)
        memmove(au + offset + n, au + offset, rx->used - offset);
    memcpy(au + offset, body, n);
    rx->lengths[i] = n;
    rx->used += n;
    if (++rx->received != rx->count) return 0;
    if (rx->trailer >= rx->used) return discard(rx);
    return (int)(rx->used - rx->trailer);
}
