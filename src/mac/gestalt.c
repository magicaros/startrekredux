#include "mac/gestalt.h"

#include <stdint.h>

#include "drivers/rtl8139.h"
#include "drivers/serial.h"
#include "mac/memory.h"

#define FOURCC(a, b, c, d) \
    (((uint32_t)(uint8_t)(a) << 24) | ((uint32_t)(uint8_t)(b) << 16) | \
     ((uint32_t)(uint8_t)(c) << 8)  |  (uint32_t)(uint8_t)(d))

/* Gestalt error codes */
#define GESTALT_UNDEF_SELECTOR (-5551)

int16_t gestalt_dispatch(uint32_t selector, uint32_t *response_out) {
    uint32_t resp = 0;

    switch (selector) {
        case FOURCC('m','a','c','h'): /* gestaltMachineType: Quadra 650 (36) */
            resp = 36U;
            break;
        case FOURCC('p','r','o','c'): /* gestaltProcessorType: 68040 (5) */
            resp = 5U;
            break;
        case FOURCC('f','p','u',' '): /* gestaltFPUType: 68040 built-in FPU (4) */
            resp = 4U;
            break;
        case FOURCC('m','m','u',' '): /* gestaltMMUType: 68040 MMU (4) */
            resp = 4U;
            break;
        case FOURCC('r','a','m',' '): /* gestaltPhysicalRAMSize: 64 MB */
        case FOURCC('l','r','a','m'): /* gestaltLogicalRAMSize: 64 MB */
            resp = MAC_RAM_SIZE;
            break;
        case FOURCC('p','g','s','z'): /* gestaltLogicalPageSize: 4 KB */
            resp = 4096U;
            break;
        case FOURCC('r','o','m',' '): /* gestaltROMSize: 1 MB */
            resp = MAC_ROM_SIZE;
            break;
        case FOURCC('r','o','m','v'): /* gestaltROMVersion: 0x067C */
            resp = 0x067CU;
            break;
        case FOURCC('s','y','s','v'): /* gestaltSystemVersion: Mac OS 8.1 */
            resp = 0x0810U;
            break;
        case FOURCC('v','m',' ',' '): /* gestaltVMAttr: VM disabled/not present */
            resp = 0x00000000U;
            break;
        case FOURCC('a','d','d','r'): /* gestaltAddressingModeAttr: 32-bit clean */
            resp = 0x00000007U;
            break;
        case FOURCC('q','d',' ',' '): /* gestaltQuickdrawVersion: 32-Bit Color QD 1.3 */
            resp = 0x0230U;
            break;
        case FOURCC('q','d','r','w'): /* gestaltQuickdrawFeatures: Color + 32-bit */
            resp = 0x0000000FU;
            break;
        case FOURCC('t','m','g','r'): /* gestaltTimeMgrVersion: Extended TM (3) */
            resp = 3U;
            break;
        case FOURCC('s','n','d',' '): /* gestaltSoundAttr: Stereo + 16-bit + Sound Mgr */
            resp = 0x00000023U;
            break;
        case FOURCC('p','m','g','r'): /* gestaltPowerMgrAttr: Desktop Mac (no battery) */
            resp = 0x00000000U;
            break;
        case FOURCC('o','s',' ',' '): /* gestaltOSAttr */
            resp = 0x0000001FU;
            break;
        case FOURCC('f','s',' ',' '): /* gestaltFSAttr: Full HFS + FSSpec */
            resp = 0x00000007U;
            break;
        case FOURCC('h','d','w','g'): /* gestaltHardwareAttr: VIA1 + VIA2 */
            resp = 0x00000018U;
            break;
        case FOURCC('k','b','d',' '): /* gestaltKeyboardType: Apple Extended ADB (5) */
            resp = 5U;
            break;
        case FOURCC('a','t','l','k'): /* gestaltAppleTalkVersion */
            if (rtl8139_is_present()) {
                return GESTALT_UNDEF_SELECTOR; /* Let Open Transport provide real version */
            }
            resp = 0U;
            break;
        default:
            if (response_out) {
                *response_out = 0U;
            }
            return GESTALT_UNDEF_SELECTOR;
    }

    if (response_out) {
        *response_out = resp;
    }
    return 0; /* noErr */
}

int16_t pmgr_dispatch(uint16_t trap_word, uint32_t a0_param) {
    (void)trap_word;
    (void)a0_param;
    /* Desktop Quadra 650: Power Manager operations succeed immediately (no battery) */
    return 0;
}
