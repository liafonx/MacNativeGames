/* host_yield(): give the CPU to a waiting thread of the same or a higher priority, else come straight back.
   macOS's sched_yield (swtch_pri) does more: as soon as anything else wants a CPU, work of a lower priority too, it drops the
   caller to the lowest priority until it runs again, for up to 10 ms. The game's workers yield after every small job (Tears of
   the Kingdom NS2, main+0x28b520: lists of 40), and the replay thread yields for its helpers, so a frame could wait whole
   10 ms spans whenever something else ran on the Mac. 5 threads with jobs of 20 us beside 10 busy utility threads on an
   M1 Pro: 1,500 jobs a second with sched_yield (3.3 ms a yield), 205,000 with this (3.3 us). Horizon's yields (0 and -1)
   pass the core to the same or a higher priority only. nxnative found the same on Ocarina of Time (2d0487121).
   One Mach trap, so a signal handler may call it. TOTK_YIELD_PRI=0 yields with sched_yield, to compare. */
#pragma once
#include <mach/mach.h>
#include <sched.h>
#include <stdlib.h>
static int host_yield_plain;
__attribute__((constructor)) static void host_yield_init(void) { const char *e = getenv("TOTK_YIELD_PRI"); host_yield_plain = e && *e == '0'; }
static inline void host_yield(void) {
    if (host_yield_plain) sched_yield();
    else thread_switch(MACH_PORT_NULL, SWITCH_OPTION_NONE, 0);
}
