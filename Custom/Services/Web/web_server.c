/**
 * @file web_server.c
 * @brief HTTP Web server implementation based on mongoose 
 */

#include "web_server.h"
#include "debug.h"
#include "buffer_mgr.h"
#include "mongoose.h"
#include "aicam_types.h"
#include "aicam_error.h"
#include "cmsis_os2.h"
#include "web_assets.h"
#include "usbh_uvc_test.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "common_utils.h"
#include "web_config.h"
#include "cJSON.h"
#include "auth_mgr.h"
#include "json_config_mgr.h"
#include "drtc.h"
#include "communication_service.h"
#include "system_service.h"
#include "api_business_error.h"
#include "device_service.h"
#include "api_ota_module.h"
#include "api_file_module.h"
#include "web_recovery.h"
#include "netif_manager.h"
#include "sl_net_netif.h"

#define WEB_SERVER_STACK_SIZE (1024 * 32)
#define WEB_SERVER_AP_SLEEP_TIMER_STACK_SIZE (1024 * 12)
#define WEB_SERVER_AP_WAKE_MAX_RETRIES 3U

 /* ==================== Web Debug Logging (see WEB_DEBUG in web_config.h) ==================== */
 #if WEB_DEBUG
 #define WEB_LOG(fmt, ...)  printf("[WEBDBG][tick %lums] " fmt "\r\n", (unsigned long) osKernelGetTickCount(), ##__VA_ARGS__)
 #else
 #define WEB_LOG(fmt, ...)  do { } while (0)
 #endif

 /* ==================== Global Variables ==================== */
 static uint8_t web_server_stack[WEB_SERVER_STACK_SIZE] ALIGN_32 IN_PSRAM;
 static uint8_t web_server_ap_sleep_timer_stack[WEB_SERVER_AP_SLEEP_TIMER_STACK_SIZE] ALIGN_32 IN_PSRAM;
 static web_server_t g_web_server = {0};
 static osSemaphoreId_t s_ap_timer_wake_sem = NULL;


 
 /* ==================== Internal Function Declarations ==================== */
 
static void web_server_event_handler(struct mg_connection *c, int ev, void *ev_data);
 static aicam_result_t web_server_handle_request(struct mg_connection *c, struct mg_http_message *hm);
 static aicam_result_t web_server_handle_api_request(http_handler_context_t* ctx);
 static aicam_result_t web_server_handle_static_request(http_handler_context_t* ctx);
 static aicam_result_t web_server_allocate_route_capacity(size_t new_capacity);
 static aicam_result_t web_server_find_route(const char* path, const char* method, const api_route_t** route);
 static aicam_result_t web_server_validate_request(http_handler_context_t* ctx);
 static aicam_result_t web_server_log_request(http_handler_context_t* ctx);
 static char *my_strdup(const char *s);
 static void web_server_ap_client_event_cb(netif_ap_client_event_t event, const uint8_t mac_addr[6]);

 /* ==================== FreeRTOS Task Attributes ==================== */
 static osThreadAttr_t web_server_task_attributes = {
    .name = "web_server",
    .priority = (osPriority_t) osPriorityRealtime,
    .stack_size = WEB_SERVER_STACK_SIZE,
    .stack_mem = web_server_stack,
 };

 static osThreadAttr_t web_server_ap_sleep_timer_task_attributes = {
    .name = "web_server_ap_sleep_timer",
    .priority = (osPriority_t) osPriorityNormal,
    .stack_size = WEB_SERVER_AP_SLEEP_TIMER_STACK_SIZE,
    .stack_mem = web_server_ap_sleep_timer_stack,
 };

 /* ==================== FreeRTOS Task Function ==================== */
static void web_server_task_function(void* argument)
{
    (void)argument;
    while (g_web_server.running)
    {
        mg_mgr_poll(&g_web_server.mgr, 10);
    }
    /* Brief drain pass (<= 50 ms) so an in-flight response such as
     * POST /api/v1/system/sleep flushes to the peer before closing sockets. */
    for (int i = 0; i < 5; i++) {
        aicam_bool_t pending = AICAM_FALSE;
        for (struct mg_connection *c = g_web_server.mgr.conns; c != NULL; c = c->next) {
            if (!c->is_listening && c->send.len > 0) {
                pending = AICAM_TRUE;
                break;
            }
        }
        if (!pending) break;
        mg_mgr_poll(&g_web_server.mgr, 10);
    }
    for (struct mg_connection *c = g_web_server.mgr.conns; c != NULL; c = c->next) {
        c->is_closing = 1;
    }
    mg_mgr_poll(&g_web_server.mgr, 0);
    g_web_server.listener = NULL;
}

static void web_server_ap_sleep_timer_task_function(void* argument)
{
    (void)argument;
    while (g_web_server.running)
    {
        web_server_ap_sleep_timer_check();
        ota_check_timeout(); // check if the OTA upload is timed out
        if (s_ap_timer_wake_sem != NULL) {
            (void)osSemaphoreAcquire(s_ap_timer_wake_sem, 1000);
        } else {
            osDelay(1000); // 1 second delay
        }
    }
}


/**
 * @brief Get relative timestamp
 * @return Relative timestamp
 */
static uint64_t get_relative_timestamp(void) {
    // Use system tick as relative time base, avoid affected by RTC time modification
    static uint32_t system_start_tick = 0;
    static uint64_t rtc_start_time = 0;
    
    if (system_start_tick == 0) {
        system_start_tick = osKernelGetTickCount();
        rtc_start_time = rtc_get_timeStamp();
    }
    
    uint32_t current_tick = osKernelGetTickCount();
    uint32_t elapsed_ticks = current_tick - system_start_tick;
    uint32_t elapsed_seconds = elapsed_ticks / osKernelGetTickFreq();
    
    return rtc_start_time + elapsed_seconds;
}

 
 /* ==================== Core HTTP Server Implementation ==================== */

/* Keep-alive idle reaper: a peer that vanishes without closing (WiFi drop,
 * tab kill) would leak its lwip netconn forever. Close web connections idle
 * longer than WEB_CONN_IDLE_TIMEOUT_MS; browsers close their own idle pooled
 * sockets well before this, so it should only ever fire on vanished peers.
 * ponytail: fixed 16-slot id table, bump WEB_CONN_TRACK_MAX if ever short. */
#define WEB_CONN_IDLE_TIMEOUT_MS  30000u
#define WEB_CONN_TRACK_MAX        16
static struct { unsigned long id; uint32_t last_ms; } s_conn_last_active[WEB_CONN_TRACK_MAX];

static void web_conn_touch(struct mg_connection *c, uint32_t now_ms)
{
    for (int i = 0; i < WEB_CONN_TRACK_MAX; i++) {
        if (s_conn_last_active[i].id == c->id || s_conn_last_active[i].id == 0) {
            s_conn_last_active[i].id = c->id;
            s_conn_last_active[i].last_ms = now_ms;
            return;
        }
    }
}

static void web_conn_forget(struct mg_connection *c)
{
    for (int i = 0; i < WEB_CONN_TRACK_MAX; i++) {
        if (s_conn_last_active[i].id == c->id) {
            s_conn_last_active[i].id = 0;
            return;
        }
    }
}

 aicam_result_t http_server_init(const http_server_config_t* config)
 {
     if (!config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     if (g_web_server.initialized) {
         return AICAM_ERROR_ALREADY_INITIALIZED;
     }
 
     /* Initialize Mongoose manager */
     mg_mgr_init(&g_web_server.mgr);
     memset(s_conn_last_active, 0, sizeof(s_conn_last_active));
 
     /* Copy configuration */
     g_web_server.config = *config;
 
     /* Initialize API router */
     g_web_server.api_router.routes = NULL;
     g_web_server.api_router.route_count = 0;
     g_web_server.api_router.route_capacity = 0;
     g_web_server.api_router.base_path = NULL;
     g_web_server.api_router.enable_cors = config->enable_cors;
     g_web_server.api_router.enable_logging = config->enable_logging;
 
     /* Initialize statistics */
     memset(&g_web_server.stats, 0, sizeof(g_web_server.stats));
     g_web_server.stats.start_time = get_relative_timestamp();
 
 
     g_web_server.initialized = AICAM_TRUE;
     g_web_server.running = AICAM_FALSE;
 
     LOG_SVC_INFO("[WEB_SERVER] HTTP server initialized successfully\n");
     return AICAM_OK;
 }
 
 aicam_result_t http_server_deinit(void)
 {
     if (!g_web_server.initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
 
     /* Stop the server */
     if (g_web_server.running) {
         http_server_stop();
     }
 
     /* Free API router resources */
     if (g_web_server.api_router.routes) {
         buffer_free(g_web_server.api_router.routes);
         g_web_server.api_router.routes = NULL;
     }
 
     if (g_web_server.api_router.base_path) {
         buffer_free(g_web_server.api_router.base_path);
         g_web_server.api_router.base_path = NULL;
     }
 
 
     /* Free Mongoose manager */
     mg_mgr_free(&g_web_server.mgr);
 
     g_web_server.initialized = AICAM_FALSE;
 
     return AICAM_OK;
 }
 
 aicam_result_t http_server_start(void)
 {
     if (!g_web_server.initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
 
     if (g_web_server.running) {
         return AICAM_ERROR_ALREADY_RUNNING;
     }

    /* Initialize AP sleep timer from configuration */
    network_service_config_t *config = (network_service_config_t *)buffer_calloc(1, sizeof(network_service_config_t));
    if (config != NULL && json_config_get_network_service_config(config) == AICAM_OK) {
        web_server_ap_sleep_timer_init(config->ap_sleep_time);
        LOG_SVC_INFO("[WEB_SERVER] AP sleep timer initialized with %u seconds timeout",
                     config->ap_sleep_time);
    } else {
        /* Fallback matches json_config_mgr default: 0 = never auto-sleep AP */
        web_server_ap_sleep_timer_init(0);
        LOG_SVC_INFO("[WEB_SERVER] AP sleep timer initialized with default 0 seconds timeout (no sleep)");
    }
    if (config != NULL) {
        buffer_free(config);
    }

    /* Build listening address and bind before spawning worker threads so a
     * listen failure is reported synchronously to the caller instead of
     * leaving the service in a half-started state. */
    char listen_addr[64];
    #if IS_HTTPS
    g_web_server.config.port = HTTPS_PORT;
    snprintf(listen_addr, sizeof(listen_addr), "https://0.0.0.0:%d", g_web_server.config.port);
    #else
    snprintf(listen_addr, sizeof(listen_addr), "http://0.0.0.0:%d", g_web_server.config.port);
    #endif

    g_web_server.listener = mg_http_listen(&g_web_server.mgr, listen_addr, web_server_event_handler, &g_web_server);
    if (!g_web_server.listener) {
        LOG_SVC_ERROR("[WEB_SERVER] Failed to create listening connection");
        return AICAM_ERROR_SERVICE_INIT;
    }

    if (s_ap_timer_wake_sem == NULL) {
        s_ap_timer_wake_sem = osSemaphoreNew(1, 0, NULL);
    } else {
        /* Drain any stale wake token left by a prior http_server_stop(). */
        while (osSemaphoreAcquire(s_ap_timer_wake_sem, 0) == osOK) {}
    }

    /* Mark running before spawning worker threads so web_server_ap_sleep_timer
     * cannot observe running == FALSE and exit immediately. */
    g_web_server.running = AICAM_TRUE;

    LOG_SVC_INFO("[WEB_SERVER] Starting web server task...\r\n");
    g_web_server.server_thread = osThreadNew(web_server_task_function, NULL, &web_server_task_attributes);
    if (!g_web_server.server_thread) {
        g_web_server.running = AICAM_FALSE;
        g_web_server.listener->is_closing = 1;
        mg_mgr_poll(&g_web_server.mgr, 0);
        g_web_server.listener = NULL;
        return AICAM_ERROR_SERVICE_INIT;
    }

    LOG_SVC_INFO("[WEB_SERVER] Starting AP timer task...\r\n");
    g_web_server.ap_sleep_timer_thread = osThreadNew(web_server_ap_sleep_timer_task_function, NULL, &web_server_ap_sleep_timer_task_attributes);
    if (!g_web_server.ap_sleep_timer_thread) {
        (void)http_server_stop();
        return AICAM_ERROR_SERVICE_INIT;
    }

    /* Subscribe once per boot: AP client association refreshes the sleep
     * countdown (see web_server_ap_client_event_cb). http_server_start may
     * run again after a stop cycle; keep the registration, only log retries. */
    static uint8_t ap_client_evt_subscribed = 0;
    if (!ap_client_evt_subscribed) {
        if (nm_subscribe_ap_client_event(web_server_ap_client_event_cb) == AICAM_OK) {
            ap_client_evt_subscribed = 1;
        } else {
            LOG_SVC_ERROR("[WEB_SERVER] AP client event subscribe failed");
        }
    }

     return AICAM_OK;
 }
 
 
 
 aicam_result_t http_server_stop(void)
 {
     if (!g_web_server.initialized || !g_web_server.running) {
         return AICAM_ERROR_BUSY;
     }
 
     g_web_server.running = AICAM_FALSE;
     if (s_ap_timer_wake_sem != NULL) {
         osSemaphoreRelease(s_ap_timer_wake_sem);
     }

     /* Wait cooperatively for both threads to finish mg_mgr_poll() and close
      * sockets before returning (e.g. before sleep tears down netifs). */
     osThreadId_t self = osThreadGetId();
     osThreadId_t srv = g_web_server.server_thread;
     osThreadId_t tmr = g_web_server.ap_sleep_timer_thread;
     g_web_server.server_thread = NULL;
     g_web_server.ap_sleep_timer_thread = NULL;

     if (srv != NULL && srv != self) {
         uint32_t t0 = osKernelGetTickCount();
         aicam_bool_t exited = AICAM_FALSE;
         while ((osKernelGetTickCount() - t0) < 1500U) {
             osThreadState_t st = osThreadGetState(srv);
             if (st == osThreadTerminated || st == osThreadInactive || st == osThreadError) {
                 exited = AICAM_TRUE;
                 break;
             }
             osDelay(10);
         }
         if (!exited) {
             LOG_SVC_ERROR("[WEB_SERVER] web_server thread did not exit within 1500ms, force-terminating");
         }
         osThreadTerminate(srv);
     }

     if (tmr != NULL && tmr != self) {
         uint32_t t0 = osKernelGetTickCount();
         aicam_bool_t exited = AICAM_FALSE;
         while ((osKernelGetTickCount() - t0) < 5000U) {
             osThreadState_t st = osThreadGetState(tmr);
             if (st == osThreadTerminated || st == osThreadInactive || st == osThreadError) {
                 exited = AICAM_TRUE;
                 break;
             }
             osDelay(10);
         }
         if (!exited) {
             LOG_SVC_WARN("[WEB_SERVER] ap_sleep_timer thread did not exit within 5000ms, force-terminating");
         }
         osThreadTerminate(tmr);
     }
 
     return AICAM_OK;
 }
 
 aicam_result_t http_server_register_route(const api_route_t* route)
 {
	 if(!route) {
		LOG_SVC_ERROR("[WEB_SERVER] register route: invalid route");
		return AICAM_ERROR_INVALID_PARAM;
	 }
	 if(!route->path){
		LOG_SVC_ERROR("[WEB_SERVER] register route: invalid path");
		return AICAM_ERROR_INVALID_PARAM;
	 }
	 if(!route->method) {
		LOG_SVC_ERROR("[WEB_SERVER] register route: invalid method");
		return AICAM_ERROR_INVALID_PARAM;
	 }
	 if(!route->handler) {
		LOG_SVC_ERROR("[WEB_SERVER] register route: invalid handler");
		return AICAM_ERROR_INVALID_PARAM;
	 }
     if (!route || !route->path || !route->method || !route->handler) {
         LOG_SVC_ERROR("[WEB_SERVER] register route: invalid param");
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     if (!g_web_server.initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
 
     /* Check if capacity needs to be expanded */
     if (g_web_server.api_router.route_count >= g_web_server.api_router.route_capacity) {
         size_t new_capacity = g_web_server.api_router.route_capacity == 0 ? 8 : g_web_server.api_router.route_capacity * 2;
         aicam_result_t result = web_server_allocate_route_capacity(new_capacity);
         if (result != AICAM_OK) {
             return result;
         }
     }
 
     /* Add the route */
     g_web_server.api_router.routes[g_web_server.api_router.route_count++] = *route;
 
     return AICAM_OK;
 }
    
 /* ==================== API Gateway Implementation ==================== */
 
 aicam_result_t api_gateway_init(const char* base_path)
 {
     if (!base_path) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     if (!g_web_server.initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
 
     /* Set the base path */
     if (g_web_server.api_router.base_path) {
         buffer_free(g_web_server.api_router.base_path);
     }
 
     g_web_server.api_router.base_path = my_strdup(base_path);
     if (!g_web_server.api_router.base_path) {
         return AICAM_ERROR_NO_MEMORY;
     }
 
     return AICAM_OK;
 }
 
 aicam_result_t api_gateway_deinit(void)
 {
     if (g_web_server.api_router.base_path) {
         buffer_free(g_web_server.api_router.base_path);
         g_web_server.api_router.base_path = NULL;
     }
 
     return AICAM_OK;
 }


static aicam_result_t api_response_set(http_handler_context_t* ctx, 
                                   const char* data, 
                                   const char* message,
                                   int code,
                                   int error_code)
{
    if (!ctx) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Set HTTP status code (default to 200 if 0)
    ctx->response.code = (code > 0) ? code : 200;
    
    // Set business error code (default to 0 for success)
    ctx->response.error_code = error_code;
    
    // Set message (default to "success" if NULL).
    // Must be copied: handlers may pass stack buffers (e.g. local result
    // structs) that are already dead when http_send_response serializes.
    snprintf(ctx->response.message, sizeof(ctx->response.message), "%s",
             message ? message : "success");
    
    // Set data
    ctx->response.data = (char*)data;
    // api_response_* default: data is heap from the cJSON allocator, owned by
    // the response and freed by the dispatcher after send.
    ctx->response.data_borrowed = AICAM_FALSE;
    ctx->response.prepared = AICAM_TRUE;

    return AICAM_OK;
}


aicam_result_t api_response_success(http_handler_context_t* ctx,
                                   const char* data,
                                   const char* message)
{
    if (!ctx) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    return api_response_set(ctx, data, message, 200, 0);
}

aicam_result_t api_response_success_static(http_handler_context_t* ctx,
                                   const char* data,
                                   const char* message)
{
    if (!ctx) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    aicam_result_t result = api_response_success(ctx, data, message);
    if (result == AICAM_OK) {
        /* Borrowed storage (string literal / static / caller-owned):
         * the dispatcher must not free it. */
        ctx->response.data_borrowed = AICAM_TRUE;
    }
    return result;
}

aicam_result_t api_response_error(http_handler_context_t* ctx,
                                  api_error_code_t error_code,
                                  const char* message)
{
    if (!ctx) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    return api_response_set(ctx, NULL, message, 200, error_code);
}

aicam_result_t api_response_error_data(http_handler_context_t* ctx,
                                  api_error_code_t error_code,
                                  const char* message,
                                  const char* data)
{
    if (!ctx) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    return api_response_set(ctx, data, message, 200, error_code);
}


/* ==================== UVC live preview (test endpoints) ====================
 * /uvc.jpg  - latest frame snapshot
 * /uvc.mjpg - multipart/x-mixed-replace MJPEG stream (browser <img>/tab).
 * Frames come from usbh_uvc_test.c's lock-free latest-frame store; sending
 * is driven by MG_EV_POLL (10ms cadence, frame-rate limited by seq). */

#define UVC_STRM_MAX 2
/* Preview throttle, runtime-tunable via web_server_uvc_preview_set_fps().
 * Default 0 = send every new frame (parsing is IRQ-based since the field
 * round that added the throttle; send load is bounded by back-pressure). */
static uint32_t s_uvc_strm_interval_ms = 0;
static struct mg_connection *s_uvc_strm[UVC_STRM_MAX];
static uint32_t s_uvc_strm_seq[UVC_STRM_MAX];
static uint32_t s_uvc_strm_last_ms[UVC_STRM_MAX];

/* preview send statistics */
static uint32_t s_uvc_sent_frames, s_uvc_sent_bytes, s_uvc_sent_fps;
static uint32_t s_uvc_sent_window_cnt, s_uvc_sent_window_tick;
static uint32_t s_uvc_bp_skips;

void web_server_uvc_preview_set_fps(uint32_t fps)
{
    s_uvc_strm_interval_ms = (fps == 0) ? 0 : (1000u / fps);
}

void web_server_uvc_preview_get_stats(uvc_preview_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    out->interval_ms = s_uvc_strm_interval_ms;
    out->sent_frames = s_uvc_sent_frames;
    out->sent_bytes = s_uvc_sent_bytes;
    out->sent_fps = s_uvc_sent_fps;
    out->bp_skips = s_uvc_bp_skips;
    out->clients = 0;
    for (int i = 0; i < UVC_STRM_MAX; i++) {
        if (s_uvc_strm[i] != NULL) {
            out->clients++;
        }
    }
}

/* Frames are sent DIRECTLY from the zero-copy preview store (no snapshot
 * copy). KNOWN THEORETICAL HAZARD, accepted deliberately: the store is a
 * 3-slot rotation assembled by the USB IRQ, so a reader stalled >3 frame
 * periods (~100ms @30fps) by higher-priority work (tcpip@5, wifi@7, USB2@4)
 * mid-send could see a slot mid-overwrite -> one torn frame. Since the
 * host IRQ priority fix (miss:0 under full load, see PORTING.md) such
 * stalls have not reproduced; a snapshot copy here would eliminate the
 * window at ~2% CPU (300KB x 10fps) — restore uvc_http_snap() from git
 * history if torn frames ever reappear. */

static void uvc_strm_del(struct mg_connection *c)
{
    for (int i = 0; i < UVC_STRM_MAX; i++) {
        if (s_uvc_strm[i] == c) {
            s_uvc_strm[i] = NULL;
            usbh_uvc_preview_release();
        }
    }
}

static void uvc_strm_poll(struct mg_connection *c)
{
    for (int i = 0; i < UVC_STRM_MAX; i++) {
        if (s_uvc_strm[i] != c) {
            continue;
        }

        /* keep the idle reaper away: streams never produce another HTTP_MSG */
        web_conn_touch(c, osKernelGetTickCount());

        {
            uint32_t now2 = osKernelGetTickCount();
            if ((now2 - s_uvc_sent_window_tick) >= 1000) {
                s_uvc_sent_fps = s_uvc_sent_window_cnt;
                s_uvc_sent_window_cnt = 0;
                s_uvc_sent_window_tick = now2;
            }
        }

        /* client back-pressure: if the socket cannot drain what was already
         * queued (Wi-Fi laptop, slow browser), drop preview frames instead
         * of letting the Realtime web task spin on futile TCP retries —
         * that starves the uvc_rx worker and wrecks the stream */
        if (c->send.len > 128 * 1024) {
            s_uvc_bp_skips++;
            return;
        }

        uint32_t now = osKernelGetTickCount();
        if (s_uvc_strm_interval_ms != 0 &&
            (now - s_uvc_strm_last_ms[i]) < s_uvc_strm_interval_ms) {
            return;
        }

        const uint8_t *p;
        uint32_t len;
        uint16_t w, h;
        uint32_t seq = usbh_uvc_preview_get(&p, &len, &w, &h);

        if (seq != 0 && seq != s_uvc_strm_seq[i] && len > 0) {
            s_uvc_strm_seq[i] = seq;
            s_uvc_strm_last_ms[i] = now;
            s_uvc_sent_frames++;
            s_uvc_sent_bytes += len;
            s_uvc_sent_window_cnt++;
            mg_printf(c, "--uvcb\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\n\r\n",
                      (unsigned long)len);
            mg_send(c, p, len);
            mg_printf(c, "\r\n");
        }
        return;
    }
}

/* Keep-alive idle reaper helpers live above http_server_init */
 static void web_server_event_handler(struct mg_connection *c, int ev, void *ev_data)
 {
    #if IS_HTTPS
     if (ev == MG_EV_ACCEPT) {
         // printf("[WEB]MG_EV_ACCEPT: %d\r\n", c->fd);
         struct mg_tls_opts opts = {
            .cert = {
                .buf = HTTPS_CERT_STR,
                .len = sizeof(HTTPS_CERT_STR) - 1,
            },
            .key = {
                .buf = HTTPS_KEY_STR,
                .len = sizeof(HTTPS_KEY_STR) - 1,
            },
            .skip_verification = 1
        };
        mg_tls_init(c, &opts);
     } else if (ev == MG_EV_TLS_HS) {
        // printf("[WEB]MG_EV_TLS_HS: %d\r\n", c->fd);
     } else if (ev == MG_EV_CLOSE) {
        // printf("[WEB]MG_EV_CLOSE: %d\r\n", c->fd);
     } else 
    #endif
     if (ev == MG_EV_HTTP_HDRS) {
        struct mg_http_message *hm = (struct mg_http_message *)ev_data;
        // check if the request is for ota upload
        if (mg_match(hm->uri, mg_str(API_PATH_PREFIX "/system/ota/upload"), NULL)) {
            ota_upload_stream_processor(c, ev, ev_data);
            return;
        }
        // check if the request is for file upload - stream to disk
        if (mg_match(hm->uri, mg_str(API_PATH_PREFIX "/files/upload"), NULL) &&
            mg_match(hm->method, mg_str("POST"), NULL)) {
            file_upload_stream_processor(c, ev, ev_data);
            return;
        }
     }

    // check if the request is for ota upload or file upload
    // IMPORTANT: Do NOT process streams on:
    // - Listener connections (is_listening = 1)
    // - During MG_EV_OPEN event (pfn not set yet, would be &g_web_server not ota_ctx)
    // - When fn_data is the server instance (&g_web_server)
    if (c->fn_data != NULL && c->pfn == NULL &&
        !c->is_listening && c->fn_data != &g_web_server) {
        /* Streaming mode detached c->pfn, so MG_EV_HTTP_MSG never fires again
         * and the idle-reaper's last_ms stays at ACCEPT time: a stream that
         * outlives WEB_CONN_IDLE_TIMEOUT_MS (a ~3.8MB app package at
         * ~125KB/s) is reaped on its FIRST post-completion poll - before the
         * queued response can flush, since mg_iotest only asks for POLLOUT
         * once send.len > 0 - and close_conn() discards the unsent response.
         * Browser sees a failed XHR (0 B, ~30s) while the burn succeeded.
         * Refresh on socket-progress events only: MG_EV_POLL fires every
         * tick for open conns and would neuter the vanished-peer reap. */
        if (ev == MG_EV_READ || ev == MG_EV_WRITE) {
            web_conn_touch(c, osKernelGetTickCount());
            /* Socket progress also keeps the AP sleep timer alive: this
             * stream never fires MG_EV_HTTP_MSG, so without this a body
             * transfer longer than the low-power 90 s window is killed by
             * a mid-flight sleep. */
            web_server_ap_sleep_timer_reset();
        }
        /* Streaming CLOSE returns below before the lifecycle block's
         * web_conn_forget() - without this the ACCEPT-time entry leaks one
         * of the 16 table slots per transfer until reaping stops working. */
        if (ev == MG_EV_CLOSE) {
            web_conn_forget(c);
        }
        // use POLL or READ event to drive data write
        // most Mongoose versions will trigger callbacks after POLL or each IO
        /* Route by the connection's OWN context tag, not by the global
         * OTA flag: a file upload and an OTA upload running concurrently
         * (separate tabs/clients) would otherwise feed the file connection's
         * context to the OTA processor - misinterpreted context, unconsumed
         * body and a file handle leaked on close. Both context structs carry
         * their magic as the first field. */
        {
            uint32_t stream_magic = *(const uint32_t *)c->fn_data;
            if (stream_magic == OTA_UPLOAD_CTX_MAGIC) {
                ota_upload_stream_processor(c, ev, ev_data);
            } else {
                file_upload_stream_processor(c, ev, ev_data);
            }
        }
        return;
    }

    /* Connection lifecycle logs: catch keep-alive sockets dying at link level
     * (a POST sent on a dead pooled socket fails instantly browser-side) */
    if (ev == MG_EV_ACCEPT) {
        WEB_LOG("[CONN] accept id=%lu", (unsigned long) c->id);
        web_conn_touch(c, osKernelGetTickCount());
    } else if (ev == MG_EV_CLOSE) {
        WEB_LOG("[CONN] close  id=%lu", (unsigned long) c->id);
        web_conn_forget(c);
        uvc_strm_del(c);
    } else if (ev == MG_EV_POLL && !c->is_listening) {
        uint32_t now = osKernelGetTickCount();
        for (int i = 0; i < WEB_CONN_TRACK_MAX; i++) {
            if (s_conn_last_active[i].id == c->id) {
                if (now - s_conn_last_active[i].last_ms > WEB_CONN_IDLE_TIMEOUT_MS) {
                    WEB_LOG("[CONN] idle-reap id=%lu", (unsigned long) c->id);
                    c->is_closing = 1;
                }
                break;
            }
        }
        uvc_strm_poll(c);
    }

    if (ev == MG_EV_HTTP_MSG) {
        struct mg_http_message *hm = (struct mg_http_message *)ev_data;
        web_conn_touch(c, osKernelGetTickCount());
        web_server_handle_request(c, hm);
    }


 }
 
/**
 * Frontend status polls must not keep the low-power 90 s web-idle sleep
 * timer alive. Only interactive traffic (config writes, connect/scan, page
 * assets that are not listed here, uploads) should reset last_request_time.
 */
static aicam_bool_t web_uri_is_idle_exempt(const char *method, const char *uri)
{
    if (!method || !uri) {
        return AICAM_FALSE;
    }
    /* CORS preflight is not user activity. */
    if (strcmp(method, "OPTIONS") == 0) {
        return AICAM_TRUE;
    }
    /* Polls are GET-only today; POST/PUT always count as activity. */
    if (strcmp(method, "GET") != 0) {
        return AICAM_FALSE;
    }

    /* Only paths the web UI actually polls on a timer. */
    static const char *const exempt[] = {
        "/api/v1/system/network/status",          /* communication page 5s */
        "/api/v1/system/network/wifi/sta",        /* wifi auto-reconnect 5s */
        "/api/v1/system/network/halow/sta",       /* halow auto-reconnect 5s */
        "/api/v1/system/network/cellular/status", /* cellular auto-reconnect 5s */
        "/api/v1/system/network/poe/status",      /* poe auto-reconnect 5s */
        "/api/v1/device/day-night/status",        /* light-sensor readout 2s */
    };
    for (size_t i = 0; i < sizeof(exempt) / sizeof(exempt[0]); i++) {
        if (strcmp(uri, exempt[i]) == 0) {
            return AICAM_TRUE;
        }
    }
    return AICAM_FALSE;
}

static aicam_result_t web_server_handle_request(struct mg_connection *c, struct mg_http_message *hm)
{
    /* Update statistics */
    g_web_server.stats.total_requests++;
    g_web_server.stats.bytes_received += hm->message.len;

     /* Create handler context */
     http_handler_context_t ctx = {0};
     ctx.conn = c;
     ctx.msg = hm;
     ctx.user_data = NULL;
     ctx.session_id = NULL;
     ctx.authenticated = AICAM_FALSE;
 
    /* Parse HTTP request */
    aicam_result_t result = http_parse_request(&ctx);
    if (result != AICAM_OK) {
        api_response_error(&ctx, API_ERROR_INVALID_REQUEST, "Failed to parse request");
        http_send_response(&ctx);   /* send the error, don't leave the client hanging until timeout */
        return result;
    }

    /* Idle-exempt GETs (status polls) skip the 90 s / AP sleep activity stamp. */
    if (!web_uri_is_idle_exempt(ctx.request.method, ctx.request.uri)) {
        web_server_ap_sleep_timer_reset();
    }

    /* Handle CORS preflight OPTIONS request */
    if (strcmp(ctx.request.method, "OPTIONS") == 0) {
        WEB_LOG("[REQ] OPTIONS %s (preflight)", ctx.request.uri);
        mg_http_reply(c, 200,
                      "Connection: close\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                      "Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
                      "Access-Control-Max-Age: 86400\r\n",
                      "");
        c->is_draining = 1;
        return AICAM_OK;
    }

    WEB_LOG("[REQ] %s %s from %s", ctx.request.method, ctx.request.uri, ctx.request.client_ip);

    /* UVC live preview test endpoints (no auth; LAN test feature) */
    if (strcmp(ctx.request.method, "GET") == 0 && strcmp(ctx.request.uri, "/uvc.jpg") == 0) {
        /* publishing is watcher-gated: become a watcher and let one frame
         * period pass so the snapshot is fresh even with no stream open */
        usbh_uvc_preview_acquire();
        osDelay(60);
        const uint8_t *p;
        uint32_t len;
        uint16_t w, h;
        uint32_t seq = usbh_uvc_preview_get(&p, &len, &w, &h);
        usbh_uvc_preview_release();
        if (seq == 0 || len == 0) {
            mg_http_reply(c, 503, "Content-Type: text/plain\r\n",
                          "uvc preview: no frame yet (usb host uvc open/start first)\r\n");
        } else {
            mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: %lu\r\nCache-Control: no-cache\r\n\r\n",
                      (unsigned long)len);
            mg_send(c, p, len);
        }
        c->is_draining = 1;
        return AICAM_OK;
    }
    if (strcmp(ctx.request.method, "GET") == 0 && strcmp(ctx.request.uri, "/uvc.mjpg") == 0) {
        int slot = -1;
        for (int i = 0; i < UVC_STRM_MAX; i++) {
            if (s_uvc_strm[i] == NULL) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            mg_http_reply(c, 503, "Content-Type: text/plain\r\n", "uvc preview: too many stream clients\r\n");
            c->is_draining = 1;
            return AICAM_OK;
        }
        s_uvc_strm[slot] = c;
        s_uvc_strm_seq[slot] = 0;
        s_uvc_strm_last_ms[slot] = 0;
        usbh_uvc_preview_acquire();
        mg_printf(c, "HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=uvcb\r\nCache-Control: no-store\r\nPragma: no-cache\r\n\r\n");
        return AICAM_OK;
    }

    /* Validate request */
    result = web_server_validate_request(&ctx);
    if (result != AICAM_OK) {
        http_send_response(&ctx);   /* error fields already set by validate */
        return result;
    }
 
     /* Log request */
     if (g_web_server.config.enable_logging) {
         web_server_log_request(&ctx);
     }
 
     /* Handle API request */
     if (g_web_server.api_router.base_path && strncmp(hm->uri.buf, g_web_server.api_router.base_path, strlen(g_web_server.api_router.base_path)) == 0) {
         LOG_SVC_INFO("[WEB] handle api request\r\n");
         result = web_server_handle_api_request(&ctx);
         /* The composed envelope is authoritative, not the handler's return
          * code: prepare-then-return-error handlers used to be dropped here,
          * leaving the client with zero bytes until its timeout. Handlers
          * that already sent (response.sent) keep ownership of the reply.
          * If the handler failed without composing anything at all, fall
          * back to a generic error envelope so the client still gets an
          * answer. */
         if (!ctx.response.sent) {
             if (result != AICAM_OK &&
                 !ctx.response.prepared &&
                 ctx.response.message[0] == '\0' &&
                 ctx.response.data == NULL) {
                 api_response_error(&ctx, API_ERROR_INTERNAL_ERROR, "Request handler failed");
             }
             LOG_SVC_INFO("[WEB] send response\r\n");
             http_send_response(&ctx);
         }
     } else {
         /* Handle static resource request (sends the response internally) */
         LOG_SVC_INFO("[WEB] handle static request\r\n");
         result = web_server_handle_static_request(&ctx);
         WEB_LOG("[RSP] %s %s -> static, result=%d (%lu ms)",
                 ctx.request.method, ctx.request.uri, (int) result,
                 (unsigned long) (osKernelGetTickCount() - ctx.request.timestamp));
     }
 
     /* Clean up resources */
     if(ctx.response.data && !ctx.response.data_borrowed) {
         buffer_free(ctx.response.data);
     }
     
     return result;
 }
 
 static aicam_result_t web_server_handle_api_request(http_handler_context_t* ctx)
 {
     LOG_SVC_INFO("[WEB]enter web_server_handle_api_request");
     /* Find matching route */
     const api_route_t* route = NULL;
     aicam_result_t result = web_server_find_route(ctx->request.uri, ctx->request.method, &route);
     if (result != AICAM_OK) {
         LOG_SVC_INFO("[WEB]web_server_handle_api_request: find route failed");
         return api_response_error(ctx, API_ERROR_NOT_FOUND, "API endpoint not found");
     }
 
     /* Check authentication requirements */
     if (route->require_auth) {
         result = auth_verify_user(ctx);
         if (result != AICAM_OK) {
             return api_response_error(ctx, API_ERROR_UNAUTHORIZED, "Authentication required");
         }
     }
 
     /* Call the handler */
     result = route->handler(ctx);
 
     return result;
 }
 
 
 static aicam_result_t web_server_allocate_route_capacity(size_t new_capacity)
 {
    api_route_t *old_routes = g_web_server.api_router.routes;
    size_t old_count = g_web_server.api_router.route_count;

    api_route_t *new_routes = buffer_calloc(1, new_capacity * sizeof(api_route_t));
    if (!new_routes) return AICAM_ERROR_NO_MEMORY;

    if (old_routes && old_count > 0) {
        memcpy(new_routes, old_routes, old_count * sizeof(api_route_t));
        buffer_free(old_routes);
    }

    g_web_server.api_router.routes = new_routes;
    g_web_server.api_router.route_capacity = new_capacity;
    return AICAM_OK;
 }
 
 static aicam_result_t web_server_find_route(const char* path, const char* method, const api_route_t** route)
 {
     if (!path || !method || !route) {
         return AICAM_ERROR_INVALID_PARAM;
     }

     LOG_SVC_INFO("[WEB_SERVER] find route: path:%s method:%s\r\n", path, method);
    
     for(int i = 0; i < (int)g_web_server.api_router.route_count; i++) {
         if (strcmp(g_web_server.api_router.routes[i].path, path) == 0 &&
             strcasecmp(g_web_server.api_router.routes[i].method, method) == 0) {
             *route = &g_web_server.api_router.routes[i];
             return AICAM_OK;
         }
     }
 
     return AICAM_ERROR_NOT_FOUND;
 }
 
 static aicam_result_t web_server_validate_request(http_handler_context_t* ctx)
 {
     if (!ctx) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Check request size */
     if (ctx->request.content_length > g_web_server.config.max_request_size) {
         api_response_error(ctx, API_ERROR_INVALID_REQUEST, "Request body too large");
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     return AICAM_OK;
 }
 
 static aicam_result_t web_server_log_request(http_handler_context_t* ctx)
 {
     if (!ctx) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Simple implementation: print request information */
     LOG_SVC_INFO("[WEB] %s %.*s from %s\r\n",
            ctx->request.method,
            (int)ctx->msg->uri.len, ctx->msg->uri.buf,
            ctx->request.client_ip);
 
     return AICAM_OK;
 }
 
 /* ==================== HTTP Request/Response Handling ==================== */
 
 aicam_result_t http_parse_request(http_handler_context_t* ctx)
 {
     if (!ctx || !ctx->msg) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Parse HTTP method */
     snprintf(ctx->request.method, sizeof(ctx->request.method), "%.*s", (int)ctx->msg->method.len, ctx->msg->method.buf);
 
     /* Parse URI */
     snprintf(ctx->request.uri, sizeof(ctx->request.uri), "%.*s", (int)ctx->msg->uri.len, ctx->msg->uri.buf);

 
     /* Parse query string */
     if (ctx->msg->query.len > 0) {
         snprintf(ctx->request.query_string, sizeof(ctx->request.query_string), "%.*s", (int)ctx->msg->query.len, ctx->msg->query.buf);
     } else {
         ctx->request.query_string[0] = '\0';
     }
 
     /* Parse Content-Type */
     struct mg_str* content_type = mg_http_get_header(ctx->msg, "Content-Type");
     if (content_type) {
         snprintf(ctx->request.content_type, sizeof(ctx->request.content_type), "%.*s", (int)content_type->len, content_type->buf);
     } else {
         ctx->request.content_type[0] = '\0';
     }
 
     /* Parse Content-Length */
     ctx->request.content_length = ctx->msg->body.len;
 
     /* Parse request body */
     if (ctx->msg->body.len > 0) {
         ctx->request.body = (char*)ctx->msg->body.buf;
     } else {
         ctx->request.body = NULL;
     }
     
     /* Parse client IP */
     mg_snprintf(ctx->request.client_ip, sizeof(ctx->request.client_ip), "%M", mg_print_ip, &ctx->conn->rem);
 
 
     /* Parse User-Agent */
     struct mg_str* user_agent = mg_http_get_header(ctx->msg, "User-Agent");
     if (user_agent) {
         snprintf(ctx->request.user_agent, sizeof(ctx->request.user_agent), "%.*s", (int)user_agent->len, user_agent->buf);
     } else {
         ctx->request.user_agent[0] = '\0';
     }
 
     /* Parse Authorization */
     struct mg_str* authorization = mg_http_get_header(ctx->msg, "Authorization");
     if (authorization) {
         snprintf(ctx->request.authorization, sizeof(ctx->request.authorization), "%.*s", (int)authorization->len, authorization->buf);
     } else {
         ctx->request.authorization[0] = '\0';
     }
 
     /* Set timestamp: kernel tick (ms) — consumed by WEB_DEBUG duration log in http_send_response */
     ctx->request.timestamp = (uint32_t) osKernelGetTickCount();
 
     return AICAM_OK;
 }
 


aicam_result_t http_send_response(http_handler_context_t* ctx) {
    if (!ctx || !ctx->conn) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    /* Mark sent first: handlers that call this directly (OTA pre-check)
     * suppress the dispatcher's send, and a failed send is not retried. */
    ctx->response.sent = AICAM_TRUE;

    // Create JSON root
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return AICAM_ERROR_NO_MEMORY;
    }

    // Determine success based on HTTP status code (2xx = success)
    aicam_bool_t is_success = (ctx->response.error_code == 0);
    cJSON_AddBoolToObject(root, "success", is_success);


    // Add business error_code (always present, 0 for success)
    if (ctx->response.error_code != 0 || !is_success) {
        cJSON_AddStringToObject(root, "error_code", api_business_error_code_to_string(ctx->response.error_code));
    }

    // Add message only when not empty
    if (ctx->response.message[0] != '\0') {
        cJSON_AddStringToObject(root, "message", ctx->response.message);
    }

    // Add data only when present and not empty
    if (ctx->response.data && ctx->response.data[0] != '\0') {
        cJSON *data_json = cJSON_Parse(ctx->response.data);
        if (data_json) {
            cJSON_AddItemToObject(root, "data", data_json);  // attach parsed JSON
        } else {
            // fallback: treat it as string
            cJSON_AddStringToObject(root, "data", ctx->response.data);
        }
    }

    // Print JSON to string
    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        cJSON_Delete(root);
        return AICAM_ERROR_NO_MEMORY;
    }

    // Send response with CORS headers
    // Use code as HTTP status code (default to 200 if not set)
    int http_status = (ctx->response.code > 0) ? ctx->response.code : 200;
    mg_http_reply(ctx->conn,
                 http_status,
                 "Content-Type: application/json\r\n"
                 "Connection: close\r\n"
                 "Access-Control-Allow-Origin: *\r\n"
                 "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                 "Access-Control-Allow-Headers: Content-Type, Authorization\r\n",
                 "%s", json_str);

    WEB_LOG("[RSP] %s %s -> http=%d err=%s (%lu ms)",
            ctx->request.method, ctx->request.uri, http_status,
            api_business_error_code_to_string(ctx->response.error_code),
            (unsigned long) (osKernelGetTickCount() - ctx->request.timestamp));

    // Cleanup
    cJSON_free(json_str);  // free string allocated by cJSON
    cJSON_Delete(root);

    /* One request per connection, ANNOUNCED via "Connection: close" above:
     * the browser then never pools the socket, so our close can't race a
     * reused request (the old instant "Network Error"). Plain keep-alive was
     * tried and the lwip/mongoose socket layer here proved unreliable with
     * long-lived conns (idle conns sometimes stop getting POLL events). */

    ctx->conn->is_draining = 1;

    return AICAM_OK;
}
 
 
 /* ==================== Static Resource Management ==================== */

/* Cache policy per asset: hashed build artifacts (js/css/img) are immutable
 * for their URL lifetime -> 24h fresh. HTML entry documents reference those
 * hashed artifacts; caching one for 24h pins the browser to the PREVIOUS
 * firmware's bundle after a web OTA (observed in the field as "the new UI
 * never shows up"). HTML gets `no-cache` instead: always revalidated, and
 * the ETag logic turns unchanged documents into a cheap 304. */
static const char *asset_cache_control(const char *path)
{
    return (path != NULL && strstr(path, ".html") != NULL)
               ? "no-cache" : "max-age=86400, public";
}

/* SPA client routes have no file extension (`/login`, `/settings/...`).
 * Paths whose final segment has an extension are real static URLs — missing
 * ones must 404, never return index.html (browsers reject module scripts
 * served as text/html). */
static aicam_bool_t static_path_should_spa_fallback(const char *path)
{
    const char *p;
    const char *slash;
    const char *base;
    const char *dot;

    if (path == NULL || path[0] == '\0' || strcmp(path, "/") == 0) {
        return AICAM_TRUE;
    }
    p = (path[0] == '/') ? path + 1 : path;
    slash = strrchr(p, '/');
    base = slash ? slash + 1 : p;
    dot = strrchr(base, '.');
    if (dot != NULL && dot != base && dot[1] != '\0') {
        return AICAM_FALSE;
    }
    return AICAM_TRUE;
}

static aicam_result_t web_server_handle_static_request(http_handler_context_t* ctx)
{
    char decoded_uri[256];
    const web_asset_t* asset = NULL;
    const char* path_to_find;

    // URL Decode the request URI
    mg_url_decode(ctx->msg->uri.buf, ctx->msg->uri.len, decoded_uri, sizeof(decoded_uri), 0);

    // Recovery mode: serve the built-in recovery page for navigations only.
    // Never return HTML for `.js`/`.css`/… — a cached SPA shell would then
    // fail module load with a MIME-type error and show a blank page.
    if (web_recovery_is_active()) {
        if (!static_path_should_spa_fallback(decoded_uri)) {
            mg_http_reply(ctx->conn, 404,
                          "Content-Type: text/plain\r\n"
                          "Cache-Control: no-store\r\n"
                          "Connection: close\r\n"
                          "Access-Control-Allow-Origin: *\r\n",
                          "Not Found\n");
            ctx->conn->is_draining = 1;
            return AICAM_OK;
        }
        const char* html = web_recovery_get_html();
        size_t html_size = web_recovery_get_html_size();
        mg_printf(ctx->conn,
                  "HTTP/1.1 200 OK\r\n"
                  "Content-Type: text/html; charset=utf-8\r\n"
                  "Content-Length: %u\r\n"
                  "Cache-Control: no-store\r\n"
                  "Connection: close\r\n"
                  "Access-Control-Allow-Origin: *\r\n"
                  "\r\n",
                  (unsigned int)html_size);
        mg_send(ctx->conn, html, html_size);
        ctx->conn->is_draining = 1;
        return AICAM_OK;
    }

    // If the root is requested, serve "index.html"
    if (strcmp(decoded_uri, "/") == 0) {
        path_to_find = "index.html";
    } else {
        path_to_find = decoded_uri;
    }

    LOG_SVC_INFO("[STATIC] Serving static file: %s\r\n", path_to_find);

    asset = web_asset_find(path_to_find);
    if (asset == NULL && static_path_should_spa_fallback(path_to_find)) {
        asset = web_asset_find("index.html");
    }

    if (asset != NULL) {
        /* ETag = content CRC32, computed once per asset. Chrome re-fetches
         * worker scripts and importScripts() on every player (re)start even
         * with max-age set; without a validator it re-downloads the full
         * bundle each time - hundreds of KB over a lossy link per tab switch.
         * With the ETag those revalidations become 304s (a few hundred bytes). */
        static struct { const void *asset; uint32_t crc; } s_etag[32];
        uint32_t etag = 0;
        int cached = 0;
        for (int i = 0; i < (int) (sizeof(s_etag) / sizeof(s_etag[0])); i++) {
            if (s_etag[i].asset == (const void *) asset) {
                etag = s_etag[i].crc;
                cached = 1;
                break;
            }
            if (s_etag[i].asset == NULL) {
                s_etag[i].asset = (const void *) asset;
                s_etag[i].crc = etag = mg_crc32(0, (const char *) asset->data, asset->size);
                cached = 1;
                break;
            }
        }
        if (!cached) {
            etag = mg_crc32(0, (const char *) asset->data, asset->size);
        }
        char etag_hdr[16];
        snprintf(etag_hdr, sizeof(etag_hdr), "\"%08lx\"", (unsigned long) etag);

        struct mg_str *inm = mg_http_get_header(ctx->msg, "If-None-Match");
        /* match `"tag"` or `W/"tag"` (single-tag form; Chrome never sends a
         * list for a plain GET) */
        bool not_modified = false;
        if (inm != NULL) {
            const char *v = inm->buf;
            size_t len = inm->len;
            if (len >= 2 && v[0] == 'W' && v[1] == '/') { v += 2; len -= 2; }
            not_modified = (len == strlen(etag_hdr)) && (memcmp(v, etag_hdr, len) == 0);
        }
        if (not_modified) {
            WEB_LOG("[RSP] %s -> 304 not modified", path_to_find);
            mg_printf(ctx->conn, "HTTP/1.1 304 Not Modified\r\n"
                                 "ETag: %s\r\n"
                                 "Cache-Control: %s\r\n"
                                 "Connection: close\r\n"
                                 "\r\n",
                      etag_hdr, asset_cache_control(path_to_find));
            ctx->conn->is_draining = 1;
            return AICAM_OK;
        }

        mg_printf(ctx->conn, "HTTP/1.1 200 OK\r\n"
                             "Content-Type: %s\r\n"
                             "Content-Length: %d\r\n"
                             "ETag: %s\r\n"
                             "Cache-Control: %s\r\n"
                             "Connection: close\r\n"
                             "Access-Control-Allow-Origin: *\r\n"
                             "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                             "Access-Control-Allow-Headers: Content-Type, Authorization\r\n"
                             "%s"
                             "\r\n",
                  asset->mime_type,
                  (int)asset->size,
                  etag_hdr,
                  asset_cache_control(path_to_find),
                  asset->is_compressed ? "Content-Encoding: gzip\r\n" : "");

        mg_send(ctx->conn, (uint8_t*)asset->data, asset->size);
        LOG_SVC_INFO("[STATIC] Sent static data size: %d", asset->size);
        ctx->conn->is_draining = 1;
    } else {
        // File not found, send 404 with CORS headers
        mg_http_reply(ctx->conn, 404,
                      "Content-Type: text/plain\r\n"
                      "Connection: close\r\n"
                      "Access-Control-Allow-Origin: *\r\n"
                      "Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS\r\n"
                      "Access-Control-Allow-Headers: Content-Type, Authorization\r\n",
                      "Not Found\n");
        ctx->conn->is_draining = 1;
    }
    
    return AICAM_OK;
}

 
 /* ==================== Authentication Management ==================== */
 
 aicam_result_t auth_verify_user(http_handler_context_t* ctx)
 {
     if (!ctx) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Check Authorization header */
     if (ctx->request.authorization[0] == '\0') {
         return AICAM_ERROR_UNAUTHORIZED;
     }

     LOG_SVC_INFO("[AUTH] Authorization header: %s\r\n", ctx->request.authorization);
     
     // parse the authorization header
     char username[32] = {0};
     char password[32] = {0};

     mg_http_creds(ctx->msg, username, sizeof(username), password, sizeof(password));

     if(username[0] == '\0' || password[0] == '\0') {
         return AICAM_ERROR_UNAUTHORIZED;
     }

     LOG_SVC_INFO("[AUTH] Username: %s\r\n", username);
     LOG_SVC_INFO("[AUTH] Password: %s\r\n", password);


     if(strcmp(username, AUTH_ADMIN_USERNAME) != 0 || !auth_mgr_verify_password(password)) {
         return AICAM_ERROR_UNAUTHORIZED;
     }

     ctx->authenticated = AICAM_TRUE;
     return AICAM_OK;
 }
 
 aicam_result_t auth_check_permission(http_handler_context_t* ctx, permission_t required_permission)
 {
     if (!ctx) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Check if authenticated */
     if (!ctx->authenticated) {
         return AICAM_ERROR_UNAUTHORIZED;
     }
 
     // In a real implementation, you would check user permissions here.
     (void)required_permission;
     return AICAM_OK;
 }
 
 /* ==================== Utility Functions ==================== */
 
 aicam_bool_t http_parse_query_param(const char* query_string,
                                    const char* param_name,
                                    char* param_value,
                                    size_t value_size)
 {
     if (!query_string || !param_name || !param_value || value_size == 0) {
         return AICAM_FALSE;
     }
     
     struct mg_str qs = mg_str(query_string);
     struct mg_str val = mg_http_var(qs, mg_str(param_name));
     
     if (val.buf) {
         snprintf(param_value, value_size, "%.*s", (int)val.len, val.buf);
         return AICAM_TRUE;
     }
     
     return AICAM_FALSE;
 }
 
 aicam_bool_t http_parse_json_body(const char* body,
                                  const char* key,
                                  char* value,
                                  size_t value_size)
 {
     if (!body || !key || !value || value_size == 0) {
         return AICAM_FALSE;
     }
     
     struct mg_str body_str = mg_str(body);
     struct mg_str val = mg_json_get_tok(body_str, key);
     
     if (val.buf) {
         snprintf(value, value_size, "%.*s", (int)val.len, val.buf);
         return AICAM_TRUE;
     }
 
     return AICAM_FALSE;
 }
 
 aicam_result_t http_generate_request_id(char* request_id, size_t buffer_size)
 {
     if (!request_id || buffer_size == 0) {
         return AICAM_ERROR_INVALID_PARAM;
     }
 
     /* Simple implementation: use timestamp and a random number */
     uint64_t timestamp = get_relative_timestamp();
     uint32_t random_val = (uint32_t)rand();
 
     snprintf(request_id, buffer_size, "%08x-%08x", (unsigned int)timestamp, (unsigned int)random_val);
 
     return AICAM_OK;
 }


static char *my_strdup(const char *s) {
   if (s == NULL) {
       return NULL;
   }

   size_t len = strlen(s) + 1;    
   char *copy = (char *)buffer_calloc(1, len);
   if (copy == NULL) {
       return NULL;
   }

   memcpy(copy, s, len); 
   return copy;
}

/* ==================== AP Client Event Handling ==================== */

/* Runs in the WiFi driver's event context (see netif_manager.h) — short and
 * non-blocking only. A station associating with the AP restarts the sleep
 * countdown so the device cannot fall asleep between the client joining and
 * its first HTTP request (user connected but has not opened the web UI yet). */
static void web_server_ap_client_event_cb(netif_ap_client_event_t event,
                                          const uint8_t mac_addr[6])
{
    if (event == NETIF_AP_CLIENT_CONNECTED) {
        LOG_SVC_INFO("[WEB_SERVER] AP client %02X:%02X:%02X:%02X:%02X:%02X connected, resetting AP sleep timer",
                     mac_addr[0], mac_addr[1], mac_addr[2],
                     mac_addr[3], mac_addr[4], mac_addr[5]);
        web_server_ap_sleep_timer_reset();
    }
}

/* ==================== AP Sleep Timer Management Functions ==================== */

aicam_result_t web_server_ap_sleep_timer_init(uint32_t sleep_timeout)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    g_web_server.ap_sleep_timeout = sleep_timeout;
    g_web_server.last_request_time = get_relative_timestamp();
    g_web_server.ap_sleep_enabled = AICAM_TRUE;
    g_web_server.ap_wake_retries = 0;
    
    LOG_SVC_INFO("[WEB_SERVER] AP sleep timer initialized with timeout: %u seconds\n", sleep_timeout);
    return AICAM_OK;
}

aicam_result_t web_server_ap_sleep_timer_reset(void)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    /* Unconditional: last_request_time is THE web-activity timestamp. It
     * feeds both the AP sleep countdown and the low-power 90 s web-idle
     * sleep check, so it must keep refreshing even when the AP sleep
     * feature is disabled — system sleep is a separate config.
     * Note: this only extends an already-running AP; it never wakes a
     * stopped AP (USB/PoE/STA HTTP traffic must not re-enable a slept AP). */
    g_web_server.last_request_time = get_relative_timestamp();

    return AICAM_OK;
}

aicam_result_t web_server_ap_wake_request(void)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    g_web_server.last_request_time = get_relative_timestamp();
    g_web_server.ap_wake_retries = WEB_SERVER_AP_WAKE_MAX_RETRIES;
    if (s_ap_timer_wake_sem != NULL) {
        osSemaphoreRelease(s_ap_timer_wake_sem);
    }
    return AICAM_OK;
}

aicam_result_t web_server_ap_sleep_timer_check(void)
{
    if (!g_web_server.initialized) {
        return AICAM_OK; // Not initialized, no action needed
    }

    uint64_t current_time = get_relative_timestamp();
    uint64_t time_since_last_request = current_time - g_web_server.last_request_time;

    //get current power mode
    power_mode_t current_power_mode = system_service_get_current_power_mode();


    if(time_since_last_request >= 90 && current_power_mode == POWER_MODE_LOW_POWER) {
        //enter sleep mode — system sleep is a SEPARATE config from AP sleep:
        // it must keep triggering even when the AP sleep feature is disabled
        LOG_SVC_INFO("[WEB_SERVER] AP sleep timeout reached (90s) in low power mode, entering sleep");
        system_service_task_completed();

        return AICAM_OK;
    }

    if (sl_net_wifi_is_recovering()) {
        // Let sl_net_thread finish Wi-Fi firmware recovery instead of colliding
        // with SL_STATUS_BUSY (4) every second.
        return AICAM_OK;
    }

    /* Handle explicit AP wake requests (e.g. 2s button long-press or switching
     * ap_sleep_time from non-0 to 0) on this owner thread, even when
     * ap_sleep_timeout == 0. Bounded retries handle transient Wi-Fi busy states
     * without spamming permanent failures; LED is synced to actual AP state. */
    if (g_web_server.ap_wake_retries > 0) {
        if (communication_is_interface_connected(NETIF_NAME_WIFI_AP) == AICAM_FALSE) {
            LOG_SVC_INFO("[WEB_SERVER] Explicit AP wake requested, starting AP (retries left=%u)",
                         (unsigned)g_web_server.ap_wake_retries);
            aicam_result_t ret = communication_start_interface(NETIF_NAME_WIFI_AP);
            if (ret == AICAM_OK) {
                g_web_server.ap_wake_retries = 0;
                g_web_server.last_request_time = get_relative_timestamp();
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_ON);
            } else {
                LOG_SVC_ERROR("[WEB_SERVER] Failed to start AP: %d", ret);
                if (ret == AICAM_ERROR_NOT_SUPPORTED ||
                    ret == (aicam_result_t)SL_STATUS_NOT_SUPPORTED ||
                    ret == (aicam_result_t)SL_STATUS_INVALID_STATE ||
                    g_web_server.ap_wake_retries <= 1) {
                    g_web_server.ap_wake_retries = 0;
                    device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_OFF);
                } else {
                    g_web_server.ap_wake_retries--;
                }
            }
        } else {
            g_web_server.ap_wake_retries = 0;
            device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_ON);
        }
        return AICAM_OK;
    }

    if (!g_web_server.ap_sleep_enabled) {
        return AICAM_OK; // AP sleep feature disabled — everything below is AP-sleep behavior only
    }

    if (g_web_server.ap_sleep_timeout == 0) {
        // no sleep timeout, keep AP running
        return AICAM_OK;
    }

    if (time_since_last_request >= g_web_server.ap_sleep_timeout) {
        // Shutdown AP hotspot
        if (communication_is_interface_connected(NETIF_NAME_WIFI_AP)) {
            LOG_SVC_INFO("[WEB_SERVER] AP is connected, AP sleep timeout reached (%u seconds), shutting down AP hotspot", (uint32_t)g_web_server.ap_sleep_timeout);
            aicam_result_t ret = communication_stop_interface(NETIF_NAME_WIFI_AP);
            if (ret != AICAM_OK) {
                LOG_SVC_ERROR("[WEB_SERVER] Failed to shut down AP hotspot: %d", ret);
            }
            else {
                // Set indicator to slow blink (AP off, system running)
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_OFF);
            }
        }
    } else if (communication_is_interface_connected(NETIF_NAME_WIFI_AP)) {
        // Log remaining time for debugging (only every 60 seconds to avoid spam)
        static uint32_t last_log_time = 0;
        if (current_time - last_log_time >= 60) {
            last_log_time = current_time;
            uint32_t remaining_time = g_web_server.ap_sleep_timeout - time_since_last_request;
            LOG_SVC_DEBUG("[WEB_SERVER] AP sleep timer: %u seconds remaining", remaining_time);
        }
    }
    
    return AICAM_OK;
}

aicam_result_t web_server_ap_sleep_timer_enable(aicam_bool_t enabled)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    g_web_server.ap_sleep_enabled = enabled;
    
    if (enabled) {
        g_web_server.last_request_time = get_relative_timestamp();
        LOG_SVC_INFO("[WEB_SERVER] AP sleep timer enabled");
    } else {
        LOG_SVC_INFO("[WEB_SERVER] AP sleep timer disabled");
    }
    
    return AICAM_OK;
}

aicam_result_t web_server_ap_sleep_timer_get_status(uint32_t* timeout, aicam_bool_t* enabled, uint32_t* remaining_time)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    if (timeout) {
        *timeout = g_web_server.ap_sleep_timeout;
    }
    
    if (enabled) {
        *enabled = g_web_server.ap_sleep_enabled;
    }
    
    if (remaining_time) {
        if (g_web_server.ap_sleep_enabled) {
            uint64_t current_time = get_relative_timestamp();
            uint64_t time_since_last_request = current_time - g_web_server.last_request_time;
            if (time_since_last_request < g_web_server.ap_sleep_timeout) {
                *remaining_time = (uint32_t)(g_web_server.ap_sleep_timeout - time_since_last_request);
            } else {
                *remaining_time = 0;
            }
        } else {
            *remaining_time = 0;
        }
    }
    
    return AICAM_OK;
}

aicam_result_t web_server_ap_sleep_timer_update(uint32_t sleep_timeout)
{
    if (!g_web_server.initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    uint32_t prev_timeout = g_web_server.ap_sleep_timeout;
    LOG_SVC_INFO("[WEB_SERVER] Updating AP sleep timer from %u to %u seconds",
                 prev_timeout, sleep_timeout);
    g_web_server.ap_sleep_timeout = sleep_timeout;
    g_web_server.last_request_time = get_relative_timestamp();
    if (prev_timeout != 0 && sleep_timeout == 0) {
        /* Explicit non-0 -> 0 ("never") transition: wake AP if it was asleep. */
        g_web_server.ap_wake_retries = WEB_SERVER_AP_WAKE_MAX_RETRIES;
        if (s_ap_timer_wake_sem != NULL) {
            osSemaphoreRelease(s_ap_timer_wake_sem);
        }
    }
    return AICAM_OK;
}   
