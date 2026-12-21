#include "drivers/rtl8139.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/io.h"
#include "drivers/pci.h"
#include "drivers/serial.h"
#include "libc/string.h"

/* RTL8139 / RTL8139C+ standard compatibility register offsets (BAR0 I/O space) */
#define RTL_REG_IDR0        0x00U /* MAC address bytes 0..5 */
#define RTL_REG_TSD0        0x10U /* TX Status of Descriptor 0..3 (4 dwords) */
#define RTL_REG_TSAD0       0x20U /* TX Start Address of Descriptor 0..3 (4 dwords) */
#define RTL_REG_RBSTART     0x30U /* RX Buffer Start Address (dword) */
#define RTL_REG_CMD         0x37U /* Command Register (byte) */
#define RTL_REG_CAPR        0x38U /* Current Address of Packet Read (word) */
#define RTL_REG_CBR         0x3AU /* Current Buffer Address (word) */
#define RTL_REG_IMR         0x3CU /* Interrupt Mask Register (word) */
#define RTL_REG_ISR         0x3EU /* Interrupt Status Register (word) */
#define RTL_REG_TCR         0x40U /* Transmit Configuration Register (dword) */
#define RTL_REG_RCR         0x44U /* Receive Configuration Register (dword) */
#define RTL_REG_CONFIG1     0x52U /* Configuration Register 1 (byte) */

#define RTL_CMD_BUFE        0x01U /* RX Buffer Empty */
#define RTL_CMD_TE          0x04U /* Transmitter Enable */
#define RTL_CMD_RE          0x08U /* Receiver Enable */
#define RTL_CMD_RST         0x10U /* Software Reset */

/* 16 KB RX ring + 16 header/guard bytes + 1536 WRAP overflow bytes */
#define RTL_RX_BUF_SIZE     16384U
#define RTL_RX_ALLOC_SIZE   (RTL_RX_BUF_SIZE + 16U + 1536U)

/* RCR: RBLEN=01 (16 KB = 0x0800) | WRAP (0x80) | AB (0x08) | AM (0x04) | APM (0x02) | AAP (0x01) */
#define RTL_RCR_CONFIG      0x0000088FU
/* TCR: Standard IFG (0x03000000) | Max DMA Burst 2048B (0x00000700) */
#define RTL_TCR_CONFIG      0x03000700U

#define RTL_TX_DESC_COUNT   4U
#define RTL_TX_BUF_SIZE     2048U

/* Static 32-byte aligned DMA buffers (flat identity-mapped physical RAM) */
static uint8_t g_rtl_rx_buf[RTL_RX_ALLOC_SIZE]                     __attribute__((aligned(32)));
static uint8_t g_rtl_tx_buf[RTL_TX_DESC_COUNT][RTL_TX_BUF_SIZE]    __attribute__((aligned(32)));

static bool     g_rtl_present  = false;
static uint16_t g_rtl_iobase   = 0;
static uint8_t  g_rtl_mac[6]   = { 0 };
static uint32_t g_rtl_tx_cur   = 0;
static uint16_t g_rtl_rx_off   = 0;
static uint32_t g_rtl_tx_count = 0;
static uint32_t g_rtl_rx_count = 0;

bool rtl8139_init(void) {
    g_rtl_present  = false;
    g_rtl_iobase   = 0;
    g_rtl_tx_cur   = 0;
    g_rtl_rx_off   = 0;
    g_rtl_tx_count = 0;
    g_rtl_rx_count = 0;

    const pci_device_t *dev = pci_find_vendor_device(RTL8139_VENDOR_ID,
                                                     RTL8139_DEVICE_ID, 0);
    if (!dev) {
        return false;
    }

    /* Enable PCI I/O Space (bit 0) and Bus Mastering (bit 2) */
    uint16_t pci_cmd = pci_config_read16(dev->bus, dev->slot, dev->func, 0x04U);
    pci_cmd |= 0x0005U;
    pci_config_write16(dev->bus, dev->slot, dev->func, 0x04U, pci_cmd);

    uint16_t iobase = (uint16_t)(dev->bar[0] & 0xFFFCU);
    if (iobase == 0U) {
        kprintf("[NET-RTL8139] Found 10EC:8139 but BAR0 is 0; skipping.\n");
        return false;
    }

    /* Power on (LWAKE/LWPTN active high) */
    outb((uint16_t)(iobase + RTL_REG_CONFIG1), 0x00U);

    /* Software reset and poll until RST bit clears */
    outb((uint16_t)(iobase + RTL_REG_CMD), RTL_CMD_RST);
    bool reset_ok = false;
    for (uint32_t i = 0; i < 100000U; i++) {
        if ((inb((uint16_t)(iobase + RTL_REG_CMD)) & RTL_CMD_RST) == 0U) {
            reset_ok = true;
            break;
        }
        io_wait();
    }
    if (!reset_ok) {
        kprintf_always("[NET-RTL8139] 10EC:8139 @ I/O 0x%04X reset timeout.\n", (uint32_t)iobase);
        return false;
    }

    /* Read 6-byte hardware MAC address from IDR0..IDR5 */
    for (uint32_t i = 0; i < 6U; i++) {
        g_rtl_mac[i] = inb((uint16_t)(iobase + RTL_REG_IDR0 + i));
    }

    memset(g_rtl_rx_buf, 0, sizeof(g_rtl_rx_buf));
    memset(g_rtl_tx_buf, 0, sizeof(g_rtl_tx_buf));

    /* Program RX ring physical address (stays in standard RTL8139 mode on RTL8139C+) */
    outl((uint16_t)(iobase + RTL_REG_RBSTART), (uint32_t)(uintptr_t)g_rtl_rx_buf);

    /* Mask all IRQs (lock-free VBL polling) and clear any pending ISR bits */
    outw((uint16_t)(iobase + RTL_REG_IMR), 0x0000U);
    outw((uint16_t)(iobase + RTL_REG_ISR), 0xFFFFU);

    /* Enable RX + TX, then configure RCR (16 KB + WRAP + AB/AM/APM/AAP) and TCR */
    outb((uint16_t)(iobase + RTL_REG_CMD), (uint8_t)(RTL_CMD_RE | RTL_CMD_TE));
    outl((uint16_t)(iobase + RTL_REG_RCR), RTL_RCR_CONFIG);
    outl((uint16_t)(iobase + RTL_REG_TCR), RTL_TCR_CONFIG);
    outw((uint16_t)(iobase + RTL_REG_CAPR), 0xFFF0U);

    g_rtl_iobase  = iobase;
    g_rtl_present = true;

    kprintf_always("[NET-RTL8139] Online @ I/O 0x%04X, MAC=%02X:%02X:%02X:%02X:%02X:%02X (16 KB RX ring)\n",
                   (uint32_t)iobase,
                   (uint32_t)g_rtl_mac[0], (uint32_t)g_rtl_mac[1], (uint32_t)g_rtl_mac[2],
                   (uint32_t)g_rtl_mac[3], (uint32_t)g_rtl_mac[4], (uint32_t)g_rtl_mac[5]);
    return true;
}

bool rtl8139_is_present(void) {
    return g_rtl_present;
}

void rtl8139_get_mac(uint8_t mac[6]) {
    if (!mac) {
        return;
    }
    memcpy(mac, g_rtl_mac, 6U);
}

int rtl8139_send_packet(const uint8_t *frame, uint16_t len) {
    if (!g_rtl_present || !frame || len < 14U || len > 1514U) {
        return -1;
    }

    uint32_t slot = g_rtl_tx_cur;
    uint8_t *dst  = g_rtl_tx_buf[slot];
    memcpy(dst, frame, len);

    uint16_t tx_len = len;
    if (tx_len < 60U) {
        memset(dst + tx_len, 0, (size_t)(60U - tx_len));
        tx_len = 60U;
    }

    outl((uint16_t)(g_rtl_iobase + RTL_REG_TSAD0 + slot * 4U), (uint32_t)(uintptr_t)dst);
    /* Writing length with OWN bit (bit 13) clear hands descriptor to NIC DMA */
    outl((uint16_t)(g_rtl_iobase + RTL_REG_TSD0 + slot * 4U), (uint32_t)tx_len);

    g_rtl_tx_cur = (slot + 1U) & (RTL_TX_DESC_COUNT - 1U);
    g_rtl_tx_count++;
    return (int)tx_len;
}

int rtl8139_poll_rx(uint8_t *out_frame, uint16_t max_len) {
    if (!g_rtl_present || !out_frame || max_len < 14U) {
        return 0;
    }

    if ((inb((uint16_t)(g_rtl_iobase + RTL_REG_CMD)) & RTL_CMD_BUFE) != 0U) {
        return 0;
    }

    const uint8_t *hdr = g_rtl_rx_buf + g_rtl_rx_off;
    uint16_t status  = (uint16_t)((uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8));
    uint16_t pkt_len = (uint16_t)((uint16_t)hdr[2] | ((uint16_t)hdr[3] << 8));

    /* Check ROK (bit 0) and sane Ethernet + 4-byte FCS length */
    if ((status & 0x0001U) == 0U || pkt_len < 18U || pkt_len > 1536U) {
        /* Resync read offset to current hardware CBR on malformed frame */
        uint16_t cbr = inw((uint16_t)(g_rtl_iobase + RTL_REG_CBR));
        g_rtl_rx_off = (uint16_t)(cbr % RTL_RX_BUF_SIZE);
        outw((uint16_t)(g_rtl_iobase + RTL_REG_CAPR), (uint16_t)((g_rtl_rx_off - 16U) & 0xFFFFU));
        uint16_t isr = inw((uint16_t)(g_rtl_iobase + RTL_REG_ISR));
        if (isr != 0U) {
            outw((uint16_t)(g_rtl_iobase + RTL_REG_ISR), isr);
        }
        return 0;
    }

    uint16_t frame_len = (uint16_t)(pkt_len - 4U); /* Strip 4-byte Ethernet CRC */
    uint16_t copy_len  = (frame_len <= max_len) ? frame_len : max_len;
    memcpy(out_frame, hdr + 4U, copy_len);

    /* Advance 4-byte-aligned RX offset and wrap modulo 16 KB */
    uint32_t next_off = (uint32_t)g_rtl_rx_off + (uint32_t)pkt_len + 4U;
    next_off = (next_off + 3U) & ~3U;
    g_rtl_rx_off = (uint16_t)(next_off % RTL_RX_BUF_SIZE);

    outw((uint16_t)(g_rtl_iobase + RTL_REG_CAPR), (uint16_t)((g_rtl_rx_off - 16U) & 0xFFFFU));

    uint16_t isr = inw((uint16_t)(g_rtl_iobase + RTL_REG_ISR));
    if (isr != 0U) {
        outw((uint16_t)(g_rtl_iobase + RTL_REG_ISR), isr);
    }

    g_rtl_rx_count++;
    return (int)copy_len;
}

uint32_t rtl8139_get_tx_count(void) {
    return g_rtl_tx_count;
}

uint32_t rtl8139_get_rx_count(void) {
    return g_rtl_rx_count;
}
