/* TOTK 1.4.3 on the Mac (Switch 1 and Switch 2 Edition): the fps-drop recorder. On by default; TOTK_DROP_REC=0 turns it off.

   hle_nvn.c hands over each frame (dm_drop_frame) and its GPU time 8 frames later (dm_drop_gpu); the frame thread only
   copies a record into a ring. A utility-QoS thread wakes each second: it sorts the frames into wall seconds, reads the
   process and system counters, judges each finished second with drop_detect.h and, per drop, writes a [掉帧] log line at
   its start and end and rows to the file TOTK_DROP_TSV names (the launcher sets <logs>/totk-drops.tsv; unset = no file).
   The file also gets a session row and a memory row every 300 s (NS2 Edition: also a heap row, below). TOTK_DROP_DEBUG=1 logs every second;
   TOTK_DROP_DRAWS_MIN sets the draws per frame of an eligible second (default 1000: the world draws 4,200-4,400 on
   the heavy test save, the inventory about 525, loading screens under 300).
   games/totk/scripts/drops_report.py reads the file; its test fixture tests/drops_report_fixture.tsv shows every row kind. */
#include <TargetConditionals.h>
#if (defined(TOTK_GAME_V143) || defined(GAME_TOTK2)) && TARGET_OS_OSX
#include "drop_detect.h"
#include "heap_fill.h"
#include "../third_party/d2r_gfx/gfx/nvn/drop_hooks.h"
#include "../third_party/d2r_gfx/gfx/nvn/totk_sysload.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <malloc/malloc.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

int dm_thermal_now(void);                                /* frontend.m (-1 = not known) */
int dm_lowpower_now(void) __attribute__((weak));         /* frontend.m */
int dm_window_active(void) __attribute__((weak));        /* frontend.m: -1 = not known */
uint64_t dm_mtl_l3_sample(uint32_t tick);                /* nvn_mtl.m: Metal allocated bytes */
void mtl_copy_totals(uint64_t *copies, uint64_t *idle);  /* nvn_mtl.m: texture copies, last report */
void mtl_board_view(int *out_w, int *out_h, int *scene_w, int *scene_h, int *metalfx);

enum { FR_N = 4096, GR_N = 1024, SEC_N = 600, OPEN_N = 8, OPEN_DRAWS = 512, RECENT_N = 1024, HB = 119, SNAP_N = 32,
       NAME_N = 32, PT_N = 4096, PIDS_N = 8192, FINAL_LAG = 3, MEM_ROW_S = 300 };
#define MBF (1024.0 * 1024.0)

/* ---- frame thread side ---- */
typedef struct { dm_drop_frame_rec r; uint64_t ns; } frame_ent;
typedef struct { uint64_t frame; double ms; } gpu_ent;
static frame_ent g_fr[FR_N];
static gpu_ent g_gr[GR_N];
/* One writer per ring (presents run one at a time) and one reader (the recorder thread); a full ring drops the new
   record (frame or GPU, counted in `lost`) instead of waiting. */
static _Atomic uint64_t g_fr_head, g_fr_tail, g_gr_head, g_gr_tail, g_lost;
static _Atomic int g_on = -1;
static uint64_t g_t0;   /* CLOCK_UPTIME_RAW ns of second 0 */

static void *rec_main(void *arg);
static void rec_start(void) {
    g_t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &a, rec_main, NULL)) { fprintf(stderr, "[掉帧] recorder thread failed to start\n"); atomic_store(&g_on, 0); }
    pthread_attr_destroy(&a);
}

int dm_drop_active(void) {   /* hle_nvn.c builds the frame record only when this is 1 */
    int on = atomic_load_explicit(&g_on, memory_order_relaxed);
    if (on < 0) { const char *e = getenv("TOTK_DROP_REC"); on = !(e && !strcmp(e, "0")); atomic_store(&g_on, on); }
    return on;
}

void dm_drop_frame(const dm_drop_frame_rec *r) {
    if (dm_drop_active() != 1) return;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, rec_start);
    uint64_t h = atomic_load_explicit(&g_fr_head, memory_order_relaxed);
    if (h - atomic_load_explicit(&g_fr_tail, memory_order_acquire) >= FR_N) { atomic_fetch_add_explicit(&g_lost, 1, memory_order_relaxed); return; }
    g_fr[h % FR_N] = (frame_ent){*r, clock_gettime_nsec_np(CLOCK_UPTIME_RAW)};
    atomic_store_explicit(&g_fr_head, h + 1, memory_order_release);
}

void dm_drop_gpu(uint64_t frame, double gpu_ms) {
    if (atomic_load_explicit(&g_on, memory_order_relaxed) != 1) return;
    uint64_t h = atomic_load_explicit(&g_gr_head, memory_order_relaxed);
    if (h - atomic_load_explicit(&g_gr_tail, memory_order_acquire) >= GR_N) { atomic_fetch_add_explicit(&g_lost, 1, memory_order_relaxed); return; }
    g_gr[h % GR_N] = (gpu_ent){frame, gpu_ms};
    atomic_store_explicit(&g_gr_head, h + 1, memory_order_release);
}

/* ---- recorder thread ---- */
typedef struct {
    int64_t idx; int final, sampled; time_t wall;
    int n, hitches, gpu_n, work_n, iv_max, iv2_n, ticks_max, held_n;
    uint16_t hist[HB];
    unsigned up_n, reup_n, pso_n;
    double ft_sum, ft_max, gpu_sum, sub_sum, draws_med, up_mb, up_ms, make_ms, work_sum, work_max;
    /* counters sampled while this second was the current one (NAN / -1 = not known) */
    double fp_mb, comp_mb, gfx_mb, mtl_mb, malloc_mb, faults_s, pageins_s, gdecomp_s, gswapin_s, game_cores, other_cores,
           swap_mb, sys_comp_s, sys_decomp_s, sys_swapin_s, p_mean, e_mean;
    int pressure, sl_ok, gpu_pct, gpu_sys, p_max, thr_pct, thr_sys, scene_w, scene_h, thermal, lowpower, power_ac, active;
    char thr[32];
    int elig, low;
} sec_t;

static sec_t g_sec[SEC_N];
static struct { int64_t idx; int n; unsigned d[OPEN_DRAWS]; } g_open[OPEN_N];   /* draws per frame of the open seconds */
static struct { uint64_t frame; int64_t idx; } g_recent[RECENT_N];              /* frame -> second, for the GPU times */
static frame_ent g_tf[FR_N];
static gpu_ent g_tg[GR_N];
static dd_state g_dd;
static int64_t g_next_final;
static double g_target = 60, g_draws_min = 1000, g_tgame0 = NAN, g_tb = 1;
static int g_debug, g_assume_focus, g_ncpu = 1;
static FILE *g_tsv;
static uint64_t g_late;

static sec_t *sec_at(int64_t idx) {   /* the second's slot, cleared on first use */
    sec_t *s = &g_sec[idx % SEC_N];
    if (s->idx != idx) {
        memset(s, 0, sizeof *s); s->idx = idx;
        s->fp_mb = s->comp_mb = s->gfx_mb = s->mtl_mb = s->malloc_mb = s->faults_s = s->pageins_s = s->gdecomp_s = s->gswapin_s = NAN;
        s->game_cores = s->other_cores = s->swap_mb = s->sys_comp_s = s->sys_decomp_s = s->sys_swapin_s = s->p_mean = s->e_mean = NAN;
        s->pressure = s->gpu_pct = s->gpu_sys = s->p_max = s->thr_pct = s->thr_sys = s->thermal = s->lowpower = s->power_ac = s->active = -1;
    }
    return s;
}
static const sec_t *sec_get(int64_t idx) { const sec_t *s = &g_sec[(idx % SEC_N + SEC_N) % SEC_N]; return idx >= 0 && s->idx == idx ? s : NULL; }

static int hbin(double ms) { if (!(ms >= 0)) return 0; if (ms < 100) return (int)ms; if (ms < 1000) return 100 + (int)((ms - 100) / 50); return HB - 1; }
static double hval(int b) { return b < 100 ? b + 0.5 : b < HB - 1 ? 100 + (b - 100) * 50 + 25 : 1000; }
static int ucmp(const void *a, const void *b) { unsigned x = *(const unsigned *)a, y = *(const unsigned *)b; return (x > y) - (x < y); }

static void drain(void) {
    size_t nf = 0, ng = 0;
    /* GPU head first: a GPU record is written 8 presents after its frame's record, so each GPU record read here
       belongs to a frame that this drain or an earlier one read. */
    uint64_t hg = atomic_load_explicit(&g_gr_head, memory_order_acquire);
    uint64_t h = atomic_load_explicit(&g_fr_head, memory_order_acquire), t = atomic_load_explicit(&g_fr_tail, memory_order_relaxed);
    for (; t < h; t++) g_tf[nf++] = g_fr[t % FR_N];
    atomic_store_explicit(&g_fr_tail, t, memory_order_release);
    h = hg; t = atomic_load_explicit(&g_gr_tail, memory_order_relaxed);
    for (; t < h; t++) g_tg[ng++] = g_gr[t % GR_N];
    atomic_store_explicit(&g_gr_tail, t, memory_order_release);
    for (size_t i = 0; i < nf; i++) {
        const frame_ent *e = &g_tf[i]; const dm_drop_frame_rec *r = &e->r;
        if (e->ns < g_t0) continue;
        int64_t idx = (int64_t)((e->ns - g_t0) / 1000000000ull);
        if (idx < g_next_final) { g_late++; continue; }
        if (isnan(g_tgame0)) g_tgame0 = r->t_s - (double)(e->ns - g_t0) / 1e9;
        sec_t *s = sec_at(idx);
        s->n++; s->hist[hbin(r->frame_ms)]++; s->ft_sum += r->frame_ms;
        if (r->frame_ms > s->ft_max) s->ft_max = r->frame_ms;
        if (r->frame_ms >= 100) s->hitches++;
        s->sub_sum += r->sub_ms; s->up_mb += r->up_mb; s->up_ms += r->up_ms; s->make_ms += r->make_ms;
        s->up_n += r->up_n; s->reup_n += r->reup_n; s->pso_n += r->pso_n;
        if (r->work_ms >= 0) { s->work_sum += r->work_ms; s->work_n++; if (r->work_ms > s->work_max) s->work_max = r->work_ms; }
        if (r->game_iv > s->iv_max) s->iv_max = r->game_iv;
        if (r->game_iv >= 2) s->iv2_n++;
        if (r->ticks > s->ticks_max) s->ticks_max = r->ticks;
        if (r->hold > 0 && r->hold < g_target - 1) s->held_n++;
        int o = (int)(idx % OPEN_N);
        if (g_open[o].idx != idx) { g_open[o].idx = idx; g_open[o].n = 0; }
        if (g_open[o].n < OPEN_DRAWS) g_open[o].d[g_open[o].n++] = r->draws;
        g_recent[r->frame % RECENT_N].frame = r->frame; g_recent[r->frame % RECENT_N].idx = idx;
    }
    for (size_t i = 0; i < ng; i++) {
        unsigned k = (unsigned)(g_tg[i].frame % RECENT_N);
        if (g_recent[k].frame != g_tg[i].frame) continue;
        sec_t *s = &g_sec[g_recent[k].idx % SEC_N];
        if (s->idx == g_recent[k].idx && !s->final) { s->gpu_sum += g_tg[i].ms; s->gpu_n++; }
    }
}

/* ---- counters ---- */
static struct { int ok, cl_ok; uint64_t ns, faults, pageins, gdecomp, gswapin, cpu_ns, comp, decomp, swapin; natural_t ticks[CPU_STATE_MAX]; } g_prev;
static host_t g_host;
static double g_malloc_mb = NAN;
static int g_power_ac = -1;
static uint64_t g_slow_ns;

static uint64_t self_cpu_ns(void) {
    struct rusage ru; if (getrusage(RUSAGE_SELF, &ru)) return 0;
    return ((uint64_t)ru.ru_utime.tv_sec + (uint64_t)ru.ru_stime.tv_sec) * 1000000000ull + ((uint64_t)ru.ru_utime.tv_usec + (uint64_t)ru.ru_stime.tv_usec) * 1000ull;
}
static int power_ac(void) {
    CFTypeRef blob = IOPSCopyPowerSourcesInfo(); if (!blob) return -1;
    CFStringRef t = IOPSGetProvidingPowerSourceType(blob);
    int ac = t ? CFStringCompare(t, CFSTR(kIOPMACPowerKey), 0) == kCFCompareEqualTo : -1;
    CFRelease(blob); return ac;
}

/* Counters read just after second `sec` ended: their rates cover that second (0.1 s into the next one). */
static void sample(int64_t sec, uint64_t now) {
    static sec_t before_start;
    sec_t *s = sec >= 0 ? sec_at(sec) : &before_start;
    s->sampled = 1;
    { struct timespec rt; clock_gettime(CLOCK_REALTIME, &rt);   /* wall time of the second's start */
      uint64_t start = sec >= 0 ? g_t0 + (uint64_t)sec * 1000000000ull : now;
      s->wall = (time_t)floor((double)rt.tv_sec + rt.tv_nsec / 1e9 - (double)(now - start) / 1e9); }
    double dt = g_prev.ok ? (double)(now - g_prev.ns) / 1e9 : 0;
    task_vm_info_data_t vi; mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    uint64_t gdecomp = 0, gswapin = 0; int vm_ok = 0;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &c) == KERN_SUCCESS) {
        s->fp_mb = (double)vi.phys_footprint / MBF; s->comp_mb = (double)vi.compressed / MBF;
        if (c >= TASK_VM_INFO_REV3_COUNT) s->gfx_mb = (double)vi.ledger_tag_graphics_footprint / MBF;
        if (c >= TASK_VM_INFO_REV6_COUNT) { gdecomp = (uint32_t)vi.decompressions; gswapin = (uint64_t)vi.ledger_swapins; vm_ok = 1; }
    }
    task_events_info_data_t ev; mach_msg_type_number_t ce = TASK_EVENTS_INFO_COUNT;
    int ev_ok = task_info(mach_task_self(), TASK_EVENTS_INFO, (task_info_t)&ev, &ce) == KERN_SUCCESS;
    uint64_t cpu = self_cpu_ns();
    host_cpu_load_info_data_t cl; mach_msg_type_number_t cc = HOST_CPU_LOAD_INFO_COUNT;
    int cl_ok = host_statistics(g_host, HOST_CPU_LOAD_INFO, (host_info_t)&cl, &cc) == KERN_SUCCESS;
    vm_statistics64_data_t vs; mach_msg_type_number_t cv = HOST_VM_INFO64_COUNT;
    int vs_ok = host_statistics64(g_host, HOST_VM_INFO64, (host_info64_t)&vs, &cv) == KERN_SUCCESS;
    double pg = (double)vm_page_size / MBF;
    if (g_prev.ok && dt > 0.2) {
        if (ev_ok) { s->faults_s = (uint32_t)((uint32_t)ev.faults - (uint32_t)g_prev.faults) / dt; s->pageins_s = (uint32_t)((uint32_t)ev.pageins - (uint32_t)g_prev.pageins) / dt; }
        if (vm_ok) { s->gdecomp_s = (uint32_t)(gdecomp - g_prev.gdecomp) * pg / dt; s->gswapin_s = gswapin >= g_prev.gswapin ? (double)(gswapin - g_prev.gswapin) / MBF / dt : NAN; }
        if (cpu >= g_prev.cpu_ns) s->game_cores = (double)(cpu - g_prev.cpu_ns) / 1e9 / dt;
        if (cl_ok && g_prev.cl_ok) {   /* 32-bit tick counters: modular deltas */
            uint64_t d[CPU_STATE_MAX], tot = 0;
            for (int i = 0; i < CPU_STATE_MAX; i++) { d[i] = (uint32_t)(cl.cpu_ticks[i] - g_prev.ticks[i]); tot += d[i]; }
            double host = tot ? (double)(d[CPU_STATE_USER] + d[CPU_STATE_SYSTEM] + d[CPU_STATE_NICE]) / (double)tot * g_ncpu : NAN;
            if (!isnan(s->game_cores) && !isnan(host)) s->other_cores = host > s->game_cores ? host - s->game_cores : 0;
        }
        if (vs_ok) { s->sys_comp_s = (double)(vs.compressions - g_prev.comp) * pg / dt; s->sys_decomp_s = (double)(vs.decompressions - g_prev.decomp) * pg / dt; s->sys_swapin_s = (double)(vs.swapins - g_prev.swapin) * pg / dt; }
    }
    g_prev.ok = 1; g_prev.ns = now; g_prev.cpu_ns = cpu;
    if (ev_ok) { g_prev.faults = (uint32_t)ev.faults; g_prev.pageins = (uint32_t)ev.pageins; }
    if (vm_ok) { g_prev.gdecomp = gdecomp; g_prev.gswapin = gswapin; }
    if (cl_ok) { memcpy(g_prev.ticks, cl.cpu_ticks, sizeof g_prev.ticks); g_prev.cl_ok = 1; }
    if (vs_ok) { g_prev.comp = vs.compressions; g_prev.decomp = vs.decompressions; g_prev.swapin = vs.swapins; }
    int lvl = 0; size_t sz = sizeof lvl;
    if (!sysctlbyname("kern.memorystatus_vm_pressure_level", &lvl, &sz, NULL, 0)) s->pressure = lvl;
    struct xsw_usage xs; sz = sizeof xs;
    if (!sysctlbyname("vm.swapusage", &xs, &sz, NULL, 0)) s->swap_mb = (double)xs.xsu_used / MBF;
    s->mtl_mb = (double)dm_mtl_l3_sample(0) / MBF;
    sysload_info sl;
    if (sysload_get(&sl)) {
        s->sl_ok = 1; s->gpu_pct = sl.gpu_game; s->gpu_sys = sl.gpu_sys; s->thr_pct = sl.thread_max; s->thr_sys = sl.thread_sys;
        snprintf(s->thr, sizeof s->thr, "%s", sl.thread_name);
        double ps = 0, es = 0; int pm = -1;
        for (int i = 0; i < sl.np; i++) { ps += sl.p[i]; if (sl.p[i] > pm) pm = sl.p[i]; }
        for (int i = 0; i < sl.ne; i++) es += sl.e[i];
        s->p_max = pm; s->p_mean = sl.np ? ps / sl.np : NAN; s->e_mean = sl.ne ? es / sl.ne : NAN;
    }
    int ow, oh, sw, sh, mfx; mtl_board_view(&ow, &oh, &sw, &sh, &mfx); s->scene_w = sw; s->scene_h = sh;
    s->thermal = dm_thermal_now();
    s->lowpower = dm_lowpower_now ? dm_lowpower_now() : -1;
    s->active = g_assume_focus ? 1 : dm_window_active ? dm_window_active() : -1;
    if (!g_slow_ns || now - g_slow_ns >= 10000000000ull) {   /* every 10 s: malloc totals take the zone locks */
        g_slow_ns = now; malloc_statistics_t ms; malloc_zone_statistics(NULL, &ms); g_malloc_mb = (double)ms.size_in_use / MBF; g_power_ac = power_ac();
    }
    s->malloc_mb = g_malloc_mb; s->power_ac = g_power_ac;
}

/* ---- other processes: CPU by name between snapshots (every 10 s, every 2 s in a drop) ---- */
typedef struct { pid_t pid; uint64_t start, cpu; char name[32]; } pt_ent;
typedef struct { uint64_t from, to; int n; char name[NAME_N][32]; double cpu_ns[NAME_N]; } snap_t;
static pt_ent g_pt[PT_N], g_pt2[PT_N];
static int g_npt;
static pid_t g_pids[PIDS_N];
static snap_t g_snap[SNAP_N];
static int g_nsnap;
static uint64_t g_snap_ns;

static int pt_find(pid_t pid) { for (int i = 0; i < g_npt; i++) if (g_pt[i].pid == pid) return i; return -1; }
static void name_add(char (*names)[32], double *cpu, int *n, const char *name, double v) {
    for (int i = 0; i < *n; i++) if (!strcmp(names[i], name)) { cpu[i] += v; return; }
    if (*n < NAME_N) { snprintf(names[*n], 32, "%s", name); cpu[(*n)++] = v; return; }
    int lo = 0; for (int i = 1; i < *n; i++) if (cpu[i] < cpu[lo]) lo = i;   /* full: the new name replaces the smallest */
    if (v > cpu[lo]) { snprintf(names[lo], 32, "%s", name); cpu[lo] = v; }
}

typedef struct { char name[NAME_N][32]; double cpu_ns[NAME_N]; int n; uint64_t covered_ns; } top_acc;
static top_acc g_top;

static void top_add(const snap_t *sn, uint64_t from_ns, uint64_t to_ns) {   /* the part of a snapshot inside [from_ns, to_ns) */
    uint64_t a = sn->from > from_ns ? sn->from : from_ns, b = sn->to < to_ns ? sn->to : to_ns;
    if (b <= a || sn->to <= sn->from) return;
    double f = (double)(b - a) / (double)(sn->to - sn->from);
    for (int j = 0; j < sn->n; j++) name_add(g_top.name, g_top.cpu_ns, &g_top.n, sn->name[j], sn->cpu_ns[j] * f);
    g_top.covered_ns += b - a;
}
static uint64_t sec_ns(int64_t idx) { return g_t0 + (uint64_t)idx * 1000000000ull; }

static void procs_tick(uint64_t now) {
    uint64_t period = (g_dd.in_drop ? 2 : 10) * 1000000000ull;
    if (g_snap_ns && now - g_snap_ns < period) return;
    int bytes = proc_listallpids(g_pids, (int)sizeof g_pids); if (bytes <= 0) return;
    int np = bytes < PIDS_N ? bytes : PIDS_N, n2 = 0; pid_t self = getpid();
    snap_t sn = {.from = g_snap_ns, .to = now};
    for (int i = 0; i < np && n2 < PT_N; i++) {
        pid_t pid = g_pids[i]; if (pid <= 0 || pid == self) continue;
        struct rusage_info_v2 ri; if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&ri)) continue;
        uint64_t cpu = (uint64_t)((double)(ri.ri_user_time + ri.ri_system_time) * g_tb);
        pt_ent *e = &g_pt2[n2++]; int k = pt_find(pid);
        if (k >= 0 && g_pt[k].start == ri.ri_proc_start_abstime) {
            *e = g_pt[k];
            if (g_snap_ns && cpu > e->cpu) name_add(sn.name, sn.cpu_ns, &sn.n, e->name, (double)(cpu - e->cpu));
        } else {
            e->pid = pid; e->start = ri.ri_proc_start_abstime; e->name[0] = 0;
            proc_name(pid, e->name, sizeof e->name);
            if (!e->name[0]) snprintf(e->name, sizeof e->name, "pid %d", pid);
            for (char *p = e->name; *p; p++) if (*p == ',' || *p == ':' || *p == '\t' || *p == '=') *p = ' ';
        }
        e->cpu = cpu;
    }
    memcpy(g_pt, g_pt2, (size_t)n2 * sizeof *g_pt); g_npt = n2;
    if (g_snap_ns) {
        g_snap[g_nsnap++ % SNAP_N] = sn;
    }
    g_snap_ns = now;
}

/* Process CPU inside the drop: adds the parts of the stored snapshots between g_top_to and the end of second `last`,
   up to the newest snapshot's end; a later call adds the rest. Each part is added once. */
static uint64_t g_top_to;
static void top_upto(int64_t last) {
    int n = g_nsnap < SNAP_N ? g_nsnap : SNAP_N; if (!n) return;
    uint64_t to = sec_ns(last + 1), newest = g_snap[(g_nsnap - 1) % SNAP_N].to;
    if (to > newest) to = newest;
    if (to <= g_top_to) return;
    for (int i = 0; i < n; i++) top_add(&g_snap[(g_nsnap - 1 - i) % SNAP_N], g_top_to, to);
    g_top_to = to;
}

/* ---- rows ---- */
typedef struct { char s[8192]; size_t n; } row_t;
static void r_init(row_t *r, const char *kind) { r->n = 0; r->s[0] = 0; snprintf(r->s, sizeof r->s, "%s", kind); r->n = strlen(r->s); }
static void r_put(row_t *r, const char *k, const char *v) {
    if (r->n + strlen(k) + 4 >= sizeof r->s) return;
    r->n += (size_t)snprintf(r->s + r->n, sizeof r->s - r->n, "\t%s=", k);
    if (!v || !*v) v = "-";
    for (; *v && r->n < sizeof r->s - 1; v++) r->s[r->n++] = *v == '\t' || *v == '\n' || *v == '\r' ? ' ' : *v;
    r->s[r->n] = 0;
}
static void r_num(row_t *r, const char *k, double v, int dec) { char b[64] = ""; if (isfinite(v)) snprintf(b, sizeof b, "%.*f", dec, v); r_put(r, k, b); }
static void r_int(row_t *r, const char *k, long v) { char b[32] = ""; if (v >= 0) snprintf(b, sizeof b, "%ld", v); r_put(r, k, b); }
static void r_wall(row_t *r, time_t t) { char b[40] = ""; struct tm tm; if (t > 0 && localtime_r(&t, &tm)) strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%S%z", &tm); r_put(r, "wall", b); }
static void r_out(const row_t *r) { if (g_tsv) { fputs(r->s, g_tsv); fputc('\n', g_tsv); fflush(g_tsv); } }

static double game_t(int64_t idx) { return isnan(g_tgame0) ? NAN : g_tgame0 + (double)idx; }
static time_t wall_of(int64_t idx) {
    const sec_t *s = sec_get(idx); if (s && s->sampled) return s->wall;
    return 0;
}

/* ---- drops ---- */
typedef struct {
    int id; int64_t first, last; double base; time_t wall0;
    int nsec, stall_s, elig_s, active_s, active_n, frames, hitches, gpu_n, work_n, draws_n, iv_max, iv2_n, ticks_max;
    uint32_t hist[HB];
    unsigned up_n, reup_n, pso_n;
    double ft_sum, ft_max, gpu_sum, sub_sum, draws_sum, up_mb, up_ms, make_ms, work_sum, work_max, fps_min, fps_sum;
    int mem_n; double fp0, fp_max, fp1, comp0, comp1, mtl0, mtl1, malloc0, malloc1, gfx0, gfx1;
    int rate_n; double faults, pageins, gdecomp, gswapin;
    double faults_b, pageins_b, gdecomp_b, other_b, game_b, thr_b;
    int sl_n, thr_sys_n, gpu_n2, gpu_sys_n, p_max, cores_n, sys_n, pressure_max, thermal_max, lowpower_any, power_ac, scene_w, scene_h, scene_min_w, scene_min_h;
    double thr_sum, thr_sys_sum, gpu_pct_sum, gpu_sys_sum, p_mean_sum, e_mean_sum, game_cores_sum, other_cores_sum, swap0, swap1, sys_comp, sys_decomp, sys_swapin;
    char thr_names[8][32]; double thr_w[8]; int thr_nn;
} drop_acc;
static drop_acc g_d;
static int g_drop_id;

static void acc_sec(const sec_t *s) {
    drop_acc *a = &g_d;
    a->nsec++;
    if (!s) { a->fps_min = 0; return; }
    if (s->n == 0) a->stall_s++;
    if (s->elig) a->elig_s++;
    if (s->active >= 0) { a->active_n++; a->active_s += s->active > 0; }
    a->frames += s->n; for (int b = 0; b < HB; b++) a->hist[b] += s->hist[b];
    a->ft_sum += s->ft_sum; if (s->ft_max > a->ft_max) a->ft_max = s->ft_max;
    a->hitches += s->hitches; a->gpu_sum += s->gpu_sum; a->gpu_n += s->gpu_n; a->sub_sum += s->sub_sum;
    if (s->n) { a->draws_sum += s->draws_med; a->draws_n++; }
    a->up_mb += s->up_mb; a->up_ms += s->up_ms; a->make_ms += s->make_ms; a->up_n += s->up_n; a->reup_n += s->reup_n; a->pso_n += s->pso_n;
    a->work_sum += s->work_sum; a->work_n += s->work_n; if (s->work_max > a->work_max) a->work_max = s->work_max;
    if (s->iv_max > a->iv_max) a->iv_max = s->iv_max;
    a->iv2_n += s->iv2_n; if (s->ticks_max > a->ticks_max) a->ticks_max = s->ticks_max;
    if (s->n < a->fps_min) a->fps_min = s->n;
    a->fps_sum += s->n;
    if (!isnan(s->fp_mb)) {
        if (!a->mem_n) { a->fp0 = s->fp_mb; a->comp0 = s->comp_mb; a->mtl0 = s->mtl_mb; a->malloc0 = s->malloc_mb; a->gfx0 = s->gfx_mb; a->swap0 = s->swap_mb; }
        a->fp1 = s->fp_mb; a->comp1 = s->comp_mb; a->mtl1 = s->mtl_mb; a->malloc1 = s->malloc_mb; a->gfx1 = s->gfx_mb; a->swap1 = s->swap_mb;
        if (s->fp_mb > a->fp_max) a->fp_max = s->fp_mb;
        a->mem_n++;
    }
    if (!isnan(s->faults_s)) { a->faults += s->faults_s; a->pageins += s->pageins_s; a->gdecomp += isnan(s->gdecomp_s) ? 0 : s->gdecomp_s; a->gswapin += isnan(s->gswapin_s) ? 0 : s->gswapin_s; a->rate_n++; }
    if (s->sl_ok) {
        a->sl_n++; a->thr_sum += s->thr_pct > 0 ? s->thr_pct : 0;
        if (s->thr_sys >= 0) { a->thr_sys_sum += s->thr_sys; a->thr_sys_n++; }
        if (s->gpu_pct >= 0) { a->gpu_pct_sum += s->gpu_pct; a->gpu_n2++; }
        if (s->gpu_sys >= 0) { a->gpu_sys_sum += s->gpu_sys; a->gpu_sys_n++; }
        if (s->p_max > a->p_max) a->p_max = s->p_max;
        a->p_mean_sum += isnan(s->p_mean) ? 0 : s->p_mean; a->e_mean_sum += isnan(s->e_mean) ? 0 : s->e_mean;
        int k = 0; while (k < a->thr_nn && strcmp(a->thr_names[k], s->thr)) k++;
        if (k == a->thr_nn && k < 8) { snprintf(a->thr_names[k], 32, "%s", s->thr); a->thr_w[k] = 0; a->thr_nn++; }
        if (k < 8) a->thr_w[k] += s->thr_pct > 0 ? s->thr_pct : 0;
    }
    if (!isnan(s->game_cores)) { a->game_cores_sum += s->game_cores; a->other_cores_sum += isnan(s->other_cores) ? 0 : s->other_cores; a->cores_n++; }
    if (!isnan(s->sys_comp_s)) { a->sys_comp += s->sys_comp_s; a->sys_decomp += s->sys_decomp_s; a->sys_swapin += s->sys_swapin_s; a->sys_n++; }
    if (s->pressure > a->pressure_max) a->pressure_max = s->pressure;
    if (s->thermal > a->thermal_max) a->thermal_max = s->thermal;
    if (s->lowpower > 0) a->lowpower_any = 1; else if (s->lowpower == 0 && a->lowpower_any < 0) a->lowpower_any = 0;
    if (a->power_ac < 0) a->power_ac = s->power_ac;
    if (s->scene_w > 0) {
        if (!a->scene_w) { a->scene_w = s->scene_w; a->scene_h = s->scene_h; }
        if (!a->scene_min_w || (int64_t)s->scene_w * s->scene_h < (int64_t)a->scene_min_w * a->scene_min_h) { a->scene_min_w = s->scene_w; a->scene_min_h = s->scene_h; }
    }
}

static double hist_pct(const uint32_t *h, int n, double q) {
    if (n <= 0) return NAN;
    double want = q * n, c = 0;
    for (int b = 0; b < HB; b++) { c += h[b]; if (c >= want) return hval(b); }
    return hval(HB - 1);
}

static void drop_begin(int64_t first, int64_t t) {
    memset(&g_d, 0, sizeof g_d); memset(&g_top, 0, sizeof g_top);
    drop_acc *a = &g_d;
    a->id = ++g_drop_id; a->first = first; a->last = t; a->base = g_dd.drop_base; a->wall0 = wall_of(first);
    a->fps_min = 1e9; a->p_max = a->pressure_max = a->thermal_max = a->lowpower_any = a->power_ac = -1;
    for (int64_t i = first; i <= t; i++) acc_sec(sec_get(i));
    double fb = 0, pb = 0, db = 0, ob = 0, gb = 0, tb = 0; int nb = 0, no = 0, ng = 0, nt = 0;
    for (int64_t i = first - 60; i < first; i++) {
        const sec_t *s = sec_get(i); if (!s || isnan(s->faults_s)) continue;
        fb += s->faults_s; pb += s->pageins_s; db += isnan(s->gdecomp_s) ? 0 : s->gdecomp_s; nb++;
        if (!isnan(s->other_cores)) { ob += s->other_cores; no++; }
        if (!isnan(s->game_cores)) { gb += s->game_cores; ng++; }
        if (s->sl_ok && s->thr_pct >= 0) { tb += s->thr_pct; nt++; }
    }
    a->faults_b = nb ? fb / nb : NAN; a->pageins_b = nb ? pb / nb : NAN; a->gdecomp_b = nb ? db / nb : NAN; a->other_b = no ? ob / no : NAN; a->game_b = ng ? gb / ng : NAN; a->thr_b = nt ? tb / nt : NAN;
    g_top_to = sec_ns(first); top_upto(t);
    double fps3 = 0; for (int64_t i = first; i <= t; i++) { const sec_t *s = sec_get(i); fps3 += s ? s->n : 0; }
    fps3 /= (double)(t - first + 1);
    fprintf(stderr, "[掉帧] 开始 #%d：t=%.0f s，%.0f fps（基准 %.0f）\n", a->id, game_t(first), fps3, a->base);
    row_t r; r_init(&r, "drop_start");
    r_int(&r, "id", a->id); r_wall(&r, wall_of(first)); r_num(&r, "t", game_t(first), 0); r_num(&r, "fps_base", a->base, 1); r_num(&r, "fps", fps3, 1);
    r_out(&r);
}

static void drop_end(void) {
    drop_acc *a = &g_d;
    top_upto(a->last);
    double dur = (double)(a->last - a->first + 1);
    double ft50 = hist_pct(a->hist, a->frames, 0.5), ft95 = hist_pct(a->hist, a->frames, 0.95);
    double gpu = a->gpu_n ? a->gpu_sum / a->gpu_n : NAN, work = a->work_n ? a->work_sum / a->work_n : NAN;
    double fpsm = a->nsec ? a->fps_sum / a->nsec : NAN;
    int bt = -1; for (int k = 0; k < a->thr_nn; k++) if (bt < 0 || a->thr_w[k] > a->thr_w[bt]) bt = k;
    const char *thr = bt >= 0 ? a->thr_names[bt] : "";
    double thr_pct = a->sl_n ? a->thr_sum / a->sl_n : NAN, other = a->cores_n ? a->other_cores_sum / a->cores_n : NAN;
    char top[256] = ""; size_t tn = 0;
    for (int pick = 0; pick < 3 && g_top.covered_ns; pick++) {
        int b = -1; for (int i = 0; i < g_top.n; i++) if (g_top.cpu_ns[i] > 0 && (b < 0 || g_top.cpu_ns[i] > g_top.cpu_ns[b])) b = i;
        if (b < 0) break;
        double cores = g_top.cpu_ns[b] / (double)g_top.covered_ns;
        if (cores >= 0.05) tn += (size_t)snprintf(top + tn, sizeof top - tn, "%s%s:%.2f", tn ? "," : "", g_top.name[b], cores);
        g_top.cpu_ns[b] = -g_top.cpu_ns[b];
        if (tn >= sizeof top) break;
    }
    fprintf(stderr, "[掉帧] #%d：t=%.0f s 起 %.0f s，fps %.1f（最低 %.0f，基准 %.0f）；帧 p50 %.1f / p95 %.1f ms；GPU %.1f ms；游戏工作 %.1f ms；最忙线程 %s %.0f%%；其他负载 %.1f 核 %s；footprint %.0f MB；内存压力 %d\n",
            a->id, game_t(a->first), dur, fpsm, a->fps_min, a->base, ft50, ft95, gpu, work, thr[0] ? thr : "-", thr_pct, other, top, a->fp_max, a->pressure_max);
    row_t r; r_init(&r, "drop");
    r_int(&r, "id", a->id); r_wall(&r, a->wall0); r_num(&r, "t", game_t(a->first), 0); r_num(&r, "dur", dur, 0);
    r_int(&r, "stall_s", a->stall_s); r_int(&r, "eligible_s", a->elig_s); r_num(&r, "active_frac", a->active_n ? (double)a->active_s / a->active_n : NAN, 2);
    r_num(&r, "fps_base", a->base, 1); r_num(&r, "fps_min", a->fps_min, 0); r_num(&r, "fps_mean", fpsm, 1); r_int(&r, "frames", a->frames);
    r_num(&r, "ft_p50", ft50, 1); r_num(&r, "ft_p95", ft95, 1); r_num(&r, "ft_max", a->frames ? a->ft_max : NAN, 1); r_int(&r, "hitches", a->hitches);
    r_num(&r, "gpu_ms", gpu, 1); r_int(&r, "gpu_n", a->gpu_n); r_num(&r, "sub_ms", a->frames ? a->sub_sum / a->frames : NAN, 1);
    r_num(&r, "work_ms", work, 1); r_num(&r, "work_max", a->work_n ? a->work_max : NAN, 1);
    r_int(&r, "iv_max", a->iv_max); r_num(&r, "iv2_frac", a->frames ? (double)a->iv2_n / a->frames : NAN, 2); r_int(&r, "ticks_max", a->ticks_max);
    char sc[32] = "", scm[32] = "";
    if (a->scene_w) snprintf(sc, sizeof sc, "%dx%d", a->scene_w, a->scene_h);
    if (a->scene_min_w) snprintf(scm, sizeof scm, "%dx%d", a->scene_min_w, a->scene_min_h);
    r_put(&r, "scene", sc); r_put(&r, "scene_min", scm);
    r_num(&r, "draws", a->draws_n ? a->draws_sum / a->draws_n : NAN, 0);
    r_num(&r, "up_mb", a->up_mb, 1); r_num(&r, "up_ms", a->up_ms, 1); r_int(&r, "up_n", (long)a->up_n); r_int(&r, "reup_n", (long)a->reup_n);
    r_int(&r, "pso_n", (long)a->pso_n); r_num(&r, "make_ms", a->make_ms, 1);
    int m = a->mem_n > 0;
    r_num(&r, "fp0_mb", m ? a->fp0 : NAN, 0); r_num(&r, "fp_max_mb", m ? a->fp_max : NAN, 0); r_num(&r, "fp1_mb", m ? a->fp1 : NAN, 0);
    r_num(&r, "comp0_mb", m ? a->comp0 : NAN, 0); r_num(&r, "comp1_mb", m ? a->comp1 : NAN, 0);
    r_num(&r, "gfx0_mb", m ? a->gfx0 : NAN, 0); r_num(&r, "gfx1_mb", m ? a->gfx1 : NAN, 0);
    r_num(&r, "mtl0_mb", m ? a->mtl0 : NAN, 0); r_num(&r, "mtl1_mb", m ? a->mtl1 : NAN, 0);
    r_num(&r, "malloc0_mb", m ? a->malloc0 : NAN, 0); r_num(&r, "malloc1_mb", m ? a->malloc1 : NAN, 0);
    int rn = a->rate_n;
    r_num(&r, "faults_s", rn ? a->faults / rn : NAN, 0); r_num(&r, "pageins_s", rn ? a->pageins / rn : NAN, 1);
    r_num(&r, "gdecomp_s", rn ? a->gdecomp / rn : NAN, 1); r_num(&r, "gswapin_s", rn ? a->gswapin / rn : NAN, 1);
    r_num(&r, "faults_s_b", a->faults_b, 0); r_num(&r, "pageins_s_b", a->pageins_b, 1); r_num(&r, "gdecomp_s_b", a->gdecomp_b, 1);
    r_put(&r, "thr", thr); r_num(&r, "thr_pct", thr_pct, 0); r_num(&r, "thr_pct_b", a->thr_b, 0); r_num(&r, "thr_sys", a->thr_sys_n ? a->thr_sys_sum / a->thr_sys_n : NAN, 0);
    r_num(&r, "gpu_pct", a->gpu_n2 ? a->gpu_pct_sum / a->gpu_n2 : NAN, 0); r_num(&r, "gpu_sys", a->gpu_sys_n ? a->gpu_sys_sum / a->gpu_sys_n : NAN, 0);
    r_int(&r, "p_max", a->p_max); r_num(&r, "p_mean", a->sl_n ? a->p_mean_sum / a->sl_n : NAN, 0); r_num(&r, "e_mean", a->sl_n ? a->e_mean_sum / a->sl_n : NAN, 0);
    r_num(&r, "game_cores", a->cores_n ? a->game_cores_sum / a->cores_n : NAN, 2); r_num(&r, "game_cores_b", a->game_b, 2); r_num(&r, "other_cores", other, 2); r_num(&r, "other_cores_b", a->other_b, 2);
    r_put(&r, "top", top);
    r_int(&r, "pressure_max", a->pressure_max); r_num(&r, "swap0_mb", m ? a->swap0 : NAN, 0); r_num(&r, "swap1_mb", m ? a->swap1 : NAN, 0);
    r_num(&r, "sys_comp_s", a->sys_n ? a->sys_comp / a->sys_n : NAN, 1); r_num(&r, "sys_decomp_s", a->sys_n ? a->sys_decomp / a->sys_n : NAN, 1);
    r_num(&r, "sys_swapin_s", a->sys_n ? a->sys_swapin / a->sys_n : NAN, 1);
    r_int(&r, "thermal", a->thermal_max); r_int(&r, "lowpower", a->lowpower_any); r_put(&r, "power", a->power_ac < 0 ? "" : a->power_ac ? "ac" : "battery");
    r_out(&r);
}

/* ---- seconds ---- */
static struct { uint64_t frames, secs, last_ns; double rec_cpu; } g_memw;
static uint64_t thread_cpu_ns(void) {
    thread_basic_info_data_t bi; mach_msg_type_number_t c = THREAD_BASIC_INFO_COUNT;
    mach_port_t th = mach_thread_self(); kern_return_t kr = thread_info(th, THREAD_BASIC_INFO, (thread_info_t)&bi, &c);
    mach_port_deallocate(mach_task_self(), th);
    if (kr != KERN_SUCCESS) return 0;
    return ((uint64_t)bi.user_time.seconds + (uint64_t)bi.system_time.seconds) * 1000000000ull + ((uint64_t)bi.user_time.microseconds + (uint64_t)bi.system_time.microseconds) * 1000ull;
}

static void judge(int64_t idx) {
    sec_t *s = sec_at(idx);
    int o = (int)(idx % OPEN_N);
    if (s->n && g_open[o].idx == idx && g_open[o].n) { qsort(g_open[o].d, (size_t)g_open[o].n, sizeof(unsigned), ucmp); s->draws_med = g_open[o].d[g_open[o].n / 2]; }
    int held = !s->sampled || s->active == 0 || (s->n && s->held_n * 2 > s->n);
    dd_sec x = {s->n, s->draws_med, held};
    int ev = dd_step(&g_dd, idx, &x, &s->elig, &s->low);
    s->final = 1;
    g_memw.frames += (uint64_t)s->n; g_memw.secs++;
    if (g_debug) fprintf(stderr, "[掉帧] 秒 %lld：%d 帧，draws %.0f，间隔 %d，节拍 %d，工作 %.1f ms，GPU %.1f ms（%d），停 %d，可判 %d，低 %d，基准 %.1f\n",
                         (long long)idx, s->n, s->draws_med, s->iv_max, s->ticks_max, s->work_n ? s->work_sum / s->work_n : -1.0, s->gpu_n ? s->gpu_sum / s->gpu_n : -1.0,
                         s->gpu_n, held, s->elig, s->low, dd_base(&g_dd));
    if (ev == DD_START) drop_begin(g_dd.first, idx);
    else if (ev == DD_GROW) { for (int64_t i = g_dd.grow_from; i <= idx; i++) acc_sec(sec_get(i)); g_d.last = idx; top_upto(idx); }
    else if (ev == DD_END) drop_end();
}

static void mem_row(uint64_t now) {
    const sec_t *s = sec_get((int64_t)((now - g_t0) / 1000000000ull) - 1);   /* the second sample() just read */
    uint64_t copies = 0, idle = 0; mtl_copy_totals(&copies, &idle);
    double cpu = (double)thread_cpu_ns() / 1e6;
    row_t r; r_init(&r, "mem");
    r_wall(&r, time(NULL)); r_num(&r, "t", isnan(g_tgame0) ? NAN : g_tgame0 + (double)(now - g_t0) / 1e9, 0);
    r_num(&r, "fp_mb", s ? s->fp_mb : NAN, 0); r_num(&r, "gfx_mb", s ? s->gfx_mb : NAN, 0); r_num(&r, "comp_mb", s ? s->comp_mb : NAN, 0);
    r_num(&r, "mtl_mb", s ? s->mtl_mb : NAN, 0); r_num(&r, "malloc_mb", s ? s->malloc_mb : NAN, 0);
    r_num(&r, "copies_mb", copies ? (double)copies / MBF : NAN, 0); r_num(&r, "idle_copies_mb", copies ? (double)idle / MBF : NAN, 0);
    r_int(&r, "pressure", s ? s->pressure : -1); r_num(&r, "swap_mb", s ? s->swap_mb : NAN, 0);
    r_num(&r, "fps", g_memw.secs ? (double)g_memw.frames / (double)g_memw.secs : NAN, 1);
    char sc[32] = ""; if (s && s->scene_w > 0) snprintf(sc, sizeof sc, "%dx%d", s->scene_w, s->scene_h);
    r_put(&r, "scene", sc); r_num(&r, "rec_cpu_ms", cpu - g_memw.rec_cpu, 0); r_int(&r, "lost", (long)atomic_load(&g_lost) + (long)g_late);
    r_out(&r);
    g_memw.frames = g_memw.secs = 0; g_memw.rec_cpu = cpu; g_memw.last_ns = now;
}

#ifdef GAME_TOTK2
void runtime_guest_regions(uint64_t base[3], uint64_t size[3]);   /* services.c: the heap, the alias region, the ASLR region */

/* NS2 Edition, with every memory row: how much of each 1/32 of the game's heap is resident and dirty (written pages in
   core) and how much is paged out (in the compressor or in swap), in MB. Fields: bucket_mb, then dirty_mb= and out_mb= as
   32 comma-separated values. With TOTK_FILE_HEAP=1 the heap is a file mapping whose pages leave through the file, and
   out_mb stays 0. mincore reads the page table only (about 7 ms for 10 GiB); the vector grows with the heap and is kept.
   The heap's base and every size SetHeapSize accepts are 2 MiB aligned. */
static void heap_row(uint64_t now) {
    enum { NB = 32 };
    static unsigned char *vec; static size_t vec_cap;
    uint64_t base[3] = {0}, size[3] = {0}; runtime_guest_regions(base, size);
    size_t pg = (size_t)vm_page_size;
    if (!base[0] || !size[0] || !pg) return;
    size_t pages = (size_t)size[0] / pg;
    if (pages > vec_cap) { unsigned char *v = realloc(vec, pages); if (!v) return; vec = v; vec_cap = pages; }
    if (mincore((void *)(uintptr_t)base[0], pages * pg, (char *)vec)) return;
    uint64_t dirty[NB], out[NB];
    heap_fill_bucket(vec, pages, pg, NB, dirty, out);
    char d[NB * 12], o[NB * 12]; size_t dn = 0, on = 0; d[0] = o[0] = 0;
    for (int i = 0; i < NB; i++) {
        dn += (size_t)snprintf(d + dn, sizeof d - dn, "%s%.1f", i ? "," : "", (double)dirty[i] / MBF);
        on += (size_t)snprintf(o + on, sizeof o - on, "%s%.1f", i ? "," : "", (double)out[i] / MBF);
    }
    row_t r; r_init(&r, "heap");
    r_wall(&r, time(NULL)); r_num(&r, "t", isnan(g_tgame0) ? NAN : g_tgame0 + (double)(now - g_t0) / 1e9, 0);
    r_num(&r, "bucket_mb", (double)size[0] / NB / MBF, 1); r_put(&r, "dirty_mb", d); r_put(&r, "out_mb", o);
    r_out(&r);
}
#endif

static void session_row(void) {
    row_t r; r_init(&r, "session");
    char model[64] = "", os[32] = ""; size_t sz = sizeof model; sysctlbyname("hw.model", model, &sz, NULL, 0);
    sz = sizeof os; sysctlbyname("kern.osproductversion", os, &sz, NULL, 0);
    uint64_t ram = 0; sz = sizeof ram; sysctlbyname("hw.memsize", &ram, &sz, NULL, 0);
    const char *b = getenv("TOTK_SOURCE_COMMIT"), *fx = getenv("TOTK_FIXED_RES"), *drs = getenv("TOTK_DRS_TARGET_MS"), *rr = getenv("TOTK_RENDER_RES");
    r_wall(&r, time(NULL)); r_put(&r, "build", b); r_int(&r, "pid", getpid()); r_put(&r, "model", model); r_put(&r, "os", os);
    r_num(&r, "ram_mb", ram ? (double)ram / MBF : NAN, 0); r_put(&r, "fixed_res", fx); r_put(&r, "drs_ms", drs); r_put(&r, "render_res", rr);
    r_num(&r, "target_fps", g_target, 1); r_num(&r, "cap", g_dd.cap, 1); r_num(&r, "draws_min", g_draws_min, 0);
    r_out(&r);
}

static void rec_init(void) {
    g_host = mach_host_self();
    for (int i = 0; i < SEC_N; i++) g_sec[i].idx = -1;
    for (int i = 0; i < OPEN_N; i++) g_open[i].idx = -1;
    for (int i = 0; i < RECENT_N; i++) g_recent[i].frame = UINT64_MAX;
    const char *e;
    g_debug = (e = getenv("TOTK_DROP_DEBUG")) && atoi(e) > 0;
    g_assume_focus = (e = getenv("TOTK_ASSUME_FOCUS")) && *e && strcmp(e, "0");
    if ((e = getenv("TOTK_DROP_DRAWS_MIN")) && atof(e) > 0) g_draws_min = atof(e);
    const char *fx = getenv("TOTK_FIXED_RES"), *drs = getenv("TOTK_DRS_TARGET_MS");
    if (fx && !strcmp(fx, "0")) {   /* the game's own parse (game_patches_v143.c): 5 to 100 ms, else 16.7 */
        double ms = 16.7; char *end = NULL;
        if (drs && *drs) { double v = strtod(drs, &end); if (!*end && v >= 5 && v <= 100) ms = v; }
        g_target = 1000.0 / ms;
    }
    dd_init(&g_dd, 0.85, 0.92 * g_target, g_draws_min);
    int n = 0; size_t sz = sizeof n; if (!sysctlbyname("hw.logicalcpu", &n, &sz, NULL, 0) && n > 0) g_ncpu = n;
    /* proc_pid_rusage times: mach ticks on Apple silicon, nanoseconds elsewhere; calibrate on this process */
    struct rusage_info_v2 ri; mach_timebase_info_data_t tb; mach_timebase_info(&tb);
    uint64_t own = self_cpu_ns();
    if (!proc_pid_rusage(getpid(), RUSAGE_INFO_V2, (rusage_info_t *)&ri) && ri.ri_user_time + ri.ri_system_time > 0) {
        double raw = (double)(ri.ri_user_time + ri.ri_system_time), r1 = (double)own / raw;
        g_tb = r1 > 0.5 && r1 < 2 ? 1.0 : (double)tb.numer / tb.denom;
    } else g_tb = (double)tb.numer / tb.denom;
    if ((e = getenv("TOTK_DROP_TSV")) && *e) {
        g_tsv = fopen(e, "a+");
        if (g_tsv) {
            fseeko(g_tsv, 0, SEEK_END);
            if (ftello(g_tsv) == 0) fputs("# totk-drops v1\n", g_tsv);
            else { int c = EOF; if (!fseeko(g_tsv, -1, SEEK_END)) c = fgetc(g_tsv); fseeko(g_tsv, 0, SEEK_END); if (c != '\n') fputs("\ttorn=1\n", g_tsv); }   /* a row cut short by a kill: marked, and the reader skips it */
            fflush(g_tsv);
        }
        else fprintf(stderr, "[掉帧] cannot open %s\n", e);
    }
    session_row();
    fprintf(stderr, "[掉帧] 记录器：目标 %.1f fps，低于基准 0.85 倍且低于 %.1f fps 连续 3 秒记一次；可判秒每帧至少 %.0f 次绘制；%s\n",
            g_target, g_dd.cap, g_draws_min, g_tsv ? "写 TOTK_DROP_TSV" : "不写表（TOTK_DROP_TSV 未设）");
}

static void *rec_main(void *arg) {
    (void)arg;
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    pthread_setname_np("totk drop recorder");
    rec_init();
    for (;;) {
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        int64_t cur = (int64_t)((now - g_t0) / 1000000000ull);
        drain();
        sample(cur - 1, now);
        procs_tick(now);   /* before judge: a drop's process CPU reads the newest snapshot */
        if (cur - FINAL_LAG - g_next_final > SEC_N - 2 * OPEN_N) {   /* the thread missed many seconds: they are not judged */
            dd_sec gap = {0, 0, 1};
            for (; g_next_final < cur - FINAL_LAG - OPEN_N; g_next_final++) if (dd_step(&g_dd, g_next_final, &gap, NULL, NULL) == DD_END) drop_end();
        }
        for (; g_next_final <= cur - FINAL_LAG; g_next_final++) judge(g_next_final);
        if (!g_memw.last_ns) g_memw.last_ns = now;
        else if (now - g_memw.last_ns >= (uint64_t)MEM_ROW_S * 1000000000ull) {
            mem_row(now);
#ifdef GAME_TOTK2
            if (g_tsv) heap_row(now);
#endif
        }
        uint64_t next = g_t0 + (uint64_t)(cur + 1) * 1000000000ull + 100000000ull, n2 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        if (next > n2) { struct timespec ts = {(time_t)((next - n2) / 1000000000ull), (long)((next - n2) % 1000000000ull)}; nanosleep(&ts, NULL); }
    }
    return NULL;
}
#endif
