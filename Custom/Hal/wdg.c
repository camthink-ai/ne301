#include "wdg.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "main.h"

#include "common_utils.h"
#include "debug.h"
#include "iwdg.h"
#include "wwdg.h"
#include "tx_api.h"

extern IWDG_HandleTypeDef hiwdg;
extern WWDG_HandleTypeDef hwwdg;
extern TX_THREAD *_tx_thread_current_ptr;
extern TX_THREAD *_tx_thread_created_ptr;
extern ULONG _tx_thread_created_count;

static wdg_t g_wdg = {0};

static int wdg_flag = 0;
const osThreadAttr_t wdgTask_attributes = {
    .name = "wdgTask",
    .priority = (osPriority_t) osPriorityRealtime,
    .stack_size = 4096,
};

/* ==================== Pre-Reset EWI Snapshot (Backup SRAM) ==================== */
#define WDG_CRASH_MAGIC         0x57444732u /* "WDG2" */
#define WDG_CRASH_VERSION       1u
#define WDG_CRASH_MAX_BT        16u
#define WDG_CRASH_MAX_SUSPECTS  16u
#define WDG_CRASH_NAME_LEN      24u
#define WDG_RUN_TRACK_MAX       48u

typedef struct {
    char     name[WDG_CRASH_NAME_LEN];
    uint32_t priority;
    uint32_t state;
    uint32_t run_count;
    uint32_t delta_runs;
    uint32_t stack_used;
    uint32_t stack_size;
} wdg_thread_snap_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t checksum;
    uint32_t ewi_tick_ms;
    uint32_t last_feed_tick_ms;
    uint32_t wdg_priority;
    uint32_t wdg_state;
    uint32_t wdg_run_count;
    uint32_t wdg_flag_val;

    uint32_t exc_return;
    uint32_t msp;
    uint32_t psp;
    uint32_t frame_sp;
    uint32_t r0, r1, r2, r3;
    uint32_t lr;
    uint32_t pc;
    uint32_t xpsr;

    uint32_t bt_count;
    uint32_t bt[WDG_CRASH_MAX_BT];

    uint32_t has_current;
    wdg_thread_snap_t current;

    uint32_t total_threads;
    uint32_t suspect_count;
    wdg_thread_snap_t suspects[WDG_CRASH_MAX_SUSPECTS];
} wdg_crash_record_t;

_Static_assert(sizeof(wdg_crash_record_t) <= BKPSRAM_SIZE,
               "wdg_crash_record_t exceeds 8KB BKPSRAM");

typedef struct {
    TX_THREAD *thread;
    ULONG      run_count;
} wdg_run_track_t;

/* Kept in .bss so IWDG_IRQHandler uses minimal MSP stack. */
static wdg_crash_record_t s_ewi_snap;
static wdg_crash_record_t s_last_snap;
static uint8_t            s_last_snap_valid = 0;
static const char        *s_last_snap_tag = "WDG_DUMP";
static wdg_run_track_t    s_run_track[WDG_RUN_TRACK_MAX];
static uint32_t           s_run_track_count = 0;
static volatile uint32_t  s_last_feed_tick_ms = 0;
static volatile uint32_t  s_ewi_fired = 0;
static volatile uint32_t  s_ewi_count = 0;

extern char _etext[];

static const char *wdg_tx_state_str(uint32_t st)
{
    static const char *const k_names[] = {
        "READY", "COMPLETED", "TERMINATED", "SUSPENDED", "SLEEP",
        "QUEUE_SUSP", "SEM_SUSP", "EVENT_FLAG", "BLOCK_MEM", "BYTE_MEM",
        "IO_DRIVER", "FILE", "TCP_IP", "MUTEX_SUSP", "PRO_CHANGE"
    };
    if (st < (sizeof(k_names) / sizeof(k_names[0]))) {
        return k_names[st];
    }
    return "UNKNOWN";
}

static void wdg_bkpsram_enable(void)
{
    HAL_PWR_EnableBkUpAccess();
    __HAL_RCC_BKPSRAM_MEM_CLK_ENABLE();
    __DSB();
}

static uint32_t wdg_calc_checksum(const wdg_crash_record_t *rec)
{
    const uint32_t *words = (const uint32_t *)rec;
    uint32_t count = sizeof(*rec) / sizeof(uint32_t);
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < count; i++) {
        if (i == 2u) continue; /* skip checksum field itself */
        hash ^= words[i];
        hash *= 16777619u;
    }
    return hash;
}

static int wdg_ptr_in_ram(uint32_t addr)
{
    if (addr >= 0x34000000u && addr < 0x34420000u) return 1; /* AXISRAM */
    if (addr >= 0x90000400u && addr < 0x94000000u) return 1; /* PSRAM */
    if (addr >= 0x30000000u && addr < 0x30040000u) return 1; /* TCM */
    return 0;
}

static int wdg_addr_is_code(uint32_t v)
{
    /* LRUN code lives in 0x90000400.._etext; Thumb return addrs are odd. */
    uint32_t text_end = (uint32_t)(uintptr_t)_etext;
    return (v >= 0x90000400u && v < text_end && (v & 1u) != 0u);
}

static void wdg_copy_name(char dst[WDG_CRASH_NAME_LEN], const char *src)
{
    uint32_t i = 0;
    if (src != NULL && (wdg_ptr_in_ram((uint32_t)src) ||
                        ((uint32_t)src >= 0x70000000u && (uint32_t)src < 0x78000000u))) {
        for (; i < WDG_CRASH_NAME_LEN - 1u; i++) {
            char c = src[i];
            if (c == '\0') break;
            dst[i] = (c >= 0x20 && c < 0x7f) ? c : '?';
        }
    }
    if (i == 0) {
        dst[0] = '?';
        dst[1] = '\0';
    } else {
        dst[i] = '\0';
    }
}

static uint32_t wdg_lookup_prev_runs(const TX_THREAD *t, uint32_t cur_runs)
{
    for (uint32_t i = 0; i < s_run_track_count; i++) {
        if (s_run_track[i].thread == t) {
            return cur_runs - (uint32_t)s_run_track[i].run_count;
        }
    }
    return 0;
}

static void wdg_fill_thread_snap(wdg_thread_snap_t *out, const TX_THREAD *t)
{
    memset(out, 0, sizeof(*out));
    if (t == NULL || !wdg_ptr_in_ram((uint32_t)t)) {
        return;
    }
    wdg_copy_name(out->name, t->tx_thread_name);
    out->priority   = (uint32_t)t->tx_thread_priority;
    out->state      = (uint32_t)t->tx_thread_state;
    out->run_count  = (uint32_t)t->tx_thread_run_count;
    out->delta_runs = wdg_lookup_prev_runs(t, out->run_count);
    out->stack_size = (uint32_t)t->tx_thread_stack_size;
    if ((uint32_t)t->tx_thread_stack_end >= (uint32_t)t->tx_thread_stack_ptr) {
        out->stack_used = (uint32_t)t->tx_thread_stack_end - (uint32_t)t->tx_thread_stack_ptr;
    }
}

/* Snapshot run counts after each feed so EWI can compute exact delta_runs
 * during the ~14s starvation window. */
static void wdg_snapshot_run_counts(void)
{
    TX_THREAD *t = _tx_thread_created_ptr;
    ULONG total = _tx_thread_created_count;
    if (total > WDG_RUN_TRACK_MAX) total = WDG_RUN_TRACK_MAX;
    uint32_t n = 0;
    for (ULONG i = 0; i < total && t != NULL; i++) {
        if (!wdg_ptr_in_ram((uint32_t)t)) break;
        s_run_track[n].thread    = t;
        s_run_track[n].run_count = t->tx_thread_run_count;
        n++;
        t = t->tx_thread_created_next;
    }
    s_run_track_count = n;
}

/* Called directly from naked IWDG_IRQHandler (priority 0) ~2s before reset.
 * Must NOT call any RTOS API, heap allocator, or printf. */
void wdg_ewi_irq_capture(uint32_t exc_return, uint32_t entry_sp)
{
    /* Acknowledge EWI immediately so the IRQ does not re-fire while waiting
     * for the hardware IWDG reset ~2s later. */
    IWDG->ICR = IWDG_ICR_EWIC;

    s_ewi_count++;
    memset(&s_ewi_snap, 0, sizeof(s_ewi_snap));

    s_ewi_snap.magic             = WDG_CRASH_MAGIC;
    s_ewi_snap.version           = WDG_CRASH_VERSION;
    s_ewi_snap.ewi_tick_ms       = HAL_GetTick();
    s_ewi_snap.last_feed_tick_ms = s_last_feed_tick_ms;
    s_ewi_snap.wdg_flag_val      = (uint32_t)wdg_flag;
    s_ewi_snap.exc_return        = exc_return;
    s_ewi_snap.msp               = __get_MSP();
    s_ewi_snap.psp               = __get_PSP();

    uint32_t fsp = (exc_return & 0x4u) ? s_ewi_snap.psp : entry_sp;
    s_ewi_snap.frame_sp = fsp;
    if ((fsp & 3u) == 0u && wdg_ptr_in_ram(fsp) && wdg_ptr_in_ram(fsp + 32u)) {
        const volatile uint32_t *sf = (const volatile uint32_t *)fsp;
        s_ewi_snap.r0   = sf[0];
        s_ewi_snap.r1   = sf[1];
        s_ewi_snap.r2   = sf[2];
        s_ewi_snap.r3   = sf[3];
        s_ewi_snap.lr   = sf[5];
        s_ewi_snap.pc   = sf[6];
        s_ewi_snap.xpsr = sf[7];

        /* Scan stack above exception frame for Thumb code return addresses.
         * Cortex-M55 EXC_RETURN bit 4 (FTYPE): 0 = extended FPU frame (26 words:
         * 8 core + S0-S15 + FPSCR + reserved), 1 = basic frame (8 words).
         * xPSR bit 9 (STKALIGN) adds 1 extra 4-byte alignment word. */
        uint32_t frame_words = ((exc_return & 0x10u) == 0u) ? 26u : 8u;
        if ((sf[7] & (1u << 9)) != 0u) {
            frame_words += 1u;
        }
        uint32_t bt_n = 0;
        for (uint32_t j = frame_words; j < frame_words + 192u && bt_n < WDG_CRASH_MAX_BT; j++) {
            uint32_t addr = fsp + j * 4u;
            if (!wdg_ptr_in_ram(addr)) break;
            uint32_t v = sf[j];
            if (wdg_addr_is_code(v)) {
                s_ewi_snap.bt[bt_n++] = v & ~1u;
            }
        }
        s_ewi_snap.bt_count = bt_n;
    }

    /* Record wdgTask state */
    TX_THREAD *wdg_t = (TX_THREAD *)g_wdg.wdg_processId;
    uint32_t wdg_prio = 63u;
    if (wdg_t != NULL && wdg_ptr_in_ram((uint32_t)wdg_t)) {
        wdg_prio                 = (uint32_t)wdg_t->tx_thread_priority;
        s_ewi_snap.wdg_priority  = wdg_prio;
        s_ewi_snap.wdg_state     = (uint32_t)wdg_t->tx_thread_state;
        s_ewi_snap.wdg_run_count = (uint32_t)wdg_t->tx_thread_run_count;
    }

    /* Record interrupted current thread */
    TX_THREAD *cur = _tx_thread_current_ptr;
    if (cur != NULL && wdg_ptr_in_ram((uint32_t)cur)) {
        s_ewi_snap.has_current = 1u;
        wdg_fill_thread_snap(&s_ewi_snap.current, cur);
    }

    /* Collect suspect threads:
     * Pass 1: all TX_READY threads (directly preempting or ready to run).
     * Pass 2: threads with delta_runs > 0 during the starvation window,
     *         prioritizing highest delta_runs. */
    ULONG total = _tx_thread_created_count;
    if (total > 64u) total = 64u;
    s_ewi_snap.total_threads = (uint32_t)total;

    uint32_t sc = 0;
    TX_THREAD *t = _tx_thread_created_ptr;
    for (ULONG i = 0; i < total && t != NULL && sc < WDG_CRASH_MAX_SUSPECTS; i++) {
        if (!wdg_ptr_in_ram((uint32_t)t)) break;
        if (t->tx_thread_state == TX_READY && t != wdg_t) {
            wdg_fill_thread_snap(&s_ewi_snap.suspects[sc++], t);
        }
        t = t->tx_thread_created_next;
    }

    t = _tx_thread_created_ptr;
    for (ULONG i = 0; i < total && t != NULL; i++) {
        if (!wdg_ptr_in_ram((uint32_t)t)) break;
        if (t->tx_thread_state != TX_READY && t != wdg_t) {
            uint32_t dr = wdg_lookup_prev_runs(t, (uint32_t)t->tx_thread_run_count);
            if (dr > 0u) {
                if (sc < WDG_CRASH_MAX_SUSPECTS) {
                    wdg_fill_thread_snap(&s_ewi_snap.suspects[sc++], t);
                } else {
                    /* Replace non-READY entry with smaller delta_runs */
                    uint32_t min_idx = WDG_CRASH_MAX_SUSPECTS;
                    uint32_t min_dr = dr;
                    for (uint32_t k = 0; k < sc; k++) {
                        if (s_ewi_snap.suspects[k].state != TX_READY &&
                            s_ewi_snap.suspects[k].delta_runs < min_dr) {
                            min_dr = s_ewi_snap.suspects[k].delta_runs;
                            min_idx = k;
                        }
                    }
                    if (min_idx < WDG_CRASH_MAX_SUSPECTS) {
                        wdg_fill_thread_snap(&s_ewi_snap.suspects[min_idx], t);
                    }
                }
            }
        }
        t = t->tx_thread_created_next;
    }
    s_ewi_snap.suspect_count = sc;
    s_ewi_snap.checksum = wdg_calc_checksum(&s_ewi_snap);

    /* Persist to Backup SRAM and flush D-Cache so it survives IWDGRST + FSBL */
    wdg_bkpsram_enable();
    memcpy((void *)BKPSRAM_BASE_S, &s_ewi_snap, sizeof(s_ewi_snap));
    SCB_CleanDCache_by_Addr((uint32_t *)BKPSRAM_BASE_S,
                            (int32_t)((sizeof(s_ewi_snap) + 31u) & ~31u));
    __DSB();
    s_ewi_fired = 1u;
}

static void wdg_print_record(const wdg_crash_record_t *rec, const char *tag, int use_simple)
{
    uint32_t stall_ms = rec->ewi_tick_ms - rec->last_feed_tick_ms;
#define WDG_OUT(fmt, ...) do { \
        if (use_simple) { LOG_SIMPLE(fmt, ##__VA_ARGS__); } \
        else { LOG_WARN(fmt, ##__VA_ARGS__); } \
    } while (0)

    WDG_OUT("[%s] ===== Pre-IWDG-Reset Snapshot (stalled %lu ms, tick=%lu ms) =====\r\n",
            tag, (unsigned long)stall_ms, (unsigned long)rec->ewi_tick_ms);
    WDG_OUT("[%s] wdgTask: tx_prio=%lu state=%s(%lu) flag=%lu runs=%lu (total_threads=%lu)\r\n",
            tag, (unsigned long)rec->wdg_priority, wdg_tx_state_str(rec->wdg_state),
            (unsigned long)rec->wdg_state, (unsigned long)rec->wdg_flag_val,
            (unsigned long)rec->wdg_run_count, (unsigned long)rec->total_threads);
    if (rec->has_current) {
        WDG_OUT("[%s] Interrupted thread: \"%s\" tx_prio=%lu state=%s(%lu) delta_runs=+%lu total=%lu stack=%lu/%lu\r\n",
                tag, rec->current.name, (unsigned long)rec->current.priority,
                wdg_tx_state_str(rec->current.state), (unsigned long)rec->current.state,
                (unsigned long)rec->current.delta_runs, (unsigned long)rec->current.run_count,
                (unsigned long)rec->current.stack_used, (unsigned long)rec->current.stack_size);
    } else {
        WDG_OUT("[%s] Interrupted context: handler/idle (no current ThreadX thread)\r\n", tag);
    }
    WDG_OUT("[%s]   EXC_RETURN=0x%08lx MSP=0x%08lx PSP=0x%08lx SP=0x%08lx\r\n",
            tag, (unsigned long)rec->exc_return, (unsigned long)rec->msp,
            (unsigned long)rec->psp, (unsigned long)rec->frame_sp);
    WDG_OUT("[%s]   PC=0x%08lx LR=0x%08lx xPSR=0x%08lx R0=0x%08lx R1=0x%08lx R2=0x%08lx R3=0x%08lx\r\n",
            tag, (unsigned long)rec->pc, (unsigned long)rec->lr, (unsigned long)rec->xpsr,
            (unsigned long)rec->r0, (unsigned long)rec->r1,
            (unsigned long)rec->r2, (unsigned long)rec->r3);
    if (rec->bt_count > 0u) {
        char bt_line[220];
        int pos = snprintf(bt_line, sizeof(bt_line), "[%s]   BT:", tag);
        for (uint32_t i = 0; i < rec->bt_count && i < WDG_CRASH_MAX_BT && pos < (int)sizeof(bt_line) - 12; i++) {
            pos += snprintf(bt_line + pos, sizeof(bt_line) - (size_t)pos,
                            " 0x%08lx", (unsigned long)rec->bt[i]);
        }
        WDG_OUT("%s\r\n", bt_line);
    }
    if (rec->suspect_count > 0u) {
        WDG_OUT("[%s] Active/READY threads during stall (lower tx_prio = higher priority):\r\n", tag);
        uint32_t n = (rec->suspect_count <= WDG_CRASH_MAX_SUSPECTS)
                         ? rec->suspect_count : WDG_CRASH_MAX_SUSPECTS;
        for (uint32_t i = 0; i < n; i++) {
            const wdg_thread_snap_t *s = &rec->suspects[i];
            WDG_OUT("[%s]   #%-2lu %-24s tx_prio=%2lu state=%-10s delta=+%lu total=%lu stack=%lu/%lu\r\n",
                    tag, (unsigned long)i, s->name, (unsigned long)s->priority,
                    wdg_tx_state_str(s->state), (unsigned long)s->delta_runs,
                    (unsigned long)s->run_count, (unsigned long)s->stack_used,
                    (unsigned long)s->stack_size);
        }
    }
    WDG_OUT("[%s] ==================================================================\r\n", tag);
#undef WDG_OUT
}

static void wdg_clear_bkpsram_record(void)
{
    wdg_bkpsram_enable();
    volatile uint32_t *magic_ptr = (volatile uint32_t *)BKPSRAM_BASE_S;
    *magic_ptr = 0u;
    SCB_CleanDCache_by_Addr((uint32_t *)BKPSRAM_BASE_S, 32);
    __DSB();
}

void wdg_dump_last_reset_info(void)
{
    wdg_crash_record_t rec;
    wdg_bkpsram_enable();
    SCB_InvalidateDCache_by_Addr((uint32_t *)BKPSRAM_BASE_S,
                                 (int32_t)((sizeof(rec) + 31u) & ~31u));
    memcpy(&rec, (const void *)BKPSRAM_BASE_S, sizeof(rec));

    if (rec.magic != WDG_CRASH_MAGIC || rec.version != WDG_CRASH_VERSION) {
        return;
    }
    if (wdg_calc_checksum(&rec) != rec.checksum) {
        LOG_WARN("[WDG_DUMP] Invalid BKPSRAM snapshot checksum, clearing\r\n");
        wdg_clear_bkpsram_record();
        return;
    }

    s_last_snap = rec;
    s_last_snap_valid = 1u;
    s_last_snap_tag = "WDG_DUMP";
    wdg_print_record(&rec, "WDG_DUMP", 0);
    wdg_clear_bkpsram_record();
}

static int wdg_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        LOG_SIMPLE("Usage: wdg <start|stop|status|dump>\r\n");
        return -1;
    }
    if (strcmp(argv[1], "start") == 0) {
        wdg_flag = 1;
    } else if (strcmp(argv[1], "stop") == 0) {
        wdg_flag = 0;
    } else if (strcmp(argv[1], "status") == 0) {
        TX_THREAD *wdg_t = (TX_THREAD *)g_wdg.wdg_processId;
        LOG_SIMPLE("wdg: flag=%d tx_prio=%lu last_feed=%lu ms now=%lu ms ewi_count=%lu\r\n",
                   wdg_flag,
                   wdg_t ? (unsigned long)wdg_t->tx_thread_priority : 0UL,
                   (unsigned long)s_last_feed_tick_ms,
                   (unsigned long)HAL_GetTick(),
                   (unsigned long)s_ewi_count);
    } else if (strcmp(argv[1], "dump") == 0) {
        wdg_crash_record_t rec;
        wdg_bkpsram_enable();
        SCB_InvalidateDCache_by_Addr((uint32_t *)BKPSRAM_BASE_S,
                                     (int32_t)((sizeof(rec) + 31u) & ~31u));
        memcpy(&rec, (const void *)BKPSRAM_BASE_S, sizeof(rec));
        if (rec.magic == WDG_CRASH_MAGIC && rec.version == WDG_CRASH_VERSION &&
            wdg_calc_checksum(&rec) == rec.checksum) {
            wdg_print_record(&rec, "WDG_DUMP", 1);
        } else if (s_last_snap_valid) {
            wdg_print_record(&s_last_snap, s_last_snap_tag, 1);
        } else {
            LOG_SIMPLE("wdg: no valid snapshot (BKPSRAM empty, none captured this boot)\r\n");
        }
    } else {
        LOG_SIMPLE("Unknown command: %s\r\n", argv[1]);
        return -1;
    }
    return 0;
}

debug_cmd_reg_t wdg_cmd_table[] = {
    {"wdg", "wdg", wdg_cmd},
};

static void wdg_cmd_register(void)
{
    debug_cmdline_register(wdg_cmd_table, sizeof(wdg_cmd_table) / sizeof(wdg_cmd_table[0]));
}

static void wdgProcess(void *argument)
{
    wdg_t *wdg = (wdg_t *)argument;
    wdg->is_init = true;
    wdg_flag = 1;
    wdg_bkpsram_enable();
#if WDG_IS_USE_IWDG
    MX_IWDG_Init();
#else
    MX_WWDG_Init();
#endif
    s_last_feed_tick_ms = HAL_GetTick();
    wdg_snapshot_run_counts();
    while (wdg->is_init) {
        if (wdg_flag == 1) {
        #if WDG_IS_USE_IWDG
            HAL_IWDG_Refresh(&hiwdg);
        #else
            HAL_WWDG_Refresh(&hwwdg);
        #endif
            if (s_ewi_fired) {
                s_ewi_fired = 0u;
                s_last_snap = s_ewi_snap;
                s_last_snap_valid = 1u;
                s_last_snap_tag = "WDG_NEAR_RST";
                wdg_print_record(&s_ewi_snap, "WDG_NEAR_RST", 0);
                wdg_clear_bkpsram_record();
            }
            s_last_feed_tick_ms = HAL_GetTick();
            wdg_snapshot_run_counts();
        }
        /* osDelay stays outside the flag check: without it `wdg stop` spun
         * this RT7-priority loop with no yield and starved the whole system
         * for the remaining IWDG window. */
        osDelay(1000);
    }
    wdg->wdg_processId = NULL;  // Thread cleans up its own ID
    osThreadExit();
}

static int wdg_init(void *priv)
{
    LOG_DRV_DEBUG("wdg_init \r\n");
    wdg_t *wdg = (wdg_t *)priv;
    wdg->wdg_processId = osThreadNew(wdgProcess, wdg, &wdgTask_attributes);
    return 0;
}

static int wdg_deinit(void *priv)
{
    wdg_t *wdg = (wdg_t *)priv;

    wdg->is_init = false;
    osDelay(100);
    if (wdg->wdg_processId != NULL && osThreadGetId() != wdg->wdg_processId) {
        osThreadTerminate(wdg->wdg_processId);
        wdg->wdg_processId = NULL;
    }

    return 0;
}

void wdg_register(void)
{
    static dev_ops_t wdg_ops = {
        .init = wdg_init,
        .deinit = wdg_deinit, 
    };
    device_t *dev = hal_mem_alloc_fast(sizeof(device_t));
    g_wdg.dev = dev;
    strcpy(dev->name, WDG_DEVICE_NAME);
    dev->type = DEV_TYPE_MISC;
    dev->ops = &wdg_ops;
    dev->priv_data = &g_wdg;

    device_register(g_wdg.dev);

    driver_cmd_register_callback(WDG_DEVICE_NAME, wdg_cmd_register);
}

void wdg_task_change_priority(osPriority_t priority)
{
    if (g_wdg.wdg_processId == NULL) return;
    osThreadSetPriority(g_wdg.wdg_processId, priority);
}

void wdg_unregister(void)
{
    device_unregister(g_wdg.dev);
    hal_mem_free(g_wdg.dev);
}

