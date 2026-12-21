#include "mac/ether_driver.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu/musashi/m68k.h"
#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "libc/string.h"
#include "mac/memory.h"
#include "mac/time_mgr.h"
#include "mac/traps.h"

/* High-RAM PV_AREA layout for .ENET driver (0x03F84000..0x03F84900) */
#define PV_ETHER_DRVR_HEADER  (MAC_PV_AREA_BASE + 0x4000U)
#define PV_ETHER_DCE          (MAC_PV_AREA_BASE + 0x4100U)
#define PV_ETHER_DCE_HANDLE   (MAC_PV_AREA_BASE + 0x4180U)
#define PV_ETHER_RX_BUF       (MAC_PV_AREA_BASE + 0x4200U) /* 1600 bytes */

/* Read-only ROM padding trampolines (installed in rom_patches.c) */
#define ROM_ETHER_PH_TRAMP    (MAC_ROM_BASE + 0x0CA300U)
#define ROM_ETHER_READ_PKT    (MAC_ROM_BASE + 0x0CA310U) /* ReadPacket = +0, ReadRest = +2 */

/* Standard Apple .ENET Control csCodes (Inside Macintosh: Networking, ENET.h) */
#define ENET_DEL_MULTI        245U
#define ENET_ADD_MULTI        246U
#define ENET_ATTACH_PH        247U
#define ENET_DETACH_PH        248U
#define ENET_WRITE            249U
#define ENET_READ             250U
#define ENET_RD_CANCEL        251U
#define ENET_GET_INFO         252U
#define ENET_SET_GENERAL      253U

/* Mac OS networking error codes */
#define MAC_ERR_NONE          0
#define MAC_ERR_CONTROL       (-17)
#define MAC_ERR_STATUS        (-18)
#define MAC_ERR_REQ_ABORTED   (-27)
#define MAC_ERR_E_MULTI       (-91)
#define MAC_ERR_E_LEN         (-92)
#define MAC_ERR_LAP_PROT      (-94)

#define ETHER_MAX_MULTI       16U
#define ETHER_MAX_PROTO       16U
#define ETHER_MAX_READ_PBS    8U
#define ETHER_MAX_FRAME       1514U

typedef struct {
    bool    in_use;
    uint8_t mac[6];
} ether_multi_t;

typedef struct {
    bool     in_use;
    uint16_t proto_type;
    uint32_t handler_addr; /* 0 = default (deliver to pending ENetRead PBs) */
} ether_proto_t;

typedef struct {
    bool     in_use;
    uint16_t proto_type;
    uint32_t pb_addr;
} ether_read_pb_t;

static ether_multi_t   g_multi[ETHER_MAX_MULTI];
static ether_proto_t   g_protos[ETHER_MAX_PROTO];
static ether_read_pb_t g_read_pbs[ETHER_MAX_READ_PBS];

static bool     g_ether_installed = false;
static bool     g_ether_open      = false;
static uint8_t  g_tx_frame[ETHER_MAX_FRAME];
static uint8_t  g_rx_frame[ETHER_MAX_FRAME];

/* Active RX packet delivery state (used by ReadPacket / ReadRest EMUL_OPs) */
static uint16_t g_rx_proto      = 0U;
static uint16_t g_rx_len        = 0U;
static uint16_t g_rx_cursor     = 0U;
static uint16_t g_rx_remain     = 0U;
static uint32_t g_rx_ph_target  = 0U;

static void ether_build_drvr_and_dce(void) {
    uint32_t hdr = PV_ETHER_DRVR_HEADER;
    /* DRVR flags: dNeedLock | dStatEnable | dCtlEnable | dWritEnable | dReadEnable */
    mac_mem_write16(hdr + 0x00U, 0x4F00U);
    mac_mem_write16(hdr + 0x02U, 0x0000U); /* drvrDelay */
    mac_mem_write16(hdr + 0x04U, 0x0000U); /* drvrEMask */
    mac_mem_write16(hdr + 0x06U, 0x0000U); /* drvrMenu */
    mac_mem_write16(hdr + 0x08U, 0x0030U); /* drvrOpen */
    mac_mem_write16(hdr + 0x0AU, 0x0038U); /* drvrPrime */
    mac_mem_write16(hdr + 0x0CU, 0x0040U); /* drvrCtl */
    mac_mem_write16(hdr + 0x0EU, 0x0060U); /* drvrStatus */
    mac_mem_write16(hdr + 0x10U, 0x0080U); /* drvrClose */

    static const char drv_name[] = ".ENET";
    mac_mem_write8(hdr + 0x12U, 5U);
    for (uint32_t i = 0; i < 5U; i++) {
        mac_mem_write8(hdr + 0x13U + i, (uint8_t)drv_name[i]);
    }

    /* Open (+0x30): EMUL_OP_ETHER_OPEN; rts */
    mac_mem_write16(hdr + 0x30U, EMUL_OP_ETHER_OPEN);
    mac_mem_write16(hdr + 0x32U, 0x4E75U);

    /* Prime (+0x38): moveq #0, d0; rts */
    mac_mem_write16(hdr + 0x38U, 0x7000U);
    mac_mem_write16(hdr + 0x3AU, 0x4E75U);

    /* Control (+0x40): EMUL_OP_ETHER_CONTROL; btst #9, 6(A0); bne.s rts;
     *                  tst.w d0; bgt.s rts; movea.l $08FC.w, A2; jmp (A2); rts */
    mac_mem_write16(hdr + 0x40U, EMUL_OP_ETHER_CONTROL);
    mac_mem_write16(hdr + 0x42U, 0x0828U); /* btst #9, 6(A0) (noQueueBit) */
    mac_mem_write16(hdr + 0x44U, 0x0009U);
    mac_mem_write16(hdr + 0x46U, 0x0006U);
    mac_mem_write16(hdr + 0x48U, 0x660AU); /* bne.s +10 -> 0x54 (rts) */
    mac_mem_write16(hdr + 0x4AU, 0x4A40U); /* tst.w d0 */
    mac_mem_write16(hdr + 0x4CU, 0x6E06U); /* bgt.s +6  -> 0x54 (rts, async pending) */
    mac_mem_write16(hdr + 0x4EU, 0x2478U); /* movea.l $08FC.w, A2 (JIODone) */
    mac_mem_write16(hdr + 0x50U, 0x08FCU);
    mac_mem_write16(hdr + 0x52U, 0x4ED2U); /* jmp (A2) */
    mac_mem_write16(hdr + 0x54U, 0x4E75U); /* rts */

    /* Status (+0x60): EMUL_OP_ETHER_STATUS; btst #9, 6(A0); bne.s rts;
     *                 movea.l $08FC.w, A2; jmp (A2); rts */
    mac_mem_write16(hdr + 0x60U, EMUL_OP_ETHER_STATUS);
    mac_mem_write16(hdr + 0x62U, 0x0828U);
    mac_mem_write16(hdr + 0x64U, 0x0009U);
    mac_mem_write16(hdr + 0x66U, 0x0006U);
    mac_mem_write16(hdr + 0x68U, 0x6606U); /* bne.s +6 -> 0x70 (rts) */
    mac_mem_write16(hdr + 0x6AU, 0x2478U); /* movea.l $08FC.w, A2 */
    mac_mem_write16(hdr + 0x6CU, 0x08FCU);
    mac_mem_write16(hdr + 0x6EU, 0x4ED2U); /* jmp (A2) */
    mac_mem_write16(hdr + 0x70U, 0x4E75U); /* rts */

    /* Close (+0x80): EMUL_OP_ETHER_CLOSE; rts */
    mac_mem_write16(hdr + 0x80U, EMUL_OP_ETHER_CLOSE);
    mac_mem_write16(hdr + 0x82U, 0x4E75U);

    /* Device Control Entry (DCE) */
    uint32_t dce = PV_ETHER_DCE;
    for (uint32_t i = 0; i < 64U; i += 4U) {
        mac_mem_write32(dce + i, 0U);
    }
    mac_mem_write32(dce + 0x00U, hdr);
    mac_mem_write16(dce + 0x04U, 0x4F00U); /* dCtlFlags (RAM-based, unlocked, closed initially) */
    mac_mem_write16(dce + 0x18U, (uint16_t)MAC_ETHER_REFNUM);
    mac_mem_write32(PV_ETHER_DCE_HANDLE, dce);
}

void ether_driver_ensure_installed(void) {
    if (!rtl8139_is_present()) {
        return;
    }
    /* If Slot Manager already opened our Slot 0x0E catNetwork .ENET driver, do not create a duplicate UnitTable entry */
    if (g_ether_open) {
        return;
    }
    if (!g_ether_installed) {
        ether_build_drvr_and_dce();
        g_ether_installed = true;
    }

    uint32_t utable = mac_mem_read32(MAC_LM_UTABLE_BASE);
    uint16_t ntry   = mac_mem_read16(MAC_LM_UNIT_NTRY);
    if (utable >= 0x400U && utable + (MAC_ETHER_UNIT_NUM + 1U) * 4U < MAC_RAM_SIZE &&
        ntry > MAC_ETHER_UNIT_NUM) {
        uint32_t cur = mac_mem_read32(utable + MAC_ETHER_UNIT_NUM * 4U);
        if (cur != PV_ETHER_DCE_HANDLE) {
            mac_mem_write32(utable + MAC_ETHER_UNIT_NUM * 4U, PV_ETHER_DCE_HANDLE);
        }
    }
}

void ether_driver_install(void) {
    memset(g_multi,    0, sizeof(g_multi));
    memset(g_protos,   0, sizeof(g_protos));
    memset(g_read_pbs, 0, sizeof(g_read_pbs));
    g_ether_installed = false;
    g_ether_open      = false;

    if (!rtl8139_is_present()) {
        kprintf("  [ETHER] No RTL8139 NIC detected; .ENET driver disabled.\n");
        return;
    }

    /* Slot 0x0E Declaration ROM (sResource 0x81: catNetwork/typeEtherNet) registers
     * and opens .ENET via Slot Manager during StartBoot. Defer UnitTable[52] fallback
     * until ether_driver_ensure_installed() so we never create duplicate .ENET DCEs. */
    uint8_t mac[6];
    rtl8139_get_mac(mac);
    kprintf_always("  [ETHER] Ready for Slot 0x0E catNetwork/.ENET (MAC=%02X:%02X:%02X:%02X:%02X:%02X)\n",
                   (uint32_t)mac[0], (uint32_t)mac[1], (uint32_t)mac[2],
                   (uint32_t)mac[3], (uint32_t)mac[4], (uint32_t)mac[5]);
}

static bool ether_dest_matches(const uint8_t dst[6]) {
    /* Broadcast FF:FF:FF:FF:FF:FF */
    if (dst[0] == 0xFFU && dst[1] == 0xFFU && dst[2] == 0xFFU &&
        dst[3] == 0xFFU && dst[4] == 0xFFU && dst[5] == 0xFFU) {
        return true;
    }

    /* Unicast match against our hardware MAC */
    uint8_t own[6];
    rtl8139_get_mac(own);
    if (memcmp(dst, own, 6U) == 0) {
        return true;
    }

    /* Registered multicast MAC match */
    if (dst[0] & 0x01U) {
        for (uint32_t i = 0; i < ETHER_MAX_MULTI; i++) {
            if (g_multi[i].in_use && memcmp(dst, g_multi[i].mac, 6U) == 0) {
                return true;
            }
        }
    }
    return false;
}

static int16_t ether_add_multi(uint32_t pb_addr) {
    uint8_t mac[6];
    for (uint32_t i = 0; i < 6U; i++) {
        mac[i] = mac_mem_read8(pb_addr + 0x1CU + i);
    }
    if ((mac[0] & 0x01U) == 0U) {
        return MAC_ERR_E_MULTI;
    }
    for (uint32_t i = 0; i < ETHER_MAX_MULTI; i++) {
        if (g_multi[i].in_use && memcmp(g_multi[i].mac, mac, 6U) == 0) {
            return MAC_ERR_NONE;
        }
    }
    for (uint32_t i = 0; i < ETHER_MAX_MULTI; i++) {
        if (!g_multi[i].in_use) {
            g_multi[i].in_use = true;
            memcpy(g_multi[i].mac, mac, 6U);
            return MAC_ERR_NONE;
        }
    }
    return MAC_ERR_E_MULTI;
}

static int16_t ether_del_multi(uint32_t pb_addr) {
    uint8_t mac[6];
    for (uint32_t i = 0; i < 6U; i++) {
        mac[i] = mac_mem_read8(pb_addr + 0x1CU + i);
    }
    for (uint32_t i = 0; i < ETHER_MAX_MULTI; i++) {
        if (g_multi[i].in_use && memcmp(g_multi[i].mac, mac, 6U) == 0) {
            g_multi[i].in_use = false;
            return MAC_ERR_NONE;
        }
    }
    return MAC_ERR_E_MULTI;
}

static int16_t ether_attach_ph(uint32_t pb_addr) {
    uint16_t ptype   = mac_mem_read16(pb_addr + 0x1CU);
    uint32_t handler = mac_mem_read32(pb_addr + 0x1EU);

    for (uint32_t i = 0; i < ETHER_MAX_PROTO; i++) {
        if (g_protos[i].in_use && g_protos[i].proto_type == ptype) {
            return MAC_ERR_LAP_PROT;
        }
    }
    for (uint32_t i = 0; i < ETHER_MAX_PROTO; i++) {
        if (!g_protos[i].in_use) {
            g_protos[i].in_use       = true;
            g_protos[i].proto_type   = ptype;
            g_protos[i].handler_addr = handler;
            kprintf("  [ETHER] ENetAttachPH proto=0x%04X handler=0x%08X\n",
                    (uint32_t)ptype, handler);
            return MAC_ERR_NONE;
        }
    }
    return MAC_ERR_LAP_PROT;
}

static int16_t ether_detach_ph(uint32_t pb_addr) {
    uint16_t ptype = mac_mem_read16(pb_addr + 0x1CU);
    for (uint32_t i = 0; i < ETHER_MAX_PROTO; i++) {
        if (g_protos[i].in_use && g_protos[i].proto_type == ptype) {
            g_protos[i].in_use = false;
            kprintf("  [ETHER] ENetDetachPH proto=0x%04X\n", (uint32_t)ptype);
            return MAC_ERR_NONE;
        }
    }
    return MAC_ERR_LAP_PROT;
}

static int16_t ether_write(uint32_t pb_addr) {
    uint32_t wds = mac_mem_read32(pb_addr + 0x1EU);
    if (wds < 0x400U || wds >= MAC_RAM_SIZE) {
        return MAC_ERR_E_LEN;
    }

    /* Gather Apple Write Data Structure chunks: { uint16_t len; uint32_t ptr; } until len == 0 */
    uint32_t total = 0U;
    for (uint32_t seg = 0; seg < 64U; seg++) {
        uint16_t seg_len = mac_mem_read16(wds + seg * 6U);
        if (seg_len == 0U) {
            break;
        }
        uint32_t seg_ptr = mac_mem_read32(wds + seg * 6U + 2U);
        if (total + seg_len > ETHER_MAX_FRAME || seg_ptr < 0x400U ||
            seg_ptr + seg_len > MAC_RAM_SIZE) {
            return MAC_ERR_E_LEN;
        }
        for (uint32_t i = 0; i < seg_len; i++) {
            g_tx_frame[total + i] = mac_mem_read8(seg_ptr + i);
        }
        total += seg_len;
    }

    if (total < 14U) {
        return MAC_ERR_E_LEN;
    }

    /* Stamp our 6-byte source MAC at offset +6 */
    uint8_t own[6];
    rtl8139_get_mac(own);
    memcpy(&g_tx_frame[6], own, 6U);

    int sent = rtl8139_send_packet(g_tx_frame, (uint16_t)total);
    if (sent < 0) {
        return MAC_ERR_E_LEN;
    }

    kprintf("  [ETHER-TX] len=%u type=0x%02X%02X dst=%02X:%02X:%02X:%02X:%02X:%02X\n",
            total, (uint32_t)g_tx_frame[12], (uint32_t)g_tx_frame[13],
            (uint32_t)g_tx_frame[0], (uint32_t)g_tx_frame[1], (uint32_t)g_tx_frame[2],
            (uint32_t)g_tx_frame[3], (uint32_t)g_tx_frame[4], (uint32_t)g_tx_frame[5]);
    return MAC_ERR_NONE;
}

static int16_t ether_queue_read(uint32_t pb_addr) {
    uint16_t ptype = mac_mem_read16(pb_addr + 0x1CU);
    for (uint32_t i = 0; i < ETHER_MAX_READ_PBS; i++) {
        if (!g_read_pbs[i].in_use) {
            g_read_pbs[i].in_use     = true;
            g_read_pbs[i].proto_type = ptype;
            g_read_pbs[i].pb_addr    = pb_addr;
            mac_mem_write16(pb_addr + 16U, 1U); /* ioResult = 1 (in progress) */
            return 1;
        }
    }
    return MAC_ERR_CONTROL;
}

static int16_t ether_cancel_read(uint32_t pb_addr) {
    uint32_t target_pb = mac_mem_read32(pb_addr + 0x1EU);
    for (uint32_t i = 0; i < ETHER_MAX_READ_PBS; i++) {
        if (g_read_pbs[i].in_use && g_read_pbs[i].pb_addr == target_pb) {
            g_read_pbs[i].in_use = false;
            mac_mem_write16(target_pb + 16U, (uint16_t)(int16_t)MAC_ERR_REQ_ABORTED);
            return MAC_ERR_NONE;
        }
    }
    return MAC_ERR_NONE;
}

static int16_t ether_get_info(uint32_t pb_addr) {
    uint32_t buf_ptr  = mac_mem_read32(pb_addr + 0x1EU);
    uint16_t buf_size = mac_mem_read16(pb_addr + 0x22U);
    if (buf_ptr < 0x400U || buf_ptr + 6U >= MAC_RAM_SIZE) {
        return MAC_ERR_CONTROL;
    }
    if (buf_size == 0U) {
        buf_size = 18U;
    }

    uint8_t info[18];
    memset(info, 0, sizeof(info));
    rtl8139_get_mac(info); /* Bytes 0..5 = 6-byte hardware MAC */

    uint32_t tx = rtl8139_get_tx_count();
    uint32_t rx = rtl8139_get_rx_count();
    /* Bytes 6..17: basic big-endian counters (zero error counters) */
    info[6]  = (uint8_t)((tx >> 24) & 0xFFU);
    info[7]  = (uint8_t)((tx >> 16) & 0xFFU);
    info[8]  = (uint8_t)((tx >> 8)  & 0xFFU);
    info[9]  = (uint8_t)(tx & 0xFFU);
    info[10] = (uint8_t)((rx >> 24) & 0xFFU);
    info[11] = (uint8_t)((rx >> 16) & 0xFFU);
    info[12] = (uint8_t)((rx >> 8)  & 0xFFU);
    info[13] = (uint8_t)(rx & 0xFFU);

    uint32_t n = (buf_size < sizeof(info)) ? buf_size : (uint32_t)sizeof(info);
    for (uint32_t i = 0; i < n; i++) {
        mac_mem_write8(buf_ptr + i, info[i]);
    }
    return MAC_ERR_NONE;
}

int16_t ether_driver_open(uint32_t pb_addr, uint32_t dce_addr) {
    if (!rtl8139_is_present()) {
        return -98; /* portNotCf */
    }
    g_ether_open = true;
    int16_t refnum = MAC_ETHER_REFNUM;
    if (dce_addr >= 0x400U && dce_addr + 0x20U < MAC_RAM_SIZE) {
        uint16_t flags = mac_mem_read16(dce_addr + 0x04U);
        mac_mem_write16(dce_addr + 0x04U, (uint16_t)(flags | 0x0020U)); /* dOpened */
        int16_t dce_ref = (int16_t)mac_mem_read16(dce_addr + 0x18U);
        if (dce_ref < 0) {
            refnum = dce_ref;
        }
    }
    if (pb_addr >= 0x400U && pb_addr + 0x1AU < MAC_RAM_SIZE) {
        mac_mem_write16(pb_addr + 16U, 0U);
        mac_mem_write16(pb_addr + 24U, (uint16_t)refnum);
    }
    kprintf_always("  [ETHER] .ENET opened (refNum=%d, dce=0x%08X)\n", (int)refnum, dce_addr);
    return MAC_ERR_NONE;
}

int16_t ether_driver_control(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    if (!rtl8139_is_present() || pb_addr < 0x400U || pb_addr + 0x28U >= MAC_RAM_SIZE) {
        return MAC_ERR_CONTROL;
    }

    uint16_t cs_code = mac_mem_read16(pb_addr + 0x1AU);
    int16_t  err     = MAC_ERR_NONE;

    switch (cs_code) {
        case 1U:               err = MAC_ERR_NONE;               break; /* killIO */
        case ENET_ADD_MULTI:   err = ether_add_multi(pb_addr);   break;
        case ENET_DEL_MULTI:   err = ether_del_multi(pb_addr);   break;
        case ENET_ATTACH_PH:   err = ether_attach_ph(pb_addr);   break;
        case ENET_DETACH_PH:   err = ether_detach_ph(pb_addr);   break;
        case ENET_WRITE:       err = ether_write(pb_addr);       break;
        case ENET_READ:        err = ether_queue_read(pb_addr);  break;
        case ENET_RD_CANCEL:   err = ether_cancel_read(pb_addr); break;
        case ENET_GET_INFO:    err = ether_get_info(pb_addr);    break;
        case ENET_SET_GENERAL: err = MAC_ERR_NONE;               break;
        default:
            kprintf("  [ETHER-CTL] Unhandled csCode=%u -> controlErr (-17)\n", (uint32_t)cs_code);
            err = MAC_ERR_CONTROL;
            break;
    }

    if (err <= 0) {
        mac_mem_write16(pb_addr + 16U, (uint16_t)err);
    }
    return err;
}

int16_t ether_driver_status(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    if (pb_addr >= 0x400U && pb_addr + 0x1CU < MAC_RAM_SIZE) {
        uint16_t cs_code = mac_mem_read16(pb_addr + 0x1AU);
        kprintf("  [ETHER-STAT] csCode=%u -> statusErr (-18)\n", (uint32_t)cs_code);
        mac_mem_write16(pb_addr + 16U, (uint16_t)(int16_t)MAC_ERR_STATUS);
    }
    return MAC_ERR_STATUS;
}

int16_t ether_driver_close(uint32_t pb_addr, uint32_t dce_addr) {
    (void)dce_addr;
    g_ether_open = false;
    memset(g_protos,   0, sizeof(g_protos));
    memset(g_read_pbs, 0, sizeof(g_read_pbs));
    if (pb_addr >= 0x400U && pb_addr + 0x12U < MAC_RAM_SIZE) {
        mac_mem_write16(pb_addr + 16U, 0U);
    }
    return MAC_ERR_NONE;
}

void ether_driver_handle_ph_prep(void) {
    /* Populate Apple .ENET Protocol Handler registers right before `jsr (a2)`:
     *   D0 = EtherType
     *   D1 = remaining payload bytes (frame_len - 14)
     *   A0 = ReadPacket entry point (0x408CA310; ReadRest = A0 + 2)
     *   A1 = pointer to full Ethernet frame in PV_ETHER_RX_BUF
     *   A2 = protocol handler routine address
     *   A3 = pointer to payload after 14-byte header (PV_ETHER_RX_BUF + 14)
     *   A4 = ReadPacket entry point (classic Apple .ENET ABI)
     *   D3 = ReadPacket entry point */
    m68k_set_reg(M68K_REG_D0, (uint32_t)g_rx_proto);
    m68k_set_reg(M68K_REG_D1, (uint32_t)g_rx_remain);
    m68k_set_reg(M68K_REG_D3, ROM_ETHER_READ_PKT);
    m68k_set_reg(M68K_REG_A0, ROM_ETHER_READ_PKT);
    m68k_set_reg(M68K_REG_A1, PV_ETHER_RX_BUF);
    m68k_set_reg(M68K_REG_A2, g_rx_ph_target);
    m68k_set_reg(M68K_REG_A3, PV_ETHER_RX_BUF + 14U);
    m68k_set_reg(M68K_REG_A4, ROM_ETHER_READ_PKT);
}

void ether_driver_handle_read_packet(bool read_rest) {
    /* Apple .ENET ReadPacket / ReadRest ABI:
     *   Input:  A3 = destination buffer in Mac RAM (0 = discard), D3.W = requested byte count
     *   Output: A3 += bytes copied, D3.W = requested - copied, D1.W = remaining bytes,
     *           CCR Z flag set if D3.W == 0 (exact read), cleared if short read */
    uint32_t dst_addr = m68k_get_reg(NULL, M68K_REG_A3);
    uint16_t req      = (uint16_t)(m68k_get_reg(NULL, M68K_REG_D3) & 0xFFFFU);
    uint16_t to_copy  = (req <= g_rx_remain) ? req : g_rx_remain;

    if (dst_addr >= 0x400U && dst_addr + to_copy <= MAC_RAM_SIZE) {
        for (uint16_t i = 0; i < to_copy; i++) {
            mac_mem_write8(dst_addr + i, g_rx_frame[g_rx_cursor + i]);
        }
        dst_addr += to_copy;
    }

    g_rx_cursor = (uint16_t)(g_rx_cursor + to_copy);
    g_rx_remain = (uint16_t)(g_rx_remain - to_copy);
    if (read_rest) {
        g_rx_remain = 0U;
    }

    uint16_t rem_req = (uint16_t)(req - to_copy);
    uint32_t new_d3  = (m68k_get_reg(NULL, M68K_REG_D3) & 0xFFFF0000U) | (uint32_t)rem_req;
    m68k_set_reg(M68K_REG_A3, dst_addr);
    m68k_set_reg(M68K_REG_D3, new_d3);
    m68k_set_reg(M68K_REG_D1, (uint32_t)g_rx_remain);

    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    if (rem_req == 0U) {
        sr |= 0x0004U; /* Set Z flag */
    } else {
        sr &= ~0x0004U; /* Clear Z flag */
    }
    m68k_set_reg(M68K_REG_SR, sr);
}

static void ether_deliver_frame(const uint8_t *frame, uint16_t len) {
    if (len < 14U || !ether_dest_matches(frame)) {
        return;
    }

    uint16_t raw_type = (uint16_t)(((uint16_t)frame[12] << 8) | (uint16_t)frame[13]);
    uint16_t proto    = (raw_type >= 0x0600U) ? raw_type : 0x0000U; /* IEEE 802.3 -> 0x0000 */

    /* Find matching registered protocol handler */
    const ether_proto_t *match = NULL;
    for (uint32_t i = 0; i < ETHER_MAX_PROTO; i++) {
        if (g_protos[i].in_use && g_protos[i].proto_type == proto) {
            match = &g_protos[i];
            break;
        }
    }
    if (!match) {
        return;
    }

    kprintf("  [ETHER-RX] len=%u proto=0x%04X handler=0x%08X\n",
            (uint32_t)len, (uint32_t)proto, match->handler_addr);

    if (match->handler_addr >= 0x400U && match->handler_addr < MAC_RAM_SIZE) {
        /* Copy frame into Mac PV_ETHER_RX_BUF and invoke 68k Protocol Handler trampoline */
        for (uint16_t i = 0; i < len; i++) {
            mac_mem_write8(PV_ETHER_RX_BUF + i, frame[i]);
        }
        g_rx_proto     = proto;
        g_rx_len       = len;
        g_rx_cursor    = 14U;
        g_rx_remain    = (uint16_t)(len - 14U);
        g_rx_ph_target = match->handler_addr;

        time_mgr_call_68k(ROM_ETHER_PH_TRAMP, 0U, 0U, 0U);
        return;
    }

    /* Default handler (handler_addr == 0): fulfill a queued ENetRead parameter block */
    for (uint32_t i = 0; i < ETHER_MAX_READ_PBS; i++) {
        if (g_read_pbs[i].in_use && g_read_pbs[i].proto_type == proto) {
            uint32_t pb = g_read_pbs[i].pb_addr;
            g_read_pbs[i].in_use = false;

            uint32_t buf_ptr  = mac_mem_read32(pb + 0x1EU);
            uint16_t buf_size = mac_mem_read16(pb + 0x22U);
            uint16_t copy_len = (len <= buf_size) ? len : buf_size;
            if (buf_ptr >= 0x400U && buf_ptr + copy_len <= MAC_RAM_SIZE) {
                for (uint16_t b = 0; b < copy_len; b++) {
                    mac_mem_write8(buf_ptr + b, frame[b]);
                }
            }
            mac_mem_write16(pb + 0x24U, copy_len); /* eDataSize */
            mac_mem_write16(pb + 16U,   0U);       /* ioResult = noErr */
            break;
        }
    }
}

void ether_driver_poll(void) {
    if (!rtl8139_is_present() || !g_ether_open) {
        return;
    }
    /* Drain up to 8 packets per 60.15 Hz VBL tick */
    for (uint32_t i = 0; i < 8U; i++) {
        int len = rtl8139_poll_rx(g_rx_frame, ETHER_MAX_FRAME);
        if (len <= 0) {
            break;
        }
        ether_deliver_frame(g_rx_frame, (uint16_t)len);
    }
}
