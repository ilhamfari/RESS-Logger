#include "eth_raw.h"
#include <string.h>

Eth_RawKind_t EthRaw_Count(Eth_RawStats_t *s, const uint8_t *frame, uint16_t len, const uint8_t mac[6])
{
    if (len < 14U || len > ETH_RAW_MAX_FRAME)
    {
        s->bad++;
        return ETH_RAW_OTHER_UNICAST;
    }
    s->frames++;
    s->bytes += len;

    uint16_t type = (uint16_t)((frame[12] << 8) | frame[13]);
    if (type == 0x0806U) s->arp++;
    else if (type == 0x0800U) s->ipv4++;
    else if (type == 0x86DDU) s->ipv6++;
    else s->other_type++;

    static const uint8_t all_ones[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    if (memcmp(frame, all_ones, 6) == 0)
    {
        s->broadcast++;
        return ETH_RAW_BROADCAST;
    }
    if ((frame[0] & 0x01U) != 0U)
    {
        s->multicast++;
        return ETH_RAW_MULTICAST;
    }
    if (memcmp(frame, mac, 6) == 0)
    {
        s->to_us++;
        return ETH_RAW_TO_US;
    }
    s->other_unicast++;
    return ETH_RAW_OTHER_UNICAST;
}

void EthRaw_Backlog(Eth_RawStats_t *s, uint16_t waiting)
{
    if (waiting > s->max_backlog) s->max_backlog = waiting;
    /* The chip drops frames that do not fit. Within 1.5 frames of full is a warning. */
    if ((uint32_t)waiting + 2U * ETH_RAW_MAX_FRAME > ETH_RAW_BUF_SIZE) s->near_full++;
}
