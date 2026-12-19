#ifndef STAR_TREK_MAC_ADB_BRIDGE_H
#define STAR_TREK_MAC_ADB_BRIDGE_H

#include <stdint.h>

/* Classic Mac Event Manager event types */
#define MAC_EVT_MOUSE_DOWN  1U
#define MAC_EVT_MOUSE_UP    2U
#define MAC_EVT_KEY_DOWN    3U
#define MAC_EVT_KEY_UP      4U

void adb_bridge_install(void);

/* Drain PS/2 keyboard & mouse ring buffers into Mac low-mem globals & EventQueue */
void adb_bridge_poll(void);

/* Direct _PostEvent (0xA02F) helper: enqueues an EvQEl into EventQueue (0x014A) */
int16_t adb_bridge_post_event(uint16_t event_what, uint32_t event_msg);

uint32_t adb_bridge_get_events_posted(void);

#endif /* STAR_TREK_MAC_ADB_BRIDGE_H */
