/**
  * @file    eth_raw.h
  * @brief   Counting of the raw Ethernet frames the W5500 hands over in MACRAW mode.
  *          Stage 1 of the Ethernet bridge: the frames are only counted and dropped.
  *          Later stages pass them to the ESP32, which then has its own Ethernet
  *          interface. No hardware here, so the PC tests run it as it is.
  */
#ifndef ETH_RAW_H
#define ETH_RAW_H

#include <stdbool.h>
#include <stdint.h>

typedef struct
{
    uint32_t frames, bytes;
    uint32_t to_us;            /* addressed to this STM32 (also seen by its own IP stack) */
    uint32_t broadcast, multicast;
    uint32_t other_unicast;    /* for another station, for example the ESP32 later */
    uint32_t arp, ipv4, ipv6, other_type;
    uint32_t bad;              /* shorter than a header, or longer than we can hold */
    uint32_t near_full;        /* polls with the chip buffer nearly full: frames may be lost */
    uint16_t max_backlog;      /* most bytes seen waiting in the chip */
    bool open;                 /* the raw socket is open */
} Eth_RawStats_t;

typedef enum
{
    ETH_RAW_TO_US = 0,
    ETH_RAW_BROADCAST,
    ETH_RAW_MULTICAST,
    ETH_RAW_OTHER_UNICAST
} Eth_RawKind_t;

#define ETH_RAW_MAX_FRAME   1536U   /* 1518 and some room */
#define ETH_RAW_BUF_SIZE    8192U   /* receive buffer of the raw socket in the chip */

/** Count one frame. 'mac' is the address of this STM32. Returns what kind it was. */
Eth_RawKind_t EthRaw_Count(Eth_RawStats_t *s, const uint8_t *frame, uint16_t len, const uint8_t mac[6]);

/** Note how many bytes were waiting in the chip before a read. */
void EthRaw_Backlog(Eth_RawStats_t *s, uint16_t waiting);

#endif /* ETH_RAW_H */
