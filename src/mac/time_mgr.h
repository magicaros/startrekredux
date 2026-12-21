#ifndef STAR_TREK_MAC_TIME_MGR_H
#define STAR_TREK_MAC_TIME_MGR_H

#include <stdint.h>

void time_mgr_init(void);

/* Mac OS Time Manager traps (A0 = TMTask*, D0 = count for PrimeTime) */
void time_mgr_ins_time(uint32_t tm_task_addr, bool extended);
void time_mgr_rmv_time(uint32_t tm_task_addr);
void time_mgr_prime_time(uint32_t tm_task_addr, int32_t count);

/* Called on each 60.15 Hz VBL tick (~16625 us) to decrement active TMTasks & fire callbacks */
void time_mgr_tick_vbl(void);

/* Walk Mac OS VBLQueue (0x0160), Slot VBL tasks, and DTQueue (0x0D92) on each 60.15 Hz tick */
void time_mgr_service_vbl_queue(void);
void time_mgr_note_vinstall(uint32_t task_addr);
void time_mgr_note_vremove(uint32_t task_addr);

uint32_t time_mgr_get_fired_count(void);

/* Invoke genuine Mac OS _PostEvent (0xA02F) via immutable ROM trampoline */
void time_mgr_post_event(uint16_t event_what, uint32_t event_msg);

/* Invoke a 68k routine from top-level host context (outside m68k_execute) */
void time_mgr_call_68k(uint32_t proc_addr, uint32_t d0_val, uint32_t a0_val, uint32_t a1_val);

#endif /* STAR_TREK_MAC_TIME_MGR_H */
