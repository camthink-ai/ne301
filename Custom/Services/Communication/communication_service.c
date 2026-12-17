/**
 * @file communication_service.c
 * @brief Communication Service Implementation
 * @details communication service standard interface implementation, focus on network interface information collection and configuration management
 */

#include "communication_service.h"
#include "aicam_types.h"
#include "debug.h"
#include "system_service.h"
#include "netif_manager.h"
#include "mm_halow_netif.h"
#include "netif_init_manager.h"
#include "sl_net_netif.h"
#include "buffer_mgr.h"
#include <string.h>
#include <stdio.h>
#include "cmsis_os2.h"
#include "common_utils.h"
#include "service_init.h"
#include "mqtt_service.h"
#include "device_service.h"
#include "u0_module.h"
#include "json_config_mgr.h"
#if NETIF_4G_CAT1_IS_ENABLE
#include "ms_modem.h"
#include "ms_modem_at.h"
#endif



/* ==================== Communication Service Context ==================== */
#define BACKGROUND_EVT_SCAN         (1UL << 0)
#define BACKGROUND_EVT_DECISION     (1UL << 1)
#define BACKGROUND_EVT_RECONNECT    (1UL << 2)
/* Reconnect poll period: the event flag wakes the task immediately, this
 * timeout lets due retries fire without a fresh event. */
#define COMM_RECONNECT_POLL_MS      1000U
uint8_t background_scan_task_stack[1024 * 4] ALIGN_32 IN_PSRAM;
/* Startup decision runs on its own thread: the startup-timeout timer callback
 * runs on the small timer thread and may only set an event; the decision/connect
 * path (netif up can block up to 30 s + deep calls) needs a large stack and must
 * not share the scan thread (scan blocks ~3 s and would be starved). */
uint8_t startup_decision_task_stack[1024 * 16] ALIGN_32 IN_PSRAM;
/* Auto-reconnect runs netif up paths (PoE DHCP waits up to 15 s, WiFi join
 * blocks several seconds, deep vendor calls) — same large-stack treatment as
 * the decision task. */
uint8_t netif_reconnect_task_stack[1024 * 16] ALIGN_32 IN_PSRAM;


typedef struct {
    aicam_bool_t initialized;
    aicam_bool_t running;
    service_state_t state;
    communication_service_config_t config;
    communication_service_stats_t stats;
    osThreadId_t scan_task_id;
    osThreadId_t decision_task_id;
    osThreadId_t reconnect_task_id;
    osEventFlagsId_t background_events;

    // Network interface management
    network_interface_status_t interfaces[MAX_NETWORK_INTERFACES];
    uint32_t interface_count;
    
    // Network scanning
    network_scan_result_t scan_results[MAX_SCAN_RESULTS];
    uint32_t scan_result_count;
    aicam_bool_t scan_in_progress;
    
    // Known networks database
    network_scan_result_t known_networks[MAX_KNOWN_NETWORKS];
    uint32_t known_network_count;
    
    // Auto-reconnection
    aicam_bool_t auto_reconnect_enabled;
    uint32_t reconnect_timer;
    
    // Network manager registration
    aicam_bool_t netif_manager_registered;
    
    // Communication type management
    communication_type_t selected_type;             // User selected type (for UI page display, may not be connected)
    communication_type_t active_type;               // Currently connected type (for data transmission)
    communication_type_t preferred_type;            // User preferred type (for auto-priority)
    communication_type_info_t type_info[COMM_TYPE_MAX];  // Type information cache
    
    // Cellular management
    aicam_bool_t cellular_available;                // 4G module hardware available
    aicam_bool_t cellular_initialized;              // 4G module initialized
    aicam_bool_t cellular_init_started;             // 4G async init started (may be deferred after HaLow)
    cellular_connection_settings_t cellular_settings;  // Cellular settings
    cellular_detail_info_t cellular_info;           // Cellular detailed info
    uint32_t cellular_connect_start_time;           // Connection start timestamp

    // HaLow management
    aicam_bool_t halow_available;                   // HaLow hardware available
    aicam_bool_t halow_initialized;                 // HaLow initialized
    aicam_bool_t halow_init_started;                // HaLow init async started
    aicam_bool_t halow_ready;                       // HaLow init completed
    
    // PoE/Ethernet management
    aicam_bool_t poe_available;                     // PoE hardware available
    aicam_bool_t poe_initialized;                   // PoE initialized
    
    // Network interface ready tracking (for startup decision)
    aicam_bool_t wifi_sta_ready;                    // WiFi STA init completed
    aicam_bool_t cellular_ready;                    // Cellular init completed  
    aicam_bool_t poe_ready;                         // PoE init completed
    aicam_bool_t startup_decision_made;             // Startup connection decision made
    uint32_t startup_begin_time;                    // When startup began (for timeout)
    osTimerId_t startup_timeout_timer;              // Startup timeout timer

    // Wake-capture netif restriction: when != COMM_TYPE_NONE, start() brings up
    // only this netif on the wake path (set by service_start via capture config).
    communication_type_t required_type;
    
    // Switch management
    aicam_bool_t switch_in_progress;                // Switch operation in progress
    communication_switch_callback_t switch_callback; // Switch callback
    communication_switch_result_t switch_result;    // Switch result
} communication_service_context_t;

static communication_service_context_t g_communication_service = {0};
static osMutexId_t g_communication_service_lock = NULL;
static void communication_service_lock(void)
{
    if (g_communication_service_lock == NULL) {
        g_communication_service_lock = osMutexNew(NULL);
    }
    osMutexAcquire(g_communication_service_lock, osWaitForever);
}
static void communication_service_unlock(void)
{
    if (g_communication_service_lock == NULL) {
        return;
    }
    osMutexRelease(g_communication_service_lock);
}

/* ==================== Default Configuration ==================== */

static const communication_service_config_t default_config = {
    .auto_start_wifi_ap = AICAM_TRUE,
    .auto_start_wifi_sta = AICAM_TRUE,
    .auto_start_halow = AICAM_TRUE,
    .auto_start_cellular = AICAM_TRUE,
    .auto_start_poe = AICAM_TRUE,
    .enable_network_scan = AICAM_TRUE,
    .enable_auto_reconnect = AICAM_TRUE,
    .enable_auto_priority = AICAM_TRUE,
    .reconnect_interval_ms = 5000,
    .scan_interval_ms = 30000,
    .connection_timeout_ms = 30000,
    .enable_debug = AICAM_FALSE,
    .enable_stats = AICAM_TRUE,
    .preferred_type = COMM_TYPE_NONE
};

static aicam_bool_t is_connected(const char *ssid, const char *bssid);
static int is_known_network(const char *ssid, const char *bssid);
static void scan_results_mark_known_from_db(void);
static void add_known_network(const network_scan_result_t *network);
static aicam_bool_t comm_should_scan_before_connect(void);
static aicam_result_t wifi_refresh_scan_results(uint32_t timeout_ms);
static aicam_result_t wifi_refresh_scan_results_mode(uint32_t timeout_ms, aicam_bool_t full_channel);
static aicam_bool_t wifi_scan_contains_ssid(const char *ssid);
static aicam_result_t try_connect_known_networks(aicam_bool_t scan_before_connect,
                                                 aicam_bool_t reuse_existing_scan);
/* SoftAP must stay on the STA radio channel (SiWx917 concurrent). Keep web
 * reachable with same-channel scans; a full-channel scan tears softAP down
 * and must not run more often than COMM_WIFI_AP_TEAR_MIN_MS. */
#define COMM_WIFI_AP_TEAR_MIN_MS (3u * 60u * 1000u)
static uint32_t s_wifi_last_ap_tear_ms;
static uint32_t s_wifi_outage_start_ms;
/* Set by a user/API STA connect or cancel so an in-flight auto-reconnect
 * aborts without stop_interface (which would kill the user's join). Cleared
 * on IF_UP, or when the deadline elapses (failed join / cancel must not
 * stick forever). */
static volatile uint8_t s_wifi_user_op;
static volatile uint32_t s_wifi_user_op_until_ms;
/* try_connect_known_networks runs on startup / type-switch threads and must
 * not look like a user op when it calls configure/start_interface. */
static volatile uint8_t s_wifi_connect_internal;

/* ==================== Network Interface Ready Callbacks ==================== */

static void on_wifi_ap_ready(const char *if_name, aicam_result_t result);
static void on_wifi_sta_ready(const char *if_name, aicam_result_t result);
#if NETIF_WIFI_HALOW_IS_ENABLE
static void on_halow_ready(const char *if_name, aicam_result_t result);

/* Normal boot: scan before connect; web / low-power wakeup connect directly. */
static aicam_bool_t halow_scan_contains_ssid(const char *ssid, uint32_t scan_timeout_ms);
static aicam_result_t apply_halow_config_from_json(void);
#endif
#if NETIF_4G_CAT1_IS_ENABLE
static void on_cellular_ready(const char *if_name, aicam_result_t result);
#endif
#if NETIF_ETH_WAN_IS_ENABLE
static void on_poe_ready(const char *if_name, aicam_result_t result);
#endif

/* ==================== Communication Type Management Helpers ==================== */
static void update_type_info_cache(void);
static communication_type_t get_highest_priority_connected_type(void);
static const char* get_interface_name_for_type(communication_type_t type);
static void check_and_handle_hardware_change(void);
static void communication_stop_conflicting(communication_type_t target);
#if NETIF_WIFI_HALOW_IS_ENABLE
static aicam_result_t communication_halow_connect_startup(uint32_t timeout_ms, aicam_bool_t scan_before_connect);
#endif

/* ==================== Startup Connection Decision ==================== */
static void check_all_ready_and_decide(void);
static void make_startup_connection_decision(void);
static communication_type_t get_highest_priority_available_type(void);
static void startup_timeout_callback(void *argument);

/**
 * @brief Validate NVS preferred_comm_type as communication_type_t (communication_service.h).
 *        Not gated on NETIF_4G_CAT1_IS_ENABLE: communication_service_init() loads the
 *        preferred type from NVS regardless of which physical interfaces are enabled.
 */
static communication_type_t comm_nvs_to_comm_type(uint32_t raw)
{
    if (raw >= (uint32_t)COMM_TYPE_MAX) {
        return COMM_TYPE_NONE;
    }
    return (communication_type_t)raw;
}

#if NETIF_WIFI_HALOW_IS_ENABLE
/**
 * @brief Probe HaLow once its init was suppressed at boot: PoE takes
 *        priority over it (shared EXTI15), and the 4G-first mode defers it
 *        until the modem fails. Guarded by the HaLow macro alone, like its
 *        callers: the PoE failure path reaches it in builds without 4G.
 */
static aicam_result_t comm_start_halow_init_fallback(const char *reason)
{
    if (!g_communication_service.config.auto_start_halow ||
        !g_communication_service.halow_available ||
        g_communication_service.halow_init_started) {
        return AICAM_OK;
    }

    g_communication_service.halow_init_started = AICAM_TRUE;
    LOG_SVC_INFO("%s", reason);
    aicam_result_t halow_result = netif_init_manager_init_async(NETIF_NAME_WIFI_HALOW);
    if (halow_result != AICAM_OK) {
        LOG_SVC_WARN("Failed to start HaLow initialization: %d", halow_result);
        g_communication_service.halow_init_started = AICAM_FALSE;
        g_communication_service.halow_ready = AICAM_TRUE;
        g_communication_service.halow_initialized = AICAM_FALSE;
        g_communication_service.halow_available = AICAM_FALSE;
    }
    return halow_result;
}
#endif

#if NETIF_4G_CAT1_IS_ENABLE
static void comm_reload_preferred_type_from_nvs(void)
{
    network_service_config_t net_cfg;
    if (json_config_get_network_service_config(&net_cfg) != AICAM_OK) {
        return;
    }

    g_communication_service.preferred_type =
        comm_nvs_to_comm_type(net_cfg.preferred_comm_type);
    g_communication_service.config.preferred_type = g_communication_service.preferred_type;
    g_communication_service.config.enable_auto_priority = net_cfg.enable_auto_priority;
}

/**
 * @brief User explicitly prefers 4G, or low-power wakeup should reuse last 4G path.
 *        In this mode init 4G first; try HaLow only if 4G init fails.
 */
static aicam_bool_t comm_prefers_cellular_over_halow_init(void)
{
    communication_type_t pref = g_communication_service.preferred_type;

    if (pref == COMM_TYPE_CELLULAR) {
        return AICAM_TRUE;
    }
    if (pref != COMM_TYPE_NONE) {
        return AICAM_FALSE;
    }

    /* RTC/PIR/button wakeup: no explicit preferred in NVS - follow last active comm type. */
    if (system_service_requires_time_optimized_mode(system_service_get_wakeup_source_type())) {
        device_info_config_t dev;
        if (json_config_get_device_info_config(&dev) == AICAM_OK &&
            communication_type_from_string(dev.communication_type) == COMM_TYPE_CELLULAR) {
            return AICAM_TRUE;
        }
    }

    return AICAM_FALSE;
}
#endif

/* ==================== Known Networks Persistence ==================== */

/**
 * @brief Save known networks to NVS
 */
static aicam_result_t save_known_networks_to_nvs(void)
{
    network_service_config_t *network_config = (network_service_config_t*)buffer_calloc(1, sizeof(network_service_config_t));
    if (!network_config) {
        LOG_SVC_ERROR("Failed to allocate memory for network config");
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Get current network service config
    aicam_result_t result = json_config_get_network_service_config(network_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to get network service config: %d", result);
        buffer_free(network_config);
        return result;
    }
    
    // Copy known networks from communication service to network config
    network_config->known_network_count = g_communication_service.known_network_count;
    for (uint32_t i = 0; i < g_communication_service.known_network_count && i < MAX_KNOWN_NETWORKS; i++) {
        memcpy(&network_config->known_networks[i], 
               &g_communication_service.known_networks[i], 
               sizeof(network_scan_result_t));
    }
    
    // Save to NVS
    result = json_config_set_network_service_config(network_config);
    
    buffer_free(network_config);
    
    if (result == AICAM_OK) {
        LOG_SVC_DEBUG("Known networks saved to NVS successfully");
    } else {
        LOG_SVC_ERROR("Failed to save known networks to NVS: %d", result);
    }
    
    return result;
}

/**
 * @brief Load known networks from NVS
 */
static aicam_result_t load_known_networks_from_nvs(void)
{
    network_service_config_t *network_config = (network_service_config_t*)buffer_calloc(1, sizeof(network_service_config_t));
    if (!network_config) {
        LOG_SVC_ERROR("Failed to allocate memory for network config");
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Get network service config from NVS
    aicam_result_t result = json_config_get_network_service_config(network_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to get network service config from NVS: %d", result);
        buffer_free(network_config);
        return result;
    }
    
    // Copy known networks to communication service
    g_communication_service.known_network_count = network_config->known_network_count;
    if (g_communication_service.known_network_count > MAX_KNOWN_NETWORKS) {
        g_communication_service.known_network_count = MAX_KNOWN_NETWORKS;
    }
    
    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        memcpy(&g_communication_service.known_networks[i], 
               &network_config->known_networks[i], 
               sizeof(network_scan_result_t));
        LOG_SVC_DEBUG("Loaded known network: %s (%s)", 
                     g_communication_service.known_networks[i].ssid,
                     g_communication_service.known_networks[i].bssid);
    }
    
    buffer_free(network_config);
    
    LOG_SVC_INFO("Loaded %u known networks from NVS", g_communication_service.known_network_count);
    
    return AICAM_OK;
}

static aicam_bool_t comm_should_scan_before_connect(void)
{
    wakeup_source_type_t wakeup_source = system_service_get_wakeup_source_type();
    return system_service_requires_time_optimized_mode(wakeup_source) ? AICAM_FALSE : AICAM_TRUE;
}

static aicam_result_t wifi_refresh_scan_results_mode(uint32_t timeout_ms, aicam_bool_t full_channel)
{
    if (nm_wireless_update_scan_result_mode(NETIF_NAME_WIFI_STA, timeout_ms,
                                            full_channel ? 1 : 0) != 0) {
        LOG_SVC_WARN("WiFi %s scan failed or timed out",
                     full_channel ? "full-channel" : "same-channel");
        return AICAM_ERROR;
    }

    wireless_scan_result_t *scan_result = nm_wireless_get_scan_result();
    g_communication_service.scan_result_count = 0;
    if (scan_result == NULL || scan_result->scan_info == NULL || scan_result->scan_count == 0) {
        LOG_SVC_INFO("WiFi scan finished with no APs visible");
        return AICAM_OK;
    }

    for (uint32_t i = 0; i < scan_result->scan_count && i < MAX_SCAN_RESULTS; i++) {
        network_scan_result_t *result = &g_communication_service.scan_results[i];
        strncpy(result->ssid, scan_result->scan_info[i].ssid, sizeof(result->ssid) - 1);
        result->ssid[sizeof(result->ssid) - 1] = '\0';
        snprintf(result->bssid, sizeof(result->bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 scan_result->scan_info[i].bssid[0], scan_result->scan_info[i].bssid[1],
                 scan_result->scan_info[i].bssid[2], scan_result->scan_info[i].bssid[3],
                 scan_result->scan_info[i].bssid[4], scan_result->scan_info[i].bssid[5]);
        result->rssi = scan_result->scan_info[i].rssi;
        result->channel = scan_result->scan_info[i].channel;
        result->security = (wireless_security_t)scan_result->scan_info[i].security;
        result->connected = AICAM_FALSE;
        result->is_known = AICAM_FALSE;
        result->last_connected_time = 0;
        result->password[0] = '\0';
        g_communication_service.scan_result_count++;
    }
    scan_results_mark_known_from_db();
    return AICAM_OK;
}

static aicam_result_t wifi_refresh_scan_results(uint32_t timeout_ms)
{
    return wifi_refresh_scan_results_mode(timeout_ms, AICAM_TRUE);
}

/* Prefer the most recently connected known network (saved channel for softAP align). */
static const network_scan_result_t *wifi_last_known_network(void)
{
    const network_scan_result_t *best = NULL;
    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        const network_scan_result_t *n = &g_communication_service.known_networks[i];
        if (best == NULL || n->last_connected_time > best->last_connected_time) {
            best = n;
        }
    }
    return best;
}

static aicam_bool_t wifi_ap_tear_allowed(void)
{
    uint32_t now = osKernelGetTickCount();
    if (s_wifi_last_ap_tear_ms != 0 &&
        (now - s_wifi_last_ap_tear_ms) < COMM_WIFI_AP_TEAR_MIN_MS) {
        return AICAM_FALSE;
    }
    return AICAM_TRUE;
}

/* Full-channel (AP-down) scan: not in the first 3 min of an outage, and at
 * most once every COMM_WIFI_AP_TEAR_MIN_MS thereafter. */
static aicam_bool_t wifi_should_full_scan(void)
{
    uint32_t now = osKernelGetTickCount();

    if (!wifi_ap_tear_allowed()) {
        return AICAM_FALSE;
    }
    if (s_wifi_last_ap_tear_ms != 0) {
        return AICAM_TRUE;
    }
    if (s_wifi_outage_start_ms != 0 &&
        (now - s_wifi_outage_start_ms) >= COMM_WIFI_AP_TEAR_MIN_MS) {
        return AICAM_TRUE;
    }
    return AICAM_FALSE;
}

static void wifi_note_ap_tear(void)
{
    s_wifi_last_ap_tear_ms = osKernelGetTickCount();
}

static void wifi_align_ap_to_last_known(void)
{
    const network_scan_result_t *last = wifi_last_known_network();
    netif_info_t ap_info;
    uint8_t cur_ch = 0;

    if (last == NULL || last->channel < 1 || last->channel > 14) {
        return;
    }
    if (nm_get_netif_state(NETIF_NAME_WIFI_AP) != NETIF_STATE_UP) {
        (void)nm_wifi_ap_align_to_channel((uint8_t)last->channel);
        return;
    }
    memset(&ap_info, 0, sizeof(ap_info));
    if (nm_get_netif_info(NETIF_NAME_WIFI_AP, &ap_info) == AICAM_OK) {
        cur_ch = (uint8_t)ap_info.wireless_cfg.channel;
    }
    if (cur_ch == (uint8_t)last->channel) {
        return;
    }
    /* Aligning restarts softAP — respect the same 3-minute tear budget. */
    if (!wifi_ap_tear_allowed()) {
        LOG_SVC_INFO("softAP align to ch%u deferred (AP tear budget)",
                     (unsigned)last->channel);
        return;
    }
    int ret = nm_wifi_ap_align_to_channel((uint8_t)last->channel);
    if (ret != 0) {
        LOG_SVC_WARN("softAP align to ch%u failed: %d", (unsigned)last->channel, ret);
    } else {
        wifi_note_ap_tear();
    }
}

static void wifi_note_user_sta_op(void);
static void wifi_user_op_clear(void);
static aicam_bool_t wifi_user_op_active(void);
static void comm_note_user_netif_op(const char *if_name);

static aicam_bool_t wifi_scan_contains_ssid(const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return AICAM_TRUE;
    }
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        if (strcmp(g_communication_service.scan_results[i].ssid, ssid) == 0) {
            return AICAM_TRUE;
        }
    }
    return AICAM_FALSE;
}

/**
 * @brief Try to connect to known networks
 * @param scan_before_connect AICAM_TRUE: scan first and only connect if SSID seen (normal boot)
 *                            AICAM_FALSE: connect directly (web / low-power wakeup)
 */
static aicam_result_t try_connect_known_networks(aicam_bool_t scan_before_connect,
                                                 aicam_bool_t reuse_existing_scan)
{
    aicam_result_t final_ret;

    if (g_communication_service.known_network_count == 0) {
        LOG_SVC_INFO("No known networks to connect");
        return AICAM_ERROR_NOT_FOUND;
    }
    /* All configure/start calls below are service-driven, not user/API. */
    s_wifi_connect_internal++;
    
    // Check if wakeup source requires time-optimized mode - only enable fast connection for time-optimized wakeup
    // This indicates low power mode with scheduled wakeup, where fast connection is critical
    wakeup_source_type_t wakeup_source = system_service_get_wakeup_source_type();
    aicam_bool_t requires_time_optimized = system_service_requires_time_optimized_mode(wakeup_source);
    
    LOG_SVC_INFO("Trying to connect to known networks (scan-first: %s, reuse-scan: %s, time-optimized: %s)...",
                 scan_before_connect ? "YES" : "NO",
                 reuse_existing_scan ? "YES" : "NO",
                 requires_time_optimized ? "YES" : "NO");

    /* Reconnect already ran wifi_refresh_scan_results_mode(); calling
     * wifi_refresh_scan_results() here would force a second FULL-channel
     * scan every reconnect_interval_ms and tear softAP despite the
     * same-channel / COMM_WIFI_AP_TEAR_MIN_MS budget above. */
    if (scan_before_connect && !reuse_existing_scan) {
        if (wifi_refresh_scan_results(3000U) != AICAM_OK) {
            final_ret = AICAM_ERROR;
            goto out;
        }
    }
    
    // Create a sorted index array
    uint32_t sorted_indices[MAX_KNOWN_NETWORKS];
    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        sorted_indices[i] = i;
    }
    
    // Sort by priority: in low power mode, prioritize last_connected_time; otherwise use hybrid strategy
    for (uint32_t i = 0; i < g_communication_service.known_network_count - 1; i++) {
        for (uint32_t j = 0; j < g_communication_service.known_network_count - i - 1; j++) {
            network_scan_result_t *net1 = &g_communication_service.known_networks[sorted_indices[j]];
            network_scan_result_t *net2 = &g_communication_service.known_networks[sorted_indices[j + 1]];
            
            aicam_bool_t should_swap = AICAM_FALSE;
            
            if (requires_time_optimized) {
                // RTC wakeup (low power mode): prioritize last connected network (most recent first)
                // If last_connected_time is same, prefer higher RSSI
                if (net1->last_connected_time < net2->last_connected_time) {
                    should_swap = AICAM_TRUE;
                } else if (net1->last_connected_time == net2->last_connected_time && 
                          net1->rssi < net2->rssi) {
                    should_swap = AICAM_TRUE;
                }
            } else {
                // Normal mode: hybrid strategy - prioritize recent connections with good RSSI
                // Score = (last_connected_time > 0 ? 1000 : 0) + RSSI
                int32_t score1 = (net1->last_connected_time > 0 ? 1000 : 0) + net1->rssi;
                int32_t score2 = (net2->last_connected_time > 0 ? 1000 : 0) + net2->rssi;
                if (score1 < score2) {
                    should_swap = AICAM_TRUE;
                }
            }
            
            if (should_swap) {
                uint32_t temp = sorted_indices[j];
                sorted_indices[j] = sorted_indices[j + 1];
                sorted_indices[j + 1] = temp;
            }
        }
    }

    // Update scan results from known networks
    for(uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        network_scan_result_t *known = &g_communication_service.known_networks[i];
        for(uint32_t j = 0; j < g_communication_service.scan_result_count; j++) {
            if (strcmp(g_communication_service.scan_results[j].ssid, known->ssid) == 0) {
                g_communication_service.scan_results[j].is_known = AICAM_TRUE;
            }
        }
    }
    
    // In RTC wakeup mode, try last connected network first without scan verification
    if (!scan_before_connect && requires_time_optimized && g_communication_service.known_network_count > 0) {
        uint32_t last_connected_idx = sorted_indices[0];
        network_scan_result_t *last_connected = &g_communication_service.known_networks[last_connected_idx];
        
        if (last_connected->last_connected_time > 0) {
            LOG_SVC_INFO("RTC wakeup: trying last connected network first: %s (%s)", 
                        last_connected->ssid, last_connected->bssid);
            
            // Try direct connection without scan verification in RTC wakeup mode
            unsigned int bssid_bytes[6];
            if (sscanf(last_connected->bssid, "%02X:%02X:%02X:%02X:%02X:%02X",
                       &bssid_bytes[0], &bssid_bytes[1], &bssid_bytes[2],
                       &bssid_bytes[3], &bssid_bytes[4], &bssid_bytes[5]) == 6) {
                
                // Configure STA interface
                netif_config_t sta_config = {0};
                nm_get_netif_cfg(NETIF_NAME_WIFI_STA, &sta_config);
                
                strncpy(sta_config.wireless_cfg.ssid, last_connected->ssid, sizeof(sta_config.wireless_cfg.ssid) - 1);
                strncpy(sta_config.wireless_cfg.pw, last_connected->password, sizeof(sta_config.wireless_cfg.pw) - 1);
                for (int i = 0; i < 6; i++) {
                    sta_config.wireless_cfg.bssid[i] = (uint8_t)(bssid_bytes[i] & 0xFF);
                }
                sta_config.wireless_cfg.channel = last_connected->channel;
                sta_config.wireless_cfg.security = last_connected->security;
                sta_config.ip_mode = NETIF_IP_MODE_DHCP;
                
                aicam_result_t result = communication_configure_interface(NETIF_NAME_WIFI_STA, &sta_config);
                
                if (result == AICAM_OK) {
                    // In RTC wakeup mode, use shorter timeout for connection check
                    uint32_t timeout_ms = 3000; // 3 seconds for fast connection
                    uint32_t start_time = rtc_get_uptime_ms();
                    
                    while ((rtc_get_uptime_ms() - start_time) < timeout_ms) {
                        if (communication_is_interface_connected(NETIF_NAME_WIFI_STA)) {
                            LOG_SVC_INFO("RTC wakeup: successfully connected to last network: %s (%s)", 
                                        last_connected->ssid, last_connected->bssid);
                            final_ret = AICAM_OK;
                            goto out;
                        }
                        osDelay(100);
                    }
                    
                    LOG_SVC_WARN("RTC wakeup: connection timeout for last network: %s (%s)", 
                                last_connected->ssid, last_connected->bssid);
                    communication_stop_interface(NETIF_NAME_WIFI_STA);
                }
            }
        }
    }
    
    aicam_bool_t saw_driver_busy = AICAM_FALSE;

    // Try to connect to each known network in order
    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        uint32_t idx = sorted_indices[i];
        network_scan_result_t *known = &g_communication_service.known_networks[idx];
        int32_t best_scan = -1;

        if (scan_before_connect && !wifi_scan_contains_ssid(known->ssid)) {
            LOG_SVC_INFO("WiFi SSID \"%s\" not in scan, skip", known->ssid);
            continue;
        }
        if (sl_net_wifi_is_recovering()) {
            LOG_SVC_INFO("WiFi connect aborted: firmware recovery in progress");
            final_ret = AICAM_ERROR_BUSY;
            goto out;
        }

        /* Prefer exact BSSID from the fresh scan; else strongest RSSI for SSID. */
        for (uint32_t j = 0; j < g_communication_service.scan_result_count; j++) {
            network_scan_result_t *scan = &g_communication_service.scan_results[j];
            if (strcmp(scan->ssid, known->ssid) != 0) {
                continue;
            }
            if (strcmp(scan->bssid, known->bssid) == 0) {
                best_scan = (int32_t)j;
                break;
            }
            if (best_scan < 0 ||
                scan->rssi > g_communication_service.scan_results[best_scan].rssi) {
                best_scan = (int32_t)j;
            }
        }
        if (best_scan >= 0) {
            network_scan_result_t *scan = &g_communication_service.scan_results[best_scan];
            memcpy(known->bssid, scan->bssid, sizeof(known->bssid));
            known->rssi = scan->rssi;
            known->channel = scan->channel;
        } else if (scan_before_connect) {
            LOG_SVC_INFO("WiFi SSID \"%s\" has no usable scan BSSID, skip", known->ssid);
            continue;
        }
        
        LOG_SVC_INFO("Trying to connect to: %s (%s), RSSI: %d dBm, Last connected: %u", 
                    known->ssid, known->bssid, known->rssi, known->last_connected_time);

        unsigned int bssid_bytes[6];
        if (sscanf(known->bssid, "%02X:%02X:%02X:%02X:%02X:%02X",
                   &bssid_bytes[0], &bssid_bytes[1], &bssid_bytes[2],
                   &bssid_bytes[3], &bssid_bytes[4], &bssid_bytes[5]) != 6) {
            LOG_SVC_ERROR("Invalid BSSID: %s", known->bssid);
            continue;
        }

        // Configure STA interface
        netif_config_t sta_config = {0};
        nm_get_netif_cfg(NETIF_NAME_WIFI_STA, &sta_config);
        
        strncpy(sta_config.wireless_cfg.ssid, known->ssid, sizeof(sta_config.wireless_cfg.ssid) - 1);
        strncpy(sta_config.wireless_cfg.pw, known->password, sizeof(sta_config.wireless_cfg.pw) - 1);
        for (int i = 0; i < 6; i++) {
            sta_config.wireless_cfg.bssid[i] = (uint8_t)(bssid_bytes[i] & 0xFF);
        }
        sta_config.wireless_cfg.channel = known->channel;
        sta_config.wireless_cfg.security = known->security;
        sta_config.ip_mode = NETIF_IP_MODE_DHCP;

        if (wifi_user_op_active()) {
            LOG_SVC_INFO("Auto connect aborted: user STA op in progress");
            final_ret = AICAM_ERROR_BUSY;
            goto out;
        }

        aicam_result_t result = communication_configure_interface(NETIF_NAME_WIFI_STA, &sta_config);
        
        if (result == AICAM_OK) {
            uint64_t timeout_ms = 3000;
            uint64_t start_time = rtc_get_uptime_ms();
            
            while ((rtc_get_uptime_ms() - start_time) < timeout_ms) {
                if (wifi_user_op_active()) {
                    LOG_SVC_INFO("Auto connect aborted during wait: user STA op");
                    final_ret = AICAM_ERROR_BUSY;
                    goto out;
                }
                if (communication_is_interface_connected(NETIF_NAME_WIFI_STA)) {
                    LOG_SVC_INFO("Successfully connected to: %s (%s)", known->ssid, known->bssid);
                    final_ret = AICAM_OK;
                    goto out;
                }
                osDelay(100);
            }

            if (wifi_user_op_active()) {
                final_ret = AICAM_ERROR_BUSY;
                goto out;
            }
            if (communication_is_interface_connected(NETIF_NAME_WIFI_STA)) {
                final_ret = AICAM_OK;
                goto out;
            }
            
            LOG_SVC_WARN("Connection timeout for: %s (%s)", known->ssid, known->bssid);
            communication_stop_interface(NETIF_NAME_WIFI_STA);
        } else {
            /* SL_STATUS_BUSY (0x4) while firmware recovery / driver mutex held
             * — do not collapse this into NOT_FOUND/"no credentials". */
            if (result == AICAM_ERROR_BUSY || (int)result == 0x4) {
                saw_driver_busy = AICAM_TRUE;
            }
            LOG_SVC_ERROR("Failed to configure interface for: %s (%s), error: %d", 
                         known->ssid, known->bssid, result);
        }
    }
    
    if (saw_driver_busy) {
        LOG_SVC_INFO("WiFi connect deferred: driver busy (e.g. firmware recovery)");
        final_ret = AICAM_ERROR_BUSY;
        goto out;
    }
    LOG_SVC_INFO("Failed to connect to any known network");
    final_ret = AICAM_ERROR_NOT_FOUND;
out:
    if (s_wifi_connect_internal > 0) {
        s_wifi_connect_internal--;
    }
    return final_ret;
}

static void background_scan_task(void *argument)
{
    (void)argument;
    for (;;) {
        uint32_t ev = osEventFlagsWait(g_communication_service.background_events,
                                       BACKGROUND_EVT_SCAN, osFlagsWaitAny, osWaitForever);
        if (ev & BACKGROUND_EVT_SCAN) {
            aicam_result_t result = communication_start_network_scan(NULL);
            if (result != AICAM_OK) {
                LOG_SVC_ERROR("Failed to start network scan: %d", result);
            }
        }
    }
}

/* Runs the startup connection decision on its own thread (large stack). The
 * startup-timeout timer callback only sets the event flag; the decision path
 * (switch -> netif up, can block up to 30 s + deep libmorse calls + printf)
 * must not run on the small timer thread, nor share the scan thread (scan
 * blocks ~3 s and would be starved while the decision blocks). */
static void startup_decision_task(void *argument)
{
    (void)argument;
    for (;;) {
        uint32_t ev = osEventFlagsWait(g_communication_service.background_events,
                                       BACKGROUND_EVT_DECISION, osFlagsWaitAny, osWaitForever);
        if ((ev & BACKGROUND_EVT_DECISION) && !g_communication_service.startup_decision_made) {
            LOG_SVC_WARN("Startup timeout (%u ms) reached, forcing connection decision", STARTUP_TIMEOUT_MS);
            LOG_SVC_INFO("Ready status at timeout: WiFi=%s, HaLow=%s, Cellular=%s, PoE=%s",
                 g_communication_service.wifi_sta_ready ? "ready" : "waiting",
#if NETIF_WIFI_HALOW_IS_ENABLE
                 g_communication_service.halow_ready ? "ready" : "waiting",
#else
                 "n/a",
#endif
                 g_communication_service.cellular_ready ? "ready" : "waiting",
                 g_communication_service.poe_ready ? "ready" : "waiting");
            make_startup_connection_decision();
        }
    }
}

/* ==================== Link Monitor & Auto Reconnect ==================== */

/* Per-netif intent tracking fed by nm_report_netif_event():
 *  - IF_DOWN (controlled: CLI "ifconfig down", web API, comm switch) sets
 *    user_down and RECONNECT NEVER fires for that netif again until an IF_UP;
 *  - LINK_DOWN (unexpected: cable pulled, router gone, USB unplug, PPP drop)
 *    sets link_lost and arms the reconnect task;
 *  - boot_retry: the startup connect failed (normal boot, not a wake) and
 *    the task retries that netif: a user's preferred type until it is up,
 *    an auto-selected type only while no uplink is connected.
 * An IF_DOWN reported by the reconnect task ITSELF is the failed attempt's
 * own cleanup (try_connect_known_networks() stops the interface it could not
 * join), not a user intent: it must not disarm the retry it belongs to.
 * Ordering is safe: a controlled down that races a link loss may emit
 * LINK_DOWN first, but the trailing IF_DOWN is authoritative. */
typedef struct {
    const char *if_name;        // monitored netif (NULL = unused slot)
    aicam_bool_t user_down;     // controlled IF_DOWN seen, no IF_UP since
    aicam_bool_t link_lost;     // unexpected LINK_DOWN seen, not yet recovered
    aicam_bool_t boot_retry;    // startup connect of this netif failed: retry it
    aicam_bool_t boot_retry_auto; // ...auto-selected type: cancelled once any uplink is up
    uint32_t next_retry_ms;     // kernel tick before which no retry fires
    uint32_t retry_count;
} comm_link_monitor_t;

static comm_link_monitor_t s_link_monitors[MAX_NETWORK_INTERFACES];

static comm_link_monitor_t *comm_link_monitor_find(const char *if_name);

/* True when retrying this netif can never succeed: WiFi with no known
 * network (comm_reconnect_one reports that as AICAM_ERROR_NOT_FOUND, the
 * same code it uses when every known network was tried and failed). */
static aicam_bool_t comm_retry_cannot_succeed(const char *if_name)
{
    return (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 &&
            g_communication_service.known_network_count == 0) ? AICAM_TRUE : AICAM_FALSE;
}

/* Startup connect of `if_name` failed on a normal boot: arm the same
 * per-netif retry the link-loss path uses. A user's preferred type is
 * retried until it is up or the user takes it down. An auto-selected type
 * (no preferred type set) is only retried while NO uplink is connected
 * (comm_boot_retries_cancel_if_online). Either is cancelled by the first
 * controlled IF_DOWN/IF_UP — a user's down wins. */
static void comm_link_monitor_arm_boot_retry(const char *if_name, aicam_bool_t auto_selected)
{
    comm_link_monitor_t *m = comm_link_monitor_find(if_name);
    if (m == NULL || comm_retry_cannot_succeed(if_name)) return;

    communication_service_lock();
    m->boot_retry = AICAM_TRUE;
    m->boot_retry_auto = auto_selected;
    m->link_lost = AICAM_FALSE;
    m->retry_count = 0;
    /* not immediately: the module that just failed gets one interval */
    m->next_retry_ms = osKernelGetTickCount() + g_communication_service.config.reconnect_interval_ms;
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 && s_wifi_outage_start_ms == 0) {
        s_wifi_outage_start_ms = osKernelGetTickCount();
    }
    communication_service_unlock();
    LOG_SVC_INFO("Boot retry armed for %s (every %u ms%s)",
                 if_name, g_communication_service.config.reconnect_interval_ms,
                 auto_selected ? ", while no uplink is connected" : ", until connected");
}

/* Boot retries of AUTO-selected types exist to get the device online. Once
 * any uplink is UP those are left alone; the retry of a user's preferred
 * type keeps going. Driver STATE queries run outside the service lock
 * (they take driver mutexes). */
static void comm_boot_retries_cancel_if_online(void)
{
    aicam_bool_t any = AICAM_FALSE;
    aicam_bool_t online = AICAM_FALSE;
    const char *online_if = NULL;

    communication_service_lock();
    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        if (s_link_monitors[i].boot_retry && s_link_monitors[i].boot_retry_auto) {
            any = AICAM_TRUE;
            break;
        }
    }
    communication_service_unlock();
    if (!any) return;

    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        const char *n = s_link_monitors[i].if_name;
        if (n != NULL && nm_get_netif_state(n) == NETIF_STATE_UP) {
            online = AICAM_TRUE;
            online_if = n;
            break;
        }
    }
    if (!online) return;

    communication_service_lock();
    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        if (s_link_monitors[i].boot_retry && s_link_monitors[i].boot_retry_auto) {
            LOG_SVC_INFO("Boot retry: %s cancelled, %s is connected", s_link_monitors[i].if_name, online_if);
            s_link_monitors[i].boot_retry = AICAM_FALSE;
        }
    }
    communication_service_unlock();
}

static void comm_link_monitor_reset(void)
{
    memset(s_link_monitors, 0, sizeof(s_link_monitors));
    int i = 0;
    s_link_monitors[i++].if_name = NETIF_NAME_WIFI_STA;
#if NETIF_WIFI_HALOW_IS_ENABLE
    s_link_monitors[i++].if_name = NETIF_NAME_WIFI_HALOW;
#endif
#if NETIF_ETH_WAN_IS_ENABLE
    s_link_monitors[i++].if_name = NETIF_NAME_ETH_WAN;
#endif
#if NETIF_4G_CAT1_IS_ENABLE
    s_link_monitors[i++].if_name = NETIF_NAME_4G_CAT1;
#endif
#if NETIF_USB_RNDIS_IS_ENABLE
    s_link_monitors[i++].if_name = NETIF_NAME_USB_RNDIS;
#endif
}

static comm_link_monitor_t *comm_link_monitor_find(const char *if_name)
{
    if (if_name == NULL) return NULL;
    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        if (s_link_monitors[i].if_name != NULL &&
            strcmp(s_link_monitors[i].if_name, if_name) == 0) {
            return &s_link_monitors[i];
        }
    }
    return NULL;
}

static void wifi_user_op_clear(void)
{
    s_wifi_user_op = 0;
    s_wifi_user_op_until_ms = 0;
}

static aicam_bool_t wifi_user_op_active(void)
{
    uint32_t now;

    if (!s_wifi_user_op) {
        return AICAM_FALSE;
    }
    now = osKernelGetTickCount();
    if ((int32_t)(now - s_wifi_user_op_until_ms) >= 0) {
        wifi_user_op_clear();
        return AICAM_FALSE;
    }
    return AICAM_TRUE;
}

/* User/API is taking over a netif: pause auto-retry. For WiFi STA also set
 * s_wifi_user_op so an in-flight try_connect exits without stop_interface. */
static void comm_note_user_netif_op(const char *if_name)
{
    uint32_t hold_ms;

    if (if_name == NULL) return;
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0) {
        hold_ms = g_communication_service.config.connection_timeout_ms;
        if (hold_ms < 3000U) {
            hold_ms = 3000U;
        }
        s_wifi_user_op = 1;
        s_wifi_user_op_until_ms = osKernelGetTickCount() + hold_ms;
    }
    communication_service_lock();
    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        if (s_link_monitors[i].if_name != NULL &&
            strcmp(s_link_monitors[i].if_name, if_name) == 0) {
            s_link_monitors[i].link_lost = AICAM_FALSE;
            s_link_monitors[i].boot_retry = AICAM_FALSE;
            break;
        }
    }
    communication_service_unlock();
}

static aicam_bool_t comm_if_auto_reconnect_active_locked(const char *if_name)
{
    for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
        if (s_link_monitors[i].if_name != NULL &&
            strcmp(s_link_monitors[i].if_name, if_name) == 0) {
            return (s_link_monitors[i].link_lost || s_link_monitors[i].boot_retry)
                       ? AICAM_TRUE : AICAM_FALSE;
        }
    }
    return AICAM_FALSE;
}

static void wifi_note_user_sta_op(void)
{
    comm_note_user_netif_op(NETIF_NAME_WIFI_STA);
}

/* Runs in the reporting driver's context (SDK event thread, W5500 ISR thread,
 * USB thread...): only flip flags under the service lock and poke the
 * reconnect task — no netif calls and no waits here (see the callback
 * contract in netif_manager.h). */
static void comm_netif_event_cb(const char *if_name, netif_event_id_t event,
                                const void *data, void *user_ctx)
{
    (void)data;
    (void)user_ctx;
    aicam_bool_t kick = AICAM_FALSE;

    communication_service_lock();
    comm_link_monitor_t *m = comm_link_monitor_find(if_name);
    if (m != NULL) {
        switch (event) {
            case NETIF_EVT_IF_UP:
                /* Connected again (manual up or our own reconnect): re-arm
                 * auto reconnect for future drops. */
                m->user_down = AICAM_FALSE;
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                m->retry_count = 0;
                if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0) {
                    wifi_user_op_clear();
                    s_wifi_last_ap_tear_ms = 0;
                    s_wifi_outage_start_ms = 0;
                }
                break;
            case NETIF_EVT_IF_DOWN:
                if (osThreadGetId() == g_communication_service.reconnect_task_id &&
                    (m->link_lost || m->boot_retry)) {
                    /* Our own failed attempt cleaning up after itself
                     * (try_connect_known_networks -> stop_interface): the
                     * retry stays armed. Used to read as user intent and
                     * ended the retry after one failed attempt. */
                    break;
                }
                /* User-intended shutdown (CLI / web / type switch): stop
                 * reconnecting, ignore link events until the next IF_UP. */
                m->user_down = AICAM_TRUE;
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                break;
            case NETIF_EVT_LINK_DOWN:
                if (!m->user_down) {
                    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 && !m->link_lost) {
                        s_wifi_outage_start_ms = osKernelGetTickCount();
                    }
                    m->link_lost = AICAM_TRUE;
                    m->next_retry_ms = 0;   // first retry immediately
                    kick = AICAM_TRUE;
                }
                break;
            case NETIF_EVT_LINK_UP:
                /* Driver self-healed (firmware recovery, USB replug). */
                m->link_lost = AICAM_FALSE;
                break;
            default:
                break;  // AP station join/leave: informational only
        }
    }
    communication_service_unlock();

    if (kick && g_communication_service.background_events != NULL) {
        osEventFlagsSet(g_communication_service.background_events, BACKGROUND_EVT_RECONNECT);
    }
}

static aicam_result_t comm_reconnect_one(const char *if_name)
{
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0) {
        /* Align softAP (budgeted) then same-channel scan; full-channel scan
         * that tears softAP is allowed at most once per COMM_WIFI_AP_TEAR_MIN_MS. */
        comm_link_monitor_t *m = comm_link_monitor_find(if_name);
        uint32_t attempt = (m != NULL) ? (m->retry_count + 1U) : 1U;
        aicam_bool_t full_scan = wifi_should_full_scan();

        if (wifi_user_op_active()) {
            LOG_SVC_INFO("WiFi auto reconnect skipped: user STA op in progress");
            return AICAM_ERROR_BUSY;
        }
        /* Firmware recovery owns STA/AP until it finishes re-init. LINK_DOWN
         * at recovery start would otherwise race us into CFG → SL_STATUS_BUSY
         * and a bogus "gave up". Defer until recovering clears; recovery's
         * own LINK_UP (success) or the still-armed link_lost (failure) takes
         * it from there. */
        if (sl_net_wifi_is_recovering()) {
            LOG_SVC_INFO("WiFi auto reconnect deferred: firmware recovery in progress");
            return AICAM_ERROR_BUSY;
        }

        wifi_align_ap_to_last_known();
        LOG_SVC_INFO("WiFi reconnect scan: %s (attempt %u)",
                     full_scan ? "full-channel" : "same-channel",
                     (unsigned)attempt);
        (void)wifi_refresh_scan_results_mode(3000U, full_scan);
        /* Budget after the tear/scan attempt — a failed scan that still
         * bounced softAP must not be free to tear again immediately. */
        if (full_scan) {
            wifi_note_ap_tear();
        }
        if (wifi_user_op_active()) {
            return AICAM_ERROR_BUSY;
        }
        if (sl_net_wifi_is_recovering()) {
            LOG_SVC_INFO("WiFi auto reconnect deferred: firmware recovery started during scan");
            return AICAM_ERROR_BUSY;
        }
        /* Scan just ran above: only join SSIDs that are visible, and reuse
         * that scan cache (do not call wifi_refresh_scan_results again —
         * it is always full-channel and would tear softAP every 5s). */
        return try_connect_known_networks(AICAM_TRUE, AICAM_TRUE);
    }
#if NETIF_ETH_WAN_IS_ENABLE
    if (strcmp(if_name, NETIF_NAME_ETH_WAN) == 0) {
        /* Respect the PoE "auto reconnect" persistent switch. */
        poe_config_persist_t poe_cfg;
        if (json_config_get_poe_config(&poe_cfg) == AICAM_OK && !poe_cfg.auto_reconnect) {
            return AICAM_ERROR_UNAVAILABLE;
        }
        return communication_poe_connect();
    }
#endif
#if NETIF_4G_CAT1_IS_ENABLE
    if (strcmp(if_name, NETIF_NAME_4G_CAT1) == 0) {
        return communication_cellular_connect();
    }
#endif
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (strcmp(if_name, NETIF_NAME_WIFI_HALOW) == 0) {
        /* Idempotent: returns 0 when already up with link, re-joins otherwise. */
        return nm_ctrl_netif_up(NETIF_NAME_WIFI_HALOW);
    }
#endif
#if NETIF_USB_RNDIS_IS_ENABLE
    if (strcmp(if_name, NETIF_NAME_USB_RNDIS) == 0) {
        /* Idempotent: waits for the dongle's UP event inside the driver,
         * fails fast while unplugged so we retry on the next interval. */
        return nm_ctrl_netif_up(NETIF_NAME_USB_RNDIS);
    }
#endif
    return AICAM_ERROR_NOT_SUPPORTED;
}

/* Auto reconnect worker. Attempts run serially and WITHOUT the service lock:
 * the reconnect actions block for seconds inside driver mutexes and call
 * public APIs that lock internally where needed. Retrying forever is
 * intentional — the cable/router may come back hours later; a user-intended
 * IF_DOWN cancels a pending retry via link_lost/user_down. The same worker
 * runs the boot retry (startup connect failed): an auto-selected type's
 * retry is cancelled as soon as any uplink is connected, a user's preferred
 * type keeps being retried. */
static void netif_reconnect_task(void *argument)
{
    (void)argument;
    for (;;) {
        uint32_t ev = osEventFlagsWait(g_communication_service.background_events,
                                       BACKGROUND_EVT_RECONNECT, osFlagsWaitAny,
                                       COMM_RECONNECT_POLL_MS);
        if (!g_communication_service.running ||
            !g_communication_service.config.enable_auto_reconnect) {
            continue;
        }
        if ((ev & osFlagsError) != 0 && ev != (uint32_t)osFlagsErrorTimeout) {
            continue;  // flags object not ready yet — nothing to do
        }

        comm_boot_retries_cancel_if_online();

        for (int i = 0; i < MAX_NETWORK_INTERFACES; i++) {
            comm_link_monitor_t *m = &s_link_monitors[i];
            if (m->if_name == NULL) continue;
            /* link loss: retry unless the user took the netif down. Boot
             * retry: the user_down the failed startup attempt left behind
             * (WiFi stops the interface it could not join) is not a user
             * intent; a real user down clears boot_retry. */
            if (!m->boot_retry && (m->user_down || !m->link_lost)) continue;
            uint32_t now = osKernelGetTickCount();
            if (now < m->next_retry_ms) continue;

            LOG_SVC_INFO("Auto reconnect: %s (attempt %u%s)", m->if_name, m->retry_count + 1,
                         m->boot_retry ? ", boot retry" : "");
            aicam_result_t ret = comm_reconnect_one(m->if_name);

            aicam_bool_t recovered = AICAM_FALSE;
            communication_service_lock();
            if (ret == AICAM_OK) {
                /* The up path reports IF_UP which normally clears this — this
                 * is the belt-and-suspenders for up paths that bypass it. */
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                m->user_down = AICAM_FALSE;
                m->retry_count = 0;
                recovered = AICAM_TRUE;
                LOG_SVC_INFO("Auto reconnect: %s recovered", m->if_name);
            } else if (ret == AICAM_ERROR_NOT_FOUND && comm_retry_cannot_succeed(m->if_name)) {
                /* Nothing to connect with (no known WiFi credentials):
                 * retrying can never succeed — drop out until a fresh event.
                 * NOT_FOUND with known networks means they were all tried
                 * and failed: that is worth another round. */
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                LOG_SVC_WARN("Auto reconnect: %s gave up (no credentials)", m->if_name);
            } else if (ret == AICAM_ERROR_UNAVAILABLE) {
                /* The path itself is switched off (PoE "auto reconnect"
                 * persistent switch) or the hardware is gone: another round
                 * would return the same. */
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                LOG_SVC_WARN("Auto reconnect: %s gave up (unavailable)", m->if_name);
            } else if (ret == AICAM_ERROR_BUSY && wifi_user_op_active() &&
                       strcmp(m->if_name, NETIF_NAME_WIFI_STA) == 0) {
                /* User/API took over STA: drop retry so we do not spin every
                 * poll interval until IF_UP. A later real LINK_DOWN re-arms. */
                m->link_lost = AICAM_FALSE;
                m->boot_retry = AICAM_FALSE;
                LOG_SVC_INFO("Auto reconnect: %s yielded to user STA op", m->if_name);
            } else if (ret == AICAM_ERROR_BUSY && (m->link_lost || m->boot_retry)) {
                /* Driver busy / firmware recovery — keep armed, try again later. */
                m->retry_count++;
                m->next_retry_ms = osKernelGetTickCount() +
                                   g_communication_service.config.reconnect_interval_ms;
                LOG_SVC_INFO("Auto reconnect: %s busy, next try in %u ms",
                             m->if_name,
                             g_communication_service.config.reconnect_interval_ms);
            } else if (m->link_lost || m->boot_retry) {
                /* Still armed (a user IF_DOWN during the blocking attempt
                 * clears both and ends the retry). */
                m->retry_count++;
                m->next_retry_ms = osKernelGetTickCount() +
                                   g_communication_service.config.reconnect_interval_ms;
                LOG_SVC_WARN("Auto reconnect: %s failed (%d), next try in %u ms",
                             m->if_name, ret,
                             g_communication_service.config.reconnect_interval_ms);
            }
            communication_service_unlock();

            if (recovered) {
                /* Minimal fix for boot-retry / auto-reconnect: paths like
                 * HaLow/RNDIS only call nm_ctrl_netif_up and never hit the
                 * existing *_connect helpers that set SERVICE_READY_STA, so
                 * MQTT stayed blocked on flags=0x00000100. Do not clear on
                 * drop or set from IF_UP — leave those to a later change. */
                (void)service_set_sta_ready(AICAM_TRUE);
                device_service_update_communication_type();
            }
        }
    }
}

/**
 * @brief Start network scan
 */
void start_network_scan(void)
{
    osEventFlagsSet(g_communication_service.background_events, BACKGROUND_EVT_SCAN);
}

/* ==================== Helper Functions ==================== */

/**
 * @brief Convert netif_info_t to network_interface_status_t
 */
static void convert_netif_info_to_status(const netif_info_t *netif_info, 
                                       network_interface_status_t *status)
{
    if (!netif_info || !status) return;
    
    memset(status, 0, sizeof(network_interface_status_t));
    
    status->state = netif_info->state;
    status->type = netif_info->type;
    
    if (netif_info->if_name) {
        strncpy(status->if_name, netif_info->if_name, sizeof(status->if_name) - 1);
    }
    
    if (netif_info->type == NETIF_TYPE_WIRELESS) {
        strncpy(status->ssid, netif_info->wireless_cfg.ssid, sizeof(status->ssid) - 1);
        snprintf(status->bssid, sizeof(status->bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 netif_info->wireless_cfg.bssid[0], netif_info->wireless_cfg.bssid[1],
                 netif_info->wireless_cfg.bssid[2], netif_info->wireless_cfg.bssid[3],
                 netif_info->wireless_cfg.bssid[4], netif_info->wireless_cfg.bssid[5]);
        status->rssi = netif_info->rssi;
        status->channel = netif_info->wireless_cfg.channel;
        status->security = (wireless_security_t)netif_info->wireless_cfg.security;
    }
    
    // Convert IP address
    snprintf(status->ip_addr, sizeof(status->ip_addr), "%d.%d.%d.%d",
             netif_info->ip_addr[0], netif_info->ip_addr[1], 
             netif_info->ip_addr[2], netif_info->ip_addr[3]);
    
    // Convert MAC address
    snprintf(status->mac_addr, sizeof(status->mac_addr), "%02X:%02X:%02X:%02X:%02X:%02X",
             netif_info->if_mac[0], netif_info->if_mac[1], netif_info->if_mac[2],
             netif_info->if_mac[3], netif_info->if_mac[4], netif_info->if_mac[5]);

    
    status->connected = (netif_info->state == NETIF_STATE_UP);
}

/**
 * @brief Update network interface list
 */
static aicam_result_t update_interface_list(void)
{
    netif_info_t *netif_list = NULL;
    int netif_count = 0;
    aicam_result_t result = AICAM_OK;
    
    // Get network interface list from netif_manager
    netif_count = nm_get_netif_list(&netif_list);
    if (netif_count < 0) {
        LOG_SVC_ERROR("Failed to get network interface list");
        return AICAM_ERROR;
    }
    
    // Clear existing interface list
    g_communication_service.interface_count = 0;
    
    // Convert and store interface information
    for (int i = 0; i < netif_count && i < MAX_NETWORK_INTERFACES; i++) {
        convert_netif_info_to_status(&netif_list[i], 
                                   &g_communication_service.interfaces[i]);
        g_communication_service.interface_count++;
    }
    
    // Free the netif_list
    nm_free_netif_list(netif_list);
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Updated interface list: %d interfaces", g_communication_service.interface_count);
    }
    
    return result;
}

/**
 * @brief Known-network identity is SSID (credentials), not BSSID.
 * BSSID is a last-seen hint — phone hotspots change it every enable.
 * @param bssid unused, kept for call-site compatibility
 */
static int is_known_network(const char *ssid, const char *bssid)
{
    (void)bssid;
    if (!ssid || ssid[0] == '\0') return -1;

    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        if (strcmp(g_communication_service.known_networks[i].ssid, ssid) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Re-stamp scan_results[].is_known from the known DB (SSID).
 * Reconnect/cancel can leave the cache with is_known=false even though
 * NVS still has the entry — classification reads the flag, not the DB. */
static void scan_results_mark_known_from_db(void)
{
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *scan = &g_communication_service.scan_results[i];
        int idx = is_known_network(scan->ssid, scan->bssid);
        scan->is_known = (idx >= 0) ? AICAM_TRUE : AICAM_FALSE;
        if (idx >= 0) {
            network_scan_result_t *known = &g_communication_service.known_networks[idx];
            known->rssi = scan->rssi;
            known->channel = scan->channel;
            /* Refresh last-seen BSSID so the next join targets the live AP. */
            if (scan->bssid[0] != '\0') {
                memcpy(known->bssid, scan->bssid, sizeof(known->bssid));
            }
        }
    }
}

/**
 * @brief Add connected network to known networks database (one entry per SSID).
 */
static void add_known_network(const network_scan_result_t *network)
{
    int known_index;

    if (!network || network->ssid[0] == '\0') return;

    known_index = is_known_network(network->ssid, network->bssid);
    if (known_index >= 0) {
        network_scan_result_t *known = &g_communication_service.known_networks[known_index];
        known->connected = network->connected;
        known->rssi = network->rssi;
        known->channel = network->channel;
        known->security = network->security;
        known->last_connected_time = rtc_get_timeStamp();
        if (network->bssid[0] != '\0') {
            memcpy(known->bssid, network->bssid, sizeof(known->bssid));
        }
        if (network->password[0] != '\0') {
            strncpy(known->password, network->password, sizeof(known->password) - 1);
            known->password[sizeof(known->password) - 1] = '\0';
        }
        LOG_SVC_DEBUG("Update known network: %s (%s)", known->ssid, known->bssid);
    } else {
        if (g_communication_service.known_network_count >= MAX_KNOWN_NETWORKS) {
            /* Drop oldest slot to make room. */
            for (uint32_t i = 0; i < MAX_KNOWN_NETWORKS - 1; i++) {
                memcpy(&g_communication_service.known_networks[i],
                       &g_communication_service.known_networks[i + 1],
                       sizeof(network_scan_result_t));
            }
            g_communication_service.known_network_count = MAX_KNOWN_NETWORKS - 1;
            memset(&g_communication_service.known_networks[MAX_KNOWN_NETWORKS - 1],
                   0, sizeof(network_scan_result_t));
        }

        network_scan_result_t *known =
            &g_communication_service.known_networks[g_communication_service.known_network_count];
        memset(known, 0, sizeof(*known));
        strncpy(known->ssid, network->ssid, sizeof(known->ssid) - 1);
        strncpy(known->bssid, network->bssid, sizeof(known->bssid) - 1);
        known->rssi = network->rssi;
        known->channel = network->channel;
        known->security = (wireless_security_t)network->security;
        known->connected = network->connected;
        known->is_known = AICAM_TRUE;
        known->last_connected_time = rtc_get_timeStamp();
        strncpy(known->password, network->password, sizeof(known->password) - 1);
        LOG_SVC_DEBUG("Add known network: %s (%s)", known->ssid, known->bssid);
        g_communication_service.known_network_count++;
    }

    /* Same SSID under any BSSID counts as known / connected in the scan cache. */
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *scan = &g_communication_service.scan_results[i];
        if (strcmp(scan->ssid, network->ssid) == 0) {
            scan->is_known = AICAM_TRUE;
            scan->connected = (strcmp(scan->bssid, network->bssid) == 0) ? network->connected
                                                                         : AICAM_FALSE;
            scan->security = network->security;
            if (network->password[0] != '\0') {
                strncpy(scan->password, network->password, sizeof(scan->password) - 1);
            }
            if (scan->connected) {
                scan->channel = network->channel;
                scan->rssi = network->rssi;
                scan->last_connected_time = rtc_get_timeStamp();
            }
        } else if (scan->connected) {
            scan->connected = AICAM_FALSE;
        }
    }

    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Known network upsert: %s (%s), count=%u",
                      network->ssid, network->bssid,
                      g_communication_service.known_network_count);
    }

    save_known_networks_to_nvs();
}

/**
 * @brief Delete network from known networks database (by SSID).
 */
static void delete_known_network(const char *ssid, const char *bssid)
{
    int found_index;

    if (!ssid || ssid[0] == '\0') return;

    LOG_SVC_INFO("Deleting known network: %s (%s)", ssid, bssid ? bssid : "-");

    if (is_connected(ssid, bssid)) {
        LOG_SVC_INFO("Disconnecting from network: %s", ssid);
        aicam_result_t disconnect_result = communication_stop_interface(NETIF_NAME_WIFI_STA);
        if (disconnect_result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to disconnect from network: %d", disconnect_result);
        }
    }

    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        if (strcmp(g_communication_service.scan_results[i].ssid, ssid) == 0) {
            g_communication_service.scan_results[i].is_known = AICAM_FALSE;
            g_communication_service.scan_results[i].connected = AICAM_FALSE;
            g_communication_service.scan_results[i].last_connected_time = 0;
        }
    }

    found_index = is_known_network(ssid, bssid);
    if (found_index >= 0) {
        for (uint32_t i = (uint32_t)found_index; i + 1 < g_communication_service.known_network_count; i++) {
            memcpy(&g_communication_service.known_networks[i],
                   &g_communication_service.known_networks[i + 1],
                   sizeof(network_scan_result_t));
        }
        memset(&g_communication_service.known_networks[g_communication_service.known_network_count - 1],
               0, sizeof(network_scan_result_t));
        g_communication_service.known_network_count--;
        LOG_SVC_INFO("Removed known network SSID: %s (count=%u)",
                     ssid, g_communication_service.known_network_count);
    } else {
        LOG_SVC_WARN("Known network SSID not found: %s", ssid);
    }

    save_known_networks_to_nvs();
}

/**
 * @brief Check if STA is connected to this SSID (BSSID may have rotated).
 */
static aicam_bool_t is_connected(const char *ssid, const char *bssid)
{
    netif_state_t state;
    netif_info_t netif_info;

    (void)bssid;
    if (!ssid || ssid[0] == '\0') return AICAM_FALSE;

    state = nm_get_netif_state(NETIF_NAME_WIFI_STA);
    if (state != NETIF_STATE_UP) {
        return AICAM_FALSE;
    }

    if (nm_get_netif_info(NETIF_NAME_WIFI_STA, &netif_info) != 0) {
        return AICAM_FALSE;
    }
    return (strcmp(netif_info.wireless_cfg.ssid, ssid) == 0) ? AICAM_TRUE : AICAM_FALSE;
}


/**
 * @brief Network scan callback
 */
static void network_scan_callback(int result, wireless_scan_result_t *scan_result)
{
    if (result != 0 || !scan_result) {
        LOG_SVC_ERROR("Network scan failed: %d", result);
        g_communication_service.scan_in_progress = AICAM_FALSE;
        return;
    }
    
    // Store scan results with known/unknown classification
    g_communication_service.scan_result_count = 0;
    for (int i = 0; i < scan_result->scan_count && i < MAX_SCAN_RESULTS; i++) {
        network_scan_result_t *result = &g_communication_service.scan_results[i];
        
        strncpy(result->ssid, scan_result->scan_info[i].ssid, sizeof(result->ssid) - 1);
        snprintf(result->bssid, sizeof(result->bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 scan_result->scan_info[i].bssid[0], scan_result->scan_info[i].bssid[1],
                 scan_result->scan_info[i].bssid[2], scan_result->scan_info[i].bssid[3],
                 scan_result->scan_info[i].bssid[4], scan_result->scan_info[i].bssid[5]);
        
        result->rssi = scan_result->scan_info[i].rssi;
        result->channel = scan_result->scan_info[i].channel;
        result->security = (wireless_security_t)scan_result->scan_info[i].security;
        result->connected = is_connected(result->ssid, result->bssid);
        result->is_known = AICAM_FALSE;
        result->last_connected_time = 0; // Will be updated when connected
        result->password[0] = '\0';
        
        g_communication_service.scan_result_count++;
    }
    scan_results_mark_known_from_db();
    
    g_communication_service.scan_in_progress = AICAM_FALSE;
    g_communication_service.stats.network_scans++;
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Network scan completed: %d networks found", g_communication_service.scan_result_count);
    }
}



/* ==================== Communication Service Implementation ==================== */

aicam_result_t communication_service_init(void *config)
{
    if (g_communication_service.initialized) {
        return AICAM_ERROR_ALREADY_INITIALIZED;
    }
    
    LOG_SVC_INFO("Initializing Communication Service...");
    
    // Initialize context
    memset(&g_communication_service, 0, sizeof(communication_service_context_t));
    
    // Set default configuration
    g_communication_service.config = default_config;
    
    // Apply custom configuration if provided
    if (config) {
        communication_service_config_t *custom_config = (communication_service_config_t *)config;
        g_communication_service.config = *custom_config;
    }
    
    // Load communication and cellular configuration from NVS
    network_service_config_t net_cfg;
    if (json_config_get_network_service_config(&net_cfg) == AICAM_OK) {
        // Apply legacy WiFi region before any WiFi netif init (both netifs DEINIT here,
        // so set takes effect at the next sl_wifi_init). Empty -> keep firmware default (US).
        if (net_cfg.wifi_country_code[0] != '\0') {
            int region_ret = sl_net_wifi_set_region_code(net_cfg.wifi_country_code);
            if (region_ret == SL_STATUS_OK) {
                LOG_SVC_INFO("WiFi region applied from NVS: %s", net_cfg.wifi_country_code);
            } else {
                LOG_SVC_WARN("WiFi region '%s' not applied (ret=%d)", net_cfg.wifi_country_code, region_ret);
            }
        }

        // Load communication type preferences (normalize COMM_PREF vs COMM_TYPE encoding)
        g_communication_service.preferred_type =
            comm_nvs_to_comm_type(net_cfg.preferred_comm_type);
        g_communication_service.config.preferred_type = g_communication_service.preferred_type;
        g_communication_service.config.enable_auto_priority = net_cfg.enable_auto_priority;
        
        // Load cellular settings
        strncpy(g_communication_service.cellular_settings.apn, net_cfg.cellular.apn, 
                sizeof(g_communication_service.cellular_settings.apn) - 1);
        strncpy(g_communication_service.cellular_settings.username, net_cfg.cellular.username,
                sizeof(g_communication_service.cellular_settings.username) - 1);
        strncpy(g_communication_service.cellular_settings.password, net_cfg.cellular.password,
                sizeof(g_communication_service.cellular_settings.password) - 1);
        strncpy(g_communication_service.cellular_settings.pin_code, net_cfg.cellular.pin_code,
                sizeof(g_communication_service.cellular_settings.pin_code) - 1);
        g_communication_service.cellular_settings.authentication = net_cfg.cellular.authentication;
        g_communication_service.cellular_settings.enable_roaming = net_cfg.cellular.enable_roaming;
        g_communication_service.cellular_settings.operator = net_cfg.cellular.operator;
        strncpy(g_communication_service.cellular_settings.plmn, net_cfg.cellular.plmn,
                sizeof(g_communication_service.cellular_settings.plmn) - 1);
        g_communication_service.cellular_settings.plmn[sizeof(g_communication_service.cellular_settings.plmn) - 1] = '\0';
        
        LOG_SVC_INFO("Loaded communication config from NVS: preferred_type=%d, auto_priority=%d",
                     g_communication_service.preferred_type,
                     g_communication_service.config.enable_auto_priority);
        
        if (net_cfg.cellular.apn[0] != '\0') {
            LOG_SVC_INFO("Loaded cellular config from NVS: APN=%s", net_cfg.cellular.apn);
        }
    }
    
    // Register network interface manager (framework only, fast < 2s)
    netif_manager_register();
    g_communication_service.netif_manager_registered = AICAM_TRUE;

    // Subscribe to netif link events (reported from driver contexts) — feeds
    // the link-loss auto reconnect task; see comm_netif_event_cb
    comm_link_monitor_reset();
    if (nm_subscribe_netif_event(comm_netif_event_cb, NULL) != AICAM_OK) {
        LOG_SVC_WARN("Failed to subscribe netif events (auto reconnect disabled)");
    }

    // Initialize network interface initialization manager
    aicam_result_t result = netif_init_manager_framework_init();
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to initialize netif init manager: %d", result);
        return result;
    }

    // Get wakeup flag directly from U0 module (doesn't require system_service to be initialized)
    uint32_t wakeup_flag = 0;
    int ret = u0_module_get_wakeup_flag(&wakeup_flag);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get wakeup flag: %d", ret);
        return ret;
    }
    
    // Check if wakeup source requires time-optimized mode (disable AP for faster startup)
    wakeup_source_type_t wakeup_source = system_service_get_wakeup_source_type();
    aicam_bool_t requires_time_optimized = system_service_requires_time_optimized_mode(wakeup_source);
    
    // If time-optimized mode is required, disable AP for faster startup
    if (requires_time_optimized) {
        g_communication_service.config.auto_start_wifi_ap = AICAM_FALSE;
        // STA-only boot: skip the fw < 2.16.5 DHCP-server compat check (the
        // version query, and on old firmware an NWP re-init). Still checked
        // before the AP if it is ever initialized.
        sl_net_netif_skip_fw_dhcps_compat_check();
        LOG_SVC_INFO("Time-optimized mode detected (wakeup source: %d), disabling AP for faster startup", wakeup_source);
    }
    
    // Register WiFi AP initialization configuration
    netif_init_config_t ap_config = {
        .if_name = NETIF_NAME_WIFI_AP,
        .state = NETIF_INIT_STATE_IDLE,
        .priority = NETIF_INIT_PRIORITY_HIGH,      // High priority
        .auto_up = AICAM_FALSE,                     // Auto bring up after init
        .async = AICAM_TRUE,                       // Asynchronous initialization
        .callback = on_wifi_ap_ready
    };
    result = netif_init_manager_register(&ap_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register WiFi AP init config: %d", result);
    }
    
    // Register WiFi STA initialization configuration
    netif_init_config_t sta_config = {
        .if_name = NETIF_NAME_WIFI_STA,
        .state = NETIF_INIT_STATE_IDLE,
        .priority = NETIF_INIT_PRIORITY_NORMAL,    // Normal priority
        .auto_up = AICAM_FALSE,                    // Manual bring up (after connect)
        .async = AICAM_TRUE,                       // Asynchronous initialization
        .callback = on_wifi_sta_ready
    };
    result = netif_init_manager_register(&sta_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register WiFi STA init config: %d", result);
    }

#if NETIF_WIFI_HALOW_IS_ENABLE
    g_communication_service.halow_available = AICAM_TRUE;

    netif_init_config_t halow_config = {
        .if_name = NETIF_NAME_WIFI_HALOW,
        .state = NETIF_INIT_STATE_IDLE,
        .priority = NETIF_INIT_PRIORITY_NORMAL,
        .auto_up = AICAM_FALSE,
        .async = AICAM_TRUE,
        .callback = on_halow_ready
    };
    result = netif_init_manager_register(&halow_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register HaLow init config: %d", result);
        g_communication_service.halow_available = AICAM_FALSE;
    } else {
        LOG_SVC_INFO("HaLow module registered");
    }
#endif
    
#if NETIF_4G_CAT1_IS_ENABLE
    // Register Cellular/4G initialization configuration
    netif_init_config_t cellular_config = {
        .if_name = NETIF_NAME_4G_CAT1,
        .state = NETIF_INIT_STATE_IDLE,
        .priority = NETIF_INIT_PRIORITY_NORMAL,    // Normal priority
        .auto_up = AICAM_FALSE,                    // Manual bring up (after config)
        .async = AICAM_TRUE,                       // Asynchronous initialization
        .callback = on_cellular_ready
    };
    result = netif_init_manager_register(&cellular_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register Cellular init config: %d", result);
    } else {
   
        LOG_SVC_INFO("Cellular/4G module registered");
    }
#endif

#if NETIF_ETH_WAN_IS_ENABLE
    // Register PoE/Ethernet initialization configuration
    netif_init_config_t poe_config = {
        .if_name = NETIF_NAME_ETH_WAN,
        .state = NETIF_INIT_STATE_IDLE,
        .priority = NETIF_INIT_PRIORITY_HIGH,      // High priority (PoE is highest)
        .auto_up = AICAM_FALSE,                     // Auto bring up when detected
        .async = AICAM_TRUE,                       // Asynchronous initialization
        .callback = on_poe_ready
    };
    result = netif_init_manager_register(&poe_config);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to register PoE init config: %d", result);
    } else {

        LOG_SVC_INFO("PoE/Ethernet module registered");
    }
#endif
    
    // Initialize statistics
    memset(&g_communication_service.stats, 0, sizeof(communication_service_stats_t));
    
    // Initialize type info cache
    update_type_info_cache();
    
    g_communication_service.initialized = AICAM_TRUE;
    g_communication_service.state = SERVICE_STATE_INITIALIZED;

    LOG_SVC_INFO("Communication Service initialized");

    return AICAM_OK;
}

/* Map a communication type to its netif interface name.
 * Returns NULL for COMM_TYPE_NONE / unknown. */
static const char *netif_name_for_comm_type(communication_type_t type)
{
    switch (type) {
    case COMM_TYPE_WIFI:     return NETIF_NAME_WIFI_STA;
    case COMM_TYPE_HALOW:    return NETIF_NAME_WIFI_HALOW;
    case COMM_TYPE_CELLULAR: return NETIF_NAME_4G_CAT1;
    case COMM_TYPE_POE:      return NETIF_NAME_ETH_WAN;
    default:                 return NULL;
    }
}

/* Wake-capture fast-fail: if we're on the single-required-netif path and this
 * callback (for the required type) reports init failure, raise the
 * NETIF_ALL_FAILED signal so the upload-coordinator's network wait aborts
 * immediately instead of timing out. */
static void comm_check_required_netif_failed(communication_type_t type, aicam_result_t result)
{
    if (g_communication_service.required_type != COMM_TYPE_NONE &&
        g_communication_service.required_type == type &&
        result != AICAM_OK) {
        LOG_SVC_WARN("Required netif %s failed (result=%d) - signalling all-failed",
                     communication_type_to_string(type), result);
        (void)service_set_netif_all_failed(AICAM_TRUE);
    }
}

/* Set the required netif for the wake-capture path. When non-NONE,
 * communication_service_start() brings up only this netif instead of all
 * auto_start_* interfaces. Called by service_start() before start() when the
 * capture-upload config specifies a particular upload network. */
void communication_service_set_required_type(communication_type_t type)
{
    g_communication_service.required_type = type;
    LOG_SVC_INFO("Required wake-capture netif set: %s",
                 type == COMM_TYPE_NONE ? "default(all)" : communication_type_to_string(type));
}

aicam_result_t communication_service_start(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_communication_service.running) {
        return AICAM_ERROR_ALREADY_INITIALIZED;
    }
    
    LOG_SVC_INFO("Starting Communication Service...");
    
    // Update interface list
    // update_interface_list();

    // Load known networks from NVS
    aicam_result_t load_result = load_known_networks_from_nvs();
    if (load_result == AICAM_OK) {
        LOG_SVC_INFO("Loaded known networks from NVS successfully");
    } else {
        LOG_SVC_WARN("Failed to load known networks from NVS: %d", load_result);
    }
    
    g_communication_service.running = AICAM_TRUE;
    g_communication_service.state = SERVICE_STATE_RUNNING;
    
    // Reset startup state
    g_communication_service.wifi_sta_ready = AICAM_FALSE;
#if NETIF_WIFI_HALOW_IS_ENABLE
    g_communication_service.halow_ready = AICAM_FALSE;
    g_communication_service.halow_init_started = AICAM_FALSE;
#endif
    g_communication_service.cellular_ready = AICAM_FALSE;
#if NETIF_4G_CAT1_IS_ENABLE
    g_communication_service.cellular_init_started = AICAM_FALSE;
#endif
    g_communication_service.poe_ready = AICAM_FALSE;
    g_communication_service.startup_decision_made = AICAM_FALSE;
    g_communication_service.startup_begin_time = rtc_get_uptime_ms();

#if NETIF_4G_CAT1_IS_ENABLE
    comm_reload_preferred_type_from_nvs();
#endif

    /* Wake-capture fast path: if a specific upload netif is required, restrict
     * auto_start to ONLY that netif and set it as preferred, then fall through
     * to the normal start logic (timer + init + decision). This way only one
     * netif initializes (saving the multi-second bring-up of the others), but
     * make_startup_connection_decision still runs to actually CONNECT it
     * (which is what sets SERVICE_READY_STA). Without this, init alone never
     * triggers a connect → upload wait times out. */
    if (g_communication_service.required_type != COMM_TYPE_NONE) {
        communication_type_t req = g_communication_service.required_type;
        const char *if_name = netif_name_for_comm_type(req);
        if (if_name) {
            LOG_SVC_INFO("Wake-capture fast path: restricting to %s",
                         communication_type_to_string(req));
            /* Only the required netif auto-starts; AP never needed on a
             * capture wake (essential-only sources, not BUTTON_LONG). */
            g_communication_service.config.auto_start_wifi_ap  = AICAM_FALSE;
            g_communication_service.config.auto_start_wifi_sta = (req == COMM_TYPE_WIFI)     ? AICAM_TRUE : AICAM_FALSE;
            g_communication_service.config.auto_start_halow    = (req == COMM_TYPE_HALOW)    ? AICAM_TRUE : AICAM_FALSE;
            g_communication_service.config.auto_start_cellular = (req == COMM_TYPE_CELLULAR) ? AICAM_TRUE : AICAM_FALSE;
            g_communication_service.config.auto_start_poe      = (req == COMM_TYPE_POE)      ? AICAM_TRUE : AICAM_FALSE;
            /* Preferred = required so the decision connects this type. */
            g_communication_service.preferred_type = req;
            g_communication_service.config.preferred_type = (uint32_t)req;
            /* Mark the non-required ready flags TRUE so check_all_ready_and_decide
             * doesn't wait on interfaces we won't start (belt-and-suspenders,
             * since their auto_start is now false). */
            if (req != COMM_TYPE_WIFI)     g_communication_service.wifi_sta_ready = AICAM_TRUE;
            if (req != COMM_TYPE_HALOW)    g_communication_service.halow_ready = AICAM_TRUE;
            if (req != COMM_TYPE_CELLULAR) g_communication_service.cellular_ready = AICAM_TRUE;
            if (req != COMM_TYPE_POE)      g_communication_service.poe_ready = AICAM_TRUE;
            /* fall through to normal start (timer + init + decision) */
        } else {
            LOG_SVC_WARN("Required comm type %d has no netif name - signalling all-failed",
                         (int)req);
            (void)service_set_netif_all_failed(AICAM_TRUE);
        }
    }
    
    // Create startup timeout timer
    if (g_communication_service.startup_timeout_timer == NULL) {
        g_communication_service.startup_timeout_timer = osTimerNew(
            startup_timeout_callback, osTimerOnce, NULL, NULL);
    }
    if (g_communication_service.startup_timeout_timer != NULL) {
        osTimerStart(g_communication_service.startup_timeout_timer, STARTUP_TIMEOUT_MS);
        LOG_SVC_INFO("Startup timeout timer started (%u ms)", STARTUP_TIMEOUT_MS);
    }

    // Background scan task (scan blocks ~3 s, keep it isolated from the decision)
    const osThreadAttr_t scan_task_attr = {
        .name = "BackgroundScanTask",
        .stack_size = sizeof(background_scan_task_stack),
        .stack_mem = background_scan_task_stack,
        .priority = osPriorityBelowNormal,
    };
    // Startup decision task (connect path blocks up to 30 s, needs large stack)
    const osThreadAttr_t decision_task_attr = {
        .name = "StartupDecisionTask",
        .stack_size = sizeof(startup_decision_task_stack),
        .stack_mem = startup_decision_task_stack,
        .priority = osPriorityNormal,
    };
    // Auto reconnect task (netif up paths block for seconds, large stack)
    const osThreadAttr_t reconnect_task_attr = {
        .name = "NetifReconnectTask",
        .stack_size = sizeof(netif_reconnect_task_stack),
        .stack_mem = netif_reconnect_task_stack,
        .priority = osPriorityBelowNormal,
    };
    g_communication_service.background_events = osEventFlagsNew(NULL);
    if (g_communication_service.background_events != NULL) {
        g_communication_service.scan_task_id = osThreadNew(background_scan_task, NULL, &scan_task_attr);
        g_communication_service.decision_task_id = osThreadNew(startup_decision_task, NULL, &decision_task_attr);
        g_communication_service.reconnect_task_id = osThreadNew(netif_reconnect_task, NULL, &reconnect_task_attr);
    }

    g_communication_service.running = AICAM_TRUE;
    g_communication_service.state = SERVICE_STATE_RUNNING;
    
    // Start asynchronous network interface initialization (non-blocking)
    if (g_communication_service.config.auto_start_wifi_ap) {
        LOG_SVC_INFO("Starting async WiFi AP initialization...");
        aicam_result_t ap_result = netif_init_manager_init_async(NETIF_NAME_WIFI_AP);
        if (ap_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to start WiFi AP initialization: %d", ap_result);
        }
    }
    
    if (g_communication_service.config.auto_start_wifi_sta) {
        LOG_SVC_INFO("Starting async WiFi STA initialization...");
        aicam_result_t sta_result = netif_init_manager_init_async(NETIF_NAME_WIFI_STA);
        if (sta_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to start WiFi STA initialization: %d", sta_result);
        }
        // Note: try_connect_known_networks() will be called in on_wifi_sta_ready() callback
    }

#if NETIF_4G_CAT1_IS_ENABLE
#if NETIF_WIFI_HALOW_IS_ENABLE
    aicam_bool_t cellular_first = comm_prefers_cellular_over_halow_init();
#else
    /* HaLow not compiled in - Cellular has no competitor, auto-start if configured */
    aicam_bool_t cellular_first = AICAM_TRUE;
#endif
#elif NETIF_WIFI_HALOW_IS_ENABLE
    aicam_bool_t cellular_first = AICAM_FALSE;
#endif

#if NETIF_4G_CAT1_IS_ENABLE
    /* Only init 4G at boot when explicitly preferred; HaLow-first uses on_halow_ready fallback. */
    if (g_communication_service.config.auto_start_cellular && cellular_first) {
        LOG_SVC_INFO("Starting async Cellular/4G initialization (preferred)...");
        g_communication_service.cellular_init_started = AICAM_TRUE;
        aicam_result_t cellular_result = netif_init_manager_init_async(NETIF_NAME_4G_CAT1);
        if (cellular_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to start Cellular initialization: %d", cellular_result);
            g_communication_service.cellular_init_started = AICAM_FALSE;
            g_communication_service.cellular_ready = AICAM_TRUE;
#if NETIF_WIFI_HALOW_IS_ENABLE
            if (cellular_first) {
                (void)comm_start_halow_init_fallback(
                    "Cellular init task failed to start, trying fallback HaLow initialization...");
            }
#endif
        }
    }
#endif

#if NETIF_WIFI_HALOW_IS_ENABLE
    /* PoE and HaLow share EXTI15 (PD15 vs PA15) - hardware-exclusive, so only
     * start the higher-priority one: PoE first, unless preferred_type is HaLow. */
    aicam_bool_t halow_suppressed = AICAM_FALSE;
#if NETIF_ETH_WAN_IS_ENABLE
    halow_suppressed = g_communication_service.config.auto_start_poe &&
                       g_communication_service.preferred_type != COMM_TYPE_HALOW;
#endif
    if (!cellular_first &&
        g_communication_service.config.auto_start_halow &&
        g_communication_service.halow_available && !halow_suppressed) {
        LOG_SVC_INFO("Starting async HaLow initialization...");
        g_communication_service.halow_init_started = AICAM_TRUE;
        aicam_result_t halow_result = netif_init_manager_init_async(NETIF_NAME_WIFI_HALOW);
        if (halow_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to start HaLow initialization: %d", halow_result);
            g_communication_service.halow_init_started = AICAM_FALSE;
            g_communication_service.halow_ready = AICAM_TRUE;
            g_communication_service.halow_initialized = AICAM_FALSE;
            g_communication_service.halow_available = AICAM_FALSE;
        }
    }
#endif

#if NETIF_ETH_WAN_IS_ENABLE
    if (g_communication_service.config.auto_start_poe &&
        g_communication_service.preferred_type != COMM_TYPE_HALOW) {
        LOG_SVC_INFO("Starting async PoE/Ethernet initialization...");
        aicam_result_t poe_result = netif_init_manager_init_async(NETIF_NAME_ETH_WAN);
        if (poe_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to start PoE initialization: %d", poe_result);
        }
    }
#endif
    
    LOG_SVC_INFO("Communication Service started (network interfaces initializing in background)");
    
    return AICAM_OK;
}

aicam_result_t communication_service_stop(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!g_communication_service.running) {
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    LOG_SVC_INFO("Stopping Communication Service...");
    
    // Stop all network interfaces
    for (uint32_t i = 0; i < g_communication_service.interface_count; i++) {
        if (g_communication_service.interfaces[i].connected) {
            communication_stop_interface(g_communication_service.interfaces[i].if_name);
        }
    }
    
    g_communication_service.running = AICAM_FALSE;
    g_communication_service.state = SERVICE_STATE_INITIALIZED;
    
    LOG_SVC_INFO("Communication Service stopped successfully");
    
    return AICAM_OK;
}

aicam_result_t communication_service_deinit(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_OK;
    }
    
    // Stop if running
    if (g_communication_service.running) {
        communication_service_stop();
    }
    
    LOG_SVC_INFO("Deinitializing Communication Service...");
    
    // Unregister network interface manager
    if (g_communication_service.netif_manager_registered) {
        netif_manager_unregister();
        g_communication_service.netif_manager_registered = AICAM_FALSE;
    }
    
    // Reset context
    memset(&g_communication_service, 0, sizeof(communication_service_context_t));
    
    LOG_SVC_INFO("Communication Service deinitialized successfully");
    
    return AICAM_OK;
}

service_state_t communication_service_get_state(void)
{
    return g_communication_service.state;
}

/* ==================== Network Interface Management ==================== */

aicam_result_t communication_get_network_interfaces(network_interface_status_t *interfaces, 
                                                   uint32_t max_count, 
                                                   uint32_t *actual_count)
{
    if (!interfaces || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Update interface list
    update_interface_list();
    
    uint32_t copy_count = (g_communication_service.interface_count < max_count) ? 
                         g_communication_service.interface_count : max_count;
    
    memcpy(interfaces, g_communication_service.interfaces, 
           copy_count * sizeof(network_interface_status_t));
    
    *actual_count = copy_count;
    
    return AICAM_OK;
}

aicam_result_t communication_get_interface_status(const char *if_name, 
                                                 network_interface_status_t *status)
{
    if (!if_name || !status) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    netif_info_t netif_info;
    aicam_result_t result = nm_get_netif_info(if_name, &netif_info);
    if (result != AICAM_OK) {
        return result;
    }
    
    convert_netif_info_to_status(&netif_info, status);
    
    return AICAM_OK;
}

aicam_bool_t communication_is_interface_connected(const char *if_name)
{
    if (!if_name) {
        return AICAM_FALSE;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_FALSE;
    }

    if (sl_net_wifi_is_recovering() &&
        (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 ||
         strcmp(if_name, NETIF_NAME_WIFI_AP) == 0)) {
        return AICAM_FALSE;
    }

    /* Read local lwIP/netif state directly — avoids heavy SPI firmware queries
     * (get_firmware_version/get_channel) on every 1s AP-sleep poll. */
    return (nm_get_netif_state(if_name) == NETIF_STATE_UP) ? AICAM_TRUE : AICAM_FALSE;
}

aicam_bool_t communication_if_is_auto_reconnecting(const char *if_name)
{
    aicam_bool_t active;

    if (!if_name || !g_communication_service.initialized) {
        return AICAM_FALSE;
    }
    communication_service_lock();
    active = comm_if_auto_reconnect_active_locked(if_name);
    communication_service_unlock();
    return active;
}

aicam_bool_t communication_type_is_auto_reconnecting(communication_type_t type)
{
    if (!g_communication_service.initialized) {
        return AICAM_FALSE;
    }
    switch (type) {
        case COMM_TYPE_WIFI:
            return communication_if_is_auto_reconnecting(NETIF_NAME_WIFI_STA);
#if NETIF_WIFI_HALOW_IS_ENABLE
        case COMM_TYPE_HALOW:
            return communication_if_is_auto_reconnecting(NETIF_NAME_WIFI_HALOW);
#endif
        case COMM_TYPE_CELLULAR: {
            aicam_bool_t active = AICAM_FALSE;
#if NETIF_4G_CAT1_IS_ENABLE
            active = communication_if_is_auto_reconnecting(NETIF_NAME_4G_CAT1);
#endif
#if NETIF_USB_RNDIS_IS_ENABLE
            if (!active) {
                active = communication_if_is_auto_reconnecting(NETIF_NAME_USB_RNDIS);
            }
#endif
            return active;
        }
#if NETIF_ETH_WAN_IS_ENABLE
        case COMM_TYPE_POE:
            return communication_if_is_auto_reconnecting(NETIF_NAME_ETH_WAN);
#endif
        default:
            return AICAM_FALSE;
    }
}

aicam_bool_t communication_any_auto_reconnecting(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_FALSE;
    }
    if (communication_type_is_auto_reconnecting(COMM_TYPE_WIFI)) {
        return AICAM_TRUE;
    }
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (communication_type_is_auto_reconnecting(COMM_TYPE_HALOW)) {
        return AICAM_TRUE;
    }
#endif
    if (communication_type_is_auto_reconnecting(COMM_TYPE_CELLULAR)) {
        return AICAM_TRUE;
    }
#if NETIF_ETH_WAN_IS_ENABLE
    if (communication_type_is_auto_reconnecting(COMM_TYPE_POE)) {
        return AICAM_TRUE;
    }
#endif
    return AICAM_FALSE;
}

aicam_result_t communication_cancel_auto_reconnect(communication_type_t type)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    switch (type) {
        case COMM_TYPE_WIFI:
            comm_note_user_netif_op(NETIF_NAME_WIFI_STA);
            break;
#if NETIF_WIFI_HALOW_IS_ENABLE
        case COMM_TYPE_HALOW:
            comm_note_user_netif_op(NETIF_NAME_WIFI_HALOW);
            break;
#endif
        case COMM_TYPE_CELLULAR:
#if NETIF_4G_CAT1_IS_ENABLE
            comm_note_user_netif_op(NETIF_NAME_4G_CAT1);
#endif
#if NETIF_USB_RNDIS_IS_ENABLE
            comm_note_user_netif_op(NETIF_NAME_USB_RNDIS);
#endif
            break;
#if NETIF_ETH_WAN_IS_ENABLE
        case COMM_TYPE_POE:
            comm_note_user_netif_op(NETIF_NAME_ETH_WAN);
            break;
#endif
        default:
            return AICAM_ERROR_INVALID_PARAM;
    }
    LOG_SVC_INFO("Auto reconnect cancelled for type %d", (int)type);
    return AICAM_OK;
}

/* Drop auto-retry on every type except `keep`, and bring down netifs we are
 * leaving. Used after the busy-guard so a switch cannot race a still-armed
 * (or just-cancelled) reconnect worker. */
static void communication_prepare_switch_from_others(communication_type_t keep)
{
    if (keep != COMM_TYPE_WIFI) {
        (void)communication_cancel_auto_reconnect(COMM_TYPE_WIFI);
        (void)communication_stop_interface(NETIF_NAME_WIFI_STA);
    }
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (keep != COMM_TYPE_HALOW) {
        (void)communication_cancel_auto_reconnect(COMM_TYPE_HALOW);
    }
#endif
    if (keep != COMM_TYPE_CELLULAR) {
        (void)communication_cancel_auto_reconnect(COMM_TYPE_CELLULAR);
    }
#if NETIF_ETH_WAN_IS_ENABLE
    if (keep != COMM_TYPE_POE) {
        (void)communication_cancel_auto_reconnect(COMM_TYPE_POE);
    }
#endif
}

    
aicam_result_t communication_get_interface_config(const char *if_name, 
                                                 netif_config_t *config)
{
    if (!if_name || !config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    // Get interface configuration using netif_manager
    aicam_result_t result = nm_get_netif_cfg(if_name, config);
    
    if (result != AICAM_OK) {
        g_communication_service.stats.last_error_code = result;
        LOG_SVC_ERROR("Failed to get interface %s configuration: %d", if_name, result);
    } else if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Interface %s configuration retrieved successfully", if_name);
    }
    
    return result;
}

aicam_result_t communication_configure_interface(const char *if_name, 
                                                 netif_config_t *config)
{
    if (!if_name || !config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    /* User/API STA configure: pause auto-retry so we do not stop_interface
     * over the join the user just started. Service-driven joins
     * (try_connect_known_networks / reconnect task) must not set this. */
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 &&
        s_wifi_connect_internal == 0 &&
        osThreadGetId() != g_communication_service.reconnect_task_id) {
        wifi_note_user_sta_op();
    }

    // Use netif_manager standard configuration flow
    // known network password should be filled
    char bssid[18] = {0};
    snprintf(bssid, sizeof(bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
             config->wireless_cfg.bssid[0], config->wireless_cfg.bssid[1],
             config->wireless_cfg.bssid[2], config->wireless_cfg.bssid[3],
             config->wireless_cfg.bssid[4], config->wireless_cfg.bssid[5]);
    int known_index = is_known_network(config->wireless_cfg.ssid, bssid);
    if(known_index >= 0) {
        strncpy(config->wireless_cfg.pw, g_communication_service.known_networks[known_index].password, sizeof(config->wireless_cfg.pw) - 1);
        config->wireless_cfg.security = g_communication_service.known_networks[known_index].security;
    }
    aicam_result_t result = nm_set_netif_cfg(if_name, config);

    // get interface status
    network_interface_status_t status;
    result = communication_get_interface_status(if_name, &status);
    if (result != AICAM_OK) {
        return result;
    }

    // if interface is not connected, start it
    if (status.connected == AICAM_FALSE) {
        result = communication_start_interface(if_name);
        if (result != AICAM_OK) {
            return result;
        }
    }
    
    // Update statistics
    if (result == AICAM_OK) {
        g_communication_service.stats.total_connections++;
        if (g_communication_service.config.enable_debug) {
            LOG_SVC_DEBUG("Interface %s configured successfully", if_name);
        }
    } else {
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;
        LOG_SVC_ERROR("Failed to configure interface %s: %d", if_name, result);
    }

    // if sta is connected, update known networks
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0) {
        //get netif info
        netif_info_t netif_info;
        nm_get_netif_info(if_name, &netif_info);

        //generate scan result
        network_scan_result_t scan_result;
        strncpy(scan_result.ssid, netif_info.wireless_cfg.ssid, sizeof(scan_result.ssid) - 1);
        snprintf(scan_result.bssid, sizeof(scan_result.bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
                 netif_info.wireless_cfg.bssid[0], netif_info.wireless_cfg.bssid[1],
                 netif_info.wireless_cfg.bssid[2], netif_info.wireless_cfg.bssid[3],
                 netif_info.wireless_cfg.bssid[4], netif_info.wireless_cfg.bssid[5]);
        scan_result.rssi = netif_info.rssi;
        scan_result.channel = netif_info.wireless_cfg.channel;
        scan_result.security = netif_info.wireless_cfg.security;
        scan_result.connected = AICAM_TRUE;
        scan_result.is_known = AICAM_TRUE;
        scan_result.last_connected_time = rtc_get_timeStamp();   
        if(strlen(netif_info.wireless_cfg.pw) > 0) {
            strncpy(scan_result.password, netif_info.wireless_cfg.pw, sizeof(scan_result.password) - 1);
            LOG_SVC_DEBUG("Interface %s connected, add known network: %s, password: %s", if_name, scan_result.ssid, scan_result.password);
        }
        else {
            strncpy(scan_result.password, "", sizeof(scan_result.password) - 1);
        }

        LOG_SVC_DEBUG("Interface %s connected, add known network: %s", if_name, scan_result.ssid);
        add_known_network(&scan_result);

        //sta ready
        service_set_sta_ready(AICAM_TRUE);
    }
    
    return result;
}

aicam_result_t communication_start_interface(const char *if_name)
{
    if (!if_name) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    if (osThreadGetId() != g_communication_service.reconnect_task_id &&
        !(strcmp(if_name, NETIF_NAME_WIFI_STA) == 0 && s_wifi_connect_internal != 0) &&
        (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0
#if NETIF_WIFI_HALOW_IS_ENABLE
         || strcmp(if_name, NETIF_NAME_WIFI_HALOW) == 0
#endif
#if NETIF_ETH_WAN_IS_ENABLE
         || strcmp(if_name, NETIF_NAME_ETH_WAN) == 0
#endif
#if NETIF_4G_CAT1_IS_ENABLE
         || strcmp(if_name, NETIF_NAME_4G_CAT1) == 0
#endif
#if NETIF_USB_RNDIS_IS_ENABLE
         || strcmp(if_name, NETIF_NAME_USB_RNDIS) == 0
#endif
         )) {
        comm_note_user_netif_op(if_name);
    }
    
    // start interface
    aicam_result_t result = nm_ctrl_netif_up(if_name);
    if (result != AICAM_OK) {
        return result;
    }
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Interface %s start requested", if_name);
    }
    
    return AICAM_OK;
}

aicam_result_t communication_stop_interface(const char *if_name)
{
    if (!if_name) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // stop interface
    aicam_result_t result = nm_ctrl_netif_down(if_name);
    if (result != AICAM_OK) {
        return result;
    }
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Interface %s stop requested", if_name);
    }
    
    return AICAM_OK;
}

aicam_result_t communication_restart_interface(const char *if_name)
{
    if (!if_name) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Communication service only collects information, does not control interface restart
    LOG_SVC_INFO("Interface %s restart requested (information only)", if_name);
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Interface %s restart request logged", if_name);
    }
    
    return AICAM_OK;
}

aicam_result_t communication_disconnect_network(const char *if_name)
{
    if (!if_name) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    // disconnect network
    aicam_result_t result = communication_stop_interface(if_name);
    if (result != AICAM_OK) {
        return result;
    }

    // get ssid and bssid
    netif_config_t config;
    result = communication_get_interface_config(if_name, &config);
    if (result != AICAM_OK) {
        return result;
    }
    const char* ssid = config.wireless_cfg.ssid;
    char bssid[18];
    snprintf(bssid, sizeof(bssid), "%02X:%02X:%02X:%02X:%02X:%02X",
             config.wireless_cfg.bssid[0], config.wireless_cfg.bssid[1],
             config.wireless_cfg.bssid[2], config.wireless_cfg.bssid[3],
             config.wireless_cfg.bssid[4], config.wireless_cfg.bssid[5]);

    LOG_SVC_INFO("Disconnecting network: %s (%s)", ssid, bssid);


    // update scan results and known networks
    for(uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        if(strcmp(g_communication_service.scan_results[i].ssid, ssid) == 0 &&
           strcmp(g_communication_service.scan_results[i].bssid, bssid) == 0) {
            g_communication_service.scan_results[i].connected = AICAM_FALSE;
        }
    }

    for(uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        if(strcmp(g_communication_service.known_networks[i].ssid, ssid) == 0 &&
           strcmp(g_communication_service.known_networks[i].bssid, bssid) == 0) {
            g_communication_service.known_networks[i].connected = AICAM_FALSE;
        }
    }

    return AICAM_OK;
}


/* ==================== Network Scanning ==================== */

aicam_result_t communication_start_network_scan(wireless_scan_callback_t callback)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_communication_service.scan_in_progress) {
        return AICAM_ERROR_BUSY;
    }
    
    g_communication_service.scan_in_progress = AICAM_TRUE;

    aicam_result_t result = nm_wireless_update_scan_result(3000);
    if (result != AICAM_OK) {
        g_communication_service.scan_in_progress = AICAM_FALSE;
        g_communication_service.stats.last_error_code = result;
        return result;
    }

    network_scan_callback(0, nm_wireless_get_scan_result());
    
    // aicam_result_t result = nm_wireless_start_scan(callback ? callback : network_scan_callback);
    // if (result != AICAM_OK) {
    //     g_communication_service.scan_in_progress = AICAM_FALSE;
    //     g_communication_service.stats.last_error_code = result;
    //     return result;
    // }
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Network scan started");
    }
    
    return AICAM_OK;
}

aicam_bool_t communication_is_scan_in_progress(void)
{
    return g_communication_service.scan_in_progress;
}

aicam_result_t communication_get_scan_results(network_scan_result_t *results,
                                             uint32_t max_count, 
                                             uint32_t *actual_count)
{
    if (!results || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    uint32_t copy_count = (g_communication_service.scan_result_count < max_count) ? 
                         g_communication_service.scan_result_count : max_count;
    
    memcpy(results, g_communication_service.scan_results, 
           copy_count * sizeof(network_scan_result_t));
    
    *actual_count = copy_count;
    
    return AICAM_OK;
}

aicam_result_t communication_get_classified_scan_results(classified_scan_results_t *results)
{
    if (!results) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Clear results
    memset(results, 0, sizeof(classified_scan_results_t));

    /* Reconnect/cancel may leave is_known=false on an otherwise matching
     * SSID+BSSID entry — rematch against the known DB before classifying. */
    scan_results_mark_known_from_db();
    
    // Classify scan results
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *scan_result = &g_communication_service.scan_results[i];
        
        if (scan_result->is_known) {
            // Add to known networks
            if (results->known_count < MAX_KNOWN_NETWORKS) {
                results->known_networks[results->known_count] = *scan_result;
                results->known_count++;
            }
        } else {
            // Add to unknown networks
            if (results->unknown_count < MAX_UNKNOWN_NETWORKS) {
                results->unknown_networks[results->unknown_count] = *scan_result;
                results->unknown_count++;
            }
        }
    }

    //updtae known networks
    for(uint32_t i = 0; i < results->known_count; i++) {
        results->known_networks[i].connected = is_connected(results->known_networks[i].ssid, results->known_networks[i].bssid);
    }
    
    return AICAM_OK;
}

aicam_result_t communication_get_known_networks(network_scan_result_t *results, 
                                               uint32_t max_count, 
                                               uint32_t *actual_count)
{
    if (!results || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    uint32_t count = 0;
    
    // Get known networks from scan results
    for (uint32_t i = 0; i < g_communication_service.scan_result_count && count < max_count; i++) {
        network_scan_result_t *scan_result = &g_communication_service.scan_results[i];
        
        if (scan_result->is_known) {
            results[count] = *scan_result;
            count++;
        }
    }
    
    *actual_count = count;
    
    return AICAM_OK;
}

aicam_result_t communication_get_unknown_networks(network_scan_result_t *results, 
                                                 uint32_t max_count, 
                                                 uint32_t *actual_count)
{
    if (!results || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    uint32_t count = 0;
    
    // Get unknown networks from scan results
    for (uint32_t i = 0; i < g_communication_service.scan_result_count && count < max_count; i++) {
        network_scan_result_t *scan_result = &g_communication_service.scan_results[i];
        
        if (!scan_result->is_known) {
            results[count] = *scan_result;
            count++;
        }
    }
    
    *actual_count = count;
    
    return AICAM_OK;
}

/* ==================== Service Management ==================== */

aicam_result_t communication_get_config(communication_service_config_t *config)
{
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    *config = g_communication_service.config;
    
    return AICAM_OK;
}

aicam_result_t communication_set_config(const communication_service_config_t *config)
{
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    g_communication_service.config = *config;
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Communication service configuration updated");
    }
    
    return AICAM_OK;
}

aicam_result_t communication_get_stats(communication_service_stats_t *stats)
{
    if (!stats) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    *stats = g_communication_service.stats;
    
    return AICAM_OK;
}

aicam_result_t communication_reset_stats(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    memset(&g_communication_service.stats, 0, sizeof(communication_service_stats_t));
    
    if (g_communication_service.config.enable_debug) {
        LOG_SVC_DEBUG("Communication service statistics reset");
    }
    
    return AICAM_OK;
}

aicam_bool_t communication_is_running(void)
{
    return g_communication_service.running;
}

const char* communication_get_version(void)
{
    return COMMUNICATION_SERVICE_VERSION;
}

/* ==================== Startup Connection Decision Implementation ==================== */

// Startup timeout: 30 seconds

/**
 * @brief Startup timeout callback
 * @note Called when startup timeout expires, forces decision
 */
static void startup_timeout_callback(void *argument)
{
    (void)argument;
    
    if (g_communication_service.startup_decision_made) {
        return;
    }
    
    /* Timers run on the tiny ThreadX timer thread: ANY printf/LOG here overflows
     * the stack (newlib printf is deep) and HardFaults (LR=0xEFEFEFEF). No logging,
     * no blocking - just signal the dedicated decision thread which logs and runs. */
    if (g_communication_service.background_events != NULL) {
        osEventFlagsSet(g_communication_service.background_events, BACKGROUND_EVT_DECISION);
    }
}

/**
 * @brief Get highest priority available (hardware present) type
 * @note This checks hardware availability, not connection status
 */
static communication_type_t get_highest_priority_available_type(void)
{
#if NETIF_4G_CAT1_IS_ENABLE && NETIF_WIFI_HALOW_IS_ENABLE
    if (comm_prefers_cellular_over_halow_init() &&
        g_communication_service.cellular_available) {
        return COMM_TYPE_CELLULAR;
    }
#endif

    // Priority: PoE > HaLow > Cellular > WiFi
#if NETIF_ETH_WAN_IS_ENABLE
    if (g_communication_service.poe_available) {
        return COMM_TYPE_POE;
    }
#endif

#if NETIF_WIFI_HALOW_IS_ENABLE
    if (g_communication_service.halow_available) {
        return COMM_TYPE_HALOW;
    }
#endif

#if NETIF_4G_CAT1_IS_ENABLE
    if (g_communication_service.cellular_available) {
        return COMM_TYPE_CELLULAR;
    }
#endif

    // WiFi is always available (built-in)
    return COMM_TYPE_WIFI;
}

/**
 * @brief Make startup connection decision
 * @note Called once when all network interfaces are ready
 * 
 * Logic:
 * 1. If preferred_type is set: only try to connect that type
 * 2. If preferred_type is not set: select by priority (PoE > HaLow > Cellular > WiFi)
 * 3. Connection failure does NOT trigger fallback to other types
 */
#if NETIF_WIFI_HALOW_IS_ENABLE
/* Startup-only HaLow connect. Separated from communication_switch_type_sync
 * (the runtime user-switch API) so an AUTO-selected HaLow is not treated as a
 * user-chosen type: no selected_type / preferred pinning here - those stay AUTO
 * for an automatic startup choice. */
static aicam_result_t communication_halow_connect_startup(uint32_t timeout_ms,
                                                          aicam_bool_t scan_before_connect)
{
    aicam_result_t connect_result;

    /* HaLow is exclusive: stop PoE (EXTI15 conflict) + 4G */
    communication_stop_conflicting(COMM_TYPE_HALOW);

    if (!netif_init_manager_is_ready(NETIF_NAME_WIFI_HALOW)) {
        if (!g_communication_service.halow_init_started) {
            g_communication_service.halow_init_started = AICAM_TRUE;
            (void)netif_init_manager_init_async(NETIF_NAME_WIFI_HALOW);
        }
        connect_result = netif_init_manager_wait_ready(NETIF_NAME_WIFI_HALOW, timeout_ms);
        if (connect_result == AICAM_OK) {
            g_communication_service.halow_initialized = AICAM_TRUE;
            g_communication_service.halow_available = AICAM_TRUE;
            g_communication_service.halow_ready = AICAM_TRUE;
        }
    } else {
        connect_result = AICAM_OK;
        g_communication_service.halow_initialized = AICAM_TRUE;
        g_communication_service.halow_available = AICAM_TRUE;
        g_communication_service.halow_ready = AICAM_TRUE;
    }

    if (connect_result == AICAM_OK && g_communication_service.halow_initialized) {
        connect_result = apply_halow_config_from_json();

        if (connect_result == AICAM_OK) {
            network_service_config_t net_cfg;
            if (scan_before_connect &&
                json_config_get_network_service_config(&net_cfg) == AICAM_OK &&
                net_cfg.halow_ssid[0] != '\0') {
                if (!halow_scan_contains_ssid(net_cfg.halow_ssid, 0U)) {
                    connect_result = AICAM_ERROR;
                }
            }
        }

        if (connect_result == AICAM_OK) {
            connect_result = (aicam_result_t)nm_ctrl_netif_up(NETIF_NAME_WIFI_HALOW);
        }
    } else if (connect_result == AICAM_OK) {
        connect_result = AICAM_ERROR_UNAVAILABLE;
    }

    if (connect_result == AICAM_OK) {
        g_communication_service.active_type = COMM_TYPE_HALOW;
        (void)service_set_sta_ready(AICAM_TRUE);
        device_service_update_communication_type();
        LOG_SVC_INFO("Successfully connected to HaLow at startup");
    }
    return connect_result;
}
#endif

static void make_startup_connection_decision(void)
{
    if (g_communication_service.startup_decision_made) {
        LOG_SVC_DEBUG("Startup decision already made, skipping");
        return;
    }
    
    g_communication_service.startup_decision_made = AICAM_TRUE;
    
    // Stop timeout timer
    if (g_communication_service.startup_timeout_timer != NULL) {
        osTimerStop(g_communication_service.startup_timeout_timer);
    }

    aicam_bool_t scan_before_connect = comm_should_scan_before_connect();
    
    uint32_t startup_duration = rtc_get_uptime_ms() - g_communication_service.startup_begin_time;
    LOG_SVC_INFO("=== Making startup connection decision (after %u ms) ===", startup_duration);
    LOG_SVC_INFO("Preferred type: %s", communication_type_to_string(g_communication_service.preferred_type));
    LOG_SVC_INFO("Available: WiFi=%s, HaLow=%s, Cellular=%s, PoE=%s",
                 "YES",  // WiFi always available
#if NETIF_WIFI_HALOW_IS_ENABLE
                 g_communication_service.halow_available ? "YES" : "NO",
#else
                 "NO",
#endif
                 g_communication_service.cellular_available ? "YES" : "NO",
                 g_communication_service.poe_available ? "YES" : "NO");
    
    communication_type_t target_type = COMM_TYPE_NONE;
    /* TRUE when the type came from the priority selection (no preferred
     * type, or the preferred one was cleared because its hardware is gone):
     * that connect is only retried while no uplink is connected. */
    aicam_bool_t auto_selected = AICAM_FALSE;
    
    // Case 1: User has set a preferred type
    if (g_communication_service.preferred_type != COMM_TYPE_NONE) {
        target_type = g_communication_service.preferred_type;
        LOG_SVC_INFO("Using user preferred type: %s", communication_type_to_string(target_type));
        
        // Check if preferred type hardware is available
        aicam_bool_t hw_available = AICAM_FALSE;
        switch (target_type) {
            case COMM_TYPE_WIFI:
                hw_available = AICAM_TRUE;  // Always available
                break;
            case COMM_TYPE_HALOW:
#if NETIF_WIFI_HALOW_IS_ENABLE
                hw_available = g_communication_service.halow_available;
#endif
                break;
            case COMM_TYPE_CELLULAR:
                hw_available = g_communication_service.cellular_available;
                break;
            case COMM_TYPE_POE:
                hw_available = g_communication_service.poe_available;
                break;
            default:
                break;
        }
        
        if (!hw_available) {
#if NETIF_4G_CAT1_IS_ENABLE && NETIF_WIFI_HALOW_IS_ENABLE
            if (target_type == COMM_TYPE_CELLULAR &&
                comm_prefers_cellular_over_halow_init()) {
                LOG_SVC_WARN("Preferred Cellular hardware not available, trying HaLow fallback init");
                (void)comm_start_halow_init_fallback(
                    "Cellular unavailable at startup, trying HaLow initialization...");
                /* Keep preferred CELLULAR in NVS; wait for HaLow init before deciding. */
                g_communication_service.startup_decision_made = AICAM_FALSE;
                g_communication_service.halow_ready = AICAM_FALSE;
                return;
            }
#endif
            LOG_SVC_WARN("Preferred type %s hardware not available, auto-fallback",
                        communication_type_to_string(target_type));
            communication_set_preferred_type(COMM_TYPE_NONE);
            target_type = get_highest_priority_available_type();
            auto_selected = AICAM_TRUE;
            LOG_SVC_INFO("Fallback to: %s", communication_type_to_string(target_type));
        }
    }
    // Case 2: No preferred type set, use priority
    else {
        target_type = get_highest_priority_available_type();
        auto_selected = AICAM_TRUE;
        LOG_SVC_INFO("No preferred type, using priority selection: %s", 
                    communication_type_to_string(target_type));
    }
    
    // Set selected type (for UI display)
    g_communication_service.selected_type = target_type;
    LOG_SVC_INFO("Selected type set to: %s", communication_type_to_string(target_type));
    
    // Try to connect the selected type
    aicam_result_t connect_result = AICAM_ERROR;  /* declared at function scope so
                                                   * the wake fast-fail check below
                                                   * can read it after the block */
    aicam_bool_t connect_attempted = AICAM_FALSE; /* a connect call really ran */
    /* Wake paths (wake-capture fast path, low-power time-optimized wake) mean
     * to sleep again soon: they abort fast and must not keep retrying. */
    aicam_bool_t wake_path = (g_communication_service.required_type != COMM_TYPE_NONE ||
                              system_service_requires_time_optimized_mode(
                                  system_service_get_wakeup_source_type()));
    if (target_type != COMM_TYPE_NONE) {
        LOG_SVC_INFO("Attempting to connect %s...", communication_type_to_string(target_type));


        switch (target_type) {
            case COMM_TYPE_WIFI:
                // WiFi needs known networks
                connect_attempted = AICAM_TRUE;
                connect_result = try_connect_known_networks(scan_before_connect, AICAM_FALSE);
                if (connect_result != AICAM_OK) {
                    LOG_SVC_INFO("WiFi: No known networks or connection failed, waiting for user config");
                }
                break;

            case COMM_TYPE_HALOW:
#if NETIF_WIFI_HALOW_IS_ENABLE
                if (g_communication_service.halow_initialized) {
                    /* Startup connect: do NOT use communication_switch_type_sync
                     * (runtime user-switch API) - an AUTO-selected HaLow must not
                     * be pinned as a user-chosen type. */
                    connect_attempted = AICAM_TRUE;
                    connect_result = communication_halow_connect_startup(
                            g_communication_service.config.connection_timeout_ms,
                            scan_before_connect);
                    if (connect_result != AICAM_OK) {
                        LOG_SVC_INFO("HaLow: Connection failed, waiting for user config");
                    }
                } else {
                    LOG_SVC_WARN("HaLow not initialized yet");
                }
#endif
                break;
                
            case COMM_TYPE_CELLULAR:
#if NETIF_4G_CAT1_IS_ENABLE
                if (g_communication_service.cellular_initialized) {
                    connect_attempted = AICAM_TRUE;
                    connect_result = communication_cellular_connect();
                    if (connect_result != AICAM_OK) {
                        LOG_SVC_INFO("Cellular: Connection failed, waiting for user config");
                    }
                } else {
                    LOG_SVC_WARN("Cellular not initialized yet");
                }
#endif
                break;
                
            case COMM_TYPE_POE:
#if NETIF_ETH_WAN_IS_ENABLE
                if (g_communication_service.poe_initialized) {
                    connect_attempted = AICAM_TRUE;
                    connect_result = communication_poe_connect();
                    if (connect_result != AICAM_OK) {
                        LOG_SVC_INFO("PoE: Connection failed (cable not connected?)");
                    }
                } else {
                    LOG_SVC_WARN("PoE not initialized yet");
                }
#endif
                break;
                
            default:
                break;
        }
        
        // Note: We do NOT fallback to other types on failure
        // User must manually switch or configure
        if (connect_result != AICAM_OK) {
            LOG_SVC_INFO("Connection failed for %s, NOT trying other types (by design)",
                        communication_type_to_string(target_type));
            LOG_SVC_INFO("User can configure network or switch type manually");

            /* A failed startup connect reports nothing the reconnect task
             * listens for (every driver reports LINK_DOWN only for "was up,
             * then dropped"), so the device stayed offline until a reboot or
             * manual action. On a normal boot let the task retry this same
             * type: the user's preferred type until it is up, an auto-selected
             * one only while no uplink is connected. */
            if (connect_attempted && !wake_path) {
                const char *retry_if = get_interface_name_for_type(target_type);
                if (retry_if != NULL) {
                    comm_link_monitor_arm_boot_retry(retry_if, auto_selected);
                }
            }
        }
        else {
            aicam_result_t sta_ready_result = service_set_sta_ready(AICAM_TRUE);
            if (sta_ready_result != AICAM_OK) {
                LOG_SVC_ERROR("Failed to set STA ready flag: %d", sta_ready_result);
            }
        }

    }

    /* Fast-fail: if no type was selected (all unavailable) or the connect
     * attempt failed, signal all-failed so the upload-coordinator's network
     * wait aborts immediately instead of timing out 30s for MQTT that can
     * never connect.
     *   - On the single-required-netif wake path (required_type != NONE), always.
     *   - On ANY low-power wake (time-optimized mode), also - the device means
     *     to sleep soon, so a netif failure should abort fast (covers the
     *     "default" upload-network case where required_type stayed NONE but
     *     the wake still wants fast sleep).
     *   - On normal full boots, do NOT raise - the user may configure the
     *     network manually (device isn't sleeping). */
    if (wake_path) {
        if (target_type == COMM_TYPE_NONE) {
            LOG_SVC_WARN("Wake fast path: no netif available - signalling all-failed");
            (void)service_set_netif_all_failed(AICAM_TRUE);
        } else if (connect_result != AICAM_OK) {
            LOG_SVC_WARN("Wake fast path: %s connect failed - signalling all-failed",
                         communication_type_to_string(target_type));
            (void)service_set_netif_all_failed(AICAM_TRUE);
        }
    }

    update_type_info_cache();
    
    LOG_SVC_INFO("=== Startup decision complete ===");
    LOG_SVC_INFO("Selected: %s, Active: %s", 
                communication_type_to_string(g_communication_service.selected_type),
                communication_type_to_string(g_communication_service.active_type));
}

/**
 * @brief Check if all network interfaces are ready and make decision
 * @note Called from each on_xxx_ready callback
 */
static void check_all_ready_and_decide(void)
{
    communication_service_lock();
    // Check which interfaces we're waiting for
    aicam_bool_t waiting_for_wifi = g_communication_service.config.auto_start_wifi_sta && 
                                    !g_communication_service.wifi_sta_ready;

#if NETIF_WIFI_HALOW_IS_ENABLE
    aicam_bool_t waiting_for_halow = g_communication_service.config.auto_start_halow &&
                                     g_communication_service.halow_init_started &&
                                     !g_communication_service.halow_ready;
#else
    aicam_bool_t waiting_for_halow = AICAM_FALSE;
#endif
    
#if NETIF_4G_CAT1_IS_ENABLE
    aicam_bool_t waiting_for_cellular = g_communication_service.config.auto_start_cellular &&
                                        g_communication_service.cellular_init_started &&
                                        !g_communication_service.cellular_ready;
#else
    aicam_bool_t waiting_for_cellular = AICAM_FALSE;
#endif

#if NETIF_ETH_WAN_IS_ENABLE
    /* Wait for PoE only when it is actually started. With preferred=HaLow the
     * PoE init is skipped (poe_ready stays false), so waiting here would block
     * the startup decision and HaLow would init but never connect. */
    aicam_bool_t poe_starting = g_communication_service.config.auto_start_poe &&
                                g_communication_service.preferred_type != COMM_TYPE_HALOW;
    aicam_bool_t waiting_for_poe = poe_starting && !g_communication_service.poe_ready;
#else
    aicam_bool_t waiting_for_poe = AICAM_FALSE;
#endif

    LOG_SVC_DEBUG("Ready check: WiFi=%s(%s), HaLow=%s(%s), Cellular=%s(%s), PoE=%s(%s)",
                 g_communication_service.wifi_sta_ready ? "ready" : "waiting",
                 waiting_for_wifi ? "needed" : "skip",
#if NETIF_WIFI_HALOW_IS_ENABLE
                 g_communication_service.halow_ready ? "ready" : "waiting",
                 waiting_for_halow ? "needed" : "skip",
#else
                 "n/a", "skip",
#endif
                 g_communication_service.cellular_ready ? "ready" : "waiting",
                 waiting_for_cellular ? "needed" : "skip",
                 g_communication_service.poe_ready ? "ready" : "waiting",
                 waiting_for_poe ? "needed" : "skip");
    
    // If still waiting for any interface, don't decide yet
    if (waiting_for_wifi || waiting_for_halow || waiting_for_cellular || waiting_for_poe) {
        LOG_SVC_DEBUG("Still waiting for interfaces, decision pending");
        communication_service_unlock();
        return;
    }
    communication_service_unlock();
    
    // All interfaces ready (or not expected), make decision
    LOG_SVC_INFO("All expected interfaces ready, making connection decision");
    make_startup_connection_decision();

}

/* ==================== Communication Type Management Helpers Implementation ==================== */

/**
 * @brief Get interface name for communication type
 */
static const char* get_interface_name_for_type(communication_type_t type)
{
    switch (type) {
        case COMM_TYPE_WIFI:
            return NETIF_NAME_WIFI_STA;
        case COMM_TYPE_HALOW:
            return NETIF_NAME_WIFI_HALOW;
        case COMM_TYPE_CELLULAR:
            return NETIF_NAME_4G_CAT1;
        case COMM_TYPE_POE:
            return NETIF_NAME_ETH_WAN;
        default:
            return NULL;
    }
}

/**
 * @brief Update type information cache
 */
static void update_type_info_cache(void)
{
    // WiFi type
    g_communication_service.type_info[COMM_TYPE_WIFI].type = COMM_TYPE_WIFI;
    g_communication_service.type_info[COMM_TYPE_WIFI].priority = 1;  // Lowest priority
    g_communication_service.type_info[COMM_TYPE_WIFI].available = AICAM_TRUE;  // WiFi always available
    strncpy(g_communication_service.type_info[COMM_TYPE_WIFI].interface_name, 
            NETIF_NAME_WIFI_STA, sizeof(g_communication_service.type_info[COMM_TYPE_WIFI].interface_name) - 1);
    
    // Check WiFi STA status
    netif_state_t wifi_state = nm_get_netif_state(NETIF_NAME_WIFI_STA);
    if (wifi_state == NETIF_STATE_UP) {
        g_communication_service.type_info[COMM_TYPE_WIFI].status = COMM_STATUS_CONNECTED;
        netif_info_t wifi_info;
        if (nm_get_netif_info(NETIF_NAME_WIFI_STA, &wifi_info) == AICAM_OK) {
            snprintf(g_communication_service.type_info[COMM_TYPE_WIFI].ip_addr,
                     sizeof(g_communication_service.type_info[COMM_TYPE_WIFI].ip_addr),
                     "%d.%d.%d.%d", wifi_info.ip_addr[0], wifi_info.ip_addr[1],
                     wifi_info.ip_addr[2], wifi_info.ip_addr[3]);
            snprintf(g_communication_service.type_info[COMM_TYPE_WIFI].mac_addr,
                     sizeof(g_communication_service.type_info[COMM_TYPE_WIFI].mac_addr),
                     "%02X:%02X:%02X:%02X:%02X:%02X",
                     wifi_info.if_mac[0], wifi_info.if_mac[1], wifi_info.if_mac[2],
                     wifi_info.if_mac[3], wifi_info.if_mac[4], wifi_info.if_mac[5]);
            g_communication_service.type_info[COMM_TYPE_WIFI].signal_strength = wifi_info.rssi;
        }
    } else if (wifi_state == NETIF_STATE_DOWN) {
        g_communication_service.type_info[COMM_TYPE_WIFI].status = COMM_STATUS_DISCONNECTED;
    } else {
        g_communication_service.type_info[COMM_TYPE_WIFI].status = COMM_STATUS_UNAVAILABLE;
    }

#if NETIF_WIFI_HALOW_IS_ENABLE
    // HaLow type - mark unavailable when init failed / module absent
    g_communication_service.type_info[COMM_TYPE_HALOW].type = COMM_TYPE_HALOW;
    g_communication_service.type_info[COMM_TYPE_HALOW].priority = 3;
    g_communication_service.type_info[COMM_TYPE_HALOW].available = g_communication_service.halow_available;
    strncpy(g_communication_service.type_info[COMM_TYPE_HALOW].interface_name,
            NETIF_NAME_WIFI_HALOW, sizeof(g_communication_service.type_info[COMM_TYPE_HALOW].interface_name) - 1);

    if (g_communication_service.halow_available) {
        netif_state_t hw_state = nm_get_netif_state(NETIF_NAME_WIFI_HALOW);
        if (hw_state == NETIF_STATE_UP) {
            g_communication_service.type_info[COMM_TYPE_HALOW].status = COMM_STATUS_CONNECTED;
            netif_info_t hw_info;
            if (nm_get_netif_info(NETIF_NAME_WIFI_HALOW, &hw_info) == AICAM_OK) {
                snprintf(g_communication_service.type_info[COMM_TYPE_HALOW].ip_addr,
                         sizeof(g_communication_service.type_info[COMM_TYPE_HALOW].ip_addr),
                         "%d.%d.%d.%d", hw_info.ip_addr[0], hw_info.ip_addr[1],
                         hw_info.ip_addr[2], hw_info.ip_addr[3]);
                g_communication_service.type_info[COMM_TYPE_HALOW].signal_strength = hw_info.rssi;
            }
        } else if (hw_state == NETIF_STATE_DOWN) {
            g_communication_service.type_info[COMM_TYPE_HALOW].status = COMM_STATUS_DISCONNECTED;
        } else {
            g_communication_service.type_info[COMM_TYPE_HALOW].status = COMM_STATUS_UNAVAILABLE;
        }
    } else {
        g_communication_service.type_info[COMM_TYPE_HALOW].status = COMM_STATUS_UNAVAILABLE;
    }
#else
    g_communication_service.type_info[COMM_TYPE_HALOW].type = COMM_TYPE_HALOW;
    g_communication_service.type_info[COMM_TYPE_HALOW].available = AICAM_FALSE;
    g_communication_service.type_info[COMM_TYPE_HALOW].status = COMM_STATUS_UNAVAILABLE;
#endif
    
#if NETIF_4G_CAT1_IS_ENABLE
    // Cellular type - dynamically recheck hardware availability
    if (g_communication_service.cellular_available && g_communication_service.startup_decision_made) {
        netif_state_t cell_hw_state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
        if (cell_hw_state == NETIF_STATE_DEINIT) {
            g_communication_service.cellular_available = AICAM_FALSE;
            g_communication_service.cellular_initialized = AICAM_FALSE;
            LOG_SVC_WARN("Cellular hardware no longer available (netif DEINIT)");
        }
    }

    g_communication_service.type_info[COMM_TYPE_CELLULAR].type = COMM_TYPE_CELLULAR;
    g_communication_service.type_info[COMM_TYPE_CELLULAR].priority = 2;  // Medium priority
    g_communication_service.type_info[COMM_TYPE_CELLULAR].available = g_communication_service.cellular_available;
    strncpy(g_communication_service.type_info[COMM_TYPE_CELLULAR].interface_name,
            NETIF_NAME_4G_CAT1, sizeof(g_communication_service.type_info[COMM_TYPE_CELLULAR].interface_name) - 1);
    
    if (g_communication_service.cellular_available) {
        netif_state_t cellular_state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
        if (cellular_state == NETIF_STATE_UP) {
            g_communication_service.type_info[COMM_TYPE_CELLULAR].status = COMM_STATUS_CONNECTED;
            netif_info_t cellular_info;
            if (nm_get_netif_info(NETIF_NAME_4G_CAT1, &cellular_info) == AICAM_OK) {
                snprintf(g_communication_service.type_info[COMM_TYPE_CELLULAR].ip_addr,
                         sizeof(g_communication_service.type_info[COMM_TYPE_CELLULAR].ip_addr),
                         "%d.%d.%d.%d", cellular_info.ip_addr[0], cellular_info.ip_addr[1],
                         cellular_info.ip_addr[2], cellular_info.ip_addr[3]);
                g_communication_service.type_info[COMM_TYPE_CELLULAR].signal_strength = cellular_info.rssi;
            }
        } else if (cellular_state == NETIF_STATE_DOWN) {
            g_communication_service.type_info[COMM_TYPE_CELLULAR].status = COMM_STATUS_DISCONNECTED;
        } else {
            g_communication_service.type_info[COMM_TYPE_CELLULAR].status = COMM_STATUS_UNAVAILABLE;
        }
    } else {
        g_communication_service.type_info[COMM_TYPE_CELLULAR].status = COMM_STATUS_UNAVAILABLE;
    }
#else
    g_communication_service.type_info[COMM_TYPE_CELLULAR].type = COMM_TYPE_CELLULAR;
    g_communication_service.type_info[COMM_TYPE_CELLULAR].available = AICAM_FALSE;
    g_communication_service.type_info[COMM_TYPE_CELLULAR].status = COMM_STATUS_UNAVAILABLE;
#endif

#if NETIF_ETH_WAN_IS_ENABLE
    // PoE type - only mark unavailable when hardware is truly gone (DEINIT)
    if (g_communication_service.poe_available && g_communication_service.startup_decision_made) {
        netif_state_t poe_hw_state = nm_get_netif_state(NETIF_NAME_ETH_WAN);
        if (poe_hw_state == NETIF_STATE_DEINIT) {
            g_communication_service.poe_available = AICAM_FALSE;
            g_communication_service.poe_initialized = AICAM_FALSE;
            LOG_SVC_WARN("PoE hardware no longer available (netif DEINIT)");
        }
    }

    g_communication_service.type_info[COMM_TYPE_POE].type = COMM_TYPE_POE;
    g_communication_service.type_info[COMM_TYPE_POE].priority = 4;  // Highest priority
    g_communication_service.type_info[COMM_TYPE_POE].available = g_communication_service.poe_available;
    strncpy(g_communication_service.type_info[COMM_TYPE_POE].interface_name,
            NETIF_NAME_ETH_WAN, sizeof(g_communication_service.type_info[COMM_TYPE_POE].interface_name) - 1);
    
    if (g_communication_service.poe_available) {
        netif_state_t poe_state = nm_get_netif_state(NETIF_NAME_ETH_WAN);
        if (poe_state == NETIF_STATE_UP) {
            g_communication_service.type_info[COMM_TYPE_POE].status = COMM_STATUS_CONNECTED;
            netif_info_t poe_info;
            if (nm_get_netif_info(NETIF_NAME_ETH_WAN, &poe_info) == AICAM_OK) {
                snprintf(g_communication_service.type_info[COMM_TYPE_POE].ip_addr,
                         sizeof(g_communication_service.type_info[COMM_TYPE_POE].ip_addr),
                         "%d.%d.%d.%d", poe_info.ip_addr[0], poe_info.ip_addr[1],
                         poe_info.ip_addr[2], poe_info.ip_addr[3]);
                snprintf(g_communication_service.type_info[COMM_TYPE_POE].mac_addr,
                         sizeof(g_communication_service.type_info[COMM_TYPE_POE].mac_addr),
                         "%02X:%02X:%02X:%02X:%02X:%02X",
                         poe_info.if_mac[0], poe_info.if_mac[1], poe_info.if_mac[2],
                         poe_info.if_mac[3], poe_info.if_mac[4], poe_info.if_mac[5]);
            }
        } else if (poe_state == NETIF_STATE_DOWN) {
            g_communication_service.type_info[COMM_TYPE_POE].status = COMM_STATUS_DISCONNECTED;
        } else {
            g_communication_service.type_info[COMM_TYPE_POE].status = COMM_STATUS_UNAVAILABLE;
        }
    } else {
        g_communication_service.type_info[COMM_TYPE_POE].status = COMM_STATUS_UNAVAILABLE;
    }
#else
    g_communication_service.type_info[COMM_TYPE_POE].type = COMM_TYPE_POE;
    g_communication_service.type_info[COMM_TYPE_POE].available = AICAM_FALSE;
    g_communication_service.type_info[COMM_TYPE_POE].status = COMM_STATUS_UNAVAILABLE;
#endif

    // Update active type (the actually connected type)
    communication_type_t connected = get_highest_priority_connected_type();
    g_communication_service.active_type = connected;
    
    // Set is_default flag based on active type
    for (int i = 0; i < COMM_TYPE_MAX; i++) {
        g_communication_service.type_info[i].is_default = (g_communication_service.type_info[i].type == connected);
    }

    // Check for hardware removal and handle fallback
    if (g_communication_service.startup_decision_made) {
        check_and_handle_hardware_change();
    }
}

/**
 * @brief Detect hardware change and auto-fallback selected type
 * @note Two cases:
 *   1) Hardware removed (available=FALSE): clear preferred_type, fallback selected, try WiFi
 *   2) Connection lost (available=TRUE but disconnected): only fallback selected, keep preferred
 *      so user can still manually switch back to the original type
 */
static void check_and_handle_hardware_change(void)
{
    communication_type_t sel = g_communication_service.selected_type;

    if (sel == COMM_TYPE_NONE || sel == COMM_TYPE_WIFI) {
        return;
    }

    aicam_bool_t sel_available = g_communication_service.type_info[sel].available;
    communication_status_t sel_status = g_communication_service.type_info[sel].status;

    // Case 1: Hardware truly removed (unavailable)
    if (!sel_available) {
        LOG_SVC_WARN("=== Hardware removal detected: %s is no longer available ===",
                     communication_type_to_string(sel));

        if (g_communication_service.preferred_type == sel) {
            (void)communication_set_preferred_type(COMM_TYPE_NONE);
            LOG_SVC_INFO("Cleared stale preferred type (was %s)", communication_type_to_string(sel));
        }

        communication_type_t fallback = get_highest_priority_available_type();
        g_communication_service.selected_type = fallback;
        LOG_SVC_INFO("Auto-fallback selected type: %s -> %s",
                     communication_type_to_string(sel), communication_type_to_string(fallback));

        if (g_communication_service.active_type == COMM_TYPE_NONE && fallback == COMM_TYPE_WIFI) {
            if (g_communication_service.wifi_sta_ready &&
                g_communication_service.type_info[COMM_TYPE_WIFI].status != COMM_STATUS_CONNECTED) {
                LOG_SVC_INFO("Attempting WiFi auto-connect after hardware removal");
                try_connect_known_networks(AICAM_FALSE, AICAM_FALSE);
            }
        }
        return;
    }

    // Case 2: Hardware present but connection lost - auto-switch to a connected type
    //         Keep preferred_type and available so user can manually switch back
    if (sel_status != COMM_STATUS_CONNECTED && sel_status != COMM_STATUS_CONNECTING) {
        communication_type_t connected = g_communication_service.active_type;
        if (connected != COMM_TYPE_NONE && connected != sel) {
            g_communication_service.selected_type = connected;
            LOG_SVC_INFO("Connection lost on %s, auto-switch selected to connected %s",
                         communication_type_to_string(sel), communication_type_to_string(connected));
        } else if (connected == COMM_TYPE_NONE) {
            communication_type_t fallback = get_highest_priority_available_type();
            if (fallback != sel) {
                g_communication_service.selected_type = fallback;
                LOG_SVC_INFO("Connection lost on %s, fallback selected to %s",
                             communication_type_to_string(sel), communication_type_to_string(fallback));
                if (fallback == COMM_TYPE_WIFI && g_communication_service.wifi_sta_ready &&
                    g_communication_service.type_info[COMM_TYPE_WIFI].status != COMM_STATUS_CONNECTED) {
                    LOG_SVC_INFO("Attempting WiFi auto-connect after connection loss");
                    try_connect_known_networks(AICAM_FALSE, AICAM_FALSE);
                }
            }
        }
    }
}

/**
 * @brief Get highest priority connected type
 */
static communication_type_t get_highest_priority_connected_type(void)
{
    // Check in priority order: PoE > HaLow > Cellular > WiFi
#if NETIF_ETH_WAN_IS_ENABLE
    if (g_communication_service.type_info[COMM_TYPE_POE].status == COMM_STATUS_CONNECTED) {
        return COMM_TYPE_POE;
    }
#endif

#if NETIF_WIFI_HALOW_IS_ENABLE
    if (g_communication_service.type_info[COMM_TYPE_HALOW].status == COMM_STATUS_CONNECTED) {
        return COMM_TYPE_HALOW;
    }
#endif

#if NETIF_4G_CAT1_IS_ENABLE
    if (g_communication_service.type_info[COMM_TYPE_CELLULAR].status == COMM_STATUS_CONNECTED) {
        return COMM_TYPE_CELLULAR;
    }
#endif

    if (g_communication_service.type_info[COMM_TYPE_WIFI].status == COMM_STATUS_CONNECTED) {
        return COMM_TYPE_WIFI;
    }
    
    return COMM_TYPE_NONE;
}

#if NETIF_WIFI_HALOW_IS_ENABLE
static aicam_bool_t halow_parse_bssid_str(const char *bssid_str, uint8_t out[6])
{
    unsigned int bssid_bytes[6];

    if (bssid_str == NULL || bssid_str[0] == '\0' || out == NULL) {
        return AICAM_FALSE;
    }
    if (sscanf(bssid_str, "%02X:%02X:%02X:%02X:%02X:%02X",
               &bssid_bytes[0], &bssid_bytes[1], &bssid_bytes[2],
               &bssid_bytes[3], &bssid_bytes[4], &bssid_bytes[5]) != 6) {
        return AICAM_FALSE;
    }
    for (int i = 0; i < 6; i++) {
        out[i] = (uint8_t)(bssid_bytes[i] & 0xFF);
    }
    return AICAM_TRUE;
}

static void halow_bssid_to_str(const uint8_t bssid[6], char *out, size_t out_len)
{
    if (out == NULL || out_len < 18U || bssid == NULL) {
        return;
    }
    snprintf(out, out_len, "%02X:%02X:%02X:%02X:%02X:%02X",
             bssid[0], bssid[1], bssid[2], bssid[3], bssid[4], bssid[5]);
}

static aicam_result_t apply_halow_config_from_json(void)
{
    network_service_config_t net_cfg;
    if (json_config_get_network_service_config(&net_cfg) != AICAM_OK) {
        return AICAM_ERROR;
    }

    netif_config_t if_cfg;
    if (nm_get_netif_cfg(NETIF_NAME_WIFI_HALOW, &if_cfg) != 0) {
        LOG_SVC_ERROR("Failed to get HaLow netif config");
        return AICAM_ERROR;
    }

    if (net_cfg.halow_ssid[0] != '\0') {
        strncpy(if_cfg.wireless_cfg.ssid, net_cfg.halow_ssid,
                sizeof(if_cfg.wireless_cfg.ssid) - 1);
        if_cfg.wireless_cfg.ssid[sizeof(if_cfg.wireless_cfg.ssid) - 1] = '\0';
    }
    if (net_cfg.halow_password[0] != '\0') {
        strncpy(if_cfg.wireless_cfg.pw, net_cfg.halow_password,
                sizeof(if_cfg.wireless_cfg.pw) - 1);
        if_cfg.wireless_cfg.pw[sizeof(if_cfg.wireless_cfg.pw) - 1] = '\0';
    }
    if (net_cfg.halow_security < WIRELESS_SECURITY_MAX) {
        if_cfg.wireless_cfg.security = (wireless_security_t)net_cfg.halow_security;
    }
    if (net_cfg.halow_country_code[0] != '\0') {
        strncpy(if_cfg.halow_cfg.country_code, net_cfg.halow_country_code,
                sizeof(if_cfg.halow_cfg.country_code) - 1);
        if_cfg.halow_cfg.country_code[sizeof(if_cfg.halow_cfg.country_code) - 1] = '\0';
    }
    if (net_cfg.halow_bssid[0] != '\0') {
        uint8_t bssid_bytes[6];
        if (halow_parse_bssid_str(net_cfg.halow_bssid, bssid_bytes)) {
            memcpy(if_cfg.wireless_cfg.bssid, bssid_bytes, sizeof(if_cfg.wireless_cfg.bssid));
        }
    }

    if_cfg.ip_mode = (net_cfg.halow_ip_mode == POE_IP_MODE_STATIC) ?
                     NETIF_IP_MODE_STATIC : NETIF_IP_MODE_DHCP;
    memcpy(if_cfg.ip_addr, net_cfg.halow_ip_addr, sizeof(if_cfg.ip_addr));
    memcpy(if_cfg.netmask, net_cfg.halow_netmask, sizeof(if_cfg.netmask));
    memcpy(if_cfg.gw, net_cfg.halow_gateway, sizeof(if_cfg.gw));

    if_cfg.halow_cfg.tx_power_dbm = net_cfg.halow_tx_power_dbm;
    if_cfg.halow_cfg.scan_dwell_ms = net_cfg.halow_scan_dwell_ms;
    if_cfg.halow_cfg.rc_mcs = (int8_t)net_cfg.halow_rc_mcs;
    if_cfg.halow_cfg.rc_bw_mhz = (int8_t)net_cfg.halow_rc_bw_mhz;
    if_cfg.halow_cfg.rc_gi = (int8_t)net_cfg.halow_rc_gi;
    if_cfg.halow_cfg.ps_mode = net_cfg.halow_ps_mode;
    if_cfg.halow_cfg.join_channel = net_cfg.halow_join_channel;

    int cfg_ret = nm_set_netif_cfg(NETIF_NAME_WIFI_HALOW, &if_cfg);
    if (cfg_ret != 0) {
        LOG_SVC_ERROR("Failed to set HaLow netif config: %d", cfg_ret);
        return AICAM_ERROR;
    }

    (void)mm_halow_set_tx_power(net_cfg.halow_tx_power_dbm);
    (void)mm_halow_set_rate_override((int8_t)net_cfg.halow_rc_mcs,
                                     (int8_t)net_cfg.halow_rc_bw_mhz,
                                     (int8_t)net_cfg.halow_rc_gi);
    (void)mm_halow_set_scan_config(net_cfg.halow_scan_dwell_ms, if_cfg.halow_cfg.ndp_probe_enabled);

    return AICAM_OK;
}

static uint32_t halow_sync_scan_timeout_ms(void)
{
    netif_config_t cfg;
    uint32_t dwell = NETIF_WIFI_HALOW_DEFAULT_SCAN_DWELL;
    const uint32_t est_channels = 16U;
    uint32_t timeout_ms;

    if (nm_get_netif_cfg(NETIF_NAME_WIFI_HALOW, &cfg) == 0 &&
        cfg.halow_cfg.scan_dwell_ms >= 15U) {
        dwell = cfg.halow_cfg.scan_dwell_ms;
    }

    timeout_ms = dwell * est_channels + 200U;
    if (timeout_ms < 5000U) {
        timeout_ms = 5000U;
    }
    if (timeout_ms > 30000U) {
        timeout_ms = 30000U;
    }
    return timeout_ms;
}

static aicam_bool_t halow_scan_contains_ssid(const char *ssid, uint32_t scan_timeout_ms)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return AICAM_TRUE;
    }

    if (scan_timeout_ms == 0U) {
        scan_timeout_ms = halow_sync_scan_timeout_ms();
    }

    (void)mm_halow_ensure_scan_idle(scan_timeout_ms);

    if (nm_wireless_update_scan_result_ex(NETIF_NAME_WIFI_HALOW, scan_timeout_ms) != 0) {
        LOG_SVC_WARN("HaLow scan failed or timed out");
        return AICAM_FALSE;
    }

    /* Let Morse hw-scan VIF finish teardown before STA connect / set_channel. */
    osDelay(50);

    wireless_scan_result_t *scan = nm_wireless_get_scan_result_ex(NETIF_NAME_WIFI_HALOW);
    if (scan == NULL || scan->scan_info == NULL || scan->scan_count == 0) {
        LOG_SVC_INFO("HaLow scan finished with no APs visible");
        return AICAM_FALSE;
    }

    netif_config_t if_cfg;
    if (nm_get_netif_cfg(NETIF_NAME_WIFI_HALOW, &if_cfg) != 0) {
        return AICAM_FALSE;
    }
    aicam_bool_t have_bssid = NETIF_MAC_IS_UNICAST(if_cfg.wireless_cfg.bssid) ? AICAM_TRUE : AICAM_FALSE;

    for (uint8_t i = 0; i < scan->scan_count; i++) {
        if (strcmp(scan->scan_info[i].ssid, ssid) != 0) {
            continue;
        }
        if (have_bssid &&
            memcmp(if_cfg.wireless_cfg.bssid, scan->scan_info[i].bssid, 6) != 0) {
            continue;
        }

        memcpy(if_cfg.wireless_cfg.bssid, scan->scan_info[i].bssid,
               sizeof(if_cfg.wireless_cfg.bssid));
        if (nm_set_netif_cfg(NETIF_NAME_WIFI_HALOW, &if_cfg) != 0) {
            LOG_SVC_WARN("Failed to update HaLow BSSID from scan");
            return AICAM_FALSE;
        }

        network_service_config_t net_cfg;
        if (json_config_get_network_service_config(&net_cfg) == AICAM_OK) {
            halow_bssid_to_str(scan->scan_info[i].bssid, net_cfg.halow_bssid,
                               sizeof(net_cfg.halow_bssid));
            (void)json_config_set_network_service_config(&net_cfg);
        }

        LOG_SVC_INFO("HaLow scan matched SSID \"%s\" BSSID %02X:%02X:%02X:%02X:%02X:%02X",
                     ssid,
                     scan->scan_info[i].bssid[0], scan->scan_info[i].bssid[1],
                     scan->scan_info[i].bssid[2], scan->scan_info[i].bssid[3],
                     scan->scan_info[i].bssid[4], scan->scan_info[i].bssid[5]);
        return AICAM_TRUE;
    }
    LOG_SVC_INFO("HaLow SSID \"%s\" not found in scan (%u APs)", ssid, scan->scan_count);
    return AICAM_FALSE;
}

/**
 * @brief HaLow ready callback
 * @note Applies saved config only; scan-before-connect happens at switch/startup connect
 */
static void on_halow_ready(const char *if_name, aicam_result_t result)
{
    (void)if_name;
    comm_check_required_netif_failed(COMM_TYPE_HALOW, result);

    g_communication_service.halow_ready = AICAM_TRUE;

    if (result == AICAM_OK) {
        LOG_SVC_INFO("HaLow initialized and ready");
        g_communication_service.halow_initialized = AICAM_TRUE;
        g_communication_service.halow_available = AICAM_TRUE;
        /* HaLow is exclusive with PoE (shared EXTI15) and 4G: treat them as unavailable. */
        g_communication_service.poe_available = AICAM_FALSE;
#if NETIF_4G_CAT1_IS_ENABLE
        g_communication_service.cellular_available = AICAM_FALSE;
#endif

        if (!g_communication_service.switch_in_progress) {
            if (apply_halow_config_from_json() != AICAM_OK) {
                LOG_SVC_WARN("Failed to apply HaLow config from json");
            }
        }

#if NETIF_4G_CAT1_IS_ENABLE
        /* HaLow succeeded - skip cellular init */
        g_communication_service.cellular_ready = AICAM_TRUE;
#endif

        update_type_info_cache();

        uint32_t init_time = netif_init_manager_get_init_time(NETIF_NAME_WIFI_HALOW);
        LOG_SVC_INFO("HaLow initialization completed in %u ms", init_time);
    } else {
        LOG_SVC_INFO("HaLow initialization failed: %d", result);
        g_communication_service.halow_initialized = AICAM_FALSE;
        g_communication_service.halow_available = AICAM_FALSE;
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;

#if NETIF_4G_CAT1_IS_ENABLE
        /* HaLow-first mode: fall back to 4G when HaLow init fails */
        if (!comm_prefers_cellular_over_halow_init() &&
            g_communication_service.config.auto_start_cellular &&
            !g_communication_service.cellular_init_started) {
            g_communication_service.cellular_init_started = AICAM_TRUE;
            LOG_SVC_INFO("HaLow failed, starting deferred Cellular/4G initialization...");
            aicam_result_t cell_result = netif_init_manager_init_async(NETIF_NAME_4G_CAT1);
            if (cell_result != AICAM_OK) {
                LOG_SVC_WARN("Failed to start deferred Cellular initialization: %d", cell_result);
                g_communication_service.cellular_init_started = AICAM_FALSE;
                g_communication_service.cellular_ready = AICAM_TRUE;
            }
        } else if (!g_communication_service.config.auto_start_cellular) {
            g_communication_service.cellular_ready = AICAM_TRUE;
        }
#endif
    }

    check_all_ready_and_decide();
}
#endif /* NETIF_WIFI_HALOW_IS_ENABLE */

#if NETIF_4G_CAT1_IS_ENABLE
/**
 * @brief Cellular/4G ready callback
 * @note Only collects hardware info, does NOT auto-connect
 *       Connection decision is made by check_all_ready_and_decide()
 */
static void on_cellular_ready(const char *if_name, aicam_result_t result)
{
    // Mark as ready regardless of result
    g_communication_service.cellular_ready = AICAM_TRUE;
    comm_check_required_netif_failed(COMM_TYPE_CELLULAR, result);
    
    if (result == AICAM_OK) {
        LOG_SVC_INFO("Cellular/4G initialized and ready");
        g_communication_service.cellular_initialized = AICAM_TRUE;
        g_communication_service.cellular_available = AICAM_TRUE;

        //set cellular settings
        aicam_result_t ret = communication_cellular_set_settings(&g_communication_service.cellular_settings);
        if (ret != AICAM_OK) {
            LOG_SVC_ERROR("Failed to set cellular settings: %d", ret);
        }
        
        // Get cellular info
        netif_info_t cellular_info;
        if (nm_get_netif_info(NETIF_NAME_4G_CAT1, &cellular_info) == AICAM_OK) {
            // Copy cellular info to our structure
            strncpy(g_communication_service.cellular_info.imei, 
                    cellular_info.cellular_info.imei,
                    sizeof(g_communication_service.cellular_info.imei) - 1);
            strncpy(g_communication_service.cellular_info.imsi,
                    cellular_info.cellular_info.imsi,
                    sizeof(g_communication_service.cellular_info.imsi) - 1);
            strncpy(g_communication_service.cellular_info.iccid,
                    cellular_info.cellular_info.iccid,
                    sizeof(g_communication_service.cellular_info.iccid) - 1);
            strncpy(g_communication_service.cellular_info.model,
                    cellular_info.cellular_info.model_name,
                    sizeof(g_communication_service.cellular_info.model) - 1);
            strncpy(g_communication_service.cellular_info.version,
                    cellular_info.cellular_info.version,
                    sizeof(g_communication_service.cellular_info.version) - 1);
            strncpy(g_communication_service.cellular_info.isp,
                    cellular_info.cellular_info.operator,
                    sizeof(g_communication_service.cellular_info.isp) - 1);
            strncpy(g_communication_service.cellular_info.network_type,
                    cellular_info.cellular_info.network_type,
                    sizeof(g_communication_service.cellular_info.network_type) - 1);
            strncpy(g_communication_service.cellular_info.plmn_id,
                    cellular_info.cellular_info.plmn_id,
                    sizeof(g_communication_service.cellular_info.plmn_id) - 1);
            strncpy(g_communication_service.cellular_info.cell_id,
                    cellular_info.cellular_info.cell_id,
                    sizeof(g_communication_service.cellular_info.cell_id) - 1);
            strncpy(g_communication_service.cellular_info.lac,
                    cellular_info.cellular_info.lac,
                    sizeof(g_communication_service.cellular_info.lac) - 1);
            strncpy(g_communication_service.cellular_info.register_status,
                    cellular_info.cellular_info.registration_status,
                    sizeof(g_communication_service.cellular_info.register_status) - 1);
            g_communication_service.cellular_info.csq = cellular_info.cellular_info.csq_value;
            g_communication_service.cellular_info.csq_level = cellular_info.cellular_info.csq_level;
            g_communication_service.cellular_info.rssi = cellular_info.cellular_info.rssi;
            g_communication_service.cellular_info.signal_level = cellular_info.cellular_info.csq_level;
            
            
            LOG_SVC_INFO("Cellular IMEI: %s", g_communication_service.cellular_info.imei);
            LOG_SVC_INFO("Cellular ISP: %s", g_communication_service.cellular_info.isp);
            LOG_SVC_INFO("Cellular Signal: %d dBm (CSQ: %d)", 
                        g_communication_service.cellular_info.rssi,
                        g_communication_service.cellular_info.csq);
        }
        
        // Update type info cache
        update_type_info_cache();
        
        uint32_t init_time = netif_init_manager_get_init_time(if_name);
        LOG_SVC_INFO("Cellular initialization completed in %u ms", init_time);

#if NETIF_WIFI_HALOW_IS_ENABLE
        /* 4G-first mode: skip HaLow init when 4G succeeded */
        if (comm_prefers_cellular_over_halow_init()) {
            g_communication_service.halow_ready = AICAM_TRUE;
        }
#endif
        
    } else {
        LOG_SVC_INFO("Cellular/4G initialization failed: %d", result);
        g_communication_service.cellular_initialized = AICAM_FALSE;
        g_communication_service.cellular_available = AICAM_FALSE;
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;

#if NETIF_WIFI_HALOW_IS_ENABLE
        /* 4G-first mode: fall back to HaLow when 4G init fails */
        if (comm_prefers_cellular_over_halow_init()) {
            (void)comm_start_halow_init_fallback(
                "Cellular failed, starting fallback HaLow initialization...");
        }
#endif
    }
    
    // Check if all interfaces ready, then make connection decision
    check_all_ready_and_decide();
}
#endif

#if NETIF_ETH_WAN_IS_ENABLE
/**
 * @brief PoE/Ethernet ready callback
 * @note Implements quick recovery: loads saved config and connects within 5s target
 *       Connection decision is made by check_all_ready_and_decide()
 */
/* Borrowed hostname pointer handed to the netif (netif_config_t::host_name is
 * char*, stored as-is by the W5500 driver): must outlive the stack frames that
 * apply the PoE config. Shared by on_poe_ready / poe_connect / apply_config. */
static char s_poe_hostname[32];

static void on_poe_ready(const char *if_name, aicam_result_t result)
{
    uint32_t init_time = netif_init_manager_get_init_time(if_name);

    // Mark as ready regardless of result
    g_communication_service.poe_ready = AICAM_TRUE;
    comm_check_required_netif_failed(COMM_TYPE_POE, result);
    
    if (result == AICAM_OK) {
        LOG_SVC_INFO("[PoE] Hardware initialized in %u ms", init_time);
        g_communication_service.poe_initialized = AICAM_TRUE;
        g_communication_service.poe_available = AICAM_TRUE;
        /* PoE is exclusive with HaLow (shared EXTI15): treat HaLow as unavailable. */
        g_communication_service.halow_available = AICAM_FALSE;
#if NETIF_4G_CAT1_IS_ENABLE
        /* PoE and 4G do not conflict; probe 4G so it stays selectable/usable. */
        if (g_communication_service.config.auto_start_cellular &&
            !g_communication_service.cellular_init_started) {
            g_communication_service.cellular_init_started = AICAM_TRUE;
            LOG_SVC_INFO("[PoE] Starting async 4G probe (PoE/4G coexist)");
            (void)netif_init_manager_init_async(NETIF_NAME_4G_CAT1);
        }
#endif
        
        // Load saved PoE configuration for quick recovery
        poe_config_persist_t poe_cfg;
        if (json_config_get_poe_config(&poe_cfg) == AICAM_OK) {
            LOG_SVC_INFO("[PoE] Loaded config: mode=%s, auto_reconnect=%s, recovery_delay=%ums",
                        poe_cfg.ip_mode == POE_IP_MODE_STATIC ? "static" : "dhcp",
                        poe_cfg.auto_reconnect ? "yes" : "no",
                        poe_cfg.power_recovery_delay_ms);
            
            // Apply configuration to netif immediately
            netif_config_t netif_cfg;
            if (nm_get_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg) == 0) {
                if (poe_cfg.ip_mode == POE_IP_MODE_STATIC) {
                    netif_cfg.ip_mode = NETIF_IP_MODE_STATIC;
                    memcpy(netif_cfg.ip_addr, poe_cfg.ip_addr, 4);
                    memcpy(netif_cfg.netmask, poe_cfg.netmask, 4);
                    memcpy(netif_cfg.gw, poe_cfg.gateway, 4);
                    LOG_SVC_INFO("[PoE] Static IP: %d.%d.%d.%d",
                                poe_cfg.ip_addr[0], poe_cfg.ip_addr[1],
                                poe_cfg.ip_addr[2], poe_cfg.ip_addr[3]);
                } else {
                    netif_cfg.ip_mode = NETIF_IP_MODE_DHCP;
                    // Use last DHCP IP for quick recovery if available
                    if (poe_cfg.persist_last_ip &&
                        !(poe_cfg.last_dhcp_ip[0] == 0 && poe_cfg.last_dhcp_ip[1] == 0 &&
                          poe_cfg.last_dhcp_ip[2] == 0 && poe_cfg.last_dhcp_ip[3] == 0)) {
                        LOG_SVC_DEBUG("[PoE] Last DHCP IP: %d.%d.%d.%d (for quick recovery hint)",
                                     poe_cfg.last_dhcp_ip[0], poe_cfg.last_dhcp_ip[1],
                                     poe_cfg.last_dhcp_ip[2], poe_cfg.last_dhcp_ip[3]);
                    }
                }

                if (poe_cfg.hostname[0] != '\0') {
                    strncpy(s_poe_hostname, poe_cfg.hostname, sizeof(s_poe_hostname) - 1);
                    s_poe_hostname[sizeof(s_poe_hostname) - 1] = '\0';
                    netif_cfg.host_name = s_poe_hostname;
                }

                int cfg_ret = nm_set_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
                if (cfg_ret != 0) {
                    LOG_SVC_ERROR("[PoE] Failed to set netif config in on_poe_ready: %d", cfg_ret);
                } else {
                    LOG_SVC_INFO("[PoE] Netif config set successfully, ip_mode=%d", netif_cfg.ip_mode);
                }
            } else {
                LOG_SVC_ERROR("[PoE] Failed to get netif config in on_poe_ready");
            }
            
            // Power recovery delay (default 5000ms = 5s target)
            // For PoE power-on, we want to bring up network ASAP
            uint32_t recovery_delay = poe_cfg.power_recovery_delay_ms;
            if (recovery_delay == 0) {
                recovery_delay = 100; // Minimal delay
            }
            
            // If auto_reconnect is enabled, schedule immediate connection
            if (poe_cfg.auto_reconnect) {
                LOG_SVC_INFO("[PoE] Auto-reconnect enabled, scheduling connection...");
                // Short delay to allow hardware stabilization
                if (recovery_delay > 0 && recovery_delay < 5000) {
                    osDelay(recovery_delay);
                }
            }
        }
        
        // Update type info cache
        update_type_info_cache();
        
        LOG_SVC_INFO("[PoE] Ready for connection (total init: %u ms)", init_time);
        
    } else {
        LOG_SVC_ERROR("[PoE] Init failed: %d (status: %s)", result,
                     poe_status_code_to_string(POE_STATUS_ERROR));
        g_communication_service.poe_available = AICAM_FALSE;
        g_communication_service.poe_initialized = AICAM_FALSE;
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;
#if NETIF_WIFI_HALOW_IS_ENABLE
        /* PoE absent: HaLow was suppressed at boot (PoE priority) - fall back to probing it. */
        (void)comm_start_halow_init_fallback(
            "[PoE] Init failed, starting fallback HaLow initialization...");
#endif
    }
    
    // Check if all interfaces ready, then make connection decision
    check_all_ready_and_decide();
}
#endif

/* ==================== Communication Type Management APIs ==================== */

const char* communication_type_to_string(communication_type_t type)
{
    switch (type) {
        case COMM_TYPE_NONE:     return "none";
        case COMM_TYPE_WIFI:     return "wifi";
        case COMM_TYPE_HALOW:    return "halow";
        case COMM_TYPE_CELLULAR: return "cellular";
        case COMM_TYPE_POE:      return "poe";
        default:                 return "unknown";
    }
}

const char* communication_status_to_string(communication_status_t status)
{
    switch (status) {
        case COMM_STATUS_UNAVAILABLE:  return "Unavailable";
        case COMM_STATUS_DISCONNECTED: return "Disconnected";
        case COMM_STATUS_CONNECTING:   return "Connecting";
        case COMM_STATUS_CONNECTED:    return "Connected";
        case COMM_STATUS_ERROR:        return "Error";
        default:                       return "Unknown";
    }
}

communication_type_t communication_type_from_string(const char *str)
{
    if (!str) return COMM_TYPE_NONE;
    
    if (strcasecmp(str, "wifi") == 0 || strcasecmp(str, "wlan") == 0) {
        return COMM_TYPE_WIFI;
    } else if (strcasecmp(str, "halow") == 0 || strcasecmp(str, "hw") == 0) {
        return COMM_TYPE_HALOW;
    } else if (strcasecmp(str, "cellular") == 0 || strcasecmp(str, "4g") == 0 || 
               strcasecmp(str, "lte") == 0) {
        return COMM_TYPE_CELLULAR;
    } else if (strcasecmp(str, "poe") == 0 || strcasecmp(str, "ethernet") == 0 || 
               strcasecmp(str, "eth") == 0) {
        return COMM_TYPE_POE;
    }
    
    return COMM_TYPE_NONE;
}

aicam_result_t communication_get_available_modules(communication_type_info_t *types,
                                                   uint32_t max_count,
                                                   uint32_t *actual_count)
{
    if (!types || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    update_type_info_cache();
    
    uint32_t count = 0;
    for (int i = 1; i < COMM_TYPE_MAX && count < max_count; i++) {  // Skip COMM_TYPE_NONE
        if (g_communication_service.type_info[i].available) {
            types[count] = g_communication_service.type_info[i];
            count++;
        }
    }
    
    *actual_count = count;
    return AICAM_OK;
}

aicam_result_t communication_get_all_types(communication_type_info_t *types,
                                           uint32_t max_count,
                                           uint32_t *actual_count)
{
    if (!types || !actual_count) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    update_type_info_cache();
    
    uint32_t count = 0;
    for (int i = 1; i < COMM_TYPE_MAX && count < max_count; i++) {  // Skip COMM_TYPE_NONE
        types[count] = g_communication_service.type_info[i];
        count++;
    }
    
    *actual_count = count;
    return AICAM_OK;
}

aicam_result_t communication_get_type_info(communication_type_t type,
                                           communication_type_info_t *info)
{
    if (!info || type >= COMM_TYPE_MAX) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    update_type_info_cache();
    
    *info = g_communication_service.type_info[type];
    return AICAM_OK;
}

communication_type_t communication_get_current_type(void)
{
    if (!g_communication_service.initialized) {
        return COMM_TYPE_NONE;
    }
    
    update_type_info_cache();
    return g_communication_service.active_type;
}

communication_type_t communication_get_selected_type(void)
{
    if (!g_communication_service.initialized) {
        return COMM_TYPE_NONE;
    }
    
    return g_communication_service.selected_type;
}

aicam_result_t communication_set_selected_type(communication_type_t type)
{
    if (type >= COMM_TYPE_MAX) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Check if type is available (hardware present)
    if (type != COMM_TYPE_NONE && !communication_is_type_available(type)) {
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    g_communication_service.selected_type = type;
    LOG_SVC_INFO("Selected communication type set to: %s (does not require connection)", 
                 communication_type_to_string(type));
    
    return AICAM_OK;
}

aicam_result_t communication_get_current_type_info(communication_type_info_t *info)
{
    if (!info) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    communication_type_t current = communication_get_current_type();
    if (current == COMM_TYPE_NONE) {
        memset(info, 0, sizeof(communication_type_info_t));
        info->type = COMM_TYPE_NONE;
        info->status = COMM_STATUS_DISCONNECTED;
        return AICAM_OK;
    }
    
    return communication_get_type_info(current, info);
}

communication_type_t communication_get_default_type(void)
{
    if (!g_communication_service.initialized) {
        return COMM_TYPE_NONE;
    }
    
    update_type_info_cache();
    
    // Return highest priority available type (PoE=4 > HaLow=3 > Cellular=2 > WiFi=1)
    for (int priority = 4; priority >= 1; priority--) {
        for (int i = 1; i < COMM_TYPE_MAX; i++) {
            if (g_communication_service.type_info[i].priority == priority &&
                g_communication_service.type_info[i].available) {
                return (communication_type_t)i;
            }
        }
    }
    
    return COMM_TYPE_NONE;
}

aicam_bool_t communication_is_type_available(communication_type_t type)
{
    if (type >= COMM_TYPE_MAX || !g_communication_service.initialized) {
        return AICAM_FALSE;
    }
    
    update_type_info_cache();
    return g_communication_service.type_info[type].available;
}

aicam_bool_t communication_is_type_connected(communication_type_t type)
{
    if (type >= COMM_TYPE_MAX || !g_communication_service.initialized) {
        return AICAM_FALSE;
    }
    
    update_type_info_cache();
    return (g_communication_service.type_info[type].status == COMM_STATUS_CONNECTED);
}

/* PoE and HaLow share EXTI15 (PD15 vs PA15), so they are hardware-exclusive;
 * HaLow also conflicts with 4G. PoE and 4G do NOT conflict and can coexist.
 * When switching to `target`, deinit every other netif it conflicts with. */
static void communication_stop_conflicting(communication_type_t target)
{
    (void)target;
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (target != COMM_TYPE_HALOW) {
        netif_state_t st = nm_get_netif_state(NETIF_NAME_WIFI_HALOW);
        if (st != NETIF_STATE_DEINIT) {
            LOG_SVC_INFO("%s switch: stopping/deinit HaLow to enforce mutual exclusion",
                         communication_type_to_string(target));
            (void)nm_ctrl_netif_down(NETIF_NAME_WIFI_HALOW);
            (void)nm_ctrl_netif_deinit(NETIF_NAME_WIFI_HALOW);
            g_communication_service.halow_initialized = AICAM_FALSE;
        }
    }
#endif
#if NETIF_ETH_WAN_IS_ENABLE
    if (target == COMM_TYPE_HALOW) {
        netif_state_t st = nm_get_netif_state(NETIF_NAME_ETH_WAN);
        if (st != NETIF_STATE_DEINIT) {
            LOG_SVC_INFO("HaLow switch: stopping/deinit PoE to enforce mutual exclusion");
            (void)nm_ctrl_netif_down(NETIF_NAME_ETH_WAN);
            (void)nm_ctrl_netif_deinit(NETIF_NAME_ETH_WAN);
            g_communication_service.poe_initialized = AICAM_FALSE;
        }
    }
#endif
#if NETIF_4G_CAT1_IS_ENABLE
    if (target == COMM_TYPE_HALOW) {
        netif_state_t st = nm_get_netif_state(NETIF_NAME_4G_CAT1);
        if (st != NETIF_STATE_DEINIT) {
            LOG_SVC_INFO("HaLow switch: stopping/deinit cellular to enforce mutual exclusion");
            (void)nm_ctrl_netif_down(NETIF_NAME_4G_CAT1);
            (void)nm_ctrl_netif_deinit(NETIF_NAME_4G_CAT1);
            g_communication_service.cellular_initialized = AICAM_FALSE;
        }
    }
#endif
}

aicam_result_t communication_switch_type(communication_type_t type,
                                         communication_switch_callback_t callback)
{
    if (type >= COMM_TYPE_MAX) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (g_communication_service.switch_in_progress) {
        return AICAM_ERROR_BUSY;
    }
    
    if (!communication_is_type_available(type)) {
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    // Store callback and start switch
    g_communication_service.switch_callback = callback;
    communication_switch_session_begin();
    
    // Initialize result
    memset(&g_communication_service.switch_result, 0, sizeof(communication_switch_result_t));
    g_communication_service.switch_result.from_type = g_communication_service.active_type;
    g_communication_service.switch_result.to_type = type;
    
    uint32_t start_time = rtc_get_uptime_ms();
    
    /* WiFi/HaLow: scan first — blind joins after leaving another type hit 0x10003. */
    aicam_bool_t scan_before_connect = AICAM_FALSE;
    if (type == COMM_TYPE_WIFI) {
        scan_before_connect = AICAM_TRUE;
    }
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (type == COMM_TYPE_HALOW) {
        scan_before_connect = AICAM_TRUE;
    }
#endif
    aicam_result_t result = communication_switch_type_sync(type,
                                                          &g_communication_service.switch_result,
                                                          g_communication_service.config.connection_timeout_ms,
                                                          scan_before_connect);
    
    g_communication_service.switch_result.switch_time_ms = rtc_get_uptime_ms() - start_time;
    communication_switch_session_end();
    
    // Call callback if provided
    if (callback) {
        callback(&g_communication_service.switch_result);
    }
    
    return result;
}

void communication_switch_session_begin(void)
{
    g_communication_service.switch_in_progress = AICAM_TRUE;
}

void communication_switch_session_end(void)
{
    g_communication_service.switch_in_progress = AICAM_FALSE;
}

aicam_result_t communication_switch_type_sync(communication_type_t type,
                                              communication_switch_result_t *result,
                                              uint32_t timeout_ms,
                                              aicam_bool_t scan_before_connect)
{
    if (type >= COMM_TYPE_MAX || !result) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    LOG_SVC_INFO("Switching communication type from %s to %s...",
                 communication_type_to_string(g_communication_service.active_type),
                 communication_type_to_string(type));
    
    uint32_t start_time = rtc_get_uptime_ms();
    
    result->from_type = g_communication_service.active_type;
    result->to_type = type;
    result->success = AICAM_FALSE;
    
    // Check if target type is available (hardware present)
    if (!communication_is_type_available(type)) {
        snprintf(result->error_message, sizeof(result->error_message),
                 "Communication type %s is not available", communication_type_to_string(type));
        return AICAM_ERROR_UNAVAILABLE;
    }

    /* Do not race an in-flight auto-reconnect / boot retry. User must cancel
     * (or wait for recovery) first — UI disables the type selector while armed. */
    if (communication_any_auto_reconnecting()) {
        snprintf(result->error_message, sizeof(result->error_message),
                 "Auto-reconnect in progress; cancel it before switching type");
        LOG_SVC_WARN("Switch to %s blocked: auto-reconnect active",
                     communication_type_to_string(type));
        return AICAM_ERROR_BUSY;
    }
    
    // Always update selected_type first (for UI display). Do NOT pin preferred
    // here — a failed/timeout switch must leave auto/manual preference unchanged
    // so low-power wake does not get stuck on an unreachable type.
    g_communication_service.selected_type = type;
    LOG_SVC_INFO("Selected type updated to: %s", communication_type_to_string(type));
    
    // If already using this type and connected, just return success
    if (g_communication_service.active_type == type && 
        communication_is_type_connected(type)) {
        (void)communication_set_preferred_type(type);
        result->success = AICAM_TRUE;
        result->switch_time_ms = rtc_get_uptime_ms() - start_time;
        LOG_SVC_INFO("Already connected to %s", communication_type_to_string(type));
        return AICAM_OK;
    }

    /* Cancel leftover retry flags on every other type and always down WiFi
     * STA when leaving it — active_type is often NONE while STA was only
     * link-lost, so the disconnect below would otherwise skip it. */
    communication_prepare_switch_from_others(type);

    //disconnect the current type
    if (g_communication_service.active_type != COMM_TYPE_NONE &&
        g_communication_service.active_type != type) {
        aicam_result_t disconnect_result = communication_disconnect_network(get_interface_name_for_type(g_communication_service.active_type));
        if (disconnect_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to disconnect current type: %d", disconnect_result);
        }
        g_communication_service.active_type = COMM_TYPE_NONE;
    }
    
    // Connect to target type
    aicam_result_t connect_result = AICAM_ERROR;
    const char *if_name = get_interface_name_for_type(type);
    
    switch (type) {
        case COMM_TYPE_WIFI:
            if (g_communication_service.known_network_count == 0) {
                /* No saved WiFi credentials yet: mirror HaLow unprovisioned
                 * switch — keep WiFi selected for configuration without
                 * blocking for timeout_ms or pinning preferred_type. */
                result->success = AICAM_TRUE;
                result->switch_time_ms = rtc_get_uptime_ms() - start_time;
                LOG_SVC_INFO("WiFi has no saved network; selected for configuration");
                return AICAM_OK;
            }
            connect_result = try_connect_known_networks(scan_before_connect, AICAM_FALSE);
            if (connect_result != AICAM_OK && !communication_is_type_connected(COMM_TYPE_WIFI)) {
                /* try_connect_known_networks() is synchronous and already
                 * stopped STA on failure; return immediately so the user can
                 * configure/connect on the WiFi page without waiting timeout_ms. */
                snprintf(result->error_message, sizeof(result->error_message),
                         "Connection failed for wifi (type selected for configuration)");
                result->switch_time_ms = rtc_get_uptime_ms() - start_time;
                result->success = AICAM_TRUE;
                LOG_SVC_WARN("WiFi known-network connect failed (%d); selected for UI configuration",
                             connect_result);
                return AICAM_OK;
            }
            break;

#if NETIF_WIFI_HALOW_IS_ENABLE
        case COMM_TYPE_HALOW:
        {
            /* HaLow is exclusive: stop PoE (EXTI15 conflict) + 4G */
            communication_stop_conflicting(COMM_TYPE_HALOW);

            if (!netif_init_manager_is_ready(NETIF_NAME_WIFI_HALOW)) {
                if (!g_communication_service.halow_init_started) {
                    g_communication_service.halow_init_started = AICAM_TRUE;
                    (void)netif_init_manager_init_async(NETIF_NAME_WIFI_HALOW);
                }
                connect_result = netif_init_manager_wait_ready(NETIF_NAME_WIFI_HALOW, timeout_ms);
                if (connect_result == AICAM_OK) {
                    g_communication_service.halow_initialized = AICAM_TRUE;
                    g_communication_service.halow_available = AICAM_TRUE;
                    g_communication_service.halow_ready = AICAM_TRUE;
                }
            } else {
                connect_result = AICAM_OK;
                g_communication_service.halow_initialized = AICAM_TRUE;
                g_communication_service.halow_available = AICAM_TRUE;
                g_communication_service.halow_ready = AICAM_TRUE;
            }

            if (connect_result == AICAM_OK && g_communication_service.halow_initialized) {
                network_service_config_t net_cfg;
                aicam_bool_t halow_provisioned =
                    (json_config_get_network_service_config(&net_cfg) == AICAM_OK &&
                     net_cfg.halow_ssid[0] != '\0');

                if (!halow_provisioned) {
                    /* Never provisioned (no DPP, no saved SSID): mirror the WiFi
                     * switch — keep the type selected for configuration instead of
                     * attempting a netif up the driver rejects (ssid=''). */
                    result->success = AICAM_TRUE;
                    result->switch_time_ms = rtc_get_uptime_ms() - start_time;
                    LOG_SVC_INFO("HaLow has no saved SSID; selected for configuration");
                    return AICAM_OK;
                }

                connect_result = apply_halow_config_from_json();

                if (connect_result == AICAM_OK) {
                    if (scan_before_connect &&
                        !halow_scan_contains_ssid(net_cfg.halow_ssid, 0U)) {
                        snprintf(result->error_message, sizeof(result->error_message),
                                 "HaLow SSID \"%s\" not found in scan", net_cfg.halow_ssid);
                        connect_result = AICAM_ERROR;
                    }
                }

                if (connect_result == AICAM_OK) {
                    connect_result = (aicam_result_t)nm_ctrl_netif_up(NETIF_NAME_WIFI_HALOW);
                }
            } else if (connect_result == AICAM_OK) {
                connect_result = AICAM_ERROR_UNAVAILABLE;
            }
            break;
        }
#else
        case COMM_TYPE_HALOW:
            snprintf(result->error_message, sizeof(result->error_message),
                     "HaLow is not enabled");
            return AICAM_ERROR_UNAVAILABLE;
#endif
            
        case COMM_TYPE_CELLULAR:
            /* 4G conflicts with HaLow only; PoE coexists */
            communication_stop_conflicting(COMM_TYPE_CELLULAR);

            connect_result = communication_cellular_connect();
            break;
            
        case COMM_TYPE_POE:
            /* PoE conflicts with HaLow (EXTI15); 4G coexists */
            communication_stop_conflicting(COMM_TYPE_POE);

            connect_result = communication_poe_connect();
            break;
            
        default:
            snprintf(result->error_message, sizeof(result->error_message),
                     "Invalid communication type");
            return AICAM_ERROR_INVALID_PARAM;
    }

#if NETIF_WIFI_HALOW_IS_ENABLE
    if (type == COMM_TYPE_HALOW && connect_result != AICAM_OK) {
        if (result->error_message[0] == '\0') {
            snprintf(result->error_message, sizeof(result->error_message),
                     "HaLow connection failed: %d", connect_result);
        }
        result->switch_time_ms = rtc_get_uptime_ms() - start_time;
        return connect_result;
    }
#endif
    
    // Wait for connection with timeout
    uint32_t elapsed = 0;
    while (elapsed < timeout_ms) {
        if (communication_is_type_connected(type)) {
            // Set as default network interface
            if (if_name) {
                nm_ctrl_set_default_netif(if_name);
            }
            
            g_communication_service.active_type = type;
            result->success = AICAM_TRUE;
            result->switch_time_ms = rtc_get_uptime_ms() - start_time;

            /* Network ready for MQTT / remote wakeup (Service 8 = SERVICE_READY_STA). */
            if (type == COMM_TYPE_WIFI || type == COMM_TYPE_HALOW ||
                type == COMM_TYPE_CELLULAR || type == COMM_TYPE_POE) {
                (void)service_set_sta_ready(AICAM_TRUE);
            }
            
            // Update device communication type
            device_service_update_communication_type();

            /* Pin preferred only after a real connection — failed switches keep
             * the previous auto/manual setting (see selected_type update above). */
            (void)communication_set_preferred_type(type);

            LOG_SVC_INFO("Successfully switched to %s in %u ms",
                        communication_type_to_string(type), result->switch_time_ms);
            return AICAM_OK;
        }
        
        osDelay(100);
        elapsed = rtc_get_uptime_ms() - start_time;
    }
    
#if NETIF_WIFI_HALOW_IS_ENABLE
    if (type == COMM_TYPE_HALOW) {
        snprintf(result->error_message, sizeof(result->error_message),
                 "Connection timeout for %s", communication_type_to_string(type));
        result->switch_time_ms = rtc_get_uptime_ms() - start_time;
        LOG_SVC_WARN("HaLow connection timeout");
        return AICAM_ERROR_TIMEOUT;
    }
#endif

    // Timeout - but selected_type is already updated for UI
    // User can still configure this type in the UI
    snprintf(result->error_message, sizeof(result->error_message),
             "Connection timeout for %s (type selected for configuration)", 
             communication_type_to_string(type));
    result->switch_time_ms = rtc_get_uptime_ms() - start_time;
    
    LOG_SVC_WARN("Connection timeout for %s, but type is selected for UI configuration", 
                 communication_type_to_string(type));
    
    // Return OK because selected_type was updated successfully
    // The connection timeout is not a fatal error - user can configure and retry
    result->success = AICAM_TRUE;  // Selected type switch succeeded
    return AICAM_OK;
}

aicam_result_t communication_set_preferred_type(communication_type_t type)
{
    if (type >= COMM_TYPE_MAX) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    aicam_bool_t auto_priority = (type == COMM_TYPE_NONE) ? AICAM_TRUE : AICAM_FALSE;
    g_communication_service.preferred_type = type;
    g_communication_service.config.preferred_type = type;
    g_communication_service.config.enable_auto_priority = auto_priority;
    
    // Save to NVS
    network_service_config_t net_cfg;
    if (json_config_get_network_service_config(&net_cfg) == AICAM_OK) {
        net_cfg.preferred_comm_type = (uint32_t)type;
        net_cfg.enable_auto_priority = auto_priority;
        json_config_set_network_service_config(&net_cfg);
    }
    
    LOG_SVC_INFO("Preferred communication type set to: %s (auto_priority=%d)",
                 communication_type_to_string(type), auto_priority);
    
    return AICAM_OK;
}

communication_type_t communication_get_preferred_type(void)
{
    return g_communication_service.preferred_type;
}

aicam_result_t communication_apply_priority(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    update_type_info_cache();
    
    communication_type_t target = get_highest_priority_connected_type();
    if (target == COMM_TYPE_NONE) {
        LOG_SVC_INFO("No connected communication type available");
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    if (target == g_communication_service.active_type) {
        LOG_SVC_INFO("Already using highest priority type: %s", communication_type_to_string(target));
        return AICAM_OK;
    }
    
    LOG_SVC_INFO("Applying priority: switching to %s", communication_type_to_string(target));
    
    communication_switch_result_t result;
    return communication_switch_type_sync(target, &result,
            g_communication_service.config.connection_timeout_ms, AICAM_FALSE);
}

aicam_result_t communication_set_auto_priority(aicam_bool_t enable)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    g_communication_service.config.enable_auto_priority = enable;
    
    // Save to NVS
    network_service_config_t net_cfg;
    if (json_config_get_network_service_config(&net_cfg) == AICAM_OK) {
        net_cfg.enable_auto_priority = enable;
        json_config_set_network_service_config(&net_cfg);
    }
    
    LOG_SVC_INFO("Auto priority %s", enable ? "enabled" : "disabled");
    
    return AICAM_OK;
}

aicam_bool_t communication_get_auto_priority(void)
{
    return g_communication_service.config.enable_auto_priority;
}

/* ==================== Cellular/4G Management APIs ==================== */

communication_status_t communication_cellular_get_status(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized || !g_communication_service.cellular_available) {
        return COMM_STATUS_UNAVAILABLE;
    }
    
    update_type_info_cache();
    return g_communication_service.type_info[COMM_TYPE_CELLULAR].status;
#else
    return COMM_STATUS_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_get_settings(cellular_connection_settings_t *settings)
{
    if (!settings) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    *settings = g_communication_service.cellular_settings;
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_set_settings(const cellular_connection_settings_t *settings)
{
    if (!settings) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Store settings
    g_communication_service.cellular_settings = *settings;
    
    // Apply to netif configuration
    netif_config_t cellular_cfg = {0};
    nm_get_netif_cfg(NETIF_NAME_4G_CAT1, &cellular_cfg);
    
    strncpy(cellular_cfg.cellular_cfg.apn, settings->apn, sizeof(cellular_cfg.cellular_cfg.apn) - 1);
    strncpy(cellular_cfg.cellular_cfg.user, settings->username, sizeof(cellular_cfg.cellular_cfg.user) - 1);
    strncpy(cellular_cfg.cellular_cfg.passwd, settings->password, sizeof(cellular_cfg.cellular_cfg.passwd) - 1);
    strncpy(cellular_cfg.cellular_cfg.pin, settings->pin_code, sizeof(cellular_cfg.cellular_cfg.pin) - 1);
    cellular_cfg.cellular_cfg.authentication = (uint8_t)settings->authentication;
    cellular_cfg.cellular_cfg.is_enable_roam = settings->enable_roaming ? 1 : 0;
    cellular_cfg.cellular_cfg.isp_selected = settings->operator;
    strncpy(cellular_cfg.cellular_cfg.plmn, settings->plmn, sizeof(cellular_cfg.cellular_cfg.plmn) - 1);
    cellular_cfg.cellular_cfg.plmn[sizeof(cellular_cfg.cellular_cfg.plmn) - 1] = '\0';
    
    aicam_result_t result = nm_set_netif_cfg(NETIF_NAME_4G_CAT1, &cellular_cfg);
    
    if (result == AICAM_OK) {
        LOG_SVC_INFO("Cellular settings applied: APN=%s, Auth=%d", 
                    settings->apn, settings->authentication);
    } else {
        LOG_SVC_ERROR("Failed to apply cellular settings: %d", result);
    }
    
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_save_settings(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Save cellular settings to NVS
    network_service_config_t net_cfg;
    aicam_result_t result = json_config_get_network_service_config(&net_cfg);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get network service config: %d", result);
        return result;
    }
    
    // Update cellular configuration
    strncpy(net_cfg.cellular.apn, g_communication_service.cellular_settings.apn,
            sizeof(net_cfg.cellular.apn) - 1);
    net_cfg.cellular.apn[sizeof(net_cfg.cellular.apn) - 1] = '\0';
    
    strncpy(net_cfg.cellular.username, g_communication_service.cellular_settings.username,
            sizeof(net_cfg.cellular.username) - 1);
    net_cfg.cellular.username[sizeof(net_cfg.cellular.username) - 1] = '\0';
    
    strncpy(net_cfg.cellular.password, g_communication_service.cellular_settings.password,
            sizeof(net_cfg.cellular.password) - 1);
    net_cfg.cellular.password[sizeof(net_cfg.cellular.password) - 1] = '\0';
    
    strncpy(net_cfg.cellular.pin_code, g_communication_service.cellular_settings.pin_code,
            sizeof(net_cfg.cellular.pin_code) - 1);
    net_cfg.cellular.pin_code[sizeof(net_cfg.cellular.pin_code) - 1] = '\0';

    net_cfg.cellular.authentication = (uint8_t)g_communication_service.cellular_settings.authentication;
    net_cfg.cellular.enable_roaming = g_communication_service.cellular_settings.enable_roaming;
    net_cfg.cellular.operator = g_communication_service.cellular_settings.operator;
    strncpy(net_cfg.cellular.plmn, g_communication_service.cellular_settings.plmn,
            sizeof(net_cfg.cellular.plmn) - 1);
    net_cfg.cellular.plmn[sizeof(net_cfg.cellular.plmn) - 1] = '\0';
    
    result = json_config_set_network_service_config(&net_cfg);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to save cellular settings to NVS: %d", result);
        return result;
    }
    
    LOG_SVC_INFO("Cellular settings saved to NVS: APN=%s", net_cfg.cellular.apn);
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_connect(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!g_communication_service.cellular_available) {
        return AICAM_ERROR_UNAVAILABLE;
    }
    
    // Check current state
    netif_state_t state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
    if (state == NETIF_STATE_UP) {
        LOG_SVC_INFO("Cellular already connected");
        return AICAM_OK;
    }
    
    if (state == NETIF_STATE_DEINIT) {
        // Need to initialize first
        LOG_SVC_INFO("Initializing cellular before connect...");
        aicam_result_t init_result = nm_ctrl_netif_init(NETIF_NAME_4G_CAT1);
        if (init_result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to initialize cellular: %d", init_result);
            return init_result;
        }
    }
    
    LOG_SVC_INFO("Connecting cellular network...");
    g_communication_service.cellular_connect_start_time = rtc_get_uptime_ms();
    
    aicam_result_t result = nm_ctrl_netif_up(NETIF_NAME_4G_CAT1);
    if (result == AICAM_OK) {
        // Update info
        g_communication_service.cellular_info.network_status = COMM_STATUS_CONNECTED;
        g_communication_service.cellular_info.connection_start_time = rtc_get_timeStamp();
        
        // Get IP info
        netif_info_t info;
        if (nm_get_netif_info(NETIF_NAME_4G_CAT1, &info) == AICAM_OK) {
            snprintf(g_communication_service.cellular_info.ipv4_address,
                     sizeof(g_communication_service.cellular_info.ipv4_address),
                     "%d.%d.%d.%d", info.ip_addr[0], info.ip_addr[1],
                     info.ip_addr[2], info.ip_addr[3]);
            snprintf(g_communication_service.cellular_info.ipv4_gateway,
                     sizeof(g_communication_service.cellular_info.ipv4_gateway),
                     "%d.%d.%d.%d", info.gw[0], info.gw[1], info.gw[2], info.gw[3]);
        }
        
        update_type_info_cache();

        //sta ready
        service_set_sta_ready(AICAM_TRUE);
        LOG_SVC_INFO("Cellular connected: IP=%s", g_communication_service.cellular_info.ipv4_address);
    } else {
        LOG_SVC_ERROR("Failed to connect cellular: %d", result);
        g_communication_service.cellular_info.network_status = COMM_STATUS_ERROR;
    }
    
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_disconnect(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    //if already disconnected, return success
    netif_state_t state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
    if (state != NETIF_STATE_UP) {
        LOG_SVC_INFO("Cellular is not connected");
        return AICAM_OK;
    }
    
    LOG_SVC_INFO("Disconnecting cellular network...");
    
    aicam_result_t result = nm_ctrl_netif_down(NETIF_NAME_4G_CAT1);
    if (result == AICAM_OK) {
        g_communication_service.cellular_info.network_status = COMM_STATUS_DISCONNECTED;
        g_communication_service.cellular_info.connection_duration_sec = 0;
        update_type_info_cache();
        LOG_SVC_INFO("Cellular disconnected");
    } else {
        LOG_SVC_ERROR("Failed to disconnect cellular: %d", result);
    }
    
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_get_detail_info(cellular_detail_info_t *info)
{
    if (!info) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Always refresh before returning to ensure latest info
    // aicam_result_t result = communication_cellular_refresh_info();
    // if (result != AICAM_OK) {
    //     LOG_SVC_WARN("Failed to refresh cellular info: %d, use cached info", result);
    // }

    // Update connection duration
    if (g_communication_service.cellular_info.network_status == COMM_STATUS_CONNECTED &&
        g_communication_service.cellular_info.connection_start_time > 0) {
        g_communication_service.cellular_info.connection_duration_sec =
            rtc_get_timeStamp() - g_communication_service.cellular_info.connection_start_time;
    }

    // Update DNS
    uint8_t dns_server[4] = {0};
    aicam_result_t 
    result = nm_ctrl_get_dns_server(0, dns_server);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get DNS server: %d", result);
        return result;
    }
    snprintf(g_communication_service.cellular_info.ipv4_dns,
             sizeof(g_communication_service.cellular_info.ipv4_dns),
             "%d.%d.%d.%d", dns_server[0], dns_server[1], dns_server[2], dns_server[3]);

    *info = g_communication_service.cellular_info;
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_refresh_info(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized || !g_communication_service.cellular_available) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    LOG_SVC_INFO("Refreshing cellular information...");
    
    // Need to be in DOWN state to refresh info (based on 4g_netif_usage.md)
    netif_state_t state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
    aicam_bool_t was_up = (state == NETIF_STATE_UP);
    
    if (was_up) {
        LOG_SVC_INFO("Cellular is UP, getting info from cache...");
        // Down the cellular network
        aicam_result_t result = nm_ctrl_netif_down(NETIF_NAME_4G_CAT1);
        if (result != AICAM_OK) {
            LOG_SVC_ERROR("Failed to down cellular network: %d", result);
            return result;
        }
    }
    
    // Get netif info
    netif_info_t cellular_info;
    aicam_result_t result = nm_get_netif_info(NETIF_NAME_4G_CAT1, &cellular_info);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get cellular info: %d", result);
        return result;
    }
    
    // Update our cache
    strncpy(g_communication_service.cellular_info.imei, 
            cellular_info.cellular_info.imei,
            sizeof(g_communication_service.cellular_info.imei) - 1);
    strncpy(g_communication_service.cellular_info.imsi,
            cellular_info.cellular_info.imsi,
            sizeof(g_communication_service.cellular_info.imsi) - 1);
    strncpy(g_communication_service.cellular_info.iccid,
            cellular_info.cellular_info.iccid,
            sizeof(g_communication_service.cellular_info.iccid) - 1);
    strncpy(g_communication_service.cellular_info.model,
            cellular_info.cellular_info.model_name,
            sizeof(g_communication_service.cellular_info.model) - 1);
    strncpy(g_communication_service.cellular_info.version,
            cellular_info.cellular_info.version,
            sizeof(g_communication_service.cellular_info.version) - 1);
    strncpy(g_communication_service.cellular_info.isp,
            cellular_info.cellular_info.operator,
            sizeof(g_communication_service.cellular_info.isp) - 1);
    strncpy(g_communication_service.cellular_info.network_type,
            cellular_info.cellular_info.network_type,
            sizeof(g_communication_service.cellular_info.network_type) - 1);
    strncpy(g_communication_service.cellular_info.plmn_id,
            cellular_info.cellular_info.plmn_id,
            sizeof(g_communication_service.cellular_info.plmn_id) - 1);
    strncpy(g_communication_service.cellular_info.cell_id,
            cellular_info.cellular_info.cell_id,
            sizeof(g_communication_service.cellular_info.cell_id) - 1);
    strncpy(g_communication_service.cellular_info.lac,
            cellular_info.cellular_info.lac,
            sizeof(g_communication_service.cellular_info.lac) - 1);
    strncpy(g_communication_service.cellular_info.register_status,
            cellular_info.cellular_info.registration_status,
            sizeof(g_communication_service.cellular_info.register_status) - 1);
    strncpy(g_communication_service.cellular_info.sim_status,
            cellular_info.cellular_info.sim_status,
            sizeof(g_communication_service.cellular_info.sim_status) - 1);
    
    g_communication_service.cellular_info.csq = cellular_info.cellular_info.csq_value;
    g_communication_service.cellular_info.csq_level = cellular_info.cellular_info.csq_level;
    g_communication_service.cellular_info.rssi = cellular_info.cellular_info.rssi;
    g_communication_service.cellular_info.signal_level = cellular_info.cellular_info.csq_level;
    
    LOG_SVC_INFO("Cellular info refreshed: IMEI=%s, Signal=%d dBm",
                g_communication_service.cellular_info.imei,
                g_communication_service.cellular_info.rssi);

    // Up the cellular network
    result = nm_ctrl_netif_up(NETIF_NAME_4G_CAT1);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to up cellular network: %d", result);
        return result;
    }


    // Get IP info
    if (nm_get_netif_info(NETIF_NAME_4G_CAT1, &cellular_info) == AICAM_OK) {
        snprintf(g_communication_service.cellular_info.ipv4_address,
                 sizeof(g_communication_service.cellular_info.ipv4_address),
                 "%d.%d.%d.%d", cellular_info.ip_addr[0], cellular_info.ip_addr[1],
                 cellular_info.ip_addr[2], cellular_info.ip_addr[3]);
        snprintf(g_communication_service.cellular_info.ipv4_gateway,
                 sizeof(g_communication_service.cellular_info.ipv4_gateway),
                 "%d.%d.%d.%d", cellular_info.gw[0], cellular_info.gw[1], cellular_info.gw[2], cellular_info.gw[3]);
    }
    
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_cellular_send_at_command(const char *command,
                                                      char *response,
                                                      uint32_t response_size,
                                                      uint32_t timeout_ms)
{
    if (!command || !response || response_size == 0) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized || !g_communication_service.cellular_available) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // According to 4g_netif_usage.md, AT commands can only be sent when netif is DOWN
    netif_state_t state = nm_get_netif_state(NETIF_NAME_4G_CAT1);
    if (state != NETIF_STATE_DOWN) {
        LOG_SVC_ERROR("Cannot send AT command: cellular must be in DOWN state");
        strncpy(response, "Error: Cellular must be disconnected to send AT commands", response_size - 1);
        response[response_size - 1] = '\0';
        return AICAM_ERROR_BUSY;
    }
    
    // Check modem state - must be in INIT state
    modem_state_t modem_state = modem_device_get_state();
    if (modem_state != MODEM_STATE_INIT) {
        LOG_SVC_ERROR("Cannot send AT command: modem not in INIT state (current: %d)", modem_state);
        strncpy(response, "Error: Modem not initialized or in PPP mode", response_size - 1);
        response[response_size - 1] = '\0';
        return AICAM_ERROR_BUSY;
    }
    
    LOG_SVC_INFO("Sending AT command: %s", command);
    
    // Get external modem AT handle
    extern modem_at_handle_t modem_at_handle;
    
    // Prepare AT command buffer (add \r\n if not present)
    char at_cmd[MODEM_AT_CMD_LEN_MAXIMUM] = {0};
    size_t cmd_len = strlen(command);
    
    if (cmd_len >= MODEM_AT_CMD_LEN_MAXIMUM - 3) {
        LOG_SVC_ERROR("AT command too long: %zu bytes", cmd_len);
        strncpy(response, "Error: AT command too long", response_size - 1);
        response[response_size - 1] = '\0';
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Copy command and ensure it ends with \r\n
    strncpy(at_cmd, command, sizeof(at_cmd) - 3);
    if (cmd_len < 2 || command[cmd_len - 1] != '\n') {
        // Add \r\n if not present
        if (cmd_len >= 1 && command[cmd_len - 1] == '\r') {
            strcat(at_cmd, "\n");
        } else {
            strcat(at_cmd, "\r\n");
        }
    }
    
    // Allocate response buffers
    int rsp_num = MODEM_AT_RSP_MAX_LINE_NUM;  // Request max lines
    char *rsp_list[MODEM_AT_RSP_MAX_LINE_NUM] = {0};
    aicam_bool_t alloc_failed = AICAM_FALSE;
    
    for (int i = 0; i < rsp_num; i++) {
        rsp_list[i] = (char *)buffer_calloc(1, MODEM_AT_RSP_LEN_MAXIMUM);
        if (rsp_list[i] == NULL) {
            LOG_SVC_ERROR("Failed to allocate response buffer %d", i);
            alloc_failed = AICAM_TRUE;
            break;
        }
    }
    
    if (alloc_failed) {
        // Free any allocated buffers
        for (int i = 0; i < rsp_num; i++) {
            if (rsp_list[i] != NULL) {
                buffer_free(rsp_list[i]);
                rsp_list[i] = NULL;
            }
        }
        strncpy(response, "Error: Memory allocation failed", response_size - 1);
        response[response_size - 1] = '\0';
        return AICAM_ERROR_NO_MEMORY;
    }
    
    // Set timeout (use default if not specified)
    if (timeout_ms == 0) {
        timeout_ms = 500;  // Default 500ms
    }
    
    // Send AT command and wait for response
    int ret = modem_at_cmd_wait_rsp(&modem_at_handle, at_cmd, rsp_list, rsp_num, timeout_ms);
    
    aicam_result_t result = AICAM_OK;
    
    if (ret >= MODEM_OK && ret > 0) {
        // Success - combine all response lines into output buffer
        response[0] = '\0';
        size_t total_len = 0;
        
        for (int i = 0; i < ret && i < rsp_num; i++) {
            if (rsp_list[i] != NULL && rsp_list[i][0] != '\0') {
                size_t line_len = strlen(rsp_list[i]);
                
                // Check if we have space for this line (plus newline and null terminator)
                if (total_len + line_len + 2 < response_size) {
                    if (total_len > 0) {
                        strcat(response, "\n");
                        total_len++;
                    }
                    strcat(response, rsp_list[i]);
                    total_len += line_len;
                } else {
                    // Response buffer full
                    LOG_SVC_WARN("Response buffer full, truncating at line %d", i);
                    break;
                }
            }
        }
        
        LOG_SVC_INFO("AT command response (%d lines): %s", ret, response);
        result = AICAM_OK;
        
    } else if (ret == MODEM_ERR_TIMEOUT) {
        LOG_SVC_ERROR("AT command timeout after %lu ms", (unsigned long)timeout_ms);
        strncpy(response, "Error: Command timeout", response_size - 1);
        response[response_size - 1] = '\0';
        result = AICAM_ERROR_TIMEOUT;
        
    } else {
        LOG_SVC_ERROR("AT command failed with error: %d", ret);
        snprintf(response, response_size, "Error: AT command failed (code: %d)", ret);
        result = AICAM_ERROR;
    }
    
    // Free response buffers
    for (int i = 0; i < rsp_num; i++) {
        if (rsp_list[i] != NULL) {
            buffer_free(rsp_list[i]);
            rsp_list[i] = NULL;
        }
    }
    
    return result;
#else
    strncpy(response, "Error: Cellular support not enabled", response_size - 1);
    response[response_size - 1] = '\0';
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_bool_t communication_cellular_is_available(void)
{
#if NETIF_4G_CAT1_IS_ENABLE
    return g_communication_service.cellular_available;
#else
    return AICAM_FALSE;
#endif
}

aicam_result_t communication_cellular_get_imei(char *imei)
{
    if (!imei) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    strncpy(imei, g_communication_service.cellular_info.imei, 31);
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

/* ==================== PoE/Ethernet Management APIs ==================== */

communication_status_t communication_poe_get_status(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.initialized || !g_communication_service.poe_available) {
        return COMM_STATUS_UNAVAILABLE;
    }
    
    update_type_info_cache();
    return g_communication_service.type_info[COMM_TYPE_POE].status;
#else
    return COMM_STATUS_UNAVAILABLE;
#endif
}

aicam_bool_t communication_poe_is_available(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    return g_communication_service.poe_available;
#else
    return AICAM_FALSE;
#endif
}

aicam_result_t communication_poe_connect(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.initialized) {
        LOG_SVC_ERROR("[PoE] Service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    if (!g_communication_service.poe_available) {
        LOG_SVC_WARN("[PoE] Module not available");
        return AICAM_ERROR_UNAVAILABLE;
    }

    netif_state_t state = nm_get_netif_state(NETIF_NAME_ETH_WAN);
    if (state == NETIF_STATE_UP) {
        LOG_SVC_INFO("[PoE] Already connected");
        return AICAM_OK;
    }

    // Load IP configuration from persistent storage
    poe_config_persist_t poe_cfg;
    const char* ip_mode_str = "dhcp";
    aicam_bool_t config_loaded = AICAM_FALSE;
    if (json_config_get_poe_config(&poe_cfg) == AICAM_OK) {
        ip_mode_str = (poe_cfg.ip_mode == POE_IP_MODE_STATIC) ? "static" : "dhcp";
        config_loaded = AICAM_TRUE;
    }

    // Initialize interface if in DEINIT state
    if (state == NETIF_STATE_DEINIT) {
        LOG_SVC_INFO("[PoE] Initializing interface...");
        aicam_result_t init_result = nm_ctrl_netif_init(NETIF_NAME_ETH_WAN);
        if (init_result != AICAM_OK) {
            LOG_SVC_ERROR("[PoE] Init failed: %d (status: %s)", init_result,
                         poe_status_code_to_string(POE_STATUS_ERROR));
            return init_result;
        }
    }

    // nm_get_netif_cfg/nm_set_netif_cfg can be called in any state (DEINIT/DOWN/UP)
    if (config_loaded) {
        netif_config_t netif_cfg;
        //update dns server
        uint8_t dns_primary[4] = {0};
        uint8_t dns_secondary[4] = {0};
        nm_ctrl_get_dns_server(0, dns_primary);
        nm_ctrl_get_dns_server(1, dns_secondary);
        if(poe_cfg.dns_primary[0] != dns_primary[0] || poe_cfg.dns_primary[1] != dns_primary[1] || poe_cfg.dns_primary[2] != dns_primary[2] || poe_cfg.dns_primary[3] != dns_primary[3]){
            nm_ctrl_set_dns_server(0, poe_cfg.dns_primary);
        }
        if(poe_cfg.dns_secondary[0] != dns_secondary[0] || poe_cfg.dns_secondary[1] != dns_secondary[1] || poe_cfg.dns_secondary[2] != dns_secondary[2] || poe_cfg.dns_secondary[3] != dns_secondary[3]){
            nm_ctrl_set_dns_server(1, poe_cfg.dns_secondary);
        }
        int get_ret = nm_get_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
        if (get_ret == 0) {
            LOG_SVC_DEBUG("[PoE] Current netif ip_mode=%d before setting", netif_cfg.ip_mode);
            if (poe_cfg.ip_mode == POE_IP_MODE_STATIC) {
                netif_cfg.ip_mode = NETIF_IP_MODE_STATIC;
                memcpy(netif_cfg.ip_addr, poe_cfg.ip_addr, 4);
                memcpy(netif_cfg.netmask, poe_cfg.netmask, 4);
                memcpy(netif_cfg.gw, poe_cfg.gateway, 4);
                LOG_SVC_INFO("[PoE] Applying static IP config: %d.%d.%d.%d",
                            poe_cfg.ip_addr[0], poe_cfg.ip_addr[1],
                            poe_cfg.ip_addr[2], poe_cfg.ip_addr[3]);
            } else {
                netif_cfg.ip_mode = NETIF_IP_MODE_DHCP;
                // Use last DHCP IP for quick recovery hint if available
                if (poe_cfg.persist_last_ip &&
                    !(poe_cfg.last_dhcp_ip[0] == 0 && poe_cfg.last_dhcp_ip[1] == 0 &&
                      poe_cfg.last_dhcp_ip[2] == 0 && poe_cfg.last_dhcp_ip[3] == 0)) {
                    LOG_SVC_DEBUG("[PoE] Last DHCP IP hint: %d.%d.%d.%d",
                                 poe_cfg.last_dhcp_ip[0], poe_cfg.last_dhcp_ip[1],
                                 poe_cfg.last_dhcp_ip[2], poe_cfg.last_dhcp_ip[3]);
                }
            }

            if (poe_cfg.hostname[0] != '\0') {
                strncpy(s_poe_hostname, poe_cfg.hostname, sizeof(s_poe_hostname) - 1);
                s_poe_hostname[sizeof(s_poe_hostname) - 1] = '\0';
                netif_cfg.host_name = s_poe_hostname;
            }

            // Set configuration (this does not bring up the interface since current state is DOWN)
            int set_ret = nm_set_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
            if (set_ret != 0) {
                LOG_SVC_ERROR("[PoE] Failed to set netif config: %d", set_ret);
            } else {
                LOG_SVC_INFO("[PoE] Netif config applied, ip_mode=%d", netif_cfg.ip_mode);
            }
        } else {
            LOG_SVC_ERROR("[PoE] Failed to get netif config: %d", get_ret);
        }
    }

    LOG_SVC_INFO("[PoE] Connecting (mode=%s)...", ip_mode_str);

    // Connect the interface using nm_ctrl_netif_up
    uint32_t start_time = osKernelGetTickCount();
    aicam_result_t result = nm_ctrl_netif_up(NETIF_NAME_ETH_WAN);
    uint32_t elapsed_ms = osKernelGetTickCount() - start_time;

    if (result == AICAM_OK) {
        update_type_info_cache();
        service_set_sta_ready(AICAM_TRUE);

        // Log connection details 
        netif_info_t netif_info;
        if (nm_get_netif_info(NETIF_NAME_ETH_WAN, &netif_info) == 0) {
            LOG_SVC_INFO("[PoE] Connected - IP=%d.%d.%d.%d, GW=%d.%d.%d.%d (took %ums)",
                        netif_info.ip_addr[0], netif_info.ip_addr[1],
                        netif_info.ip_addr[2], netif_info.ip_addr[3],
                        netif_info.gw[0], netif_info.gw[1],
                        netif_info.gw[2], netif_info.gw[3],
                        elapsed_ms);
        }
    } else {
        LOG_SVC_ERROR("[PoE] Connect failed: %d (status: %s, elapsed: %ums)",
                     result, poe_status_code_to_string(POE_STATUS_ERROR), elapsed_ms);
    }

    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_disconnect(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Log current IP before disconnect
    netif_info_t netif_info;
    if (nm_get_netif_info(NETIF_NAME_ETH_WAN, &netif_info) == 0 && 
        netif_info.state == NETIF_STATE_UP) {
        LOG_SVC_INFO("[PoE] Disconnecting (IP=%d.%d.%d.%d)...",
                    netif_info.ip_addr[0], netif_info.ip_addr[1], 
                    netif_info.ip_addr[2], netif_info.ip_addr[3]);
    } else {
        LOG_SVC_INFO("[PoE] Disconnecting...");
    }
    
    aicam_result_t result = nm_ctrl_netif_down(NETIF_NAME_ETH_WAN);
    if (result == AICAM_OK) {
        update_type_info_cache();
        LOG_SVC_INFO("[PoE] Disconnected (status: %s)", 
                    poe_status_code_to_string(POE_STATUS_LINK_DOWN));
    } else {
        LOG_SVC_ERROR("[PoE] Disconnect failed: %d", result);
    }
    
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_get_detail_info(poe_detail_info_t *info)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!info) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    memset(info, 0, sizeof(poe_detail_info_t));

    // Get network interface configuration using nm_get_netif_cfg
    netif_config_t netif_cfg;
    int cfg_ret = nm_get_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
    if (cfg_ret == 0) {
        // IP mode from netif config (actual running config)
        info->ip_mode = (netif_cfg.ip_mode == NETIF_IP_MODE_STATIC) ? 1 : 0;

        // Hostname from config
        if (netif_cfg.host_name) {
            strncpy(info->hostname, netif_cfg.host_name, sizeof(info->hostname) - 1);
        }
    }

    // Get network interface info for status and addresses
    netif_info_t netif_info;
    int ret = nm_get_netif_info(NETIF_NAME_ETH_WAN, &netif_info);
    if (ret == 0) {
        // Network status
        info->network_status = g_communication_service.type_info[COMM_TYPE_POE].status;
        info->link_up = (netif_info.state == NETIF_STATE_UP);
        info->poe_powered = g_communication_service.poe_available;

        // Format IP addresses from netif_info (current actual addresses)
        snprintf(info->ip_address, sizeof(info->ip_address), "%d.%d.%d.%d",
                netif_info.ip_addr[0], netif_info.ip_addr[1],
                netif_info.ip_addr[2], netif_info.ip_addr[3]);
        snprintf(info->netmask, sizeof(info->netmask), "%d.%d.%d.%d",
                netif_info.netmask[0], netif_info.netmask[1],
                netif_info.netmask[2], netif_info.netmask[3]);
        snprintf(info->gateway, sizeof(info->gateway), "%d.%d.%d.%d",
                netif_info.gw[0], netif_info.gw[1],
                netif_info.gw[2], netif_info.gw[3]);

        // Get DNS servers
        uint8_t dns1[4], dns2[4];
        if (nm_ctrl_get_dns_server(0, dns1) == 0) {
            snprintf(info->dns_primary, sizeof(info->dns_primary), "%d.%d.%d.%d",
                    dns1[0], dns1[1], dns1[2], dns1[3]);
        }
        if (nm_ctrl_get_dns_server(1, dns2) == 0) {
            snprintf(info->dns_secondary, sizeof(info->dns_secondary), "%d.%d.%d.%d",
                    dns2[0], dns2[1], dns2[2], dns2[3]);
        }

        // MAC address
        snprintf(info->mac_address, sizeof(info->mac_address),
                "%02X:%02X:%02X:%02X:%02X:%02X",
                netif_info.if_mac[0], netif_info.if_mac[1], netif_info.if_mac[2],
                netif_info.if_mac[3], netif_info.if_mac[4], netif_info.if_mac[5]);

        strncpy(info->interface_name, NETIF_NAME_ETH_WAN, sizeof(info->interface_name) - 1);

        // Hostname fallback from netif_info if not set from config
        if (info->hostname[0] == '\0' && netif_info.host_name) {
            strncpy(info->hostname, netif_info.host_name, sizeof(info->hostname) - 1);
        }

        // Status code and message
        info->status_code = (info->link_up && info->network_status == COMM_STATUS_CONNECTED) ?
                           POE_STATUS_CONNECTED : POE_STATUS_LINK_DOWN;
        strncpy(info->status_message, poe_status_code_to_string((poe_status_code_t)info->status_code),
               sizeof(info->status_message) - 1);
    }
    
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

uint8_t communication_poe_get_ip_mode(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    return (uint8_t)json_config_get_poe_ip_mode();
#else
    return 0;
#endif
}

aicam_result_t communication_poe_set_ip_mode(uint8_t mode)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (mode > POE_IP_MODE_STATIC) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    return json_config_set_poe_ip_mode((poe_ip_mode_t)mode);
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_get_static_config(poe_static_config_t *config)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    poe_config_persist_t poe_cfg;
    aicam_result_t result = json_config_get_poe_config(&poe_cfg);
    if (result == AICAM_OK) {
        memcpy(config->ip_addr, poe_cfg.ip_addr, 4);
        memcpy(config->netmask, poe_cfg.netmask, 4);
        memcpy(config->gateway, poe_cfg.gateway, 4);
        memcpy(config->dns_primary, poe_cfg.dns_primary, 4);
        memcpy(config->dns_secondary, poe_cfg.dns_secondary, 4);
        strncpy(config->hostname, poe_cfg.hostname, sizeof(config->hostname) - 1);
    }
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_set_static_config(const poe_static_config_t *config)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    poe_config_persist_t poe_cfg;
    aicam_result_t result = json_config_get_poe_config(&poe_cfg);
    if (result != AICAM_OK) {
        return result;
    }
    
    memcpy(poe_cfg.ip_addr, config->ip_addr, 4);
    memcpy(poe_cfg.netmask, config->netmask, 4);
    memcpy(poe_cfg.gateway, config->gateway, 4);
    memcpy(poe_cfg.dns_primary, config->dns_primary, 4);
    memcpy(poe_cfg.dns_secondary, config->dns_secondary, 4);
    strncpy(poe_cfg.hostname, config->hostname, sizeof(poe_cfg.hostname) - 1);
    
    LOG_SVC_INFO("PoE static config set: IP=%d.%d.%d.%d", 
                config->ip_addr[0], config->ip_addr[1], 
                config->ip_addr[2], config->ip_addr[3]);
    
    return json_config_set_poe_config(&poe_cfg);
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_save_config(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    poe_config_persist_t poe_cfg;
    aicam_result_t result = json_config_get_poe_config(&poe_cfg);
    if (result != AICAM_OK) {
        return result;
    }
    
    result = json_config_set_poe_config(&poe_cfg);
    if (result == AICAM_OK) {
        LOG_SVC_INFO("PoE configuration saved to NVS");
    }
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_load_config(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    poe_config_persist_t poe_cfg;
    aicam_result_t result = json_config_get_poe_config(&poe_cfg);
    if (result == AICAM_OK) {
        LOG_SVC_INFO("PoE configuration loaded: mode=%d", poe_cfg.ip_mode);
    }
    return result;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_apply_config(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.initialized) {
        LOG_SVC_ERROR("[PoE] Service not initialized");
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    // Load configuration
    poe_config_persist_t poe_cfg;
    aicam_result_t result = json_config_get_poe_config(&poe_cfg);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("[PoE] Failed to load config: %d", result);
        return result;
    }

    LOG_SVC_INFO("[PoE] Applying config: mode=%s, auto_reconnect=%s",
                poe_cfg.ip_mode == POE_IP_MODE_STATIC ? "static" : "dhcp",
                poe_cfg.auto_reconnect ? "yes" : "no");

    if (poe_cfg.ip_mode == POE_IP_MODE_STATIC) {
        LOG_SVC_INFO("[PoE] Static config: IP=%d.%d.%d.%d, GW=%d.%d.%d.%d, DNS=%d.%d.%d.%d",
                    poe_cfg.ip_addr[0], poe_cfg.ip_addr[1],
                    poe_cfg.ip_addr[2], poe_cfg.ip_addr[3],
                    poe_cfg.gateway[0], poe_cfg.gateway[1],
                    poe_cfg.gateway[2], poe_cfg.gateway[3],
                    poe_cfg.dns_primary[0], poe_cfg.dns_primary[1],
                    poe_cfg.dns_primary[2], poe_cfg.dns_primary[3]);
    }

    // Get current interface config 
    netif_config_t netif_cfg;
    result = nm_get_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
    if (result != 0) {
        LOG_SVC_ERROR("[PoE] Failed to get netif config");
        return AICAM_ERROR;
    }

    // Apply IP mode
    if (poe_cfg.ip_mode == POE_IP_MODE_STATIC) {
        netif_cfg.ip_mode = NETIF_IP_MODE_STATIC;
        memcpy(netif_cfg.ip_addr, poe_cfg.ip_addr, 4);
        memcpy(netif_cfg.netmask, poe_cfg.netmask, 4);
        memcpy(netif_cfg.gw, poe_cfg.gateway, 4);
    } else {
        netif_cfg.ip_mode = NETIF_IP_MODE_DHCP;
    }

    if (poe_cfg.hostname[0] != '\0') {
        strncpy(s_poe_hostname, poe_cfg.hostname, sizeof(s_poe_hostname) - 1);
        s_poe_hostname[sizeof(s_poe_hostname) - 1] = '\0';
        netif_cfg.host_name = s_poe_hostname;
    }

    // Apply configuration using nm_set_netif_cfg
    // If the interface is currently UP, it will automatically restore UP state after config.
    // No need to manually call disconnect/connect.
    int ret = nm_set_netif_cfg(NETIF_NAME_ETH_WAN, &netif_cfg);
    if (ret != 0) {
        LOG_SVC_ERROR("[PoE] Failed to set netif config: %d", ret);
        return AICAM_ERROR;
    }

    LOG_SVC_INFO("[PoE] Config applied successfully (nm_set_netif_cfg handles reconnect automatically)");

    update_type_info_cache();

    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_validate_static_config(const poe_static_config_t *config,
                                                        char *error_msg,
                                                        size_t error_msg_size)
{
#if NETIF_ETH_WAN_IS_ENABLE
    uint32_t mask;
    uint32_t ip;
    uint32_t gw;
    uint32_t inv;

    if (!config) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    mask = ((uint32_t)config->netmask[0] << 24) |
           ((uint32_t)config->netmask[1] << 16) |
           ((uint32_t)config->netmask[2] << 8) |
           (uint32_t)config->netmask[3];
    inv = ~mask;
    /* Contiguous non-zero mask (leading 1s then 0s). */
    if (mask == 0U || ((inv + 1U) & inv) != 0U) {
        if (error_msg && error_msg_size > 0) {
            snprintf(error_msg, error_msg_size, "Invalid subnet mask");
        }
        return AICAM_ERROR_INVALID_PARAM;
    }

    ip = ((uint32_t)config->ip_addr[0] << 24) |
         ((uint32_t)config->ip_addr[1] << 16) |
         ((uint32_t)config->ip_addr[2] << 8) |
         (uint32_t)config->ip_addr[3];
    if (!nm_ipv4_usable_host(ip, mask)) {
        if (error_msg && error_msg_size > 0) {
            snprintf(error_msg, error_msg_size, "Invalid IP address");
        }
        return AICAM_ERROR_INVALID_PARAM;
    }

    gw = ((uint32_t)config->gateway[0] << 24) |
         ((uint32_t)config->gateway[1] << 16) |
         ((uint32_t)config->gateway[2] << 8) |
         (uint32_t)config->gateway[3];
    if (!nm_ipv4_usable_host(gw, mask)) {
        if (error_msg && error_msg_size > 0) {
            snprintf(error_msg, error_msg_size, "Invalid gateway address");
        }
        return AICAM_ERROR_INVALID_PARAM;
    }

    if ((ip & mask) != (gw & mask)) {
        if (error_msg && error_msg_size > 0) {
            snprintf(error_msg, error_msg_size, "Gateway not in same subnet");
        }
        return AICAM_ERROR_INVALID_PARAM;
    }

    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_check_ip_conflict(const uint8_t *ip_addr)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!ip_addr) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Check if IP is all zeros or broadcast
    if ((ip_addr[0] == 0 && ip_addr[1] == 0 && ip_addr[2] == 0 && ip_addr[3] == 0) ||
        (ip_addr[0] == 255 && ip_addr[1] == 255 && ip_addr[2] == 255 && ip_addr[3] == 255)) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Check if IP conflicts with current interface IP
    netif_info_t netif_info;
    int ret = nm_get_netif_info(NETIF_NAME_ETH_WAN, &netif_info);
    if (ret == 0 && netif_info.state == NETIF_STATE_UP) {
        // If the IP is already assigned to us, it's not a conflict
        if (memcmp(netif_info.ip_addr, ip_addr, 4) == 0) {
            return AICAM_OK;
        }
    }
    
    // TODO: Implement ARP-based conflict detection
    // Send ARP request for the IP address
    // If we get a reply, there's a conflict
    // For now, we assume no conflict
    
    LOG_SVC_DEBUG("PoE IP conflict check for %d.%d.%d.%d - no conflict detected",
                 ip_addr[0], ip_addr[1], ip_addr[2], ip_addr[3]);
    
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

aicam_result_t communication_poe_check_gateway(const uint8_t *gateway, uint32_t timeout_ms)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!gateway) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Check if gateway is valid (not all zeros)
    if (gateway[0] == 0 && gateway[1] == 0 && gateway[2] == 0 && gateway[3] == 0) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Check if PoE interface is up
    netif_state_t state = nm_get_netif_state(NETIF_NAME_ETH_WAN);
    if (state != NETIF_STATE_UP) {
        LOG_SVC_WARN("PoE interface not up, cannot check gateway");
        return AICAM_ERROR;
    }
    
    // Simple gateway reachability check using ICMP
    // TODO: Implement proper ping using lwip raw sockets
    // For now, we check if we have a valid route to the gateway
    
    netif_info_t netif_info;
    int ret = nm_get_netif_info(NETIF_NAME_ETH_WAN, &netif_info);
    if (ret != 0) {
        return AICAM_ERROR;
    }
    
    // Check if gateway is in the same subnet
    uint32_t ip = ((uint32_t)netif_info.ip_addr[0] << 24) | 
                 ((uint32_t)netif_info.ip_addr[1] << 16) |
                 ((uint32_t)netif_info.ip_addr[2] << 8) | 
                 netif_info.ip_addr[3];
    uint32_t mask = ((uint32_t)netif_info.netmask[0] << 24) | 
                   ((uint32_t)netif_info.netmask[1] << 16) |
                   ((uint32_t)netif_info.netmask[2] << 8) | 
                   netif_info.netmask[3];
    uint32_t gw = ((uint32_t)gateway[0] << 24) | 
                 ((uint32_t)gateway[1] << 16) |
                 ((uint32_t)gateway[2] << 8) | 
                 gateway[3];
    
    if ((ip & mask) != (gw & mask)) {
        LOG_SVC_WARN("Gateway %d.%d.%d.%d not in same subnet",
                    gateway[0], gateway[1], gateway[2], gateway[3]);
        return AICAM_ERROR;
    }
    
    LOG_SVC_DEBUG("PoE gateway check for %d.%d.%d.%d - reachable (timeout=%ums)",
                 gateway[0], gateway[1], gateway[2], gateway[3], timeout_ms);
    
    return AICAM_OK;
#else
    (void)timeout_ms;
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

uint32_t communication_poe_get_status_code(void)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.initialized || !g_communication_service.poe_available) {
        return POE_STATUS_OFFLINE;
    }
    
    netif_state_t state = nm_get_netif_state(NETIF_NAME_ETH_WAN);
    if (state == NETIF_STATE_UP) {
        return POE_STATUS_CONNECTED;
    } else if (state == NETIF_STATE_DOWN) {
        return POE_STATUS_LINK_DOWN;
    }
    return POE_STATUS_OFFLINE;
#else
    return POE_STATUS_OFFLINE;
#endif
}

aicam_result_t communication_poe_get_status_message(char *buffer, size_t buffer_size)
{
#if NETIF_ETH_WAN_IS_ENABLE
    if (!buffer || buffer_size == 0) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    uint32_t status_code = communication_poe_get_status_code();
    const char *status_str = poe_status_code_to_string((poe_status_code_t)status_code);
    strncpy(buffer, status_str, buffer_size - 1);
    buffer[buffer_size - 1] = '\0';
    
    return AICAM_OK;
#else
    return AICAM_ERROR_UNAVAILABLE;
#endif
}

/* ==================== Additional Service Management APIs ==================== */

aicam_result_t communication_save_config_to_nvs(void)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // TODO: Implement NVS save for communication config
    LOG_SVC_INFO("Communication configuration saved to NVS");
    return AICAM_OK;
}

/* ==================== CLI Commands ==================== */

/**
 * @brief CLI command: comm status
 */
static int comm_status_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    printf("\r\n================== COMMUNICATION SERVICE STATUS ==================\r\n");
    printf("Service State: %s\r\n", 
           (g_communication_service.state == SERVICE_STATE_RUNNING) ? "RUNNING" :
           (g_communication_service.state == SERVICE_STATE_INITIALIZED) ? "INITIALIZED" : "UNINITIALIZED");
    printf("Version: %s\r\n", COMMUNICATION_SERVICE_VERSION);
    printf("Auto-start WiFi AP: %s\r\n", g_communication_service.config.auto_start_wifi_ap ? "YES" : "NO");
    printf("Auto-start WiFi STA: %s\r\n", g_communication_service.config.auto_start_wifi_sta ? "YES" : "NO");
    printf("Network Scan Enabled: %s\r\n", g_communication_service.config.enable_network_scan ? "YES" : "NO");
    printf("Auto-reconnect Enabled: %s\r\n", g_communication_service.config.enable_auto_reconnect ? "YES" : "NO");
    
    printf("\r\nNetwork Interfaces (%lu):\r\n", g_communication_service.interface_count);
    for (uint32_t i = 0; i < g_communication_service.interface_count; i++) {
        network_interface_status_t *iface = &g_communication_service.interfaces[i];
        printf("  %s: %s %s %s\r\n", 
               iface->if_name,
               iface->connected ? "UP" : "DOWN",
               iface->ip_addr,
               iface->type == NETIF_TYPE_WIRELESS ? iface->ssid : "");
    }
    
    printf("\r\nStatistics:\r\n");
    printf("  Total Connections: %lu\r\n", (unsigned long)g_communication_service.stats.total_connections);
    printf("  Successful Connections: %lu\r\n", (unsigned long)g_communication_service.stats.successful_connections);
    printf("  Failed Connections: %lu\r\n", (unsigned long)g_communication_service.stats.failed_connections);
    printf("  Current Connections: %lu\r\n", (unsigned long)g_communication_service.stats.current_connections);
    printf("  Network Scans: %lu\r\n", (unsigned long)g_communication_service.stats.network_scans);
    printf("  Last Error: 0x%08lX\r\n", (unsigned long)g_communication_service.stats.last_error_code);
    printf("===============================================================\r\n\r\n");


    printf("\r\n================== NETWORK SCAN RESULTS ==================\r\n");
    printf("Found %lu networks:\r\n", g_communication_service.scan_result_count);
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *result = &g_communication_service.scan_results[i];
        printf("  %s (%s) - %d dBm, Channel %d, Security: %d\r\n",
               result->ssid, result->bssid, (int)result->rssi, (int)result->channel, (int)result->security);
    }
    printf("=======================================================\r\n\r\n");


    printf("\r\n================== KNOWN NETWORKS ==================\r\n");
    for (uint32_t i = 0; i < g_communication_service.known_network_count; i++) {
        network_scan_result_t *result = &g_communication_service.known_networks[i];
        printf("  %s (%s) - %d dBm, Channel %d, Security: %d\r\n",
               result->ssid, result->bssid, (int)result->rssi, (int)result->channel, (int)result->security);
    }
    printf("=======================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm interfaces
 */
static int comm_interfaces_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    // Update interface list
    update_interface_list();
    
    printf("\r\n================== NETWORK INTERFACES ==================\r\n");
    for (uint32_t i = 0; i < g_communication_service.interface_count; i++) {
        network_interface_status_t *iface = &g_communication_service.interfaces[i];
        printf("Interface: %s\r\n", iface->if_name);
        printf("  State: %s\r\n", iface->connected ? "UP" : "DOWN");
        printf("  Type: %s\r\n", 
               (iface->type == NETIF_TYPE_WIRELESS) ? "WIRELESS" :
               (iface->type == NETIF_TYPE_LOCAL) ? "LOCAL" : "UNKNOWN");
        printf("  IP Address: %s\r\n", iface->ip_addr);
        printf("  MAC Address: %s\r\n", iface->mac_addr);
        
        if (iface->type == NETIF_TYPE_WIRELESS) {
            printf("  SSID: %s\r\n", iface->ssid);
            printf("  RSSI: %lu dBm\r\n", iface->rssi);
            printf("  Channel: %lu\r\n", iface->channel);
        }
        printf("\r\n");
    }
    printf("=======================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm scan
 */
static int comm_scan_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    if (g_communication_service.scan_in_progress) {
        printf("Network scan already in progress\r\n");
        return -1;
    }
    
    printf("Starting network scan...\r\n");
    
    aicam_result_t result = communication_start_network_scan(NULL);
    if (result != AICAM_OK) {
        printf("Failed to start network scan: %d\r\n", result);
        return -1;
    }
    
    // Wait for scan to complete (simplified)
    int timeout = 100; // 10 seconds
    while (g_communication_service.scan_in_progress && timeout > 0) {
        osDelay(100);
        timeout--;
    }
    
    if (g_communication_service.scan_in_progress) {
        printf("Network scan timeout\r\n");
        return -1;
    }
    
    printf("\r\n================== NETWORK SCAN RESULTS ==================\r\n");
    printf("Found %lu networks:\r\n", g_communication_service.scan_result_count);
    
    // Show known networks first
    printf("\r\n--- KNOWN NETWORKS ---\r\n");
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *result = &g_communication_service.scan_results[i];
        if (result->is_known) {
            printf("  [KNOWN] %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
                   result->ssid, result->bssid, result->rssi, result->channel, (int)result->security);
        }
    }
    
    // Show unknown networks
    printf("\r\n--- UNKNOWN NETWORKS ---\r\n");
    for (uint32_t i = 0; i < g_communication_service.scan_result_count; i++) {
        network_scan_result_t *result = &g_communication_service.scan_results[i];
        if (!result->is_known) {
            printf("  [NEW] %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
                   result->ssid, result->bssid, result->rssi, result->channel, (int)result->security);
        }
    }
    printf("=======================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm known
 */
static int comm_known_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    network_scan_result_t known_networks[MAX_KNOWN_NETWORKS];
    uint32_t count = 0;
    
    aicam_result_t result = communication_get_known_networks(known_networks, MAX_KNOWN_NETWORKS, &count);
    if (result != AICAM_OK) {
        printf("Failed to get known networks: %d\r\n", result);
        return -1;
    }
    
    printf("\r\n================== KNOWN NETWORKS ==================\r\n");
    printf("Found %lu known networks:\r\n", count);
    
    for (uint32_t i = 0; i < count; i++) {
        network_scan_result_t *network = &known_networks[i];
        printf("  %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
               network->ssid, network->bssid, network->rssi, network->channel, (int)network->security);
    }
    printf("=======================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm unknown
 */
static int comm_unknown_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    network_scan_result_t unknown_networks[MAX_KNOWN_NETWORKS];
    uint32_t count = 0;
    
    aicam_result_t result = communication_get_unknown_networks(unknown_networks, MAX_KNOWN_NETWORKS, &count);
    if (result != AICAM_OK) {
        printf("Failed to get unknown networks: %d\r\n", result);
        return -1;
    }
    
    printf("\r\n================== UNKNOWN NETWORKS ==================\r\n");
    printf("Found %lu unknown networks:\r\n", count);
    
    for (uint32_t i = 0; i < count; i++) {
        network_scan_result_t *network = &unknown_networks[i];
        printf("  %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
               network->ssid, network->bssid, network->rssi, network->channel, (int)network->security);
    }
    printf("=======================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm classified
 */
static int comm_classified_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    classified_scan_results_t results;
    
    aicam_result_t result = communication_get_classified_scan_results(&results);
    if (result != AICAM_OK) {
        printf("Failed to get classified scan results: %d\r\n", result);
        return -1;
    }
    
    printf("\r\n================== CLASSIFIED NETWORK SCAN ==================\r\n");
    printf("Total networks: %d\r\n", (int)results.known_count + (int)results.unknown_count);
    printf("Known networks: %d\r\n", (int)results.known_count);
    printf("Unknown networks: %d\r\n", (int)results.unknown_count);
    
    printf("\r\n--- KNOWN NETWORKS ---\r\n");
    for (uint32_t i = 0; i < results.known_count; i++) {
        network_scan_result_t *network = &results.known_networks[i];
        printf("  %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
               network->ssid, network->bssid, network->rssi, network->channel, (int)network->security);
    }
    
    printf("\r\n--- UNKNOWN NETWORKS ---\r\n");
    for (uint32_t i = 0; i < results.unknown_count; i++) {
        network_scan_result_t *network = &results.unknown_networks[i];
        printf("  %s (%s) - %lu dBm, Channel %lu, Security: %d\r\n",
               network->ssid, network->bssid, network->rssi, network->channel, (int)network->security);
    }
    printf("=============================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm start (information only)
 */
static int comm_start_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        printf("Usage: comm start <interface>\r\n");
        printf("  Interfaces: ap, sta, lo\r\n");
        printf("  Note: This command only logs the request, does not actually start the interface\r\n");
        return -1;
    }
    
    const char* if_name = NULL;
    if (strcmp(argv[1], "ap") == 0) {
        if_name = NETIF_NAME_WIFI_AP;
    } else if (strcmp(argv[1], "sta") == 0) {
        if_name = NETIF_NAME_WIFI_STA;
    } else if (strcmp(argv[1], "lo") == 0) {
        if_name = NETIF_NAME_LOCAL;
    } else {
        printf("Invalid interface: %s\r\n", argv[1]);
        return -1;
    }
    
    printf("Interface %s start request logged (information only)\r\n", if_name);
    
    aicam_result_t result = communication_start_interface(if_name);
    if (result != AICAM_OK) {
        printf("Failed to log start request for interface %s: %d\r\n", if_name, result);
        return -1;
    }
    
    printf("Interface %s start request logged successfully\r\n", if_name);
    return 0;
}

/**
 * @brief CLI command: comm stop (information only)
 */
static int comm_stop_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        printf("Usage: comm stop <interface>\r\n");
        printf("  Interfaces: ap, sta, lo\r\n");
        printf("  Note: This command only logs the request, does not actually stop the interface\r\n");
        return -1;
    }
    
    const char* if_name = NULL;
    if (strcmp(argv[1], "ap") == 0) {
        if_name = NETIF_NAME_WIFI_AP;
    } else if (strcmp(argv[1], "sta") == 0) {
        if_name = NETIF_NAME_WIFI_STA;
    } else if (strcmp(argv[1], "lo") == 0) {
        if_name = NETIF_NAME_LOCAL;
    } else {
        printf("Invalid interface: %s\r\n", argv[1]);
        return -1;
    }
    
    printf("Interface %s stop request logged (information only)\r\n", if_name);
    
    aicam_result_t result = communication_stop_interface(if_name);
    if (result != AICAM_OK) {
        printf("Failed to log stop request for interface %s: %d\r\n", if_name, result);
        return -1;
    }
    
    printf("Interface %s stop request logged successfully\r\n", if_name);
    return 0;
}

/**
 * @brief CLI command: comm restart (information only)
 */
static int comm_restart_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        printf("Usage: comm restart <interface>\r\n");
        printf("  Interfaces: ap, sta, lo\r\n");
        printf("  Note: This command only logs the request, does not actually restart the interface\r\n");
        return -1;
    }
    
    const char* if_name = NULL;
    if (strcmp(argv[1], "ap") == 0) {
        if_name = NETIF_NAME_WIFI_AP;
    } else if (strcmp(argv[1], "sta") == 0) {
        if_name = NETIF_NAME_WIFI_STA;
    } else if (strcmp(argv[1], "lo") == 0) {
        if_name = NETIF_NAME_LOCAL;
    } else {
        printf("Invalid interface: %s\r\n", argv[1]);
        return -1;
    }
    
    printf("Interface %s restart request logged (information only)\r\n", if_name);
    
    aicam_result_t result = communication_restart_interface(if_name);
    if (result != AICAM_OK) {
        printf("Failed to log restart request for interface %s: %d\r\n", if_name, result);
        return -1;
    }
    
    printf("Interface %s restart request logged successfully\r\n", if_name);
    return 0;
}

/**
 * @brief CLI command: comm config
 */
static int comm_config_cmd(int argc, char* argv[])
{
    if (argc < 3) {
        printf("Usage: comm config <interface> <ssid> [password]\r\n");
        printf("  Example: comm config sta MyWiFi mypassword\r\n");
        return -1;
    }
    
    const char* if_name = NULL;
    if (strcmp(argv[2], "ap") == 0) {
        if_name = NETIF_NAME_WIFI_AP;
    } else if (strcmp(argv[2], "sta") == 0) {
        if_name = NETIF_NAME_WIFI_STA;
    } else {
        printf("Invalid interface: %s (use 'ap' or 'sta')\r\n", argv[2]);
        return -1;
    }
    
    netif_config_t config = {0};
    strncpy(config.wireless_cfg.ssid, argv[3], sizeof(config.wireless_cfg.ssid) - 1);
    
    if (argc > 3) {
        strncpy(config.wireless_cfg.pw, argv[4], sizeof(config.wireless_cfg.pw) - 1);
        config.wireless_cfg.security = WIRELESS_WPA_WPA2_MIXED;
    } else {
        config.wireless_cfg.security = WIRELESS_OPEN;
    }
    
    if (strcmp(if_name, NETIF_NAME_WIFI_STA) == 0) {
        config.ip_mode = NETIF_IP_MODE_DHCP;
    } else {
        config.ip_mode = NETIF_IP_MODE_DHCPS;
    }
    
    printf("Configuring interface %s with SSID '%s'...\r\n", if_name, argv[3]);
    
    aicam_result_t result = communication_configure_interface(if_name, &config);
    if (result != AICAM_OK) {
        printf("Failed to configure interface %s: %d\r\n", if_name, result);
        return -1;
    }
    
    printf("Interface %s configured successfully\r\n", if_name);
    return 0;
}

/**
 * @brief CLI command: comm stats
 */
static int comm_stats_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    printf("\r\n================== COMMUNICATION STATISTICS ==================\r\n");
    printf("Total Connections: %llu\r\n", (unsigned long long)g_communication_service.stats.total_connections);
    printf("Successful Connections: %llu\r\n", (unsigned long long)g_communication_service.stats.successful_connections);
    printf("Failed Connections: %llu\r\n", (unsigned long long)g_communication_service.stats.failed_connections);
    printf("Disconnections: %llu\r\n", (unsigned long long)g_communication_service.stats.disconnections);
    printf("Current Connections: %lu\r\n", (unsigned long)g_communication_service.stats.current_connections);
    printf("Network Scans: %llu\r\n", (unsigned long long)g_communication_service.stats.network_scans);
    printf("Bytes Sent: %llu\r\n", (unsigned long long)g_communication_service.stats.bytes_sent);
    printf("Bytes Received: %llu\r\n", (unsigned long long)g_communication_service.stats.bytes_received);
    printf("Last Error Code: 0x%08X\r\n", (unsigned int)g_communication_service.stats.last_error_code);
    printf("=============================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm reset
 */
static int comm_reset_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    printf("Resetting communication service statistics...\r\n");
    
    aicam_result_t result = communication_reset_stats();
    if (result != AICAM_OK) {
        printf("Failed to reset statistics: %d\r\n", result);
        return -1;
    }
    
    printf("Statistics reset successfully\r\n");
    return 0;
}

/**
 * @brief CLI command: comm delete
 */
static int comm_delete_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    if (argc < 4) {
        printf("Usage: comm delete <ssid> <bssid>\r\n");
        printf("  ssid  - Network SSID (e.g., \"MyWiFi\")\r\n");
        printf("  bssid - Network BSSID (e.g., \"AA:BB:CC:DD:EE:FF\")\r\n");
        printf("Example: comm delete \"MyWiFi\" \"AA:BB:CC:DD:EE:FF\"\r\n");
        return -1;
    }
    
    const char* ssid = argv[2];
    const char* bssid = argv[3];
    
    printf("Deleting known network: %s (%s)\r\n", ssid, bssid);
    
    aicam_result_t result = communication_delete_known_network(ssid, bssid);
    if (result != AICAM_OK) {
        printf("Failed to delete known network: %d\r\n", result);
        return -1;
    }
    
    printf("Successfully deleted known network: %s (%s)\r\n", ssid, bssid);
    return 0;
}

/**
 * @brief CLI command: comm types - Show all communication types
 */
static int comm_types_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    update_type_info_cache();
    
    printf("\r\n================== COMMUNICATION TYPES ==================\r\n");
    printf("Active Type (Connected): %s\r\n", communication_type_to_string(g_communication_service.active_type));
    printf("Selected Type (UI Page): %s\r\n", communication_type_to_string(g_communication_service.selected_type));
    printf("Preferred Type (Auto):   %s\r\n", communication_type_to_string(g_communication_service.preferred_type));
    printf("\r\n");
    
    // Startup status
    printf("--- Startup Status ---\r\n");
    printf("Decision Made: %s\r\n", g_communication_service.startup_decision_made ? "YES" : "NO");
    printf("WiFi STA Ready: %s\r\n", g_communication_service.wifi_sta_ready ? "YES" : "NO");
    printf("Cellular Ready: %s\r\n", g_communication_service.cellular_ready ? "YES" : "NO");
    printf("PoE Ready: %s\r\n", g_communication_service.poe_ready ? "YES" : "NO");
    if (g_communication_service.startup_begin_time > 0) {
        uint32_t elapsed = rtc_get_uptime_ms() - g_communication_service.startup_begin_time;
        printf("Startup Elapsed: %lu ms\r\n", (unsigned long)elapsed);
    }
    printf("\r\n");
    
    printf("Priority Order: PoE (3) > Cellular (2) > WiFi (1)\r\n\r\n");
    
    for (int i = 1; i < COMM_TYPE_MAX; i++) {
        communication_type_info_t *info = &g_communication_service.type_info[i];
        printf("--- %s ---\r\n", communication_type_to_string(info->type));
        printf("  Available: %s\r\n", info->available ? "YES" : "NO");
        printf("  Status: %s\r\n", communication_status_to_string(info->status));
        printf("  Priority: %d\r\n", (int)info->priority);
        printf("  Is Default: %s\r\n", info->is_default ? "YES" : "NO");
        if (info->status == COMM_STATUS_CONNECTED) {
            printf("  IP Address: %s\r\n", info->ip_addr);
            if (strlen(info->mac_addr) > 0) {
                printf("  MAC Address: %s\r\n", info->mac_addr);
            }
            if (info->signal_strength != 0) {
                printf("  Signal: %d dBm\r\n", (int)info->signal_strength);
            }
        }
        printf("\r\n");
    }
    printf("=========================================================\r\n\r\n");
    
    return 0;
}

/**
 * @brief CLI command: comm switch - Switch communication type
 */
static int comm_switch_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    if (argc < 3) {
        printf("Usage: comm switch <type>\r\n");
        printf("  Types: wifi, cellular (or 4g), poe (or ethernet)\r\n");
        return -1;
    }
    
    communication_type_t target = communication_type_from_string(argv[2]);
    if (target == COMM_TYPE_NONE) {
        printf("Invalid type: %s\r\n", argv[2]);
        printf("Valid types: wifi, cellular, 4g, poe, ethernet\r\n");
        return -1;
    }
    
    if (!communication_is_type_available(target)) {
        printf("Communication type %s is not available\r\n", communication_type_to_string(target));
        return -1;
    }

    if (communication_any_auto_reconnecting()) {
        printf("Auto-reconnect in progress; cancel it first "
               "(or wait for recovery) before switching type\r\n");
        return -1;
    }
    
    printf("Switching to %s...\r\n", communication_type_to_string(target));
    
    communication_switch_result_t result;
    aicam_result_t ret = communication_switch_type_sync(target, &result, 30000, AICAM_FALSE);
    
    if (ret == AICAM_OK && result.success) {
        printf("Successfully switched to %s in %lu ms\r\n", 
               communication_type_to_string(target), ((unsigned long)result.switch_time_ms));
    } else {
        printf("Failed to switch to %s: %s\r\n", 
               communication_type_to_string(target), result.error_message);
    }
    
    return (ret == AICAM_OK) ? 0 : -1;
}

/**
 * @brief CLI command: comm priority - Apply priority-based selection
 */
static int comm_priority_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    printf("Applying priority-based communication selection...\r\n");
    
    aicam_result_t result = communication_apply_priority();
    
    if (result == AICAM_OK) {
        printf("Priority applied. Current type: %s\r\n", 
               communication_type_to_string(communication_get_current_type()));
    } else {
        printf("Failed to apply priority: %d\r\n", result);
    }
    
    return (result == AICAM_OK) ? 0 : -1;
}

/**
 * @brief CLI command: comm prefer - Set preferred type
 */
static int comm_prefer_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    if (argc < 3) {
        printf("Usage: comm prefer <type>\r\n");
        printf("  Types: none, wifi, cellular (or 4g), poe (or ethernet)\r\n");
        printf("  Current preferred: %s\r\n", 
               communication_type_to_string(g_communication_service.preferred_type));
        return 0;
    }
    
    communication_type_t target = communication_type_from_string(argv[2]);
    
    aicam_result_t result = communication_set_preferred_type(target);
    if (result == AICAM_OK) {
        printf("Preferred type set to: %s\r\n", communication_type_to_string(target));
    } else {
        printf("Failed to set preferred type: %d\r\n", result);
    }
    
    return (result == AICAM_OK) ? 0 : -1;
}

/**
 * @brief CLI command: comm cellular - Cellular management
 */
static int comm_cellular_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (!g_communication_service.cellular_available) {
        printf("Cellular module not available\r\n");
        return -1;
    }
    
    if (argc < 3) {
        printf("Usage: comm cellular <command>\r\n");
        printf("Commands:\r\n");
        printf("  status    - Show cellular status\r\n");
        printf("  connect   - Connect cellular network\r\n");
        printf("  disconnect- Disconnect cellular network\r\n");
        printf("  info      - Show detailed cellular information\r\n");
        printf("  refresh   - Refresh cellular information\r\n");
        printf("  settings  - Show/set cellular settings\r\n");
        return -1;
    }
    
    if (strcmp(argv[2], "status") == 0) {
        communication_status_t status = communication_cellular_get_status();
        printf("Cellular Status: %s\r\n", communication_status_to_string(status));
        return 0;
        
    } else if (strcmp(argv[2], "connect") == 0) {
        printf("Connecting cellular network...\r\n");
        aicam_result_t result = communication_cellular_connect();
        if (result == AICAM_OK) {
            printf("Cellular connected successfully\r\n");
        } else {
            printf("Failed to connect cellular: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "disconnect") == 0) {
        printf("Disconnecting cellular network...\r\n");
        aicam_result_t result = communication_cellular_disconnect();
        if (result == AICAM_OK) {
            printf("Cellular disconnected successfully\r\n");
        } else {
            printf("Failed to disconnect cellular: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "info") == 0) {
        cellular_detail_info_t info;
        aicam_result_t result = communication_cellular_get_detail_info(&info);
        if (result != AICAM_OK) {
            printf("Failed to get cellular info: %d\r\n", result);
            return -1;
        }
        
        printf("\r\n================== CELLULAR DETAILED INFO ==================\r\n");
        printf("Network Status: %s\r\n", communication_status_to_string(info.network_status));
        printf("SIM Status: %s\r\n", info.sim_status);
        printf("\r\n--- Device Info ---\r\n");
        printf("Model: %s\r\n", info.model);
        printf("Version: %s\r\n", info.version);
        printf("IMEI: %s\r\n", info.imei);
        printf("IMSI: %s\r\n", info.imsi);
        printf("ICCID: %s\r\n", info.iccid);
        printf("\r\n--- Network Info ---\r\n");
        printf("ISP: %s\r\n", info.isp);
        printf("Network Type: %s\r\n", info.network_type);
        printf("Register Status: %s\r\n", info.register_status);
        printf("PLMN ID: %s\r\n", info.plmn_id);
        printf("LAC: %s\r\n", info.lac);
        printf("Cell ID: %s\r\n", info.cell_id);
        printf("\r\n--- Signal Info ---\r\n");
        printf("Signal Level: %d\r\n", (int)info.signal_level);
        printf("CSQ: %d\r\n", (int)info.csq);
        printf("CSQ Level: %d\r\n", (int)info.csq_level);
        printf("RSSI: %d dBm\r\n", (int)info.rssi);
        printf("\r\n--- IPv4 Info ---\r\n");
        printf("Address: %s\r\n", info.ipv4_address);
        printf("Gateway: %s\r\n", info.ipv4_gateway);
        printf("DNS: %s\r\n", info.ipv4_dns);
        printf("\r\n--- IPv6 Info ---\r\n");
        printf("Address: %s\r\n", info.ipv6_address);
        printf("Gateway: %s\r\n", info.ipv6_gateway);
        printf("DNS: %s\r\n", info.ipv6_dns);
        printf("\r\n--- Connection Info ---\r\n");
        printf("Connection Duration: %lu seconds\r\n", (unsigned long)info.connection_duration_sec);
        printf("============================================================\r\n\r\n");
        return 0;
        
    } else if (strcmp(argv[2], "refresh") == 0) {
        printf("Refreshing cellular information...\r\n");
        aicam_result_t result = communication_cellular_refresh_info();
        if (result == AICAM_OK) {
            printf("Cellular information refreshed\r\n");
        } else {
            printf("Failed to refresh: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "settings") == 0) {
        if (argc < 4) {
            // Show current settings
            cellular_connection_settings_t settings;
            communication_cellular_get_settings(&settings);
            
            printf("\r\n================== CELLULAR SETTINGS ==================\r\n");
            printf("APN: %s\r\n", settings.apn);
            printf("Username: %s\r\n", settings.username);
            printf("Password: %s\r\n", settings.password);
            printf("PIN Code: %s\r\n", settings.pin_code);
            printf("Authentication: %d (0=None, 1=PAP, 2=CHAP, 3=Auto)\r\n", settings.authentication);
            printf("Roaming: %s\r\n", settings.enable_roaming ? "Enabled" : "Disabled");
            printf("PLMN: %s\r\n", settings.plmn[0] ? settings.plmn : "(auto)");
            printf("========================================================\r\n\r\n");
            return 0;
        }
        
        // Set settings: comm cellular settings apn <apn> [user <user>] [pass <pass>] [auth <auth>]
        cellular_connection_settings_t settings;
        communication_cellular_get_settings(&settings);
        
        for (int i = 3; i < argc - 1; i += 2) {
            if (strcmp(argv[i], "apn") == 0) {
                strncpy(settings.apn, argv[i+1], sizeof(settings.apn) - 1);
            } else if (strcmp(argv[i], "user") == 0) {
                strncpy(settings.username, argv[i+1], sizeof(settings.username) - 1);
            } else if (strcmp(argv[i], "pass") == 0) {
                strncpy(settings.password, argv[i+1], sizeof(settings.password) - 1);
            } else if (strcmp(argv[i], "pin") == 0) {
                strncpy(settings.pin_code, argv[i+1], sizeof(settings.pin_code) - 1);
            } else if (strcmp(argv[i], "auth") == 0) {
                settings.authentication = (cellular_auth_type_t)atoi(argv[i+1]);
            } else if (strcmp(argv[i], "roam") == 0) {
                settings.enable_roaming = (strcmp(argv[i+1], "1") == 0 ||
                                          strcasecmp(argv[i+1], "true") == 0);
            } else if (strcmp(argv[i], "plmn") == 0) {
                strncpy(settings.plmn, argv[i+1], sizeof(settings.plmn) - 1);
                settings.plmn[sizeof(settings.plmn) - 1] = '\0';
            }
        }
        
        aicam_result_t result = communication_cellular_set_settings(&settings);
        if (result == AICAM_OK) {
            printf("Cellular settings updated\r\n");
        } else {
            printf("Failed to update settings: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else {
        printf("Unknown cellular command: %s\r\n", argv[2]);
        return -1;
    }
#else
    printf("Cellular support not enabled (NETIF_4G_CAT1_IS_ENABLE=0)\r\n");
    return -1;
#endif
}

/**
 * @brief CLI command: comm poe - PoE management
 */
static int comm_poe_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
#if NETIF_ETH_WAN_IS_ENABLE
    if (!g_communication_service.poe_available) {
        printf("PoE module not available\r\n");
        return -1;
    }
    
    if (argc < 3) {
        printf("Usage: comm poe <command> [args]\r\n");
        printf("Commands:\r\n");
        printf("  status      - Show PoE status\r\n");
        printf("  info        - Show detailed PoE information\r\n");
        printf("  connect     - Connect PoE network\r\n");
        printf("  disconnect  - Disconnect PoE network\r\n");
        printf("  mode [dhcp|static] - Get/set IP mode\r\n");
        printf("  config      - Show current configuration\r\n");
        printf("  static <ip> <mask> <gw> [dns] - Set static IP config\r\n");
        printf("  apply       - Apply current configuration\r\n");
        printf("  save        - Save configuration to NVS\r\n");
        printf("  validate    - Validate current static config\r\n");
        return -1;
    }
    
    if (strcmp(argv[2], "status") == 0) {
        communication_status_t status = communication_poe_get_status();
        uint32_t status_code = communication_poe_get_status_code();
        printf("PoE Status: %s (code: %lu - %s)\r\n", 
               communication_status_to_string(status),
               (unsigned long)status_code,
               poe_status_code_to_string((poe_status_code_t)status_code));
        return 0;
        
    } else if (strcmp(argv[2], "info") == 0) {
        poe_detail_info_t info;
        aicam_result_t result = communication_poe_get_detail_info(&info);
        if (result != AICAM_OK) {
            printf("Failed to get PoE info: %d\r\n", result);
            return -1;
        }
        
        printf("\r\n================== POE DETAILED INFO ==================\r\n");
        printf("Network Status: %s\r\n", communication_status_to_string(info.network_status));
        printf("Status Code:    %lu (%s)\r\n", (unsigned long)info.status_code, info.status_message);
        printf("Link Up:        %s\r\n", info.link_up ? "YES" : "NO");
        printf("PoE Powered:    %s\r\n", info.poe_powered ? "YES" : "NO");
        printf("IP Mode:        %s\r\n", info.ip_mode == 0 ? "DHCP" : "Static");
        printf("IP Address:     %s\r\n", info.ip_address);
        printf("Netmask:        %s\r\n", info.netmask);
        printf("Gateway:        %s\r\n", info.gateway);
        printf("DNS Primary:    %s\r\n", info.dns_primary);
        printf("DNS Secondary:  %s\r\n", info.dns_secondary);
        printf("Hostname:       %s\r\n", info.hostname);
        printf("MAC Address:    %s\r\n", info.mac_address);
        printf("Interface:      %s\r\n", info.interface_name);
        printf("Connect Count:  %lu\r\n", (unsigned long)info.connect_count);
        printf("Disconnect Cnt: %lu\r\n", (unsigned long)info.disconnect_count);
        printf("DHCP Fail Cnt:  %lu\r\n", (unsigned long)info.dhcp_fail_count);
        printf("=======================================================\r\n");
        return 0;
        
    } else if (strcmp(argv[2], "connect") == 0) {
        printf("Connecting PoE network...\r\n");
        aicam_result_t result = communication_poe_connect();
        if (result == AICAM_OK) {
            printf("PoE connected successfully\r\n");
        } else {
            printf("Failed to connect PoE: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "disconnect") == 0) {
        printf("Disconnecting PoE network...\r\n");
        aicam_result_t result = communication_poe_disconnect();
        if (result == AICAM_OK) {
            printf("PoE disconnected successfully\r\n");
        } else {
            printf("Failed to disconnect PoE: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "mode") == 0) {
        if (argc >= 4) {
            // Set mode
            uint8_t mode = 0;
            if (strcmp(argv[3], "dhcp") == 0) {
                mode = 0;
            } else if (strcmp(argv[3], "static") == 0) {
                mode = 1;
            } else {
                printf("Invalid mode: %s (use dhcp or static)\r\n", argv[3]);
                return -1;
            }
            aicam_result_t result = communication_poe_set_ip_mode(mode);
            if (result == AICAM_OK) {
                printf("PoE IP mode set to: %s\r\n", mode == 0 ? "DHCP" : "Static");
            } else {
                printf("Failed to set IP mode: %d\r\n", result);
            }
            return (result == AICAM_OK) ? 0 : -1;
        } else {
            // Get mode
            uint8_t mode = communication_poe_get_ip_mode();
            printf("PoE IP Mode: %s\r\n", mode == 0 ? "DHCP" : "Static");
            return 0;
        }
        
    } else if (strcmp(argv[2], "config") == 0) {
        poe_config_persist_t poe_cfg;
        aicam_result_t result = json_config_get_poe_config(&poe_cfg);
        if (result != AICAM_OK) {
            printf("Failed to get config: %d\r\n", result);
            return -1;
        }
        
        printf("\r\n================== POE CONFIGURATION ==================\r\n");
        printf("IP Mode:          %s\r\n", poe_cfg.ip_mode == POE_IP_MODE_DHCP ? "DHCP" : "Static");
        printf("Static IP:        %d.%d.%d.%d\r\n", 
               poe_cfg.ip_addr[0], poe_cfg.ip_addr[1], poe_cfg.ip_addr[2], poe_cfg.ip_addr[3]);
        printf("Netmask:          %d.%d.%d.%d\r\n", 
               poe_cfg.netmask[0], poe_cfg.netmask[1], poe_cfg.netmask[2], poe_cfg.netmask[3]);
        printf("Gateway:          %d.%d.%d.%d\r\n", 
               poe_cfg.gateway[0], poe_cfg.gateway[1], poe_cfg.gateway[2], poe_cfg.gateway[3]);
        printf("DNS Primary:      %d.%d.%d.%d\r\n", 
               poe_cfg.dns_primary[0], poe_cfg.dns_primary[1], 
               poe_cfg.dns_primary[2], poe_cfg.dns_primary[3]);
        printf("DNS Secondary:    %d.%d.%d.%d\r\n", 
               poe_cfg.dns_secondary[0], poe_cfg.dns_secondary[1], 
               poe_cfg.dns_secondary[2], poe_cfg.dns_secondary[3]);
        printf("Hostname:         %s\r\n", poe_cfg.hostname);
        printf("DHCP Timeout:     %lu ms\r\n", (unsigned long)poe_cfg.dhcp_timeout_ms);
        printf("DHCP Retry:       %lu times\r\n", (unsigned long)poe_cfg.dhcp_retry_count);
        printf("Recovery Delay:   %lu ms\r\n", (unsigned long)poe_cfg.power_recovery_delay_ms);
        printf("Auto Reconnect:   %s\r\n", poe_cfg.auto_reconnect ? "YES" : "NO");
        printf("Validate Gateway: %s\r\n", poe_cfg.validate_gateway ? "YES" : "NO");
        printf("Detect Conflict:  %s\r\n", poe_cfg.detect_ip_conflict ? "YES" : "NO");
        printf("=======================================================\r\n");
        return 0;
        
    } else if (strcmp(argv[2], "static") == 0) {
        if (argc < 6) {
            printf("Usage: comm poe static <ip> <mask> <gateway> [dns]\r\n");
            printf("Example: comm poe static 192.168.1.100 255.255.255.0 192.168.1.1 8.8.8.8\r\n");
            return -1;
        }
        
        poe_static_config_t config;
        memset(&config, 0, sizeof(config));
        
        // Parse IP address
        unsigned int ip[4];
        if (sscanf(argv[3], "%u.%u.%u.%u", &ip[0], &ip[1], &ip[2], &ip[3]) != 4) {
            printf("Invalid IP address: %s\r\n", argv[3]);
            return -1;
        }
        config.ip_addr[0] = ip[0]; config.ip_addr[1] = ip[1];
        config.ip_addr[2] = ip[2]; config.ip_addr[3] = ip[3];
        
        // Parse netmask
        if (sscanf(argv[4], "%u.%u.%u.%u", &ip[0], &ip[1], &ip[2], &ip[3]) != 4) {
            printf("Invalid netmask: %s\r\n", argv[4]);
            return -1;
        }
        config.netmask[0] = ip[0]; config.netmask[1] = ip[1];
        config.netmask[2] = ip[2]; config.netmask[3] = ip[3];
        
        // Parse gateway
        if (sscanf(argv[5], "%u.%u.%u.%u", &ip[0], &ip[1], &ip[2], &ip[3]) != 4) {
            printf("Invalid gateway: %s\r\n", argv[5]);
            return -1;
        }
        config.gateway[0] = ip[0]; config.gateway[1] = ip[1];
        config.gateway[2] = ip[2]; config.gateway[3] = ip[3];
        
        // Parse DNS if provided
        if (argc >= 7) {
            if (sscanf(argv[6], "%u.%u.%u.%u", &ip[0], &ip[1], &ip[2], &ip[3]) != 4) {
                printf("Invalid DNS: %s\r\n", argv[6]);
                return -1;
            }
            config.dns_primary[0] = ip[0]; config.dns_primary[1] = ip[1];
            config.dns_primary[2] = ip[2]; config.dns_primary[3] = ip[3];
        } else {
            // Default DNS
            config.dns_primary[0] = 8; config.dns_primary[1] = 8;
            config.dns_primary[2] = 8; config.dns_primary[3] = 8;
        }
        
        // Validate first
        char error_msg[128];
        aicam_result_t result = communication_poe_validate_static_config(&config, error_msg, sizeof(error_msg));
        if (result != AICAM_OK) {
            printf("Invalid configuration: %s\r\n", error_msg);
            return -1;
        }
        
        // Set the configuration
        result = communication_poe_set_static_config(&config);
        if (result == AICAM_OK) {
            // Also set mode to static
            communication_poe_set_ip_mode(1);
            printf("Static IP configured: %d.%d.%d.%d\r\n", 
                   config.ip_addr[0], config.ip_addr[1], config.ip_addr[2], config.ip_addr[3]);
            printf("Use 'comm poe apply' to apply the configuration\r\n");
        } else {
            printf("Failed to set static config: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "apply") == 0) {
        printf("Applying PoE configuration...\r\n");
        aicam_result_t result = communication_poe_apply_config();
        if (result == AICAM_OK) {
            printf("PoE configuration applied successfully\r\n");
        } else {
            printf("Failed to apply configuration: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "save") == 0) {
        printf("Saving PoE configuration...\r\n");
        aicam_result_t result = communication_poe_save_config();
        if (result == AICAM_OK) {
            printf("PoE configuration saved to NVS\r\n");
        } else {
            printf("Failed to save configuration: %d\r\n", result);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else if (strcmp(argv[2], "validate") == 0) {
        poe_static_config_t config;
        aicam_result_t result = communication_poe_get_static_config(&config);
        if (result != AICAM_OK) {
            printf("Failed to get static config: %d\r\n", result);
            return -1;
        }
        
        char error_msg[128];
        result = communication_poe_validate_static_config(&config, error_msg, sizeof(error_msg));
        if (result == AICAM_OK) {
            printf("Static configuration is valid\r\n");
        } else {
            printf("Invalid configuration: %s\r\n", error_msg);
        }
        return (result == AICAM_OK) ? 0 : -1;
        
    } else {
        printf("Unknown PoE command: %s\r\n", argv[2]);
        return -1;
    }
#else
    printf("PoE support not enabled (NETIF_ETH_WAN_IS_ENABLE=0)\r\n");
    return -1;
#endif
}

/**
 * @brief CLI command: comm save - Save configuration
 */
static int comm_save_cmd(int argc, char* argv[])
{
    if (!g_communication_service.initialized) {
        printf("Communication service not initialized\r\n");
        return -1;
    }
    
    printf("Saving communication configuration...\r\n");
    
    aicam_result_t result = communication_save_config_to_nvs();
    
#if NETIF_4G_CAT1_IS_ENABLE
    if (result == AICAM_OK) {
        result = communication_cellular_save_settings();
    }
#endif
    
    if (result == AICAM_OK) {
        printf("Configuration saved successfully\r\n");
    } else {
        printf("Failed to save configuration: %d\r\n", result);
    }
    
    return (result == AICAM_OK) ? 0 : -1;
}

/**
 * @brief Main CLI command handler
 */
static int comm_cmd(int argc, char* argv[])
{
    if (argc < 2) {
        printf("Usage: comm <command> [args]\r\n");
        printf("Commands:\r\n");
        printf("  status     - Show service status\r\n");
        printf("  interfaces - List network interfaces\r\n");
        printf("  types      - Show all communication types\r\n");
        printf("  switch     - Switch communication type (wifi/cellular/poe)\r\n");
        printf("  priority   - Apply priority-based selection\r\n");
        printf("  prefer     - Set/show preferred type\r\n");
        printf("  cellular   - Cellular/4G management\r\n");
        printf("  poe        - PoE/Ethernet management\r\n");
        printf("  scan       - Scan for WiFi networks\r\n");
        printf("  known      - Show known networks only\r\n");
        printf("  unknown    - Show unknown networks only\r\n");
        printf("  classified - Show classified scan results\r\n");
        printf("  delete     - Delete known network (ssid bssid)\r\n");
        printf("  start      - Start interface\r\n");
        printf("  stop       - Stop interface\r\n");
        printf("  restart    - Restart interface\r\n");
        printf("  config     - Configure interface (ap/sta ssid [password])\r\n");
        printf("  save       - Save configuration to NVS\r\n");
        printf("  stats      - Show statistics\r\n");
        printf("  reset      - Reset statistics\r\n");
        return -1;
    }
    
    if (strcmp(argv[1], "status") == 0) {
        return comm_status_cmd(argc, argv);
    } else if (strcmp(argv[1], "interfaces") == 0) {
        return comm_interfaces_cmd(argc, argv);
    } else if (strcmp(argv[1], "types") == 0) {
        return comm_types_cmd(argc, argv);
    } else if (strcmp(argv[1], "switch") == 0) {
        return comm_switch_cmd(argc, argv);
    } else if (strcmp(argv[1], "priority") == 0) {
        return comm_priority_cmd(argc, argv);
    } else if (strcmp(argv[1], "prefer") == 0) {
        return comm_prefer_cmd(argc, argv);
    } else if (strcmp(argv[1], "cellular") == 0) {
        return comm_cellular_cmd(argc, argv);
    } else if (strcmp(argv[1], "poe") == 0) {
        return comm_poe_cmd(argc, argv);
    } else if (strcmp(argv[1], "scan") == 0) {
        return comm_scan_cmd(argc, argv);
    } else if (strcmp(argv[1], "known") == 0) {
        return comm_known_cmd(argc, argv);
    } else if (strcmp(argv[1], "unknown") == 0) {
        return comm_unknown_cmd(argc, argv);
    } else if (strcmp(argv[1], "classified") == 0) {
        return comm_classified_cmd(argc, argv);
    } else if (strcmp(argv[1], "delete") == 0) {
        return comm_delete_cmd(argc, argv);
    } else if (strcmp(argv[1], "start") == 0) {
        return comm_start_cmd(argc, argv);
    } else if (strcmp(argv[1], "stop") == 0) {
        return comm_stop_cmd(argc, argv);
    } else if (strcmp(argv[1], "restart") == 0) {
        return comm_restart_cmd(argc, argv);
    } else if (strcmp(argv[1], "config") == 0) {
        return comm_config_cmd(argc, argv);
    } else if (strcmp(argv[1], "save") == 0) {
        return comm_save_cmd(argc, argv);
    } else if (strcmp(argv[1], "stats") == 0) {
        return comm_stats_cmd(argc, argv);
    } else if (strcmp(argv[1], "reset") == 0) {
        return comm_reset_cmd(argc, argv);
    } else {
        printf("Unknown command: %s\r\n", argv[1]);
        return -1;
    }
}

/* ==================== Known Network Management ==================== */

aicam_result_t communication_delete_known_network(const char *ssid, const char *bssid)
{
    if (!g_communication_service.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (!ssid || !bssid) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    if (strlen(ssid) == 0 || strlen(bssid) == 0) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    LOG_SVC_INFO("Public API: Deleting known network: %s (%s)", ssid, bssid);
    
    // Call internal delete function
    delete_known_network(ssid, bssid);
    
    LOG_SVC_INFO("Public API: Successfully deleted known network: %s (%s)", ssid, bssid);
    
    return AICAM_OK;
}

/* ==================== Network Interface Ready Callbacks Implementation ==================== */

/**
 * @brief WiFi AP ready callback
 */
static void on_wifi_ap_ready(const char *if_name, aicam_result_t result)
{
    if (result == AICAM_OK) {
        LOG_SVC_INFO("WiFi AP initialized, configuring...");

        // Update statistics
        g_communication_service.stats.successful_connections++;

        // Update device MAC address
        device_service_update_device_mac_address();

        // Update communication type
        device_service_update_communication_type();

        // Update MQTT client ID and topic
        mqtt_service_update_client_id_and_topic();

        //Configure AP interface using configuration from json_config_mgr
        network_service_config_t* network_config = (network_service_config_t*)buffer_calloc(1, sizeof(network_service_config_t));
        if (!network_config) {
            LOG_SVC_ERROR("Failed to allocate memory for network config");
            return;
        }
        netif_config_t ap_config = {0};
        aicam_result_t config_result = json_config_get_network_service_config(network_config);
        if (config_result == AICAM_OK) {
            aicam_result_t if_cfg_result = communication_get_interface_config(NETIF_NAME_WIFI_AP, &ap_config);
            if (if_cfg_result != AICAM_OK) {
                LOG_SVC_WARN("Failed to get AP interface config: %d", if_cfg_result);
            }

            /* The hotspot address is web-configurable: override whatever the
             * interface reported with the persisted plan (factory
             * 192.168.10.10/24 when unset) so it applies on every boot. */
            ip4_addr_t ap_ip, ap_mask;
            if (nm_wifi_ap_addr_plan(&ap_ip, &ap_mask, NULL) == AICAM_OK) {
                memcpy(ap_config.ip_addr, &ap_ip.addr, sizeof(ap_config.ip_addr));
                memcpy(ap_config.netmask, &ap_mask.addr, sizeof(ap_config.netmask));
                memcpy(ap_config.gw, &ap_ip.addr, sizeof(ap_config.gw));
                ap_config.ip_mode = NETIF_IP_MODE_STATIC;
            }

            LOG_SVC_INFO("Configuring AP with SSID: %s", network_config->ssid);
            if (strcmp(network_config->ssid, "AICAM-AP") == 0 || strlen(network_config->ssid) == 0) {
                /* Echo the live AP config back into the service config only
                 * when it was actually fetched — on failure ap_config is all
                 * zeros and persisting it would store an empty SSID; the AP
                 * keeps running its generated default instead. */
                if (if_cfg_result == AICAM_OK) {
                    LOG_SVC_INFO("Default AP SSID, use current config");
                    strncpy(network_config->ssid, ap_config.wireless_cfg.ssid, sizeof(network_config->ssid) - 1);
                    strncpy(network_config->password, ap_config.wireless_cfg.pw, sizeof(network_config->password) - 1);
                    aicam_result_t result = json_config_set_network_service_config(network_config);
                    LOG_SVC_INFO("ssid: %s, password: %s", network_config->ssid, network_config->password);
                    if (result != AICAM_OK) {
                        LOG_SVC_WARN("Failed to set network service configuration: %d", result);
                    } else {
                        LOG_SVC_INFO("Network service configuration set successfully");
                    }
                    /* Also apply the (possibly custom) address plan with the
                     * default SSID: idempotent for ssid/pw, sets the plan's
                     * ip/mask/gateway. */
                    aicam_result_t cfg_result = nm_set_netif_cfg(NETIF_NAME_WIFI_AP, &ap_config);
                    if (cfg_result != AICAM_OK) {
                        LOG_SVC_WARN("Failed to apply AP address plan: %d", cfg_result);
                    }
                }
            } else {
                strncpy(ap_config.wireless_cfg.ssid, network_config->ssid, sizeof(ap_config.wireless_cfg.ssid) - 1);
                strncpy(ap_config.wireless_cfg.pw, network_config->password, sizeof(ap_config.wireless_cfg.pw) - 1);
                ap_config.wireless_cfg.security = (strlen(network_config->password) > 0) ? WIRELESS_WPA_WPA2_MIXED : WIRELESS_OPEN;

                aicam_result_t result = nm_set_netif_cfg(NETIF_NAME_WIFI_AP, &ap_config);
                if (result != AICAM_OK) {
                    LOG_SVC_WARN("Failed to configure WiFi AP: %d", result);
                } else {
                    LOG_SVC_INFO("WiFi AP configured with SSID: %s", network_config->ssid);
                }
            }
        } else {
            LOG_SVC_WARN("Failed to get network service configuration: %d", config_result);
        }

        buffer_free(network_config);

        // Single unified UP — netif_init_manager only does INIT, UP is handled here
        {
            aicam_result_t up_result = communication_start_interface(NETIF_NAME_WIFI_AP);
            if (up_result == AICAM_OK) {
                /* Solid-on only AFTER the AP is actually UP. Setting it earlier let
                 * device_service_start's initial AP_OFF blink (its is-connected check
                 * ran mid-bring-up) clobber the solid-on, and this callback fires once
                 * only — the LED then stayed blinking while the AP was running. */
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_ON);
            } else {
                LOG_SVC_WARN("Failed to start WiFi AP: %d", up_result);
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_OFF);
            }
        }


        uint32_t init_time = netif_init_manager_get_init_time(if_name);
        LOG_SVC_INFO("WiFi AP initialization completed in %u ms", init_time);
        service_set_ap_ready(AICAM_TRUE);
    } else {
        LOG_SVC_ERROR("WiFi AP initialization failed: %d", result);
        
        // Update statistics
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;
    }
}

/**
 * @brief WiFi STA ready callback
 * @note Scan-before-connect runs at startup decision / switch (normal boot only).
 *       Connection decision is made by check_all_ready_and_decide().
 */
static void on_wifi_sta_ready(const char *if_name, aicam_result_t result)
{
    // Mark as ready regardless of result
    g_communication_service.wifi_sta_ready = AICAM_TRUE;
    comm_check_required_netif_failed(COMM_TYPE_WIFI, result);
    
    if (result == AICAM_OK) {
        LOG_SVC_INFO("WiFi STA initialized and ready");

        if (system_service_requires_time_optimized_mode(system_service_get_wakeup_source_type())) {
            /* Low-power wakeup: skip cached scan; try_connect uses saved credentials directly */
            g_communication_service.scan_result_count = 0;
        }

        uint32_t init_time = netif_init_manager_get_init_time(if_name);
        LOG_SVC_INFO("WiFi STA initialization completed in %u ms", init_time);

    } else {
        LOG_SVC_ERROR("WiFi STA initialization failed: %d", result);
        
        // Update statistics
        g_communication_service.stats.failed_connections++;
        g_communication_service.stats.last_error_code = result;
    }
    
    // Check if all interfaces ready, then make connection decision
    check_all_ready_and_decide();
}

/* ==================== CLI Command Registration ==================== */

debug_cmd_reg_t comm_cmd_table[] = {
    {"comm", "Communication service management.", comm_cmd},
};

void comm_cmd_register(void)
{
    debug_cmdline_register(comm_cmd_table, sizeof(comm_cmd_table) / sizeof(comm_cmd_table[0]));
}

