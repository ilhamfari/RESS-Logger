#include "w5500_port.h"
#include "spi.h"
#include "spi_bus.h"
#include "iwdg.h"
#include "socket.h"
#include <string.h>

static W5500_Ctx_t s_ctx[W5500_COUNT];
static W5500_Ctx_t *s_current;

static uint32_t s_busy_since;

void W5500_BeginBusy(void)
{
    s_busy_since = HAL_GetTick();
}

static void W5500_CS_Select(void)
{
    if (s_current == NULL) return;
    if ((HAL_GetTick() - s_busy_since) < 3000U)
    {
        HAL_IWDG_Refresh(&hiwdg);
    }
    SPIBus_Select(SPIBUS_DEV_W5500);
    HAL_GPIO_WritePin(s_current->cs_port, s_current->cs_pin, GPIO_PIN_RESET);
}

static void W5500_CS_Deselect(void)
{
    if (s_current == NULL) return;
    HAL_GPIO_WritePin(s_current->cs_port, s_current->cs_pin, GPIO_PIN_SET);
}

static uint8_t W5500_SPI_ReadByte(void)
{
    uint8_t tx = 0xFF, rx = 0xFF;
    if (s_current == NULL) return 0xFF;
    HAL_SPI_TransmitReceive(s_current->hspi, &tx, &rx, 1, HAL_MAX_DELAY);
    return rx;
}

static void W5500_SPI_WriteByte(uint8_t wb)
{
    uint8_t rx;
    if (s_current == NULL) return;
    HAL_SPI_TransmitReceive(s_current->hspi, &wb, &rx, 1, HAL_MAX_DELAY);
}

static void W5500_SPI_ReadBurst(uint8_t *buf, uint16_t len)
{
    if (s_current == NULL) return;
    memset(buf, 0xFF, len);
    HAL_SPI_TransmitReceive(s_current->hspi, buf, buf, len, HAL_MAX_DELAY);
}

static void W5500_SPI_WriteBurst(uint8_t *buf, uint16_t len)
{
    uint8_t rx[1];
    if (s_current == NULL) return;
    /* HAL_SPI_TransmitReceive would need an equal-size rx buffer; reuse
     * buf in place is fine since W5500 doesn't care about MISO data during
     * a write-burst, so transmit-only avoids needing a second len-sized
     * scratch buffer. */
    (void)rx;
    HAL_SPI_Transmit(s_current->hspi, buf, len, HAL_MAX_DELAY);
}

void W5500_Port_Init(void)
{
    s_ctx[W5500_LAN].hspi     = &hspi3;
    s_ctx[W5500_LAN].cs_port  = W5500_1_CS_GPIO_Port;
    s_ctx[W5500_LAN].cs_pin   = W5500_1_CS_Pin;
    s_ctx[W5500_LAN].rst_port = W5500_1_RST_GPIO_Port;
    s_ctx[W5500_LAN].rst_pin  = W5500_1_RST_Pin;
    s_ctx[W5500_LAN].int_port = W5500_1_INT_GPIO_Port;
    s_ctx[W5500_LAN].int_pin  = W5500_1_INT_Pin;

    /* CS idles high until a transfer selects it. */
    HAL_GPIO_WritePin(s_ctx[W5500_LAN].cs_port, s_ctx[W5500_LAN].cs_pin, GPIO_PIN_SET);

    /* Registered once; the callbacks always act on whichever instance
     * W5500_Select() last pointed s_current at. */
    reg_wizchip_cs_cbfunc(W5500_CS_Select, W5500_CS_Deselect);
    reg_wizchip_spi_cbfunc(W5500_SPI_ReadByte, W5500_SPI_WriteByte);
    reg_wizchip_spiburst_cbfunc(W5500_SPI_ReadBurst, W5500_SPI_WriteBurst);
}

void W5500_Select(W5500_Instance_t inst)
{
    if (inst >= W5500_COUNT) return;
    s_current = &s_ctx[inst];
}

void W5500_Reset(W5500_Instance_t inst)
{
    if (inst >= W5500_COUNT) return;
    W5500_Ctx_t *ctx = &s_ctx[inst];

    /* W5500 datasheet: RSTn low pulse >= 500us, then wait >= 50ms before
     * accessing registers (PLL lock time). */
    HAL_GPIO_WritePin(ctx->rst_port, ctx->rst_pin, GPIO_PIN_RESET);
    HAL_Delay(1);
    HAL_GPIO_WritePin(ctx->rst_port, ctx->rst_pin, GPIO_PIN_SET);
    HAL_Delay(50);
}

uint8_t W5500_HardInit(W5500_Instance_t inst, const wiz_NetInfo *net)
{
    /* KB per socket. Socket 0 is the raw frame socket: 8 KB receive holds several frames.
     * Socket 7 is DHCP. The rest are for the TCP/IP stack of the chip itself. */
    uint8_t txsize[8] = {4, 1, 1, 1, 1, 1, 1, 2};
    uint8_t rxsize[8] = {8, 1, 1, 1, 1, 1, 1, 2};
    wiz_NetInfo net_local;

    if (inst >= W5500_COUNT) return 0;

    W5500_Select(inst);
    W5500_Reset(inst);

    if (wizchip_init(txsize, rxsize) != 0) return 0;

    if (getVERSIONR() != 0x04) return 0;

    memcpy(&net_local, net, sizeof(net_local));
    wizchip_setnetinfo(&net_local);

    return 1;
}

/* ------------------------------------------------------------------------- */
/* Raw frames                                                                 */
/* ------------------------------------------------------------------------- */

#define RAW_SOCKET  0U

/* A command to the chip finishes within microseconds; do not wait for ever if it does not. */
static void RawWaitCommand(void)
{
    for (uint16_t i = 0U; i < 2000U && getSn_CR(RAW_SOCKET) != 0U; i++) { }
}

bool W5500_RawOpen(void)
{
    W5500_Select(W5500_LAN);
    return socket(RAW_SOCKET, Sn_MR_MACRAW, 0, Sn_MR_MIP6B) == (int8_t)RAW_SOCKET;
}

void W5500_RawClose(void)
{
    W5500_Select(W5500_LAN);
    (void)close(RAW_SOCKET);
}

int W5500_RawRead(uint8_t *buf, uint16_t capacity, uint16_t *backlog)
{
    W5500_Select(W5500_LAN);
    uint16_t waiting = (uint16_t)getSn_RX_RSR(RAW_SOCKET);
    if (backlog != NULL) *backlog = waiting;
    if (waiting < 2U) return 0;

    /* Every frame is preceded by two bytes: its length including these two. */
    uint8_t head[2];
    wiz_recv_data(RAW_SOCKET, head, 2);
    setSn_CR(RAW_SOCKET, Sn_CR_RECV);
    RawWaitCommand();
    uint16_t total = (uint16_t)((head[0] << 8) | head[1]);
    uint16_t left = (uint16_t)(waiting - 2U);

    if (total < 2U || (uint16_t)(total - 2U) > left)
    {
        /* The length makes no sense: drop everything that is waiting. */
        setSn_RX_RD(RAW_SOCKET, (uint16_t)(getSn_RX_RD(RAW_SOCKET) + left));
        setSn_CR(RAW_SOCKET, Sn_CR_RECV);
        RawWaitCommand();
        return -1;
    }
    uint16_t len = (uint16_t)(total - 2U);
    if (len > capacity)
    {
        setSn_RX_RD(RAW_SOCKET, (uint16_t)(getSn_RX_RD(RAW_SOCKET) + len));    /* skip this frame */
        setSn_CR(RAW_SOCKET, Sn_CR_RECV);
        RawWaitCommand();
        return -1;
    }
    wiz_recv_data(RAW_SOCKET, buf, len);
    setSn_CR(RAW_SOCKET, Sn_CR_RECV);
    RawWaitCommand();
    return (int)len;
}

bool W5500_RawWrite(const uint8_t *frame, uint16_t len)
{
    static uint8_t padded[60];
    if (len < 14U || len > 1514U) return false;

    W5500_Select(W5500_LAN);
    if (len < sizeof(padded))
    {
        memset(padded, 0, sizeof(padded));
        memcpy(padded, frame, len);
        frame = padded;
        len = (uint16_t)sizeof(padded);
    }

    /* Room in the send buffer: it empties within a few hundred microseconds. */
    uint16_t tries = 0U;
    while (getSn_TX_FSR(RAW_SOCKET) < len)
    {
        if (++tries > 400U) return false;
    }

    wiz_send_data(RAW_SOCKET, (uint8_t *)(uintptr_t)frame, len);
    setSn_CR(RAW_SOCKET, Sn_CR_SEND);
    RawWaitCommand();

    for (uint16_t i = 0U; i < 2000U; i++)
    {
        uint8_t ir = getSn_IR(RAW_SOCKET);
        if ((ir & Sn_IR_SENDOK) != 0U)
        {
            setSn_IR(RAW_SOCKET, Sn_IR_SENDOK);
            return true;
        }
        if ((ir & Sn_IR_TIMEOUT) != 0U)
        {
            setSn_IR(RAW_SOCKET, Sn_IR_TIMEOUT);
            return false;
        }
    }
    return false;
}
