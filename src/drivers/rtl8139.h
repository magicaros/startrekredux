#ifndef STAR_TREK_DRIVERS_RTL8139_H
#define STAR_TREK_DRIVERS_RTL8139_H

#include <stdbool.h>
#include <stdint.h>

#define RTL8139_VENDOR_ID 0x10ECU
#define RTL8139_DEVICE_ID 0x8139U

/* Probe PCI for 10EC:8139 (RTL8139 / RTL8139C+) and initialize standard ring-buffer mode */
bool rtl8139_init(void);

bool rtl8139_is_present(void);
void rtl8139_get_mac(uint8_t mac[6]);

/* Transmit a raw Ethernet frame (14..1514 bytes; pads < 60 bytes to 60 bytes) */
int rtl8139_send_packet(const uint8_t *frame, uint16_t len);

/* Poll RX ring buffer; copies one frame (without 4-byte FCS/CRC) and returns length, or 0 if empty */
int rtl8139_poll_rx(uint8_t *out_frame, uint16_t max_len);

uint32_t rtl8139_get_tx_count(void);
uint32_t rtl8139_get_rx_count(void);

#endif /* STAR_TREK_DRIVERS_RTL8139_H */
