/**
 * @file system_service.c
 * @brief System Management Service Implementation
 * @details Implements system-wide management including work modes, scheduling, power mode, etc.
 *         Integrated with json_config_mgr for configuration management
 */

#include "system_service.h"
#include "buffer_mgr.h"
#include "debug.h"
#include "drtc.h"
#include "json_config_mgr.h"
#include "device_service.h"
#if ENABLE_U0_MODULE
#include "u0_module.h"
#endif
#include "ms_bridging.h"
#include "mqtt_service.h"
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "ai_service.h"
#include "device_service.h"
#include "service_init.h"
#include "sl_net_netif.h"
#include "communication_service.h"
#include "web_server.h"
#include "web_service.h"
#include "ai_draw_service.h"
#include "nn.h"
#include "drtc.h"
#include "quick_snapshot.h"
#include "cJSON.h"
#include "webhook_service.h"
#include "upload_coordinator.h"
#include "wake_scheduler.h"
#include "ota_service.h"
#include "Services/Video/video_stream_hub.h"
 
 /* ==================== System Controller Implementation ==================== */
 
 struct system_controller_s {
     system_state_t current_state;        // Current system state
     system_state_t previous_state;       // Previous system state
     system_event_callback_t callback;    // State change callback
     void *callback_user_data;            // Callback user data
     uint64_t state_change_time;          // Last state change timestamp
     uint32_t state_change_count;         // State change counter
     bool is_initialized;                 // Initialization status
     
     // Power mode management
     power_mode_config_t power_config;    // Power mode configuration
     power_mode_change_callback_t power_callback;  // Power mode change callback
     power_mode_features_t power_features;    // Power mode features
     void *power_callback_user_data;      // Power callback user data
     
     // Work mode management
     aicam_work_mode_t current_work_mode; // Current work mode
     work_mode_config_t work_config;      // Work mode configuration
     work_mode_change_callback_t work_callback; // Work mode change callback
     void *work_callback_user_data;       // Work callback user data
     
     // Capture trigger management
     capture_trigger_callback_t capture_callback; // Capture trigger callback
     void *capture_callback_user_data;    // Capture callback user data
     
     // Timer trigger management
     aicam_bool_t timer_trigger_active;    // Timer trigger active status
     char timer_task_name[32];             // Timer task name for RTC registration
     uint32_t timer_task_count;            // Timer task execution counter
     
     // Wakeup source management
     wakeup_source_config_t wakeup_sources[WAKEUP_SOURCE_MAX]; // Wakeup source configurations
     uint32_t activity_counter;            // Activity counter for power management
 };

 struct system_service_context_s {
    system_controller_t *controller;       // System controller
    bool is_initialized;                   // Initialization status
    bool is_started;                       // Service started status
    bool timer_trigger_configured;         // Timer trigger configuration status
    bool timer_trigger_active;             // Timer trigger active status
    bool pir_runtime_armed;                // Runtime PIR cb armed (chip OK or IO mode)
    
    // U0 module integration
    uint32_t last_wakeup_flag;             // Last wakeup flag from U0
    bool task_completed;                   // Task completion flag for sleep decision
    bool sleep_pending;                    // Sleep operation pending flag
    uint32_t pending_sleep_duration;       // Pending sleep duration in seconds (0 = use config)
};


 static struct system_service_context_s g_system_service_ctx = {0};
static volatile aicam_bool_t g_capture_in_progress = AICAM_FALSE;
static volatile aicam_bool_t g_fast_fail_mqtt_policy = AICAM_FALSE;
static const system_capture_request_t g_capture_defaults = {
    .enable_ai = AICAM_TRUE,
    .chunk_size = 0,
    .store_to_sd = AICAM_TRUE,
    .fast_fail_mqtt = AICAM_FALSE,
    .trigger_type = AICAM_CAPTURE_TRIGGER_UNKNOWN
};
 
 static uint64_t get_timestamp_ms(void)
 {
     return rtc_get_timestamp_ms();
 }
 
 /**
  * @brief Initialize default wakeup source configurations
  */
 static void init_default_wakeup_sources(wakeup_source_config_t *wakeup_sources)
 {
     if (!wakeup_sources) return;
     
     // IO wakeup source
     wakeup_sources[WAKEUP_SOURCE_IO] = (wakeup_source_config_t){
         .enabled = AICAM_TRUE,
         .low_power_supported = AICAM_FALSE,
         .full_speed_supported = AICAM_TRUE,
         .debounce_ms = 50,
         .config_data = NULL
     };
     
     // RTC wakeup source
     wakeup_sources[WAKEUP_SOURCE_RTC] = (wakeup_source_config_t){
         .enabled = AICAM_TRUE,
         .low_power_supported = AICAM_TRUE,
         .full_speed_supported = AICAM_TRUE,
         .debounce_ms = 0,
         .config_data = NULL
     };
     
     // PIR wakeup source
     wakeup_sources[WAKEUP_SOURCE_PIR] = (wakeup_source_config_t){
         .enabled = AICAM_TRUE,
         .low_power_supported = AICAM_TRUE,
         .full_speed_supported = AICAM_TRUE,
         .debounce_ms = 100,
         .config_data = NULL
     };
     
     // Button wakeup source
     wakeup_sources[WAKEUP_SOURCE_BUTTON] = (wakeup_source_config_t){
         .enabled = AICAM_TRUE,
         .low_power_supported = AICAM_TRUE,
         .full_speed_supported = AICAM_TRUE,
         .debounce_ms = 200,
         .config_data = NULL
     };
     
     // Remote wakeup source
     wakeup_sources[WAKEUP_SOURCE_REMOTE] = (wakeup_source_config_t){
         .enabled = AICAM_TRUE,
         .low_power_supported = AICAM_TRUE,
         .full_speed_supported = AICAM_TRUE,
         .debounce_ms = 0,
         .config_data = NULL
     };
 }
 
 /**
  * @brief Initialize power mode configuration with defaults
  */
 static void init_default_power_config(power_mode_config_t *config)
 {
     if (!config) return;
     
     // Device defaults to low power mode
     config->current_mode = POWER_MODE_LOW_POWER;
     config->default_mode = POWER_MODE_LOW_POWER;
     
     // Return to low power mode after 1 minute of inactivity
     config->low_power_timeout_ms = 60000; // 60 seconds
     config->last_activity_time = get_timestamp_ms();
     config->mode_switch_count = 0;
 }
 
 /**
  * @brief Load power mode configuration from NVS
  */
 static aicam_result_t load_power_mode_config_from_nvs(power_mode_config_t *config)
 {
     if (!config) return AICAM_ERROR_INVALID_PARAM;
     
     // Try to load from NVS
     power_mode_config_t* power_config = NULL;
     aicam_result_t result = json_config_get_power_mode_config(power_config);
     if (result == AICAM_OK) {
         memcpy(config, power_config, sizeof(power_mode_config_t));
         LOG_SVC_INFO("Power mode configuration loaded from NVS: current=%u, default=%u", 
                      config->current_mode, config->default_mode);
         return AICAM_OK;
     }
     
     // If loading failed, use default configuration
     LOG_SVC_WARN("Failed to load power mode config from NVS, using defaults: %d", result);
     init_default_power_config(config);
     
     // Save default configuration to NVS
     result = json_config_set_power_mode_config(config);
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save default power mode config to NVS: %d", result);
     }
     
     return AICAM_OK;
 }
 
 system_controller_t* system_controller_create(void)
 {
     system_controller_t *controller = buffer_calloc(1, sizeof(system_controller_t));
     if (!controller) {
         LOG_SVC_ERROR("Failed to allocate system controller");
         return NULL;
     }
     
     controller->current_state = SYSTEM_STATE_INIT;
     controller->previous_state = SYSTEM_STATE_INIT;
     controller->callback = NULL;
     controller->callback_user_data = NULL;
     controller->state_change_time = get_timestamp_ms();
     controller->state_change_count = 0;
     controller->is_initialized = false;
     
     // Initialize power mode configuration from NVS
     aicam_result_t power_result = load_power_mode_config_from_nvs(&controller->power_config);
     if (power_result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to load power mode configuration: %d", power_result);
         // Continue with default configuration
     }
     controller->power_callback = NULL;
     controller->power_callback_user_data = NULL;
     
     // Initialize work mode management
     controller->current_work_mode = AICAM_WORK_MODE_IMAGE; // Default to image mode
     memset(&controller->work_config, 0, sizeof(work_mode_config_t));
     controller->work_callback = NULL;
     controller->work_callback_user_data = NULL;
     
     // Initialize capture trigger management
     controller->capture_callback = NULL;
     controller->capture_callback_user_data = NULL;
     
     // Initialize timer trigger management
     controller->timer_trigger_active = AICAM_FALSE;
     memset(controller->timer_task_name, 0, sizeof(controller->timer_task_name));
     controller->timer_task_count = 0;
     
     // Initialize wakeup source management
     init_default_wakeup_sources(controller->wakeup_sources);
     controller->activity_counter = 0;
     
     return controller;
 }
 
 void system_controller_destroy(system_controller_t *controller)
 {
     if (controller) {
         system_controller_deinit(controller);
         buffer_free(controller);
     }
 }
 
 aicam_result_t system_controller_init(system_controller_t *controller)
 {
     if (!controller) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (controller->is_initialized) {
         return AICAM_OK; // Already initialized
     }
     
     controller->current_state = SYSTEM_STATE_INIT;
     controller->previous_state = SYSTEM_STATE_INIT;
     controller->state_change_time = get_timestamp_ms();
     controller->state_change_count = 0;
     controller->is_initialized = true;
     
     LOG_SVC_INFO("System controller initialized");
     return AICAM_OK;
 }
 
 void system_controller_deinit(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return;
     }
     
     controller->is_initialized = false;
     controller->callback = NULL;
     controller->callback_user_data = NULL;
     
     // Clear power mode callbacks
     controller->power_callback = NULL;
     controller->power_callback_user_data = NULL;
     
     // Clear work mode callbacks
     controller->work_callback = NULL;
     controller->work_callback_user_data = NULL;
     
     // Clear capture trigger callbacks
     controller->capture_callback = NULL;
     controller->capture_callback_user_data = NULL;
     
     // Clear timer trigger management
     if (controller->timer_trigger_active && strlen(controller->timer_task_name) > 0) {
         rtc_unregister_task_by_name(controller->timer_task_name);
         controller->timer_trigger_active = AICAM_FALSE;
     }
     
     LOG_SVC_INFO("System controller deinitialized");
 }
 
 system_state_t system_controller_get_state(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return SYSTEM_STATE_ERROR;
     }
     return controller->current_state;
 }
 
 aicam_result_t system_controller_set_state(system_controller_t *controller, 
                                           system_state_t new_state)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (new_state >= SYSTEM_STATE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (controller->current_state == new_state) {
         return AICAM_OK; // No change needed
     }
     
     system_state_t old_state = controller->current_state;
     
     // Update state
     controller->previous_state = controller->current_state;
     controller->current_state = new_state;
     controller->state_change_time = get_timestamp_ms();
     controller->state_change_count++;
     
     LOG_SVC_INFO("System state changed: %d -> %d", old_state, new_state);
     
     // Notify callback if registered
     if (controller->callback) {
         controller->callback(old_state, new_state, controller->callback_user_data);
     }
     
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_register_callback(system_controller_t *controller,
                                                   system_event_callback_t callback,
                                                   void *user_data)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     controller->callback = callback;
     controller->callback_user_data = user_data;
     
     return AICAM_OK;
 }
 
 /* ==================== Power Mode Management Implementation ==================== */
 
 power_mode_t system_controller_get_power_mode(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return POWER_MODE_LOW_POWER; // Default to low power mode
     }
     return controller->power_config.current_mode;
 }
 
 aicam_result_t system_controller_set_power_mode(system_controller_t *controller,
                                                power_mode_t mode,
                                                power_trigger_type_t trigger_type)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (mode >= POWER_MODE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (controller->power_config.current_mode == mode) {
         return AICAM_OK; // No change needed
     }
     
     power_mode_t old_mode = controller->power_config.current_mode;
     
     // Update power mode
     controller->power_config.current_mode = mode;
     controller->power_config.last_activity_time = get_timestamp_ms();
     controller->power_config.mode_switch_count++;
     
     // Save power mode configuration to NVS
     aicam_result_t save_result = json_config_set_power_mode_config(&controller->power_config);
     if (save_result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save power mode configuration to NVS: %d", save_result);
         // Continue execution even if save fails
     }
     
     const char *mode_names[] = {"LOW_POWER", "FULL_SPEED"};
     const char *trigger_names[] = {"MANUAL", "AUTO_WAKEUP", "TIMEOUT"};
     
     LOG_SVC_INFO("Power mode changed: %s -> %s (trigger: %s)", 
                  mode_names[old_mode], 
                  mode_names[mode],
                  trigger_names[trigger_type]);
     
     // Notify callback if registered
     if (controller->power_callback) {
         controller->power_callback(old_mode, mode, trigger_type, controller->power_callback_user_data);
     }
     
     // Handle mode-specific logic
     switch (mode) {
         case POWER_MODE_LOW_POWER:
            // Low power mode: may need to disable some features, maintain basic functionality
            LOG_SVC_DEBUG("Entering low power mode - conserving power");
            // TODO: Add specific low power control logic here
             break;
             
         case POWER_MODE_FULL_SPEED:
            // Full speed mode: enable all features
            LOG_SVC_DEBUG("Entering full speed mode - all features active");
            // TODO: Add specific full speed mode control logic here
             break;
             
         default:
             break;
     }
     
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_get_power_config(system_controller_t *controller,
                                                  power_mode_config_t *config)
 {
     if (!controller || !controller->is_initialized || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     *config = controller->power_config;
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_set_power_config(system_controller_t *controller,
                                                  const power_mode_config_t *config)
 {
     if (!controller || !controller->is_initialized || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Validate configuration
     if (config->current_mode >= POWER_MODE_MAX || config->default_mode >= POWER_MODE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     power_mode_t old_mode = controller->power_config.current_mode;
     controller->power_config = *config;
     
     // If current mode changed, trigger callback
     if (old_mode != config->current_mode && controller->power_callback) {
         controller->power_callback(old_mode, config->current_mode, 
                                   POWER_TRIGGER_MANUAL, controller->power_callback_user_data);
     }
     
     LOG_SVC_DEBUG("Power mode configuration updated");
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_register_power_callback(system_controller_t *controller,
                                                         power_mode_change_callback_t callback,
                                                         void *user_data)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     controller->power_callback = callback;
     controller->power_callback_user_data = user_data;
     
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_update_activity(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     controller->power_config.last_activity_time = get_timestamp_ms();
     
     // If currently in low power mode and there is activity, may need to switch to full speed mode
    //  if (controller->power_config.current_mode == POWER_MODE_LOW_POWER) {
    //      // Automatically switch to full speed mode when device is woken up (based on trigger conditions in diagram)
    //      system_controller_set_power_mode(controller, POWER_MODE_FULL_SPEED, POWER_TRIGGER_AUTO_WAKEUP);
    //  }
     
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_check_power_timeout(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Only check timeout in full speed mode
     if (controller->power_config.current_mode != POWER_MODE_FULL_SPEED) {
         return AICAM_OK;
     }
     
     uint64_t current_time = get_timestamp_ms();
     uint64_t elapsed_time = current_time - controller->power_config.last_activity_time;
     
     // Check if 1 minute timeout with no activity
     if (elapsed_time >= controller->power_config.low_power_timeout_ms) {
         LOG_SVC_INFO("Power mode timeout reached (%lu ms), switching to low power mode", (unsigned long)elapsed_time);
         return system_controller_set_power_mode(controller, POWER_MODE_LOW_POWER, POWER_TRIGGER_TIMEOUT);
     }
     return AICAM_OK;
     
 }
 
 // system_controller_set_power_feature function removed - use wakeup source configuration instead
 
 /* ==================== Wakeup Source Management Helper Functions ==================== */
 
 /**
  * @brief Check if wakeup source is supported in current power mode
  */
 static aicam_bool_t is_wakeup_source_supported(system_controller_t *controller, wakeup_source_type_t source)
 {
     if (!controller || source >= WAKEUP_SOURCE_MAX) {
         return AICAM_FALSE;
     }
     
     wakeup_source_config_t *config = &controller->wakeup_sources[source];
     
     if (!config->enabled) {
         return AICAM_FALSE;
     }
     
     switch (controller->power_config.current_mode) {
         case POWER_MODE_LOW_POWER:
             return config->low_power_supported;
         case POWER_MODE_FULL_SPEED:
             return config->full_speed_supported;
         default:
             return AICAM_FALSE;
     }
 }
 
 /**
  * @brief Update activity timestamp and counter
  */
 static void update_activity(system_controller_t *controller)
 {
     if (!controller) return;
     
     controller->power_config.last_activity_time = get_timestamp_ms();
     controller->activity_counter++;
 }
 
/**
 * @brief Handle wakeup event
 * @details Handles different wakeup sources with specific behaviors:
 *          - Short press: LED slow blink, take photo
 *          - Long press (2s): LED solid on, enable AP
 *          - Super long press (10s): Factory reset
 *          - Other sources: Default behavior
 */
static aicam_result_t handle_wakeup_event(system_controller_t *controller, wakeup_source_type_t source)
{
    if (!controller) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    LOG_SVC_INFO("Wakeup event from source: %d", source);
    
    // Update activity
    update_activity(controller);
    
    // Set system state to active
    aicam_result_t result = system_controller_set_state(controller, SYSTEM_STATE_ACTIVE);
    if (result != AICAM_OK) {
        return result;
    }
    
    // Handle different button press types with specific behaviors
    switch (source) {
        case WAKEUP_SOURCE_BUTTON_SUPER_LONG:
            // Super long press (10s) - Factory reset (highest priority)
            LOG_SVC_INFO("Button super long press (10s) - triggering factory reset");
            // Factory reset function will set fast blink LED internally
            device_service_reset_to_factory_defaults();
            // Note: device_service_reset_to_factory_defaults() will restart the system
            break;
            
        case WAKEUP_SOURCE_BUTTON_LONG:
            // Long press (2s) - Enable AP, LED solid on
            LOG_SVC_INFO("Button long press (2s) - enabling AP");
            device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_ON);
            // // Reset AP sleep timer and start AP if not running
            // web_server_ap_sleep_timer_reset();
            // if (communication_is_interface_connected(NETIF_NAME_WIFI_AP) == AICAM_FALSE) {
            //     communication_start_interface(NETIF_NAME_WIFI_AP);
            // }
            break;
            
        case WAKEUP_SOURCE_BUTTON:
        case WAKEUP_SOURCE_PIR:
            // Short press - Take photo, LED slow blink (AP off state)
            LOG_SVC_INFO("Button short press - taking photo");
            // Set LED to slow blink (system running, AP may be off)
        
            device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_OFF);
            
            // Execute capture callback
            if (controller->capture_callback) {
                if (source == WAKEUP_SOURCE_BUTTON) {
                    controller->capture_callback(CAPTURE_TRIGGER_BUTTON, controller->capture_callback_user_data);
                } else if (source == WAKEUP_SOURCE_PIR) {
                    controller->capture_callback(CAPTURE_TRIGGER_PIR, controller->capture_callback_user_data);
                }
            }
            break;
            
        default:
            // Other wakeup sources - default behavior
            // Set LED based on current AP state
            if (communication_is_interface_connected(NETIF_NAME_WIFI_AP)) {
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_ON);
            } else {
                device_service_set_indicator_state(SYSTEM_INDICATOR_RUNNING_AP_OFF);
            }
            // Execute capture callback if registered
            if (controller->capture_callback) {
                capture_trigger_type_t trigger_type = (capture_trigger_type_t)source;
                controller->capture_callback(trigger_type, controller->capture_callback_user_data);
            }
            break;
    }
    
    return AICAM_OK;
}
 
 /* ==================== Work Mode Management Helper Functions ==================== */
 
 /**
  * @brief Configure PIR sensor with current configuration
  * @param controller System controller
  * @return AICAM_OK on success, error code otherwise
  */
 static aicam_result_t configure_pir_sensor(system_controller_t *controller);
static void pir_value_change_callback(uint32_t pir_value);
static aicam_result_t register_pir_runtime_callback(system_controller_t *controller);
static aicam_result_t unregister_pir_runtime_callback(void);
 
 /**
  * @brief Save work mode configuration to persistent storage
  * @param controller System controller handle
  * @return AICAM_OK on success
  */
 static aicam_result_t save_work_mode_config_to_nvs(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }

     /* RTMP/RTSP APIs save video_stream_mode straight to NVS without
      * touching this RAM copy; refresh it from NVS so this full write
      * doesn't clobber those values with boot-time stale ones. */
     (void)json_config_get_video_stream_mode(&controller->work_config.video_stream_mode);

     // Save configuration to json_config_mgr (includes NVS persistence)
     aicam_result_t config_result = json_config_set_work_mode_config(&controller->work_config);
     if (config_result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save work mode config: %d", config_result);
         return config_result;
     }
     
     LOG_SVC_DEBUG("Work mode configuration saved successfully");
     return AICAM_OK;
 }
 
 /* ==================== Work Mode Management Implementation ==================== */
 static aicam_result_t apply_timer_trigger_config(system_controller_t *controller,
                                                  const timer_trigger_config_t *timer_config);
 
 aicam_work_mode_t system_controller_get_work_mode(system_controller_t *controller)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_WORK_MODE_IMAGE; // Default to image mode
     }
     return controller->current_work_mode;
 }
 
 aicam_result_t system_controller_set_work_mode(system_controller_t *controller,
                                               aicam_work_mode_t mode)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (mode >= AICAM_WORK_MODE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (controller->current_work_mode == mode) {
         return AICAM_OK; // No change needed
     }
     
     aicam_work_mode_t old_mode = controller->current_work_mode;
     
     // Update work mode
     controller->current_work_mode = mode;
     controller->work_config.work_mode = mode;
     
     const char *mode_names[] = {"IMAGE", "VIDEO_STREAM"};
     LOG_SVC_INFO("Work mode changed: %s -> %s", 
                  mode_names[old_mode], 
                  mode_names[mode]);
     
     // Save configuration to persistent storage
     aicam_result_t config_result = save_work_mode_config_to_nvs(controller);
     if (config_result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save work mode configuration persistently: %d", config_result);
         // Continue execution even if save fails, as the mode change is already applied
     }
     
     // Notify callback if registered
     if (controller->work_callback) {
         controller->work_callback(old_mode, mode, controller->work_callback_user_data);
     }
     
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_get_work_config(system_controller_t *controller,
                                                 work_mode_config_t *config)
 {
     if (!controller || !controller->is_initialized || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     *config = controller->work_config;
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_set_work_config(system_controller_t *controller,
                                                 const work_mode_config_t *config,
                                                 aicam_bool_t *pir_apply_failed,
                                                 aicam_bool_t skip_pir_apply)
 {
     if (!controller || !controller->is_initialized || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }

     if (pir_apply_failed) {
         *pir_apply_failed = AICAM_FALSE;
     }

     aicam_work_mode_t old_mode = controller->current_work_mode;

     // Update configuration
     memcpy(&controller->work_config, config, sizeof(work_mode_config_t));
     controller->current_work_mode = config->work_mode;

     //log timer trigger configuration
     LOG_SVC_INFO("Timer trigger configuration: %s", config->timer_trigger.enable ? "enabled" : "disabled");
     LOG_SVC_INFO("Timer trigger capture mode: %d", config->timer_trigger.capture_mode);
     LOG_SVC_INFO("Timer trigger interval: %d", config->timer_trigger.interval_sec);
     LOG_SVC_INFO("Timer trigger time nodes: %d", config->timer_trigger.time_node_count);
     for (uint32_t i = 0; i < config->timer_trigger.time_node_count; i++) {
         LOG_SVC_INFO("Timer trigger time node %d: %d", i, config->timer_trigger.time_node[i]);
     }
    for (uint32_t i = 1; i < config->timer_trigger.time_node_count; i++) {
        LOG_SVC_INFO("Timer trigger weekdays %d: %d", i, config->timer_trigger.weekdays[i]);
    }

    // Sync PIR trigger enable state to wakeup source configuration
    aicam_bool_t pir_was_enabled = controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled;
    controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled = config->pir_trigger.enable;
    LOG_SVC_INFO("PIR trigger configuration: %s, device_type: %d (wakeup source enabled: %s)",
                 config->pir_trigger.enable ? "enabled" : "disabled",
                 (int)config->pir_trigger.device_type,
                 controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled ? "yes" : "no");

    /* Persist FIRST, before the (potentially slow / failing) chip write: an
     * absent PIR sensor is a normal state — the parameters must survive no
     * matter what the sensor does, because the sensor may be attached later
     * (the sleep path re-applies the chip config on every sleep). */
    uint32_t dbg_t0 = (uint32_t)rtc_get_uptime_ms();   /* stage timing: locate web-POST watchdog stalls */
    aicam_result_t config_result = save_work_mode_config_to_nvs(controller);
    LOG_SVC_DEBUG("[PIRDBG] nvs save done +%lu ms", (unsigned long)((uint32_t)rtc_get_uptime_ms() - dbg_t0));
    if (config_result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to save work mode configuration persistently: %d", config_result);
        // Continue execution even if save fails, as the configuration change is already applied
    }

    // Configure PIR sensor if PIR trigger is enabled or configuration changed.
    // skip_pir_apply: partial-update callers (timer/remote endpoints) must not
    // re-run the chip-level PIR write - it is a seconds-long bridge retry loop
    // and has nothing to do with the field being changed.
    if (config->pir_trigger.enable && !skip_pir_apply) {
        aicam_result_t pir_result = configure_pir_sensor(controller);
        LOG_SVC_DEBUG("[PIRDBG] cfg pir done +%lu ms (ret %d)", (unsigned long)((uint32_t)rtc_get_uptime_ms() - dbg_t0), (int)pir_result);
        if (pir_result != AICAM_OK) {
            LOG_SVC_WARN("Failed to configure PIR sensor after config update: %d", pir_result);
            /* Config is still saved and retried at sleep/boot, but the caller
             * must be able to surface the chip-level failure (web warning toast).
             * PIR chip mode: do NOT arm the runtime callback on failure — a
             * floating INT line would otherwise spam captures. IO mode never
             * fails here (chip write is skipped). */
            if (pir_apply_failed) {
                *pir_apply_failed = AICAM_TRUE;
            }
            (void)unregister_pir_runtime_callback();
            LOG_SVC_INFO("PIR runtime callback not armed (chip config failed)");
        } else {
            LOG_SVC_INFO("PIR sensor configured after config update");

            // Arm runtime callback only after successful apply (PIR chip write
            // or IO no-op). Re-register even if already enabled for robustness.
            pir_result = register_pir_runtime_callback(controller);
            LOG_SVC_DEBUG("[PIRDBG] cb reg done +%lu ms (ret %d)", (unsigned long)((uint32_t)rtc_get_uptime_ms() - dbg_t0), (int)pir_result);
            if (pir_result != AICAM_OK) {
                LOG_SVC_WARN("Failed to register PIR runtime callback: %d", pir_result);
            } else if (!pir_was_enabled) {
                LOG_SVC_INFO("PIR runtime callback registered");
            } else {
                LOG_SVC_DEBUG("PIR runtime callback re-registered (was already enabled)");
            }
        }
    } else if (!config->pir_trigger.enable) {
        // Unregister runtime callback if PIR trigger is disabled
        // (skip_pir_apply with enable still true must not tear the callback down)
        if (pir_was_enabled) {
            aicam_result_t pir_result = unregister_pir_runtime_callback();
            if (pir_result != AICAM_OK) {
                LOG_SVC_WARN("Failed to unregister PIR runtime callback: %d", pir_result);
            } else {
                LOG_SVC_INFO("PIR runtime callback unregistered");
            }
        }
    }

    // Apply timer trigger configuration whenever work mode changes
    aicam_result_t timer_result = apply_timer_trigger_config(controller, &config->timer_trigger);
    LOG_SVC_DEBUG("[PIRDBG] timer apply done +%lu ms (ret %d)", (unsigned long)((uint32_t)rtc_get_uptime_ms() - dbg_t0), (int)timer_result);
     if (timer_result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to apply timer trigger configuration: %d", timer_result);
     }

     // If work mode changed, trigger callback
     if (old_mode != config->work_mode && controller->work_callback) {
         controller->work_callback(old_mode, config->work_mode, controller->work_callback_user_data);
     }

     LOG_SVC_DEBUG("Work mode configuration updated");
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_register_work_callback(system_controller_t *controller,
                                                        work_mode_change_callback_t callback,
                                                        void *user_data)
 {
     if (!controller || !controller->is_initialized) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     controller->work_callback = callback;
     controller->work_callback_user_data = user_data;
     
     return AICAM_OK;
 }
 
 /* ==================== Timer Trigger Implementation ==================== */

/**
 * @brief Map weekdays to bits
 * @param weekdays Weekdays
 * @return Bits
 */
 static int map_weekdays_to_bits(uint8_t weekdays)
 {
     if (weekdays == 0) {
         return WEEKDAYS_ALL;
     }
     return (1 << (weekdays - 1));
 }
 
 /**
  * @brief Timer trigger callback function for RTC scheduled tasks
  * @param user_data Pointer to system controller
  */
/* Dedup-guarded chain capture + node timestamp helper (defined after the
 * lattice helpers below). */
static void guarded_chain_capture(system_controller_t *controller, uint64_t node_ts);
static uint64_t node_abs_ts(uint32_t node_sod);

 static void timer_trigger_callback(void *user_data)
 {
     system_controller_t *controller = (system_controller_t *)user_data;
     if (!controller || !controller->is_initialized) {
         LOG_SVC_ERROR("Invalid controller in timer trigger callback");
         return;
     }

     controller->timer_task_count++;
     LOG_SVC_INFO("Timer trigger activated (count: %lu)", controller->timer_task_count);

     /* Same dedup as the interval chain: find the configured time_node this
      * job fired for (nearest by circular distance, must be within the wake
      * tolerance of now) and skip the capture if the early-wake path already
      * took that node. */
     const timer_trigger_config_t *tc = &controller->work_config.timer_trigger;
     RTC_TIME_S now_rtc = rtc_get_time();
     uint32_t now_sec = now_rtc.hour * 3600 + now_rtc.minute * 60 + now_rtc.second;
     uint64_t node_ts = 0;
     uint32_t best_dist = WAKE_TOLERANCE_SEC + 1u;
     uint32_t best_sod = 0;
     for (uint32_t i = 0; i < tc->time_node_count && i < 10; i++) {
         uint32_t d1 = (now_sec + 86400u - tc->time_node[i]) % 86400u;
         uint32_t d = (d1 < 86400u - d1) ? d1 : (86400u - d1);
         if (d < best_dist) {
             best_dist = d;
             best_sod = tc->time_node[i];
         }
     }
     if (best_dist <= WAKE_TOLERANCE_SEC) {
         node_ts = node_abs_ts(best_sod);
     }

     guarded_chain_capture(controller, node_ts);

     // Update activity time to prevent power mode timeout during capture
     system_controller_update_activity(controller);
 }

// Register RTC trigger without locking (for use within scheduler callbacks that already hold the lock)
static aicam_result_t register_rtc_trigger_locked(system_controller_t *controller,
                                                   wakeup_type_t type,
                                                   const char *name,
                                                   uint64_t trigger_sec,
                                                   int16_t day_offset,
                                                   uint8_t weekdays,
                                                   repeat_type_t repeat,
                                                   timer_trigger_callback_t callback,
                                                   void *user_data)
{
    if (!controller || !controller->is_initialized || !name || !callback) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    rtc_wakeup_t wakeup = {0};
    strncpy(wakeup.name, name, sizeof(wakeup.name) - 1);
    wakeup.type = type;
    wakeup.repeat = repeat;
    wakeup.trigger_sec = trigger_sec;
    wakeup.day_offset = day_offset;
    wakeup.weekdays = weekdays;
    wakeup.callback = (void(*)(void*))callback;
    wakeup.arg = user_data;

    int result = rtc_register_wakeup_ex_locked(&wakeup);
    if (result != 0) {
        LOG_SVC_ERROR("Failed to register RTC trigger (locked): %d", result);
        return AICAM_ERROR;
    }
    return AICAM_OK;
}

/**
 * @brief Calculate next trigger for scheduled_interval mode
 * Daily window [start_time, end_time): end==0 -> full day (legacy configs),
 * end>start -> same-day window, end<start -> window wraps past midnight
 * (e.g. start=20:00 end=06:00). Inside the window the points are
 * start + k*interval; the lattice restarts at start_time every day, so after
 * the day's last point the next trigger is (possibly tomorrow's) start_time.
 * @param end_time_sec  seconds-since-midnight window end (== start = full day;
 *                      otherwise the window is CLOSED — a node landing exactly
 *                      on end_time fires; 00:00 with start > 00:00 ends at
 *                      midnight)
 * @return Seconds-since-midnight of next trigger
 */
static uint32_t calculate_next_scheduled_interval_trigger(
    uint32_t start_time_sec, uint32_t end_time_sec, uint32_t interval_sec, uint32_t now_sec)
{
    if (interval_sec == 0) return start_time_sec;

    /* Inclusive window length: windows are CLOSED (a grid node landing
     * exactly on end_time fires — raw span + 1 so the strict `<` below
     * includes the end second). end == start is NORMAL MODE'S internal
     * full-day representation (scheduled mode's web API rejects equal
     * start/end) and stays half-open at 86400 so adjacent days tile
     * without a shared boundary node. A smaller end — including 00:00 —
     * wraps past midnight. */
    uint32_t window = 86400;
    if (end_time_sec != start_time_sec) {
        window = (end_time_sec > start_time_sec)
               ? (end_time_sec - start_time_sec + 1)
               : (end_time_sec + 86400 - start_time_sec + 1);
    }

    // Position within the day relative to window start
    uint32_t cycle_now = (now_sec - start_time_sec + 86400) % 86400;
    // Next interval boundary within the window
    uint32_t cycle_next = (cycle_now / interval_sec + 1) * interval_sec;

    if (cycle_next >= window) {
        // Window exhausted: next trigger is the next window start. Returning
        // start_time_sec means "today's start" — callers detect the wrap via
        // "returned value <= now_sec" and move it to tomorrow.
        return start_time_sec;
    }
    return (start_time_sec + cycle_next) % 86400;
}

/**
 * @brief Resolve the daily lattice window for INTERVAL mode, shared by both
 *        interval modes. Scheduled: [start_time, end_time) (end == start =
 *        full day, may wrap past midnight). Normal: the anchor_time
 *        seconds-of-day grid start with a full-day window (anchor 11:00 /
 *        5h interval -> 11:00 16:00 21:00 02:00 07:00, restarting at 11:00
 *        every day).
 */
static void interval_capture_window(const timer_trigger_config_t *tc,
                                    uint32_t *start_sec, uint32_t *end_sec)
{
    /* Both interval modes share one lattice; floor to whole minutes so
     * nodes land on :00 (HH:MM UI / web parse; clears legacy stamp-seconds).
     * Normal-mode midnight is stored as 86400 (0 remains "unstamped"). */
    if (tc->interval_mode == AICAM_TIMER_INTERVAL_MODE_SCHEDULED) {
        *start_sec = tc->start_time - (tc->start_time % 60u);
        *end_sec = tc->end_time - (tc->end_time % 60u);
    } else {
        uint32_t a = tc->anchor_time % 86400u;
        *start_sec = a - (a % 60u);
        *end_sec = *start_sec;
    }
}

/* Midnight-anchored absolute timestamp for a seconds-of-day node — the same
 * construction wake_scheduler's collectors use (now_ts - local sec-of-day),
 * so the result compares equal against the NVS handled markers. 0 = RTC
 * invalid. */
static uint64_t node_abs_ts(uint32_t node_sod)
{
    RTC_TIME_S r = rtc_get_time();
    uint64_t now_ts = rtc_get_timeStamp();
    uint32_t sod = r.hour * 3600 + r.minute * 60 + r.second;
    if (now_ts <= sod) return 0;
    uint64_t t = (now_ts - sod) + node_sod;
    /* Snap to the instance of this daily node_sod NEAREST to now: callers
     * only ask for nodes within ±WAKE_TOLERANCE_SEC of the clock, but a
     * node_sod straddling midnight built on the current day's midnight
     * lands on the wrong side — a 00:00 node claimed from 23:59:xx gets
     * TODAY 00:00 (24h early), a 23:5x node from 00:00:xx gets 24h late.
     * A constructed time more than 12h away from now is the adjacent
     * day's instance; shift it so the dedup marker compares against the
     * node the trigger really fired for (healed_handled_at would
     * otherwise read a legitimate forward marker as poison and clear it). */
    if (t + 43200u < now_ts) {
        t += 86400u;
    } else if (now_ts + 43200u < t && t >= 86400u) {
        t -= 86400u;
    }
    return t;
}

/**
 * @brief Dedup-guarded capture for the RTC job-chain callbacks.
 *
 * The U0-wake path (process_u0_wakeup_flag) captures nodes that fall inside
 * the ±WAKE_TOLERANCE_SEC window — i.e. up to 60 s EARLY — and marks the
 * node's due time handled (NVS-persisted before its drain). The job chain
 * registered at boot is NOT marker-aware, so if the device stays awake past
 * the exact node time (slow capture pipeline, long drain, delayed sleep),
 * the chain job fires again and the SAME node gets a second photo. Guard
 * both directions: skip when the node is already marked, and mark after the
 * chain takes it so a wake landing in the node's window doesn't re-judge it
 * due. node_ts == 0 (RTC invalid / now not within tolerance of a node)
 * degrades to the old unconditional fire.
 */
static void guarded_chain_capture(system_controller_t *controller,
                                  uint64_t node_ts)
{
    if (node_ts != 0 && wake_scheduler_is_handled(WAKE_DUTY_CAPTURE, node_ts)) {
        LOG_SVC_INFO("Capture node %lu already handled (early-wake capture) - skip duplicate",
                     (unsigned long)node_ts);
        return;
    }
    if (controller->capture_callback) {
        controller->capture_callback(CAPTURE_TRIGGER_RTC,
                                     controller->capture_callback_user_data);
    } else {
        LOG_SVC_ERROR("No capture callback registered");
    }
    if (node_ts != 0) {
        wake_scheduler_mark_handled(WAKE_DUTY_CAPTURE, node_ts);
        wake_scheduler_flush_state();
    }
}

/**
 * @brief Scheduled interval timer callback - fires capture, then re-registers next
 * @note Called from within scheduler_handle_event which holds the scheduler lock,
 *       so we must use _locked variants and skip unregister (REPEAT_ONCE auto-deletes).
 */
static void scheduled_interval_timer_callback(void *user_data)
{
    system_controller_t *controller = (system_controller_t *)user_data;
    if (!controller || !controller->is_initialized) return;

    controller->timer_task_count++;
    LOG_SVC_INFO("Scheduled interval timer triggered (count: %lu)", controller->timer_task_count);

    const timer_trigger_config_t *tc = &controller->work_config.timer_trigger;
    RTC_TIME_S now_rtc = rtc_get_time();
    uint32_t now_sec = now_rtc.hour * 3600 + now_rtc.minute * 60 + now_rtc.second;

    /* Which lattice node did this job fire for? Align now onto the daily
     * grid, rounding to the NEAREST node (a trigger firing a few seconds
     * early/late still maps to its own node, never to a neighbour); only
     * claim a node when now is within the wake tolerance of it. */
    uint64_t node_ts = 0;
    if (tc->interval_sec > 0) {
        uint32_t start_sec, end_sec;
        interval_capture_window(tc, &start_sec, &end_sec);
        uint32_t cyc = (now_sec + 86400u - start_sec) % 86400u;
        uint32_t off = cyc % tc->interval_sec;
        uint32_t back = off;                    /* distance to the floor node */
        uint32_t fwd = tc->interval_sec - off;  /* distance to the next node  */
        /* Normally the job runs at/just after its node (back small). A clock
         * step-back / re-anchor edge can run it just BEFORE the node (fwd
         * small) — claiming the floor node there would name the PREVIOUS
         * node, whose marker usually already exists, and the dedup guard
         * would skip the imminent capture. Claim whichever node is nearest. */
        if (back <= WAKE_TOLERANCE_SEC && back <= fwd) {
            node_ts = node_abs_ts((start_sec + cyc - back + 86400u) % 86400u);
        } else if (fwd <= WAKE_TOLERANCE_SEC) {
            node_ts = node_abs_ts((start_sec + cyc + fwd) % 86400u);
        }
    }

    // Perform capture (dedup-guarded against the early-wake capture path)
    guarded_chain_capture(controller, node_ts);

    // Calculate and register next trigger
    uint32_t start_sec, end_sec;
    interval_capture_window(tc, &start_sec, &end_sec);
    uint32_t next = calculate_next_scheduled_interval_trigger(
        start_sec, end_sec, tc->interval_sec, now_sec);

    // REPEAT_ONCE job is already auto-deleted by process_wakeup_jobs - no unregister needed.
    // Use unique name for the new job to avoid collisions.
    snprintf(controller->timer_task_name, sizeof(controller->timer_task_name),
             "tiv_%lu", (unsigned long)rtc_get_timeStamp() % 100000);

    // Determine if next trigger is tomorrow (next <= now_sec means it wrapped past midnight)
    uint8_t day_offset = (next <= now_sec) ? 1 : 0;

    register_rtc_trigger_locked(controller,
        WAKEUP_TYPE_ABSOLUTE, controller->timer_task_name,
        next, day_offset, 0x7F, REPEAT_ONCE,
        scheduled_interval_timer_callback, controller);
    LOG_SVC_INFO("Scheduled interval: next trigger at %lu sec (day_offset=%u)", next, day_offset);

    system_controller_update_activity(controller);
}

 /**
  * @brief Apply timer trigger configuration
  * @param controller System controller handle
  * @param timer_config Timer trigger configuration
  * @return AICAM_OK on success
  */
/* Step-generation snapshot taken when the timer jobs were last (re)registered
 * — consumed by check_rtc_step_reanchor_timer(). Boot-time U0 sync bumps the
 * counter BEFORE registration, so a poll-side zero baseline would fire one
 * spurious re-anchor every boot; anchoring here makes "changed since the jobs
 * were registered" the exact condition. */
static uint32_t s_timer_reg_step_gen = 0;

 static aicam_result_t apply_timer_trigger_config(system_controller_t *controller,
                                                 const timer_trigger_config_t *timer_config)
 {
     if (!controller || !controller->is_initialized || !timer_config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Stop existing timer trigger if active
     if (controller->timer_trigger_active && strlen(controller->timer_task_name) > 0) {
         rtc_unregister_task_by_name(controller->timer_task_name);
         controller->timer_trigger_active = AICAM_FALSE;
         LOG_SVC_INFO("Stopped existing timer trigger: %s", controller->timer_task_name);
     }
     
     // If timer trigger is disabled, just return
     if (!timer_config->enable) {
         LOG_SVC_INFO("Timer trigger is disabled");
         return AICAM_OK;
     }
     
     // Generate unique task name
     snprintf(controller->timer_task_name, sizeof(controller->timer_task_name),
              "timer_capture_%lu", (unsigned long)rtc_get_timeStamp() % 10000);
     
     aicam_result_t result = AICAM_OK;
     
     switch (timer_config->capture_mode) {
         case AICAM_TIMER_CAPTURE_MODE_INTERVAL:
             if (timer_config->interval_sec == 0 || timer_config->interval_sec >= 86400) {
                 /* Both interval modes are daily lattices — the interval must
                  * be a strict sub-day step (1..86399 s) or the grid never
                  * advances inside the window. */
                 LOG_SVC_ERROR("Invalid capture interval %lu s (must be 1..86399)",
                               (unsigned long)timer_config->interval_sec);
                 return AICAM_ERROR_INVALID_PARAM;
             }
             if (timer_config->interval_mode != AICAM_TIMER_INTERVAL_MODE_SCHEDULED &&
                 timer_config->anchor_time == 0 && rtc_get_timeStamp() > 0) {
                 /* First enable and no web anchor supplied: stamp "now" as the
                  * daily grid anchor (seconds-of-day — no date component; the
                  * lattice restarts at this time every day). Floor to the
                  * minute (UI is HH:MM) so nodes land on :00, not the stamp
                  * second. Never stamp while the RTC is invalid — a garbage
                  * anchor would poison the grid; the fallback in
                  * wake_scheduler keeps now+interval until a later apply/save
                  * stamps a real one. */
                 RTC_TIME_S stamp = rtc_get_time();
                 /* 0 means "unstamped"; encode midnight as 86400 so an
                  * auto-stamp (or web "00:00") is not re-stamped next apply. */
                 uint32_t sod = stamp.hour * 3600u + stamp.minute * 60u;
                 controller->work_config.timer_trigger.anchor_time =
                     (sod == 0u) ? 86400u : sod;
                 /* save (not raw json_config_set) — it refreshes
                  * video_stream_mode from NVS first, because the RTMP/RTSP
                  * keys are written straight to NVS elsewhere and a full
                  * write-back from this RAM copy would revert them. */
                 (void)save_work_mode_config_to_nvs(controller);
                 LOG_SVC_INFO("Interval grid anchor stamped: %lu sec-of-day",
                              (unsigned long)controller->work_config.timer_trigger.anchor_time);
             }
             /* Both interval modes share ONE job chain: a REPEAT_ONCE
              * ABSOLUTE job per lattice point that re-registers itself on the
              * next point (scheduled_interval_timer_callback). The grid is
              * config-owned (anchor_time / start_time), so flush/PIR/other
              * wakes and reboots can never re-base it to "wake + interval". */
             {
                 RTC_TIME_S now_rtc = rtc_get_time();
                 uint32_t now_sec = now_rtc.hour * 3600 + now_rtc.minute * 60 + now_rtc.second;
                 uint32_t start_sec, end_sec;
                 interval_capture_window(&controller->work_config.timer_trigger,
                                         &start_sec, &end_sec);
                 uint32_t next = calculate_next_scheduled_interval_trigger(
                     start_sec, end_sec, timer_config->interval_sec, now_sec);

                 uint8_t day_offset = (next <= now_sec) ? 1 : 0;
                 result = system_controller_register_rtc_trigger(controller,
                     WAKEUP_TYPE_ABSOLUTE, controller->timer_task_name,
                     next, day_offset, 0x7F, REPEAT_ONCE,
                     scheduled_interval_timer_callback, controller);
                 LOG_SVC_INFO("Interval lattice: first trigger at %lu sec (day_offset=%u)",
                              next, day_offset);
             }
             break;
             
         case AICAM_TIMER_CAPTURE_MODE_ABSOLUTE:
             // One-time mode: capture once at specified time
             if (timer_config->time_node_count > 0) {
                 //should effective to every time node in the array
                 for (int i = 0; i < timer_config->time_node_count; i++) {
                     uint64_t trigger_time = timer_config->time_node[i];
                     result = system_controller_register_rtc_trigger(controller,
                                                                WAKEUP_TYPE_ABSOLUTE,
                                                                controller->timer_task_name,
                                                                trigger_time,
                                                                0,  // day_offset
                                                                map_weekdays_to_bits(timer_config->weekdays[i]),
                                                                timer_config->weekdays[i] == 0 ? REPEAT_DAILY : REPEAT_WEEKLY,
                                                                timer_trigger_callback,
                                                                controller);
                     if (result != AICAM_OK) {
                         LOG_SVC_ERROR("Failed to register RTC capture trigger: %d", result);
                         return result;
                     }
                 }
             } else {
                 LOG_SVC_ERROR("Timer trigger once mode requires at least one time node");
                 result = AICAM_ERROR_INVALID_PARAM;
             }
             break;
             
         default:
             LOG_SVC_ERROR("Unsupported timer capture mode: %d", timer_config->capture_mode);
             result = AICAM_ERROR_NOT_SUPPORTED;
             break;
     }
     
     if (result == AICAM_OK) {
         controller->timer_trigger_active = AICAM_TRUE;
         controller->timer_task_count = 0;
         /* Jobs now live on the current clock scale — re-baseline the step
          * detector. A step landing inside this same call is swallowed, but
          * its own rtc_trigger_scheduler_check already re-armed the alarms. */
         s_timer_reg_step_gen = rtc_step_generation();
     }
     
     return result;
 }
 
/* ==================== Capture Trigger Management Implementation ==================== */



/**
 * @brief Async wakeup task - handles image capture and upload based on work mode
 * @param controller System controller pointer
 */
 static void wakeup_task_async(system_controller_t *controller, aicam_capture_trigger_t trigger_type)
 {
     LOG_SVC_INFO("=== Wakeup Task Started ===");

     if (ota_is_upload_in_progress()) {
         LOG_SVC_WARN("Wakeup task skipped: OTA upgrade in progress");
         return;
     }

     LOG_SVC_INFO("Current work mode: %d", controller->current_work_mode);


     // Check current work mode
     if (controller->current_work_mode == AICAM_WORK_MODE_IMAGE)
     {
        LOG_SVC_INFO("Image mode detected - starting capture and upload to MQTT");
        
        system_capture_request_t req = {
            .enable_ai = AICAM_TRUE,
            .chunk_size = 0,
            .store_to_sd = AICAM_TRUE,
            .trigger_type = trigger_type
        };
        aicam_result_t ret = system_service_capture_request(&req, NULL);
        
        if (ret == AICAM_OK) {
            LOG_SVC_INFO("Image capture and upload completed successfully");
        } else {
            LOG_SVC_ERROR("Image capture and upload failed: %d", ret);
        }
     }
     else if (controller->current_work_mode == AICAM_WORK_MODE_VIDEO_STREAM)
     {
         LOG_SVC_INFO("Video stream mode detected - no action (future: stream to remote)");
         // TODO: Future implementation for video streaming
         // This would involve:
         // 1. Starting video stream
         // 2. Establishing remote connection (RTSP/etc)
         // 3. Streaming video frames
         LOG_SVC_WARN("Video streaming not yet implemented");
     }
     else
     {
         LOG_SVC_WARN("Unknown work mode: %d", controller->current_work_mode);
     }

     LOG_SVC_INFO("=== Wakeup Task Completed ===");

     // Update activity timestamp
     system_controller_update_activity(controller);
 }

/**
 * @brief Default capture callback function framework
 * @details This is a simple framework demonstrating how to handle capture triggers
 *          Users can register their own callback or extend this implementation
 * @param trigger_type Type of trigger that initiated the capture
 * @param user_data User data passed during callback registration
 */
static void default_capture_callback(capture_trigger_type_t trigger_type, void *user_data)
{
    (void)user_data; // Unused in default implementation

    system_controller_t *controller = (system_controller_t *)user_data;
    if(!controller) {
        LOG_SVC_ERROR("Controller is NULL");
        return;
    }
    
    const char *trigger_names[] = {
        "IO",
        "RTC_WAKEUP",
        "PIR",
        "BUTTON",
        "REMOTE",
        "WUFI",
        "RTC"
    };
    
    LOG_SVC_INFO("=== Capture Trigger Activated ===");
    LOG_SVC_INFO("Trigger Type: %s (%d)", 
                 (trigger_type < sizeof(trigger_names)/sizeof(trigger_names[0])) ? trigger_names[trigger_type] : "UNKNOWN",
                 trigger_type);
    
    // Handle different trigger types
    switch (trigger_type) {
        case CAPTURE_TRIGGER_IO:
            LOG_SVC_INFO("IO trigger detected - starting capture sequence");
            // TODO: Implement IO trigger capture logic
            // Example: trigger_image_capture(CAPTURE_MODE_IO);
            break;
            
        case CAPTURE_TRIGGER_RTC_WAKEUP:
            LOG_SVC_INFO("RTC wakeup trigger detected - scheduled capture");
            wakeup_task_async(controller, AICAM_CAPTURE_TRIGGER_RTC);
            LOG_SVC_INFO("RTC wakeup trigger detected - scheduled capture completed");
            system_service_task_completed();
            break;
        
        case CAPTURE_TRIGGER_RTC:
            LOG_SVC_INFO("RTC timer trigger detected - scheduled capture");
            wakeup_task_async(controller, AICAM_CAPTURE_TRIGGER_RTC);
            LOG_SVC_INFO("RTC timer trigger detected - scheduled capture completed");
            break;
            
        case CAPTURE_TRIGGER_PIR:
            // PIR wakeup from sleep: trigger capture and mark task completed (will enter sleep after)
            LOG_SVC_INFO("PIR wakeup detected - triggering capture (will enter sleep after completion)");
            wakeup_task_async(controller, AICAM_CAPTURE_TRIGGER_PIR);
            LOG_SVC_INFO("PIR wakeup trigger capture completed");
            system_service_task_completed();
            break;
            
        case CAPTURE_TRIGGER_BUTTON:
            LOG_SVC_INFO("Button pressed - manual capture");
            wakeup_task_async(controller, AICAM_CAPTURE_TRIGGER_BUTTON);
            system_service_task_completed();
            // TODO: Implement button trigger capture logic
            // Example: trigger_manual_capture();
            break;
            
        case CAPTURE_TRIGGER_REMOTE:
            LOG_SVC_INFO("Remote trigger detected - network capture");
            // TODO: Implement remote trigger capture logic
            // Example: trigger_remote_capture();
            break;

        case CAPTURE_TRIGGER_WUFI:
            LOG_SVC_INFO("WUFI trigger detected - WUFI capture");
            // TODO: Implement WUFI trigger capture logic
            // Example: trigger_wufi_capture();
            break;
        default:
            LOG_SVC_WARN("Unknown trigger type: %d", trigger_type);
            break;
    }
    
    LOG_SVC_INFO("=== Capture Sequence Initiated ===");
    
    // Mark task as completed for sleep management
    // Note: In real implementation, this should be called after capture actually completes
 
}

/**
 * @brief Register capture callback function
 * @param callback Capture callback function (NULL to use default)
 * @param user_data User data to pass to callback
 * @return AICAM_OK on success, error code otherwise
 */
aicam_result_t system_service_register_capture_callback(capture_trigger_callback_t callback, void *user_data)
{
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    // Use default callback if NULL provided
    controller->capture_callback = (callback != NULL) ? callback : default_capture_callback;
    controller->capture_callback_user_data = user_data;
    
    LOG_SVC_INFO("Capture callback registered: %s", 
                 (callback != NULL) ? "custom" : "default");
    
    return AICAM_OK;
}

/**
 * @brief Unregister capture callback function
 * @return AICAM_OK on success, error code otherwise
 */
aicam_result_t system_service_unregister_capture_callback(void)
{
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    controller->capture_callback = NULL;
    controller->capture_callback_user_data = NULL;
    
    LOG_SVC_INFO("Capture callback unregistered");
    return AICAM_OK;
}

/**
 * @brief Trigger capture manually
 * @param trigger_type Trigger type for this capture
 * @return AICAM_OK on success, error code otherwise
 */
aicam_result_t system_service_trigger_capture(capture_trigger_type_t trigger_type)
{
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    if (!controller->capture_callback) {
        LOG_SVC_WARN("No capture callback registered, using default");
        controller->capture_callback = default_capture_callback;
    }
    
    LOG_SVC_INFO("Manually triggering capture: type=%d", trigger_type);
    controller->capture_callback(trigger_type, controller->capture_callback_user_data);

    return AICAM_OK;
}

aicam_result_t system_controller_get_next_capture_at(
    system_controller_t *controller, uint64_t *next_capture_at)
{
    if (!controller || !next_capture_at) return AICAM_ERROR_INVALID_PARAM;
    *next_capture_at = 0;

    if (!controller->timer_trigger_active) return AICAM_OK;

    /* Single source of truth: the same mode-aware grid math the due lookup
     * uses (config-anchored interval lattice, SCHEDULED daily window,
     * ABSOLUTE nodes). The previous local copy drifted from the actual
     * schedule — e.g. normal interval reported now+interval while the real
     * job fires on the anchor grid anchor + k*interval. */
    *next_capture_at = wake_scheduler_next_capture(rtc_get_timeStamp());
    return AICAM_OK;
}

aicam_result_t system_controller_register_io_trigger(system_controller_t *controller,
                                                     int io_pin,
                                                     int trigger_mode,
                                                     capture_trigger_callback_t callback,
                                                     void *user_data)
 {
     if (!controller || !controller->is_initialized || !callback) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Store callback for IO triggers
     controller->capture_callback = callback;
     controller->capture_callback_user_data = user_data;
     
 
     // Here you would typically configure the actual IO hardware
     // This is a simplified implementation
     LOG_SVC_INFO("IO trigger registered: pin=%d, mode=%d", io_pin, trigger_mode);
     
     return AICAM_OK;
 }

 aicam_result_t system_controller_register_rtc_trigger(system_controller_t *controller,
                                                      wakeup_type_t type,
                                                      const char *name,
                                                      uint64_t trigger_sec,
                                                      int16_t day_offset,
                                                      uint8_t weekdays,
                                                      repeat_type_t repeat,
                                                      timer_trigger_callback_t callback,
                                                      void *user_data)
 {
     if (!controller || !controller->is_initialized || !name || !callback) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Store callback for RTC triggers
     // controller->capture_callback = NULL;
     // controller->capture_callback_user_data = NULL;
     
     // Create rtc_wakeup_t structure for scheduled capture
     rtc_wakeup_t wakeup = {0};
     strncpy(wakeup.name, name, sizeof(wakeup.name) - 1);
     wakeup.type = type;
     wakeup.repeat = repeat;
     wakeup.trigger_sec = trigger_sec;
     wakeup.day_offset = day_offset;
     wakeup.weekdays = weekdays;
     wakeup.callback = (void(*)(void*))callback;
     wakeup.arg = user_data;
     
     // Register with drtc for scheduled capture
     int result = rtc_register_wakeup_ex(&wakeup);
     if (result != 0) {
         LOG_SVC_ERROR("Failed to register RTC capture trigger: %d", result);
         return AICAM_ERROR;
     }
     
     LOG_SVC_INFO("RTC capture trigger registered: %s", name);
     return AICAM_OK;
 }
 
 aicam_result_t system_controller_unregister_trigger(system_controller_t *controller,
                                                    const char *name)
 {
     if (!controller || !controller->is_initialized || !name) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Unregister from drtc
     int result = rtc_unregister_task_by_name(name);
     if (result != 0) {
         LOG_SVC_ERROR("Failed to unregister capture trigger: %d", result);
         return AICAM_ERROR;
     }
     
     LOG_SVC_INFO("Capture trigger unregistered: %s", name);
     return AICAM_OK;
 }
 
 /* ==================== Simplified System Service Integration ==================== */
 
 
 /* ==================== U0 Module Integration ==================== */
 
 /**
  * @brief Process wakeup flag from U0 module
  * @param wakeup_flag Wakeup flag from U0 module
  * @return AICAM_OK on success
  */
 static aicam_result_t process_u0_wakeup_flag(uint32_t wakeup_flag)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!(wakeup_flag & PWR_WAKEUP_FLAG_VALID)) {
         LOG_SVC_INFO("No valid wakeup flag, cold boot or power-on reset");
         return AICAM_OK;
     }
     
     LOG_SVC_INFO("Wakeup flag: 0x%08X", wakeup_flag);
     g_system_service_ctx.last_wakeup_flag = wakeup_flag;
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     // Check wakeup source and handle accordingly

     /* RTC wake (timing or alarm): use wake_scheduler to determine whether
      * a capture, an upload-flush, or both are due now. Pure flush wakes
      * don't trigger a capture - they just drain pending uploads and sleep. */
     if (wakeup_flag & (PWR_WAKEUP_FLAG_RTC_TIMING |
                        PWR_WAKEUP_FLAG_RTC_ALARM_A |
                        PWR_WAKEUP_FLAG_RTC_ALARM_B)) {
         LOG_SVC_INFO("Woken by RTC");

         if (wakeup_flag & PWR_WAKEUP_FLAG_RTC_ALARM_A) {
             rtc_trigger_scheduler_check(1);
         }
         if (wakeup_flag & PWR_WAKEUP_FLAG_RTC_ALARM_B) {
             rtc_trigger_scheduler_check(2);
         }

         uint64_t now_unix = rtc_get_timeStamp();
         wake_event_t evs[WAKE_DUTY_MAX];
         int n = wake_scheduler_due_events(
             now_unix,
             now_unix > WAKE_TOLERANCE_SEC ? now_unix - WAKE_TOLERANCE_SEC : 0,
             now_unix + WAKE_TOLERANCE_SEC,
             evs, WAKE_DUTY_MAX);

         aicam_bool_t need_capture = AICAM_FALSE;
         aicam_bool_t need_flush   = AICAM_FALSE;
         for (int i = 0; i < n; i++) {
             if (evs[i].duty == WAKE_DUTY_CAPTURE)      need_capture = AICAM_TRUE;
             if (evs[i].duty == WAKE_DUTY_UPLOAD_FLUSH) need_flush   = AICAM_TRUE;
             wake_scheduler_mark_handled(evs[i].duty, evs[i].due_unix_sec);
         }
         /* Verdict line for field diagnosis: a pure flush wake must show
          * capture=0 - a 1 there means an unsolicited image was taken. */
         LOG_SVC_INFO("RTC wake verdict: events=%d capture=%d flush=%d flags=0x%lX",
                      n, (int)need_capture, (int)need_flush,
                      (unsigned long)wakeup_flag);
        /* Single NVS write for the whole cycle, before the (potentially
         * 30s+) drain below so the marks survive a power cut mid-drain. */
        wake_scheduler_flush_state();

         if (need_flush) {
             (void)upload_coordinator_kick();
         }
         /* Capture ONLY when the schedule grid actually has a node in the
          * window. The old "|| n == 0" fallback captured on any RTC wake
          * that judged nothing due — which is exactly the SCHEDULED mode's
          * closed-window period (the U0 timer keeps firing every interval
          * outside [start, end)) and the grid gaps of normal mode, so
          * end_time was effectively ignored and off-grid photos appeared.
          * A truly due node is always judged here (config-driven, not
          * job-driven), so no capture path is lost by dropping it. */
         if (need_capture) {
             handle_wakeup_event(controller, WAKEUP_SOURCE_RTC);
             /* When capture + flush coincide (e.g. 3-min interval landing on the
              * upload node), the kick above is async and would be abandoned when
              * the device sleeps after the capture. Drain synchronously so the
              * flush completes before sleep. Timeout scales with the backlog so
              * a large backlog isn't cut short (the flush self-limits to the same
              * budget internally). No task_completed here: the capture
              * completion path reports it itself. */
             if (need_flush) {
                 uint32_t fb = upload_coordinator_get_flush_budget_ms();
                 (void)upload_coordinator_drain(fb > 30000 ? fb + 2000 : 30000);
             }
         } else {
             /* Pure flush (or nothing due — e.g. timer wake inside a closed
              * SCHEDULED window): drain any pending uploads and go back to
              * sleep; no capture. */
             uint32_t fb = upload_coordinator_get_flush_budget_ms();
             (void)upload_coordinator_drain(fb > 30000 ? fb + 2000 : 30000);
             system_service_task_completed();
         }
     }
    else if (wakeup_flag & PWR_WAKEUP_FLAG_WUFI) {
        LOG_SVC_INFO("Woken by WUFI");
        handle_wakeup_event(controller, WAKEUP_SOURCE_WUFI);
    }
    else if (wakeup_flag & PWR_WAKEUP_FLAG_KEY_MAX_PRESS) {
        // Super long press (10s) - Factory reset (highest priority)
        LOG_SVC_INFO("Woken by super long press (10s) - triggering factory reset");
        handle_wakeup_event(controller, WAKEUP_SOURCE_BUTTON_SUPER_LONG);
    }
    else if (wakeup_flag & PWR_WAKEUP_FLAG_KEY_LONG_PRESS) {
        // Long press (2s) - Enable AP
        LOG_SVC_INFO("Woken by long press (2s) - enabling AP");
        handle_wakeup_event(controller, WAKEUP_SOURCE_BUTTON_LONG);
    }
    else if (wakeup_flag & PWR_WAKEUP_FLAG_CONFIG_KEY) {
        // Short press - Take photo
        LOG_SVC_INFO("Woken by short press - taking photo");
        handle_wakeup_event(controller, WAKEUP_SOURCE_BUTTON);
    }
    else if (wakeup_flag & (PWR_WAKEUP_FLAG_PIR_HIGH | PWR_WAKEUP_FLAG_PIR_LOW | 
                       PWR_WAKEUP_FLAG_PIR_RISING | PWR_WAKEUP_FLAG_PIR_FALLING)) {
        // PIR sensor wakeup detected
        uint32_t pir_value = u0_module_get_pir_value_ex();
        
        // Log detailed PIR wakeup information
        if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_RISING) {
            LOG_SVC_INFO("Woken by PIR sensor: rising edge (motion detected), PIR value: %u", pir_value);
        } else if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_FALLING) {
            LOG_SVC_INFO("Woken by PIR sensor: falling edge (motion ended), PIR value: %u", pir_value);
        } else if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_HIGH) {
            LOG_SVC_INFO("Woken by PIR sensor: high level, PIR value: %u", pir_value);
        } else if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_LOW) {
            LOG_SVC_INFO("Woken by PIR sensor: low level, PIR value: %u", pir_value);
        }
        
        handle_wakeup_event(controller, WAKEUP_SOURCE_PIR);
    }
    else if (wakeup_flag & (PWR_WAKEUP_FLAG_SI91X | PWR_WAKEUP_FLAG_NET)) {
        LOG_SVC_INFO("Woken by network");
        handle_wakeup_event(controller, WAKEUP_SOURCE_REMOTE);
    }
     
    return AICAM_OK;
}

/**
 * @brief PIR value change callback for runtime trigger
 * @param pir_value PIR sensor value (0 or 1)
 * @details This callback is called when PIR sensor value changes during runtime.
 *          It triggers capture if PIR trigger is enabled and configured.
 *          Note: Runtime PIR trigger does NOT enter sleep after capture completion,
 *          unlike PIR wakeup from sleep mode.
 */
static void pir_value_change_callback(uint32_t pir_value)
{
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        return;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    // Check if PIR trigger is enabled
    if (!controller->work_config.pir_trigger.enable) {
        LOG_SVC_DEBUG("PIR value changed but trigger is disabled, ignoring (value: %u)", pir_value);
        return;
    }

    /* Chip write failed / not yet armed: ignore (IO mode arms without a write). */
    if (!g_system_service_ctx.pir_runtime_armed) {
        LOG_SVC_DEBUG("PIR value changed but runtime not armed, ignoring (value: %u)", pir_value);
        return;
    }

    // Skip PIR runtime capture when preview is active (if configured)
    if (controller->work_config.pir_trigger.disable_in_preview &&
        video_hub_is_initialized() && video_hub_has_subscribers()) {
        LOG_SVC_DEBUG("PIR trigger skipped: preview is active and disable_in_preview is enabled (value: %u)", pir_value);
        return;
    }
    
    // Check trigger type match
    aicam_trigger_type_t trigger_type = controller->work_config.pir_trigger.trigger_type;
    aicam_bool_t should_trigger = AICAM_FALSE;

    if (controller->work_config.pir_trigger.device_type != AICAM_PIR_DEVICE_IO) {
        /* PIR chip mode: the conditioning IC drives a high INT pulse on motion,
         * so U0 reports both edges (1 then 0) for a single motion event. Only
         * trigger on the rising edge (1), matching PWR_WAKEUP_FLAG_PIR_RISING
         * in sleep mode and avoiding duplicate back-to-back triggers. */
        should_trigger = (pir_value == 1);
    } else {
        switch (trigger_type) {
        case AICAM_TRIGGER_TYPE_RISING:
            // Trigger on rising edge (0 -> 1)
            should_trigger = (pir_value == 1);
            break;
        case AICAM_TRIGGER_TYPE_FALLING:
            // Trigger on falling edge (1 -> 0)
            should_trigger = (pir_value == 0);
            break;
        case AICAM_TRIGGER_TYPE_HIGH:
            // Trigger on high level (value == 1)
            should_trigger = (pir_value == 1);
            break;
        case AICAM_TRIGGER_TYPE_LOW:
            // Trigger on low level (value == 0)
            should_trigger = (pir_value == 0);
            break;
        case AICAM_TRIGGER_TYPE_BOTH_EDGES:
            // Trigger on both edges (any change)
            should_trigger = AICAM_TRUE;
            break;
        default:
            LOG_SVC_WARN("Unknown PIR trigger type: %d", trigger_type);
            return;
        }
    }
    
    if (should_trigger) {
        if (system_service_capture_in_progress()) {
            LOG_SVC_INFO("PIR runtime trigger ignored: capture already in progress");
            return;
        }
        LOG_SVC_INFO("PIR runtime trigger detected (value: %u, trigger_type: %d) - triggering capture (no sleep)", 
                     pir_value, trigger_type);
        
        // Runtime PIR trigger: directly call wakeup_task_async without system_service_task_completed()
        // This ensures the system does not enter sleep after runtime trigger
        wakeup_task_async(controller, AICAM_CAPTURE_TRIGGER_PIR);
        LOG_SVC_INFO("PIR runtime trigger capture completed (system will remain active)");
    } else {
        LOG_SVC_DEBUG("PIR value changed but doesn't match trigger type (value: %u, trigger_type: %d)", 
                     pir_value, trigger_type);
    }
}

/**
 * @brief Register PIR runtime callback
 * @param controller System controller
 * @return AICAM_OK on success, error code otherwise
 */
static aicam_result_t register_pir_runtime_callback(system_controller_t *controller)
{
    if (!controller) {
        return AICAM_ERROR_INVALID_PARAM;
    }
    
    // Register callback with u0_module
    int ret = u0_module_pir_value_change_cb_register(pir_value_change_callback);
    if (ret != 0) {
        LOG_SVC_ERROR("Failed to register PIR value change callback: %d", ret);
        g_system_service_ctx.pir_runtime_armed = false;
        return AICAM_ERROR;
    }

    g_system_service_ctx.pir_runtime_armed = true;
    LOG_SVC_INFO("PIR runtime callback registered successfully");
    return AICAM_OK;
}

/**
 * @brief Unregister PIR runtime callback
 * @return AICAM_OK on success, error code otherwise
 */
static aicam_result_t unregister_pir_runtime_callback(void)
{
    g_system_service_ctx.pir_runtime_armed = false;
    int ret = u0_module_pir_value_change_cb_unregister();
    if (ret != 0) {
        LOG_SVC_WARN("Failed to unregister PIR value change callback: %d", ret);
        return AICAM_ERROR;
    }
    
    LOG_SVC_INFO("PIR runtime callback unregistered successfully");
    return AICAM_OK;
}

/**
 * @brief Configure U0 wakeup sources based on power mode and user configuration
  * @param controller System controller
  * @return Configured wakeup flags
  */
/**
 * @brief Configure U0 wakeup sources based on power mode
 * @param controller System controller
 * @param fallback_sleep_sec Output: fallback sleep duration when remote wakeup fails (0 = no fallback needed)
 * @param remote_wakeup_ok Output: whether remote wakeup was successfully configured
 * @return Configured wakeup flags
 */
static uint32_t configure_u0_wakeup_sources(system_controller_t *controller, uint32_t *fallback_sleep_sec, aicam_bool_t *remote_wakeup_ok)
{
    if (!controller) {
        return 0;
    }
    
    // Initialize output parameters
    if (fallback_sleep_sec) {
        *fallback_sleep_sec = 0;
    }
    if (remote_wakeup_ok) {
        *remote_wakeup_ok = AICAM_FALSE;
    }
    
    uint32_t wakeup_flags = 0;
    power_mode_t power_mode = controller->power_config.current_mode;
    
    // Low power mode: default only RTC, button, wifi wakeup
    if (power_mode == POWER_MODE_LOW_POWER) {
        // Default wakeup sources for low power mode
        wakeup_flags = PWR_WAKEUP_FLAG_RTC_TIMING | PWR_WAKEUP_FLAG_CONFIG_KEY;

         LOG_SVC_INFO("pir trigger enable: %d", controller->work_config.pir_trigger.enable);
         LOG_SVC_INFO("pir wakeup source enabled: %d", controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled);
         LOG_SVC_INFO("pir wakeup source low power supported: %d", controller->wakeup_sources[WAKEUP_SOURCE_PIR].low_power_supported);
         
        // Check user-configured wakeup sources
        if (controller->work_config.pir_trigger.enable &&
            controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled &&
            controller->wakeup_sources[WAKEUP_SOURCE_PIR].low_power_supported) {
            /* PIR chip mode: the conditioning IC drives a motion pulse on its
             * INT output - always arm the rising edge regardless of what the
             * (hidden) trigger_type field holds. IO mode: the wake edge is
             * user-selected via trigger_type. */
            if (controller->work_config.pir_trigger.device_type == AICAM_PIR_DEVICE_IO) {
                switch (controller->work_config.pir_trigger.trigger_type) {
                    case AICAM_TRIGGER_TYPE_RISING:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: rising edge");
                        break;
                    case AICAM_TRIGGER_TYPE_FALLING:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_FALLING;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: falling edge");
                        break;
                    case AICAM_TRIGGER_TYPE_HIGH:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_HIGH;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: high level");
                        break;
                    case AICAM_TRIGGER_TYPE_LOW:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_LOW;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: low level");
                        break;
                    case AICAM_TRIGGER_TYPE_BOTH_EDGES:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: both edges (using rising)");
                        break;
                    default:
                        wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                        LOG_SVC_INFO("IO wakeup enabled in low power mode: default (rising edge)");
                        break;
                }
            } else {
                wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                LOG_SVC_INFO("PIR wakeup enabled in low power mode: rising edge (chip INT)");
            }
        }
         
         if (controller->wakeup_sources[WAKEUP_SOURCE_RTC].enabled) {
             wakeup_flags |= PWR_WAKEUP_FLAG_RTC_ALARM_A;
         }

        if (controller->work_config.remote_trigger.enable &&
            controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].enabled &&
            controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].low_power_supported) {
            
            // Configuration for remote wakeup setup
            #define REMOTE_WAKEUP_NETWORK_WAIT_MS     120000  // Wait up to 2 minutes for network
            #define REMOTE_WAKEUP_MAX_RETRIES         3       // Max retry attempts
            #define REMOTE_WAKEUP_RETRY_DELAY_MS      5000    // 5 seconds between retries
            #define REMOTE_WAKEUP_FALLBACK_SEC        1800    // 30 minutes fallback wakeup
            
            aicam_bool_t remote_wakeup_success = AICAM_FALSE;
            aicam_result_t result;
            
            // Step 1: Wait for network connection (if not connected)
            uint32_t ready_flags = service_get_ready_flags();
            if (!(ready_flags & SERVICE_READY_STA)) {
                LOG_SVC_INFO("Network not connected, waiting up to %d ms...", REMOTE_WAKEUP_NETWORK_WAIT_MS);
                result = service_wait_for_ready(SERVICE_READY_STA, AICAM_TRUE, REMOTE_WAKEUP_NETWORK_WAIT_MS);
                if (result != AICAM_OK) {
                    LOG_SVC_WARN("Network connection timeout after %d ms", REMOTE_WAKEUP_NETWORK_WAIT_MS);
                    goto remote_wakeup_failed;
                }
                LOG_SVC_INFO("Network connected successfully");
            }
            
            // Step 2: Switch to si91x mqtt client
            mqtt_service_stop();
            mqtt_service_set_api_type(MQTT_API_TYPE_SI91X);
            // From here on all publishes go through the Si91x embedded MQTT. Its command
            // buffer (CE_TX) is only 2324B; si91x_mqtt_client_publish rejects payloads
            // >1800B with MQTT_ERR_SIZE (prevents a memcpy overflow that corrupts the
            // shared heap -- see the guard in si91x_mqtt_client.c). So PIR-triggered
            // captures (~50KB base64) during remote wakeup CANNOT be uploaded via Si91x
            // and are dropped. Architectural direction TBD (queue until MS wakes /
            // suppress capture during remote wakeup / use Si91x socket transport).
            result = sl_net_netif_romote_wakeup_mode_ctrl(WAKEUP_MODE_WIFI);
            if (result != AICAM_OK) {
                LOG_SVC_WARN("Failed to enable remote wakeup mode: %d", result);
                goto remote_wakeup_failed;
            }
            
            // Step 3: Start MQTT service and wait for connection with retries
            // Note: SI91X mqtt_service_start() uses synchronous connection internally,
            // so we check connection status directly instead of waiting for event
            for (int retry = 0; retry < REMOTE_WAKEUP_MAX_RETRIES; retry++) {
                if (retry > 0) {
                    LOG_SVC_INFO("Retrying MQTT connection (attempt %d/%d)...", 
                                retry + 1, REMOTE_WAKEUP_MAX_RETRIES);
                    osDelay(REMOTE_WAKEUP_RETRY_DELAY_MS);
                }
                
                result = mqtt_service_start();
                if (result != AICAM_OK) {
                    LOG_SVC_WARN("Failed to start si91x mqtt client: %d", result);
                    continue;
                }
                
                // Check if MQTT is connected (SI91X uses sync connect, no event callback)
                if (mqtt_service_is_connected()) {
                    remote_wakeup_success = AICAM_TRUE;
                    LOG_SVC_INFO("MQTT connected successfully");
                    break;
                }
                
                LOG_SVC_WARN("MQTT connection attempt %d failed", retry + 1);
                mqtt_service_stop();
            }
            
            if (!remote_wakeup_success) {
                LOG_SVC_WARN("All MQTT connection attempts failed");
                sl_net_netif_romote_wakeup_mode_ctrl(WAKEUP_MODE_NORMAL);
                goto remote_wakeup_failed;
            }
            
            // Step 4: Enter low power mode
            result = sl_net_netif_low_power_mode_ctrl(1, NULL);
            if (result != AICAM_OK) {
                LOG_SVC_WARN("Failed to enable low power mode: %d", result);
                mqtt_service_stop();
                sl_net_netif_romote_wakeup_mode_ctrl(WAKEUP_MODE_NORMAL);
                goto remote_wakeup_failed;
            }

            wakeup_flags |= PWR_WAKEUP_FLAG_SI91X;
            if (remote_wakeup_ok) {
                *remote_wakeup_ok = AICAM_TRUE;
            }
            LOG_SVC_INFO("Remote wakeup enabled successfully");
            goto skip_remote_wakeup;
            
        remote_wakeup_failed:
            // Remote wakeup setup failed, configure fallback RTC wakeup
            // Device will wake up periodically to retry remote wakeup setup
            if (fallback_sleep_sec) {
                *fallback_sleep_sec = REMOTE_WAKEUP_FALLBACK_SEC;
                LOG_SVC_WARN("Remote wakeup failed, setting fallback RTC wakeup in %d seconds", 
                            REMOTE_WAKEUP_FALLBACK_SEC);
            }
        }
        skip_remote_wakeup:
         
         LOG_SVC_INFO("Low power mode wakeup sources: 0x%08X", wakeup_flags);
     }
     // Full speed mode: support more wakeup sources
     else if (power_mode == POWER_MODE_FULL_SPEED) {
         // All wakeup sources available in full speed mode
         wakeup_flags = PWR_WAKEUP_FLAG_RTC_TIMING | 
                       PWR_WAKEUP_FLAG_RTC_ALARM_A |
                       PWR_WAKEUP_FLAG_CONFIG_KEY;
         
        if (controller->work_config.pir_trigger.enable &&
            controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled &&
            controller->wakeup_sources[WAKEUP_SOURCE_PIR].full_speed_supported) {
            // Select PIR wakeup flag based on trigger type
            switch (controller->work_config.pir_trigger.trigger_type) {
                case AICAM_TRIGGER_TYPE_RISING:
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                    break;
                case AICAM_TRIGGER_TYPE_FALLING:
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_FALLING;
                    break;
                case AICAM_TRIGGER_TYPE_HIGH:
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_HIGH;
                    break;
                case AICAM_TRIGGER_TYPE_LOW:
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_LOW;
                    break;
                case AICAM_TRIGGER_TYPE_BOTH_EDGES:
                    // Both edges: use rising edge as default
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                    break;
                default:
                    // Default to rising edge
                    wakeup_flags |= PWR_WAKEUP_FLAG_PIR_RISING;
                    break;
            }
        }
         
         if (controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].enabled &&
             controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].full_speed_supported) {
             wakeup_flags |= PWR_WAKEUP_FLAG_SI91X;
         }
         
         LOG_SVC_INFO("Full speed mode wakeup sources: 0x%08X", wakeup_flags);
     }
     
     return wakeup_flags;
 }
 
/**
 * @brief Configure U0 power switches based on power mode
 * @param controller System controller
 * @param remote_wakeup_ok Whether remote wakeup was successfully configured
 * @return Configured power switch bits
 */
static uint32_t configure_u0_power_switches(system_controller_t *controller, aicam_bool_t remote_wakeup_ok)
{
    if (!controller) {
        return 0;
    }
    
    uint32_t switch_bits = 0;
    power_mode_t power_mode = controller->power_config.current_mode;
    
    // Low power mode: turn off all power (Standby mode)
    if (power_mode == POWER_MODE_LOW_POWER) {
       // Check if PIR is enabled and needs 3V3 power
       // if (controller->work_config.pir_trigger.enable &&
       //     controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled &&
       //     controller->wakeup_sources[WAKEUP_SOURCE_PIR].low_power_supported) {
       //     switch_bits |= PWR_3V3_SWITCH_BIT;
       //     LOG_SVC_INFO("Keeping 3V3 power for PIR in low power mode");
       // }

        // Only keep WiFi power if remote wakeup was successfully configured
        if (remote_wakeup_ok &&
            controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].enabled &&
            controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].low_power_supported &&
            controller->work_config.remote_trigger.enable) {
            switch_bits |= PWR_WIFI_SWITCH_BIT;
            switch_bits |= PWR_3V3_SWITCH_BIT;
            LOG_SVC_INFO("Keeping WiFi and 3V3 power for remote wakeup in low power mode");
        }
         // Otherwise all power off for maximum power saving
     }
     // Full speed mode: keep necessary power (Stop2 mode)
     else if (power_mode == POWER_MODE_FULL_SPEED) {
         // Keep essential power switches on
         switch_bits = PWR_3V3_SWITCH_BIT | PWR_AON_SWITCH_BIT | PWR_N6_SWITCH_BIT;
         
         // Keep WiFi on if remote wakeup is enabled
         if (controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].enabled &&
             controller->wakeup_sources[WAKEUP_SOURCE_REMOTE].full_speed_supported) {
             switch_bits |= PWR_WIFI_SWITCH_BIT;
             LOG_SVC_INFO("Keeping WiFi power for remote wakeup");
         }
     }
     
     LOG_SVC_INFO("Power switches: 0x%08X", switch_bits);
     return switch_bits;
 }
 
/**
 * @brief Configure PIR sensor with current configuration
 * @param controller System controller
 * @return AICAM_OK on success, error code otherwise
 */
static aicam_result_t configure_pir_sensor(system_controller_t *controller)
{
    if (!controller) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    // Check if PIR wakeup is enabled
    if (!controller->work_config.pir_trigger.enable ||
        !controller->wakeup_sources[WAKEUP_SOURCE_PIR].enabled) {
        return AICAM_OK;  // PIR not enabled, skip configuration
    }

    /* Plain IO signal on the wake input: there is no PIR conditioning chip to
     * program - the wake edge comes from trigger_type alone. */
    if (controller->work_config.pir_trigger.device_type == AICAM_PIR_DEVICE_IO) {
        LOG_SVC_INFO("PIR input is IO mode - skipping chip configuration");
        return AICAM_OK;
    }

    // Configure PIR sensor with parameters from configuration
    ms_bridging_pir_cfg_t pir_cfg = {0};
    pir_cfg.sensitivity_level = controller->work_config.pir_trigger.sensitivity_level;
    if (pir_cfg.sensitivity_level == 0) {
        pir_cfg.sensitivity_level = 77;  // Outdoor anti-jam factory default (web enforces 10-255; 0 only from degenerate configs)
    }
    // ignore_time_s == 0 (0.5s) and pulse_count == 0 (1 pulse, web stores value-1)
    // are legal register values selectable from the web UI - no override here.
    // Defaults are guaranteed by the NVS base (json_config_mgr.c default_config).
    pir_cfg.ignore_time_s = controller->work_config.pir_trigger.ignore_time_s;
    pir_cfg.pulse_count = controller->work_config.pir_trigger.pulse_count;
    pir_cfg.window_time_s = controller->work_config.pir_trigger.window_time_s;
    pir_cfg.motion_enable = 1;         // Enable motion detection
    pir_cfg.interrupt_src = 0;          // Interrupt source: 0 = motion detection
    pir_cfg.volt_select = 0;           // ADC selection: 0 = PIR signal BFP output
    pir_cfg.reserved1 = 0;
    pir_cfg.reserved2 = 0;
    
    int ret = u0_module_cfg_pir(&pir_cfg);
    if (ret != 0) {
        LOG_SVC_ERROR("Failed to configure PIR sensor: %d", ret);
        return AICAM_ERROR;
    }
    
    LOG_SVC_INFO("PIR sensor configured: sensitivity=%u, ignore_time=%u (%.1fs), pulse_count=%u (actual: %u pulses), window_time=%u (%.0fs)",
                 pir_cfg.sensitivity_level, 
                 pir_cfg.ignore_time_s, 0.5 + 0.5 * pir_cfg.ignore_time_s,
                 pir_cfg.pulse_count, pir_cfg.pulse_count + 1,
                 pir_cfg.window_time_s, 2.0 + 2.0 * pir_cfg.window_time_s);
    
    return AICAM_OK;
}

/**
 * @brief Prepare system for sleep mode
 * @return AICAM_OK on success
 */
static aicam_result_t prepare_for_sleep(void)
{
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    system_controller_t *controller = g_system_service_ctx.controller;
    aicam_result_t result;

    LOG_SVC_INFO("Preparing system for sleep mode...");

    /* Wait for any in-progress upload flush to finish BEFORE tearing anything
     * down. Without this, a sleep triggered mid-flush (e.g. AP 90s timeout, a
     * button, or task_completed from another path) cuts power while
     * delete_record_files / move_record are between "remove .json" and "write
     * tombstone" - leaving .idx entries pointing at gone .json (stale PENDING,
     * upload retried forever). flush_active is set by do_flush_pass/drain. */
    (void)system_service_wait_upload_before_sleep(30000);

    // Stop web/WebSocket server before any network teardown to avoid MG_EV_CLOSE
    // running while the stack is being deinited (which can cause hang).
    // NOT_INITIALIZED is benign: on a low-power essential-only wake web_service
    // init is skipped, so there is nothing to stop.
    result = web_service_stop();
    if (result != AICAM_OK && result != AICAM_ERROR_UNAVAILABLE
        && result != AICAM_ERROR_NOT_INITIALIZED) {
        LOG_SVC_WARN("Web service stop before sleep: %d", result);
    }
    
    // Update RTC time to U0 chip before sleep
    // int ret = u0_module_update_rtc_time();
    // if (ret != 0) {
    //     LOG_SVC_ERROR("Failed to update RTC time to U0: %d", ret);
    // }
    
    // Configure PIR sensor if PIR wakeup is enabled
    result = configure_pir_sensor(controller);
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to configure PIR for sleep: %d", result);
        // Continue even if PIR configuration fails
    }
    
    // Save critical configuration to NVS
    result = system_service_save_config();
    if (result != AICAM_OK) {
        LOG_SVC_WARN("Failed to save config before sleep: %d", result);
    }

    /* Persist any pending wake-scheduler state — the dedup markers marked
     * during this duty cycle. No-op unless dirty. */
    wake_scheduler_flush_state();

    // Set system state to sleep
    system_controller_set_state(controller, SYSTEM_STATE_SLEEP);
    
    return AICAM_OK;
}
 
 /**
  * @brief Enter sleep mode based on current power mode configuration
  * @param sleep_duration_sec Sleep duration in seconds (0 = use timer trigger config)
  * @return AICAM_OK on success
  */
 static aicam_result_t enter_sleep_mode(uint32_t sleep_duration_sec)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     // Prepare for sleep
     aicam_result_t result = prepare_for_sleep();
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to prepare for sleep: %d", result);
         return result;
     }
     
    // Configure wakeup sources and power switches
    uint32_t fallback_sleep_sec = 0;
    aicam_bool_t remote_wakeup_ok = AICAM_FALSE;
    uint32_t wakeup_flags = configure_u0_wakeup_sources(controller, &fallback_sleep_sec, &remote_wakeup_ok);
    uint32_t switch_bits = configure_u0_power_switches(controller, remote_wakeup_ok);
    
    // Determine sleep duration
    uint32_t sleep_sec = sleep_duration_sec;
    aicam_bool_t sleep_sec_derived = AICAM_FALSE;
    if (sleep_sec == 0) {
        // Use timer trigger interval if configured
        timer_trigger_config_t *timer_config = &controller->work_config.timer_trigger;
        if (timer_config->enable && timer_config->capture_mode == AICAM_TIMER_CAPTURE_MODE_INTERVAL) {
            sleep_sec = timer_config->interval_sec;
            sleep_sec_derived = AICAM_TRUE;
        }
    }

    // Apply fallback sleep duration if remote wakeup failed
    // Use the shorter of configured sleep and fallback to ensure periodic retry
    if (fallback_sleep_sec > 0) {
        if (sleep_sec == 0 || fallback_sleep_sec < sleep_sec) {
            sleep_sec = fallback_sleep_sec;
            sleep_sec_derived = AICAM_FALSE;   // deliberate remote-retry cadence
            LOG_SVC_INFO("Using fallback sleep duration: %u seconds", sleep_sec);
        }
    }

    /* Align the U0 periodic timer with the next scheduled event (capture
     * grid node, SCHEDULED window start after end_time closes the day,
     * upload flush node).
     *  - derived interval base: SET the duration to the delta. A plain
     *    min()-cap only shrinks, so through a closed SCHEDULED window
     *    (next node = tomorrow's window start, delta >> interval_sec) the
     *    timer would keep waking the device every interval_sec — each wake
     *    a full cold boot that judges nothing due and goes back to sleep,
     *    all night. Aligned, the timer fires exactly on the node: never
     *    early, never late, and it cannot drift (the grid is config-owned).
     *  - explicit caller duration or remote-retry fallback: only cap DOWN
     *    so the request never sleeps past the next node; the shorter
     *    cadence was chosen deliberately and stays.
     * Deltas are scale-free durations (both endpoints on the same node
     * scale), so the mixed UTC/local-shifted node scales inside
     * wake_scheduler cancel out. */
    if (rtc_get_timeStamp() > 0) {
        wake_event_t next_ev;
        uint64_t now_ts = rtc_get_timeStamp();
        uint64_t t_next = wake_scheduler_next_event(now_ts, 0, &next_ev);
        if (t_next > now_ts) {
            uint64_t delta = t_next - now_ts;
            if (delta < 1) delta = 1;
            if (sleep_sec_derived) {
                LOG_SVC_INFO("Sleep aligned to next event: %lu s (duty %d)",
                             (unsigned long)delta, (int)next_ev.duty);
                sleep_sec = (uint32_t)delta;
            } else if (sleep_sec == 0 || delta < (uint64_t)sleep_sec) {
                LOG_SVC_INFO("Sleep capped to next event: %lu s (duty %d)",
                             (unsigned long)delta, (int)next_ev.duty);
                sleep_sec = (uint32_t)delta;
            }
        }
    }
     
     // Get RTC alarm times from scheduler
     ms_bridging_alarm_t alarm_a = {0};
     ms_bridging_alarm_t alarm_b = {0};
     uint64_t next_wakeup_a = 0;
     uint64_t next_wakeup_b = 0;

     // Get next wakeup time for Alarm A (scheduler 1)
     if (rtc_get_next_wakeup_time(1, &next_wakeup_a) == 0) {
         // Convert timestamp to local time
         time_t wake_time = (time_t)next_wakeup_a;
         struct tm *tm_info = localtime(&wake_time);
         if (tm_info) {
             alarm_a.is_valid = 1;
             alarm_a.week_day = tm_info->tm_wday == 0 ? 7 : tm_info->tm_wday;
             alarm_a.date = 0;       // Not restricted by date
             alarm_a.hour = tm_info->tm_hour;
             alarm_a.minute = tm_info->tm_min;
             alarm_a.second = tm_info->tm_sec;
             wakeup_flags |= PWR_WAKEUP_FLAG_RTC_ALARM_A;
             LOG_SVC_INFO("RTC Alarm A configured: %02d:%02d:%02d, weekday=%d",
                          alarm_a.hour, alarm_a.minute, alarm_a.second, alarm_a.week_day);
         }
     }

     // Get next wakeup time for Alarm B (scheduler 2)
     if (rtc_get_next_wakeup_time(2, &next_wakeup_b) == 0) {
         // Convert timestamp to local time
         time_t wake_time = (time_t)next_wakeup_b;
         struct tm *tm_info = localtime(&wake_time);
         if (tm_info) {
             alarm_b.is_valid = 1;
             alarm_b.week_day = tm_info->tm_wday == 0 ? 7 : tm_info->tm_wday;
             alarm_b.date = 0;       // Not restricted by date
             alarm_b.hour = tm_info->tm_hour;
             alarm_b.minute = tm_info->tm_min;
             alarm_b.second = tm_info->tm_sec;
             wakeup_flags |= PWR_WAKEUP_FLAG_RTC_ALARM_B;
             LOG_SVC_INFO("RTC Alarm B configured: %02d:%02d:%02d, weekday=%d",
                          alarm_b.hour, alarm_b.minute, alarm_b.second, alarm_b.week_day);
         }
     }

     /* Flush-only alarm override: the RTC scheduler only has capture timer jobs.
      * Upload-flush nodes (SCHEDULED mode) live in wake_scheduler. Wake for the
      * next flush node IF it's earlier than the RTC capture alarm, so flush
      * nodes between captures aren't missed. Flush nodes are fixed
      * time-of-day (anchored to midnight), so this does NOT drift (unlike the
      * old wake_scheduler capture override which used now+interval).
      *
      * IMPORTANT: wake_scheduler_next_flush returns UTC, but rtc_earliest
      * (next_wakeup_a/b) is LOCAL (rtc_get_timeStamp + tz). Convert t_flush
      * to LOCAL (add tz) so both the comparison and localtime() match the
      * rtc path — otherwise the flush appears one-timezone earlier and the
      * override fires when it shouldn't. */
     {
         uint64_t t_flush = wake_scheduler_next_flush(rtc_get_timeStamp());
         if (t_flush > 0) {
             int32_t tz = rtc_get_timezone();
             uint64_t t_flush_local = t_flush + (uint64_t)((int64_t)tz * 3600);
             uint64_t rtc_earliest = next_wakeup_a;
             if (next_wakeup_b > 0 && (rtc_earliest == 0 || next_wakeup_b < rtc_earliest)) {
                 rtc_earliest = next_wakeup_b;
             }
            LOG_SVC_DEBUG("[WAKE] flush alarm: %lu (local: %lu), RTC earliest: %lu",
                (unsigned long)t_flush, (unsigned long)t_flush_local,
                (unsigned long)rtc_earliest);
             if (rtc_earliest == 0 || t_flush_local < rtc_earliest) {
                 time_t wake_time = (time_t)t_flush_local;
                 struct tm *tm_info = localtime(&wake_time);
                 if (tm_info) {
                     alarm_a.is_valid = 1;
                     alarm_a.week_day = tm_info->tm_wday == 0 ? 7 : tm_info->tm_wday;
                     alarm_a.date = 0;
                     alarm_a.hour = tm_info->tm_hour;
                     alarm_a.minute = tm_info->tm_min;
                     alarm_a.second = tm_info->tm_sec;
                     wakeup_flags |= PWR_WAKEUP_FLAG_RTC_ALARM_A;
                     LOG_SVC_INFO("[WAKE] flush alarm override: %02d:%02d:%02d earlier than RTC %lu",
                                 alarm_a.hour, alarm_a.minute, alarm_a.second,
                                 (unsigned long)rtc_earliest);
                 }
             }
         }
     }

     LOG_SVC_INFO("Entering sleep mode: wakeup=0x%08lX, power=0x%08lX, duration=%lu",
                  wakeup_flags, switch_bits, sleep_sec);
     
     // Enter sleep mode via U0 module with RTC alarms
     int ret = u0_module_enter_sleep_mode_ex(wakeup_flags, switch_bits, sleep_sec,
                                             alarm_a.is_valid ? &alarm_a : NULL,
                                             alarm_b.is_valid ? &alarm_b : NULL);
     if (ret != 0) {
         LOG_SVC_ERROR("Failed to enter sleep mode: %d", ret);
         return AICAM_ERROR;
     }
     
     // Note: System will reset/wakeup after this point
     // Execution will continue from system startup
     
     return AICAM_OK;
 }
 
 /**
  * @brief Check if system should enter sleep after task completion
  * @return AICAM_TRUE if should sleep, AICAM_FALSE otherwise
  */
 static aicam_bool_t should_enter_sleep_after_task(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_FALSE;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     power_mode_t power_mode = controller->power_config.current_mode;
     
     // Low power mode: enter sleep after task completion
     if (power_mode == POWER_MODE_LOW_POWER) {
         LOG_SVC_INFO("Low power mode: will enter sleep after task completion");
         return AICAM_TRUE;
     }
     
     // Full speed mode: do not enter sleep, keep running
     LOG_SVC_INFO("Full speed mode: remain active after task completion");
     return AICAM_FALSE;
 }
 
 aicam_result_t system_service_init(void* config)
 {
     if (g_system_service_ctx.is_initialized) {
         return AICAM_OK; // Already initialized
     }
     
     LOG_SVC_INFO("Initializing simplified system service...");
     
     // Create system controller
     g_system_service_ctx.controller = system_controller_create();
     if (!g_system_service_ctx.controller) {
         LOG_SVC_ERROR("Failed to create system controller");
         return AICAM_ERROR_NO_MEMORY;
     }
     
     // Initialize system controller
     aicam_result_t result = system_controller_init(g_system_service_ctx.controller);
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to initialize system controller");
         system_controller_destroy(g_system_service_ctx.controller);
         memset(&g_system_service_ctx, 0, sizeof(g_system_service_ctx));
         return result;
     }
     
     // Load work mode configuration from json_config_mgr
     work_mode_config_t work_config;
     result = json_config_get_work_mode_config(&work_config);
     if (result == AICAM_OK) {
         // Set the configuration without triggering save (to avoid redundant NVS writes)
         g_system_service_ctx.controller->work_config = work_config;
         g_system_service_ctx.controller->current_work_mode = work_config.work_mode;
         LOG_SVC_INFO("Work mode configuration loaded from NVS: mode=%d", work_config.work_mode);
         
     } else {
         LOG_SVC_WARN("Failed to load work mode config from NVS, using defaults: %d", result);
         // Initialize with default work mode configuration
         memset(&g_system_service_ctx.controller->work_config, 0, sizeof(work_mode_config_t));
         g_system_service_ctx.controller->work_config.work_mode = AICAM_WORK_MODE_IMAGE;
         g_system_service_ctx.controller->current_work_mode = AICAM_WORK_MODE_IMAGE;
     }
     
     // Initialize U0 module integration
     g_system_service_ctx.last_wakeup_flag = 0;
     g_system_service_ctx.task_completed = false;
     g_system_service_ctx.sleep_pending = false;
     
     int ret = 0;
#if ENABLE_U0_MODULE
     //  Sync RTC time from U0 on startup
     if (rtc_get_wakeup_timeStamp() == 0) {
        ret = u0_module_sync_rtc_time();
        if (ret == 0) {
            LOG_SVC_INFO("RTC time synchronized from U0");
        } else {
            LOG_SVC_WARN("Failed to sync RTC time from U0: %d", ret);
        }
     }
#endif
     
     // Check and store wakeup flag from U0 (but don't process yet)
     uint32_t wakeup_flag = 0;
     ret = u0_module_get_wakeup_flag(&wakeup_flag);
     if (ret == 0) {
         LOG_SVC_INFO("System woken by U0, wakeup flag: 0x%08X (stored for later processing)", wakeup_flag);
         g_system_service_ctx.last_wakeup_flag = wakeup_flag;
     } else {
         LOG_SVC_WARN("Failed to get wakeup flag from U0: %d", ret);
         g_system_service_ctx.last_wakeup_flag = 0;
     }
     
    g_system_service_ctx.is_initialized = true;
    g_system_service_ctx.is_started = false;
    g_system_service_ctx.timer_trigger_configured = false;
    g_system_service_ctx.timer_trigger_active = false;
    
    // Initialize PIR sensor if PIR trigger is enabled.
    // On a low-power one-shot capture wake (RTC/PIR/Button-short/IO), the wake
    // path already performs the single capture and re-applies PIR config right
    // before sleep (prepare_for_sleep). Arming the runtime PIR callback here
    // would fire concurrently with the in-flight wakeup capture (returning
    // AICAM_ERROR_BUSY/-6) and could invoke a second capture against a freed
    // quick_snapshot buffer.
    if (g_system_service_ctx.controller->work_config.pir_trigger.enable) {
        aicam_bool_t low_power_one_shot_wake =
            (g_system_service_ctx.controller->power_config.current_mode == POWER_MODE_LOW_POWER) &&
            system_service_requires_time_optimized_mode(system_service_get_wakeup_source_type());
        if (low_power_one_shot_wake) {
            LOG_SVC_INFO("Skipping runtime PIR callback arming on low-power one-shot wake");
        } else {
            result = configure_pir_sensor(g_system_service_ctx.controller);
            if (result != AICAM_OK) {
                LOG_SVC_WARN("Failed to initialize PIR sensor on startup: %d", result);
                /* PIR chip write failed: leave runtime callback unarmed. IO mode
                 * returns OK without a chip write, so it still arms below. */
            } else {
                LOG_SVC_INFO("PIR sensor initialized on startup");

                // Register PIR value change callback for runtime trigger
                result = register_pir_runtime_callback(g_system_service_ctx.controller);
                if (result != AICAM_OK) {
                    LOG_SVC_WARN("Failed to register PIR runtime callback: %d", result);
                } else {
                    LOG_SVC_INFO("PIR runtime callback registered");
                }
            }
        }
    }
    
    LOG_SVC_INFO("Simplified system service initialized successfully");
    return AICAM_OK;
}
 
aicam_result_t system_service_deinit(void)
{
    if (!g_system_service_ctx.is_initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }
    
    // Unregister PIR runtime callback
    unregister_pir_runtime_callback();
     
     LOG_SVC_INFO("Deinitializing simplified system service...");
     
     // Stop service if still running
     if (g_system_service_ctx.is_started) {
         aicam_result_t result = system_service_stop();
         if (result != AICAM_OK) {
             LOG_SVC_ERROR("Failed to stop system service: %d", result);
             return result;
         }
     }
     
     if (g_system_service_ctx.controller) {
         system_controller_deinit(g_system_service_ctx.controller);
         system_controller_destroy(g_system_service_ctx.controller);
     }
     
     memset(&g_system_service_ctx, 0, sizeof(g_system_service_ctx));
     
     LOG_SVC_INFO("Simplified system service deinitialized");

     return AICAM_OK;
 }
 
 system_service_context_t* system_service_get_context(void)
 {
     if (!g_system_service_ctx.is_initialized) {
         return NULL;
     }
     return &g_system_service_ctx;
 }
 
 aicam_result_t system_service_get_status(void)
 {
     if (!g_system_service_ctx.is_initialized) {
         return AICAM_ERROR;
     }
     
     // Check if system controller is properly initialized
     if (g_system_service_ctx.controller) {
         return AICAM_OK;
     }
     
     return AICAM_ERROR;
 }
 
 system_controller_t* system_service_get_controller(void)
 {
     if (!g_system_service_ctx.is_initialized) {
         return NULL;
     }
     
     return g_system_service_ctx.controller;
 }
 
 /* ==================== System Service Start/Stop Implementation ==================== */
 
 aicam_result_t system_service_start(void)
 {
     if (!g_system_service_ctx.is_initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (g_system_service_ctx.is_started) {
         LOG_SVC_INFO("System service already started");
         return AICAM_OK;
     }
     
     LOG_SVC_INFO("Starting system service...");
     
     system_controller_t *controller = g_system_service_ctx.controller;
     if (!controller) {
         LOG_SVC_ERROR("System controller not available");
         return AICAM_ERROR_UNAVAILABLE;
     }
     
    // Set system state to running
    aicam_result_t result = system_controller_set_state(controller, SYSTEM_STATE_ACTIVE);
    if (result != AICAM_OK) {
        LOG_SVC_ERROR("Failed to set system state to running: %d", result);
        return result;
    }
    
    // Register default capture callback if none registered
    if (!controller->capture_callback) {
        LOG_SVC_INFO("No capture callback registered, using default framework");
        controller->capture_callback = default_capture_callback;
        controller->capture_callback_user_data = controller;
    }
    
    // Apply timer trigger configuration if enabled
     timer_trigger_config_t *timer_config = &controller->work_config.timer_trigger;
     if (timer_config->enable) {
         result = apply_timer_trigger_config(controller, timer_config);
         if (result == AICAM_OK) {
             g_system_service_ctx.timer_trigger_configured = true;
             g_system_service_ctx.timer_trigger_active = true;
             LOG_SVC_INFO("Timer trigger configuration applied successfully");
         } else {
             LOG_SVC_ERROR("Failed to apply timer trigger configuration: %d", result);
             g_system_service_ctx.timer_trigger_configured = false;
             g_system_service_ctx.timer_trigger_active = false;
         }
     } else {
         LOG_SVC_INFO("Timer trigger is disabled");
         g_system_service_ctx.timer_trigger_configured = true;
         g_system_service_ctx.timer_trigger_active = false;
     }
     
     g_system_service_ctx.is_started = true;
     
     LOG_SVC_INFO("System service started successfully");
     return AICAM_OK;
 }
 
 aicam_result_t system_service_stop(void)
 {
     if (!g_system_service_ctx.is_initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!g_system_service_ctx.is_started) {
         LOG_SVC_INFO("System service already stopped");
         return AICAM_OK;
     }
     
     LOG_SVC_INFO("Stopping system service...");
     
     system_controller_t *controller = g_system_service_ctx.controller;
     if (controller) {
         // Stop timer trigger if active
         if (g_system_service_ctx.timer_trigger_active && strlen(controller->timer_task_name) > 0) {
             rtc_unregister_task_by_name(controller->timer_task_name);
             controller->timer_trigger_active = AICAM_FALSE;
             g_system_service_ctx.timer_trigger_active = false;
             LOG_SVC_INFO("Timer trigger stopped");
         }
         
         // Set system state to stopped
         system_controller_set_state(controller, SYSTEM_STATE_SHUTDOWN);
     }
     
     g_system_service_ctx.is_started = false;
     g_system_service_ctx.timer_trigger_configured = false;
     g_system_service_ctx.timer_trigger_active = false;
     
     LOG_SVC_INFO("System service stopped successfully");
     return AICAM_OK;
 }
 
 /* ==================== Timer Trigger Public API ==================== */
 
 /**
  * @brief Start timer trigger with current configuration
  * @return AICAM_OK on success
  */
 aicam_result_t system_service_start_timer_trigger(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!g_system_service_ctx.is_started) {
         LOG_SVC_WARN("System service not started, cannot start timer trigger");
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     timer_trigger_config_t *timer_config = &controller->work_config.timer_trigger;
     if (!timer_config->enable) {
         LOG_SVC_WARN("Timer trigger is disabled in configuration");
         return AICAM_ERROR_NOT_SUPPORTED;
     }
     
     aicam_result_t result = apply_timer_trigger_config(controller, timer_config);
     if (result == AICAM_OK) {
         g_system_service_ctx.timer_trigger_configured = true;
         g_system_service_ctx.timer_trigger_active = true;
         LOG_SVC_INFO("Timer trigger started successfully");
     } else {
         g_system_service_ctx.timer_trigger_configured = false;
         g_system_service_ctx.timer_trigger_active = false;
         LOG_SVC_ERROR("Failed to start timer trigger: %d", result);
     }
     
     return result;
 }
 
 /**
  * @brief Stop timer trigger
  * @return AICAM_OK on success
  */
 aicam_result_t system_service_stop_timer_trigger(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     if (g_system_service_ctx.timer_trigger_active && strlen(controller->timer_task_name) > 0) {
         rtc_unregister_task_by_name(controller->timer_task_name);
         controller->timer_trigger_active = AICAM_FALSE;
         g_system_service_ctx.timer_trigger_active = false;
         LOG_SVC_INFO("Timer trigger stopped manually");
         return AICAM_OK;
     }
     
     LOG_SVC_WARN("Timer trigger is not active");
     return AICAM_ERROR_UNAVAILABLE;
 }
 
 /**
  * @brief Get timer trigger status
  * @param active Pointer to store active status
  * @param task_count Pointer to store task execution count
  * @return AICAM_OK on success
  */
 aicam_result_t system_service_get_timer_trigger_status(aicam_bool_t *active, uint32_t *task_count)
 {
     if (!active || !task_count) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     *active = g_system_service_ctx.timer_trigger_active;
     *task_count = controller->timer_task_count;
     
     return AICAM_OK;
 }
 
 /**
  * @brief Apply timer trigger configuration changes
  * @return AICAM_OK on success
  */
 aicam_result_t system_service_apply_timer_trigger_config(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!g_system_service_ctx.is_started) {
         LOG_SVC_WARN("System service not started, cannot apply timer trigger configuration");
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     
     timer_trigger_config_t *timer_config = &controller->work_config.timer_trigger;
     
     // Stop existing timer trigger if active
     if (g_system_service_ctx.timer_trigger_active && strlen(controller->timer_task_name) > 0) {
         rtc_unregister_task_by_name(controller->timer_task_name);
         controller->timer_trigger_active = AICAM_FALSE;
         g_system_service_ctx.timer_trigger_active = false;
         LOG_SVC_INFO("Stopped existing timer trigger for reconfiguration");
     }
     
     // Apply new configuration if enabled
     if (timer_config->enable) {
         aicam_result_t result = apply_timer_trigger_config(controller, timer_config);
         if (result == AICAM_OK) {
             g_system_service_ctx.timer_trigger_configured = true;
             g_system_service_ctx.timer_trigger_active = true;
             LOG_SVC_INFO("Timer trigger configuration applied successfully");
         } else {
             g_system_service_ctx.timer_trigger_configured = false;
             g_system_service_ctx.timer_trigger_active = false;
             LOG_SVC_ERROR("Failed to apply timer trigger configuration: %d", result);
             return result;
         }
     } else {
         LOG_SVC_INFO("Timer trigger is disabled, configuration applied");
         g_system_service_ctx.timer_trigger_configured = true;
         g_system_service_ctx.timer_trigger_active = false;
     }
     
     return AICAM_OK;
 }
 
 /**
  * @brief Get system service status
  * @param is_started Pointer to store started status
  * @param timer_configured Pointer to store timer configuration status
  * @param timer_active Pointer to store timer active status
  * @return AICAM_OK on success
  */
 aicam_result_t system_service_get_status_info(aicam_bool_t *is_started, 
                                             aicam_bool_t *timer_configured, 
                                             aicam_bool_t *timer_active)
 {
     if (!is_started || !timer_configured || !timer_active) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (!g_system_service_ctx.is_initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     *is_started = g_system_service_ctx.is_started;
     *timer_configured = g_system_service_ctx.timer_trigger_configured;
     *timer_active = g_system_service_ctx.timer_trigger_active;
     
     return AICAM_OK;
 }
 
 /* ==================== Wakeup Source Management Public API ==================== */
 


/**
 * @brief Get wakeup source type
 * @return Wakeup source type
 */
wakeup_source_type_t system_service_get_wakeup_source_type(void)
{
   uint32_t wakeup_flag = u0_module_get_wakeup_flag_ex();
   
   if (wakeup_flag & PWR_WAKEUP_FLAG_RTC_TIMING || wakeup_flag & PWR_WAKEUP_FLAG_RTC_ALARM_A || wakeup_flag & PWR_WAKEUP_FLAG_RTC_ALARM_B) {
       return WAKEUP_SOURCE_RTC;
   } else if (wakeup_flag & PWR_WAKEUP_FLAG_KEY_MAX_PRESS) {
       // Super long press (10s) - highest priority
       return WAKEUP_SOURCE_BUTTON_SUPER_LONG;
   } else if (wakeup_flag & PWR_WAKEUP_FLAG_KEY_LONG_PRESS) {
       // Long press (2s)
       return WAKEUP_SOURCE_BUTTON_LONG;
   } else if (wakeup_flag & PWR_WAKEUP_FLAG_CONFIG_KEY) {
       // Short press
       return WAKEUP_SOURCE_BUTTON;
   } else if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_HIGH || wakeup_flag & PWR_WAKEUP_FLAG_PIR_LOW || wakeup_flag & PWR_WAKEUP_FLAG_PIR_RISING || wakeup_flag & PWR_WAKEUP_FLAG_PIR_FALLING) {
       return WAKEUP_SOURCE_PIR;
   } else if( wakeup_flag & PWR_WAKEUP_FLAG_VALID) {
       return WAKEUP_SOURCE_OTHER;
   }

   return WAKEUP_SOURCE_OTHER;
}

/**
 * @brief Check if wakeup source requires time-optimized mode (skip time-consuming operations)
 * @param source Wakeup source type
 * @return AICAM_TRUE if time-optimized mode is required, AICAM_FALSE otherwise
 * @details Time-optimized mode is used for wakeup sources that need quick response,
 *          such as RTC timer wakeup and button short press. In this mode, time-consuming
 *          operations (like network scan, auto-subscribe) should be skipped to save time.
 *          Wakeup sources like button long press (AP enable) or other sources don't need this optimization.
 */
aicam_bool_t system_service_requires_time_optimized_mode(wakeup_source_type_t source)
{
    switch (source) {
        case WAKEUP_SOURCE_RTC:           // RTC timer wakeup - needs time optimization
        case WAKEUP_SOURCE_BUTTON:        // Button short press - needs time optimization
        case WAKEUP_SOURCE_PIR:           // PIR sensor wakeup - needs time optimization
        case WAKEUP_SOURCE_IO:            // IO trigger wakeup - needs time optimization
            return AICAM_TRUE;

        case WAKEUP_SOURCE_BUTTON_LONG:   // Button long press (AP enable) - no time optimization needed
        case WAKEUP_SOURCE_BUTTON_SUPER_LONG: // Button super long press (factory reset) - no time optimization needed
        case WAKEUP_SOURCE_REMOTE:       // Remote wakeup (MQTT/Network) - no time optimization needed
        case WAKEUP_SOURCE_WUFI:          // WUFI wakeup - no time optimization needed
        case WAKEUP_SOURCE_OTHER:         // Other wakeup - no time optimization needed
        default:
            return AICAM_FALSE;
    }
}

/**
 * @brief Check if wakeup source requires only essential services in low power mode
 * @param source Wakeup source type
 * @return AICAM_TRUE if only essential services should be started, AICAM_FALSE otherwise
 * @details In low power mode, some wakeup sources (like RTC, button short press, PIR, IO)
 *          only need essential services to be started for quick response.
 *          Other wakeup sources (like button long press for AP enable) require all services.
 */
aicam_bool_t system_service_requires_only_essential_services(wakeup_source_type_t source)
{
    switch (source) {
        case WAKEUP_SOURCE_RTC:           // RTC timer wakeup - only essential services
        case WAKEUP_SOURCE_BUTTON:        // Button short press - only essential services
        case WAKEUP_SOURCE_PIR:           // PIR sensor wakeup - only essential services
        case WAKEUP_SOURCE_IO:            // IO trigger wakeup - only essential services
        case WAKEUP_SOURCE_BUTTON_SUPER_LONG: // Button super long press (factory reset) - only essential services
        case WAKEUP_SOURCE_REMOTE:       // Remote wakeup (MQTT/Network) - only essential services
        case WAKEUP_SOURCE_WUFI:          // WUFI wakeup - only essential services
            return AICAM_TRUE;
            
        case WAKEUP_SOURCE_BUTTON_LONG:   // Button long press (AP enable) - needs all services
        case WAKEUP_SOURCE_OTHER:         // Other wakeup - needs all services
        default:
            return AICAM_FALSE;
    }
}
 
 /**
  * @brief Configure wakeup source
  * @param source Wakeup source type
  * @param config Wakeup source configuration
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_configure_wakeup_source(wakeup_source_type_t source, const wakeup_source_config_t *config)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (source >= WAKEUP_SOURCE_MAX || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     controller->wakeup_sources[source] = *config;
     
     LOG_SVC_INFO("Wakeup source %d configured: enabled=%d, low_power=%d, full_speed=%d", 
                  source, config->enabled, config->low_power_supported, config->full_speed_supported);
     
     return AICAM_OK;
 }
 
 /**
  * @brief Get wakeup source configuration
  * @param source Wakeup source type
  * @param config Pointer to store wakeup source configuration
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_get_wakeup_source_config(wakeup_source_type_t source, wakeup_source_config_t *config)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (source >= WAKEUP_SOURCE_MAX || !config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     system_controller_t *controller = g_system_service_ctx.controller;
     *config = controller->wakeup_sources[source];
     
     return AICAM_OK;
 }
 
 /**
  * @brief Check if wakeup source is supported in current power mode
  * @param source Wakeup source type
  * @return AICAM_TRUE if supported, AICAM_FALSE otherwise
  */
 aicam_bool_t system_service_is_wakeup_source_supported(wakeup_source_type_t source)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_FALSE;
     }
     
     return is_wakeup_source_supported(g_system_service_ctx.controller, source);
 }
 
 /**
  * @brief Handle wakeup event from external source
  * @param source Wakeup source type
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_handle_wakeup_event(wakeup_source_type_t source)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (source >= WAKEUP_SOURCE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Check if wakeup source is supported in current power mode
     if (!is_wakeup_source_supported(g_system_service_ctx.controller, source)) {
         LOG_SVC_WARN("Wakeup source %d not supported in current power mode", source);
         return AICAM_ERROR_NOT_SUPPORTED;
     }
     
     return handle_wakeup_event(g_system_service_ctx.controller, source);
 }
 
 /**
  * @brief Update system activity (for power management)
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_update_activity(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     update_activity(g_system_service_ctx.controller);
     return AICAM_OK;
 }
 
 /**
  * @brief Get system activity counter
  * @param counter Pointer to store activity counter
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_get_activity_counter(uint32_t *counter)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!counter) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     *counter = g_system_service_ctx.controller->activity_counter;
     return AICAM_OK;
 }
 
 /**
  * @brief Force save configuration to persistent storage
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_save_config(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     // Save work mode configuration using existing helper function
     aicam_result_t result = save_work_mode_config_to_nvs(g_system_service_ctx.controller);
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save work mode config: %d", result);
         return result;
     }
     
     LOG_SVC_INFO("System service configuration saved successfully");
     return AICAM_OK;
 }
 
 /**
  * @brief Force load configuration from persistent storage
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_load_config(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     // Load work mode configuration
     work_mode_config_t work_config;
     aicam_result_t result = json_config_get_work_mode_config(&work_config);
     if (result == AICAM_OK) {
         result = system_controller_set_work_config(g_system_service_ctx.controller, &work_config, NULL, AICAM_FALSE);
         if (result != AICAM_OK) {
             LOG_SVC_ERROR("Failed to load work mode config: %d", result);
             return result;
         }
     } else {
         LOG_SVC_ERROR("Failed to get work mode config from storage: %d", result);
         return result;
     }
     
     LOG_SVC_INFO("System service configuration loaded successfully");
     return AICAM_OK;
 }
 
 /* ==================== Power Mode Configuration API Implementation ==================== */
 
 /**
  * @brief Get power mode configuration
  * @param config Pointer to store power mode configuration
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_get_power_mode_config(power_mode_config_t *config)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     *config = g_system_service_ctx.controller->power_config;
     return AICAM_OK;
 }
 
 /**
  * @brief Set power mode configuration
  * @param config Power mode configuration to set
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_set_power_mode_config(const power_mode_config_t *config)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (!config) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Validate configuration
     if (config->current_mode >= POWER_MODE_MAX || config->default_mode >= POWER_MODE_MAX) {
         LOG_SVC_ERROR("Invalid power mode values: current=%u, default=%u", 
                       config->current_mode, config->default_mode);
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     // Update configuration
     g_system_service_ctx.controller->power_config = *config;
     
     // Save to NVS
     aicam_result_t result = json_config_set_power_mode_config(config);
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to save power mode configuration to NVS: %d", result);
         return result;
     }
     
     LOG_SVC_INFO("Power mode configuration updated: current=%u, default=%u, timeout=%u", 
                  config->current_mode, config->default_mode, config->low_power_timeout_ms);
     
     return AICAM_OK;
 }
 
 /**
  * @brief Get current power mode
  * @return Current power mode (POWER_MODE_LOW_POWER or POWER_MODE_FULL_SPEED)
  */
 power_mode_t system_service_get_current_power_mode(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return POWER_MODE_LOW_POWER; // Default to low power mode
     }
     
     return g_system_service_ctx.controller->power_config.current_mode;
 }
 
 /**
  * @brief Set current power mode
  * @param mode Power mode to set
  * @param trigger_type Trigger type for this change
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_set_current_power_mode(power_mode_t mode, power_trigger_type_t trigger_type)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     if (mode >= POWER_MODE_MAX) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     return system_controller_set_power_mode(g_system_service_ctx.controller, mode, trigger_type);
 }
 
 /* ==================== Sleep Management Public API ==================== */
 
 /**
  * @brief Mark task as completed and check if should enter sleep
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_task_completed(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     g_system_service_ctx.task_completed = true;
     LOG_SVC_INFO("Task marked as completed");
     
     // Check if should enter sleep after task
     if (should_enter_sleep_after_task()) {
         g_system_service_ctx.sleep_pending = true;
         LOG_SVC_INFO("Sleep pending after task completion");
     }
     
     return AICAM_OK;
 }
 
 /**
  * @brief Enter sleep mode immediately
  * @param sleep_duration_sec Sleep duration in seconds (0 = use timer config)
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_enter_sleep(uint32_t sleep_duration_sec)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     LOG_SVC_INFO("Entering sleep mode with duration: %u seconds", sleep_duration_sec);
     return enter_sleep_mode(sleep_duration_sec);
 }
 
 /**
  * @brief Check if sleep is pending
  * @param pending Pointer to store pending status
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_is_sleep_pending(aicam_bool_t *pending)
 {
     if (!pending) {
         LOG_SVC_ERROR("Pending pointer is NULL");
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (!g_system_service_ctx.is_initialized) {
         LOG_SVC_ERROR("System service not initialized");
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     // mutex lock
     *pending = g_system_service_ctx.sleep_pending;
     return AICAM_OK;
 }
 
 /**
  * @brief Execute pending sleep if applicable
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_execute_pending_sleep(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }

     if (!g_system_service_ctx.sleep_pending) {
         return AICAM_OK; // No pending sleep
     }

     LOG_SVC_INFO("Executing pending sleep operation with duration: %u seconds",
                  g_system_service_ctx.pending_sleep_duration);
     g_system_service_ctx.sleep_pending = false;
     uint32_t duration = g_system_service_ctx.pending_sleep_duration;
     g_system_service_ctx.pending_sleep_duration = 0;

     return enter_sleep_mode(duration);
 }

/**
 * @brief Request async sleep (for use in callbacks to avoid deadlock)
 * @param duration_sec Sleep duration in seconds (0 = use timer config)
 * @return AICAM_OK on success, error code otherwise
 * @note This sets sleep_pending flag, actual sleep is executed by main loop
 */
aicam_result_t system_service_request_sleep(uint32_t duration_sec)
{
    if (!g_system_service_ctx.is_initialized) {
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    //should check if the system is in low power mode
    if (g_system_service_ctx.controller->power_config.current_mode != POWER_MODE_LOW_POWER) {
        LOG_SVC_INFO("System is not in low power mode, cannot request sleep");
        return AICAM_OK;
    }

    LOG_SVC_INFO("Sleep requested with duration: %u seconds", duration_sec);
    g_system_service_ctx.pending_sleep_duration = duration_sec;
    g_system_service_ctx.sleep_pending = true;

    return AICAM_OK;
}

 /**
  * @brief Get last wakeup flag from U0 module
  * @param wakeup_flag Pointer to store wakeup flag
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_get_last_wakeup_flag(uint32_t *wakeup_flag)
 {
     if (!wakeup_flag) {
         return AICAM_ERROR_INVALID_PARAM;
     }
     
     if (!g_system_service_ctx.is_initialized) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     *wakeup_flag = g_system_service_ctx.last_wakeup_flag;
     return AICAM_OK;
 }
 
 /**
  * @brief Force update RTC time to U0 module
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_update_rtc_to_u0(void)
 {
     int ret = u0_module_update_rtc_time();
     if (ret != 0) {
         LOG_SVC_ERROR("Failed to update RTC time to U0: %d", ret);
         return AICAM_ERROR;
     }
     
     LOG_SVC_INFO("RTC time updated to U0 successfully");
     return AICAM_OK;
 }
 
 /**
  * @brief Process stored wakeup event (call this after all services are started)
  * @details This should be called by application after all services are initialized
  *          and started to handle wakeup events that triggered system boot
  * @return AICAM_OK on success, error code otherwise
  */
 aicam_result_t system_service_process_wakeup_event(void)
 {
     if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
         return AICAM_ERROR_NOT_INITIALIZED;
     }
     
     uint32_t wakeup_flag = g_system_service_ctx.last_wakeup_flag;
     
     if (wakeup_flag == 0) {
         LOG_SVC_INFO("No wakeup flag to process (cold boot or no wakeup event)");
         return AICAM_OK;
     }
     
     LOG_SVC_INFO("Processing stored wakeup event: 0x%08X", wakeup_flag);
     
     // Process the wakeup event now that all services are ready
     aicam_result_t result = process_u0_wakeup_flag(wakeup_flag);
     if (result != AICAM_OK) {
         LOG_SVC_ERROR("Failed to process wakeup event: %d", result);
         return result;
     }
     
    LOG_SVC_INFO("Wakeup event processed successfully");
    return AICAM_OK;
}

/**
 * @brief Re-anchor the RTC capture timer when the clock scale changed since
 *        the jobs were last registered (NTP correction, U0 sync, manual set,
 *        timezone change). The scheduler walks interval jobs back after a
 *        backward step, but the SCHEDULED capture mode registers a
 *        REPEAT_ONCE absolute point that keeps the old clock scale until
 *        wall time reaches it — only re-registering from config re-derives
 *        the lattice on the new clock. Runs from the awake poll (~15s),
 *        which executes during both power modes' awake periods; low-power
 *        sleep is covered by cold-boot re-registration instead.
 */
static void check_rtc_step_reanchor_timer(void)
{
    system_controller_t *controller = g_system_service_ctx.controller;
    /* controller->timer_trigger_active tracks apply success precisely (the
     * ctx-level flag goes stale across set_work_config reconfiguration). */
    if (!controller || !controller->is_initialized ||
        !controller->timer_trigger_active) {
        return;  /* nothing registered - nothing to re-anchor */
    }

    if (rtc_step_generation() == s_timer_reg_step_gen) {
        return;
    }

    LOG_SVC_INFO("RTC clock stepped - re-anchoring timer trigger from config");
    (void)system_service_apply_timer_trigger_config();
}

/**
 * @brief Poll for a scheduled upload-flush node that's due now, while awake.
 *        Covers FULL_SPEED mode and LOW_POWER awake periods that span a
 *        scheduled node without a dedicated wake (the wake path only fires on
 *        cold-boot wake; a device awake across a node would otherwise miss it).
 *        Idempotent: mark_handled prevents repeat triggers. Call ~every 15s.
 *
 *        Arrived-only: due_events also returns a still-future node from the
 *        forward tolerance half (early-wake semantics meant for the WAKE path,
 *        where a U0/RTC alarm fires up to WAKE_TOLERANCE_SEC ahead of the node).
 *        The poll ignores those — it re-runs every 15s anyway, so waiting for
 *        arrival costs at most one poll period, while firing early would drain
 *        ahead of the node and stamp flush_handled_at with a future timestamp.
 *        A device that sleeps before the node still gets it via the RTC wake
 *        armed by wake_scheduler_next_flush.
 */
aicam_result_t system_service_poll_scheduled_flush(void)
{
    if (!g_system_service_ctx.is_initialized) return AICAM_ERROR_NOT_INITIALIZED;

    /* Re-anchor capture jobs first so both duties run on the clock the
     * flush-node window below is about to evaluate against. */
    check_rtc_step_reanchor_timer();

    uint64_t now = rtc_get_timeStamp();
    wake_event_t evs[WAKE_DUTY_MAX];
    int n = wake_scheduler_due_events(
        now,
        now > WAKE_TOLERANCE_SEC ? now - WAKE_TOLERANCE_SEC : 0,
        now + WAKE_TOLERANCE_SEC, evs, WAKE_DUTY_MAX);

    for (int i = 0; i < n; i++) {
        /* Arrived nodes only (see header note): no due <= now gate here would
         * fire every node up to WAKE_TOLERANCE_SEC early on the first poll
         * that sees it enter the forward window half. */
        if (evs[i].duty == WAKE_DUTY_UPLOAD_FLUSH
            && evs[i].due_unix_sec <= now) {
            LOG_SVC_INFO("[WAKE] scheduled flush due (awake poll) at=%lu",
                         (unsigned long)evs[i].due_unix_sec);
            wake_scheduler_mark_handled(WAKE_DUTY_UPLOAD_FLUSH, evs[i].due_unix_sec);
            wake_scheduler_flush_state();  /* before the drain below */
            {
                uint32_t fb = upload_coordinator_get_flush_budget_ms();
                (void)upload_coordinator_drain(fb > 30000 ? fb + 2000 : 30000);
            }
            return AICAM_OK;
        }
    }
    return AICAM_OK;
}

/**
 * @brief Wait for an in-progress upload flush to finish before sleeping.
 *        Does NOT start a new flush - pending that hasn't started waits for
 *        the next wake. Only protects an upload already in flight. The timeout
 *        scales with the pending backlog (via upload_coordinator_get_flush_budget_ms)
 *        so a small backlog → short wait, large backlog → longer wait, capped.
 */
aicam_result_t system_service_wait_upload_before_sleep(uint32_t timeout_ms)
{
    uint32_t budget = upload_coordinator_get_flush_budget_ms();
    if (budget > timeout_ms) timeout_ms = budget;   /* scale up to the flush's need */
    uint64_t t0 = rtc_get_uptime_ms();
    while (upload_coordinator_is_flushing() && (rtc_get_uptime_ms() - t0) < timeout_ms) {
        osDelay(50);
    }
    if (upload_coordinator_is_flushing()) {
        LOG_SVC_WARN("Sleep: upload still in progress after %u ms, sleeping anyway",
                     timeout_ms);
    }
    return AICAM_OK;
}

/* ==================== Unified Capture Entry ==================== */

aicam_bool_t system_service_capture_in_progress(void)
{
    return g_capture_in_progress;
}

aicam_result_t system_service_capture_request(const system_capture_request_t *request,
                                              system_capture_response_t *response)
{
    system_capture_request_t resolved = g_capture_defaults;
    if (request) {
        resolved.enable_ai = request->enable_ai;
        resolved.store_to_sd = request->store_to_sd;
        resolved.fast_fail_mqtt = request->fast_fail_mqtt;
        resolved.trigger_type = request->trigger_type;
        if (request->chunk_size > 0) {
            resolved.chunk_size = request->chunk_size;
        }
    }

    // Early reject without touching global policies/state.
    // The actual capture function also guards against busy/OTA, but doing this here
    // prevents concurrent requests from temporarily overriding global policy knobs.
    if (g_capture_in_progress) {
        return AICAM_ERROR_BUSY;
    }

    if (ota_is_upload_in_progress()) {
        LOG_SVC_WARN("Capture rejected: OTA upgrade in progress");
        return AICAM_ERROR_BUSY;
    }

    g_fast_fail_mqtt_policy = resolved.fast_fail_mqtt;

    aicam_bool_t ai_filtered = AICAM_FALSE;
    uint64_t start_ms = rtc_get_uptime_ms();
    aicam_result_t ret = system_service_capture_and_upload_mqtt(
        resolved.enable_ai,
        resolved.chunk_size,
        resolved.store_to_sd,
        resolved.trigger_type,
        &ai_filtered);
    uint64_t duration_ms = rtc_get_uptime_ms() - start_ms;

    g_fast_fail_mqtt_policy = AICAM_FALSE;

    if (response) {
        response->result = ret;
        response->duration_ms = duration_ms;
        response->ai_filtered = ai_filtered;
    }

    return ret;
}

/* ==================== SD Card Storage Helper Functions ==================== */

/**
 * @brief Generate image with detection boxes drawn (inference image)
 * @param jpeg_buffer Original JPEG buffer
 * @param jpeg_size Original JPEG size
 * @param nn_result AI detection result
 * @param output_jpeg Output JPEG buffer (allocated by function)
 * @param output_jpeg_size Output JPEG size
 * @return aicam_result_t Operation result
 */
static aicam_result_t generate_inference_image(const uint8_t *jpeg_buffer, 
                                           uint32_t jpeg_size,
                                           const nn_result_t *nn_result,
                                           uint8_t **output_jpeg,
                                           uint32_t *output_jpeg_size)
{
    if (!jpeg_buffer || jpeg_size == 0 || !nn_result || !output_jpeg || !output_jpeg_size) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    // Check if there are any detections to draw
    if (!nn_result->is_valid || 
        (nn_result->od.nb_detect == 0 && nn_result->mpe.nb_detect == 0)) {
        LOG_SVC_INFO("No AI detections to draw, skipping inference image generation");
        return AICAM_ERROR_UNAVAILABLE;
    }

    aicam_result_t ret = AICAM_OK;
    // uint8_t *jpeg_copy = NULL;
    uint8_t *raw_data = NULL;
    uint8_t *rgb_data = NULL;
    uint32_t raw_size = 0;

    // Step 1: Copy JPEG data
    // jpeg_copy = buffer_calloc(1, jpeg_size);
    // if (!jpeg_copy) {
    //     LOG_SVC_ERROR("Failed to allocate JPEG copy buffer");
    //     return AICAM_ERROR_NO_MEMORY;
    // }
    // memcpy(jpeg_copy, jpeg_buffer, jpeg_size);

    // Step 2: Decode JPEG to raw YCbCr
    jpegc_params_t jpeg_params = {0};
    ret = device_service_camera_get_jpeg_params(&jpeg_params);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get JPEG parameters: %d", ret);
        // buffer_free(jpeg_copy);
        return ret;
    }

    ai_jpeg_decode_config_t decode_config = {
        .width = jpeg_params.ImageWidth,
        .height = jpeg_params.ImageHeight,
        .chroma_subsampling = jpeg_params.ChromaSubsampling,
        .quality = jpeg_params.ImageQuality
    };

    ret = ai_jpeg_decode(jpeg_buffer, jpeg_size, &decode_config, &raw_data, &raw_size);
    // buffer_free(jpeg_copy);
    // jpeg_copy = NULL;

    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to decode JPEG: %d", ret);
        return ret;
    }

    // Step 3: Convert YCbCr to RGB565 for drawing
    ret = ai_color_convert(raw_data, decode_config.width, decode_config.height,
                          DMA2D_INPUT_YCBCR, 0, decode_config.chroma_subsampling, &rgb_data, &raw_size, DMA2D_OUTPUT_RGB565);
    
    // Return decode buffer
    device_t *jpeg_dev = device_find_pattern(JPEG_DEVICE_NAME, DEV_TYPE_VIDEO);
    if (jpeg_dev) {
        device_ioctl(jpeg_dev, JPEGC_CMD_RETURN_DEC_BUFFER, raw_data, 0);
    }
    raw_data = NULL;

    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to convert color: %d", ret);
        return ret;
    }

    // Step 4: Initialize AI draw service if needed
    if (!ai_draw_is_initialized()) {
        ai_draw_config_t draw_config;
        ai_draw_get_default_config(&draw_config);
        draw_config.image_width = decode_config.width;
        draw_config.image_height = decode_config.height;

        ret = ai_draw_service_init(&draw_config);
        if (ret != AICAM_OK) {
            LOG_SVC_WARN("Failed to initialize AI draw service: %d", ret);
            buffer_free(rgb_data);
            return ret;
        }
    }

    // Step 5: Draw AI results on image
    if (ai_draw_is_initialized()) {
        ret = ai_draw_results(rgb_data, decode_config.width, decode_config.height, nn_result);
        if (ret != AICAM_OK) {
            LOG_SVC_WARN("Failed to draw AI results: %d", ret);
            buffer_free(rgb_data);
            return ret;
        }
    }

    // Step 6: Encode RGB565 back to JPEG
    ai_jpeg_encode_config_t encode_config = {
        .width = decode_config.width,
        .height = decode_config.height,
        .chroma_subsampling = decode_config.chroma_subsampling,
        .quality = jpeg_params.ImageQuality
    };

    ret = ai_jpeg_encode(rgb_data, raw_size, &encode_config, output_jpeg, output_jpeg_size);
    buffer_free(rgb_data);
    rgb_data = NULL;

    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to encode inference image to JPEG: %d", ret);
        return ret;
    }

    LOG_SVC_INFO("Inference image generated: %u bytes", *output_jpeg_size);
    return AICAM_OK;
}

/**
 * @brief Generate JSON file with detection boxes (inference JSON)
 * @param nn_result AI detection result
 * @param json_buffer Output JSON buffer (allocated by function, caller must free)
 * @param json_size Output JSON size
 * @return aicam_result_t Operation result
 */
static aicam_result_t generate_inference_json(const nn_result_t *nn_result,
                                        char **json_buffer,
                                        uint32_t *json_size)
{
    if (!nn_result || !json_buffer || !json_size) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    // Check if there are any detections
    if (!nn_result->is_valid || 
        (nn_result->od.nb_detect == 0 && nn_result->mpe.nb_detect == 0)) {
        LOG_SVC_INFO("No AI detections, skipping JSON generation");
        return AICAM_ERROR_UNAVAILABLE;
    }

    // Generate JSON using existing function
    cJSON *json_obj = nn_create_ai_result_json(nn_result);
    if (!json_obj) {
        LOG_SVC_ERROR("Failed to create AI result JSON");
        return AICAM_ERROR;
    }

    // Convert to string
    char *json_string = cJSON_Print(json_obj);
    cJSON_Delete(json_obj);

    if (!json_string) {
        LOG_SVC_ERROR("Failed to print JSON string");
        return AICAM_ERROR;
    }

    *json_buffer = json_string;
    *json_size = strlen(json_string);

    LOG_SVC_INFO("Inference JSON generated: %u bytes", *json_size);
    return AICAM_OK;
}

/* ==================== Image Capture and Upload API Implementation ==================== */

/**
 * @brief Capture image with AI inference and upload to MQTT
 * @param enable_ai Enable AI inference (AICAM_TRUE/AICAM_FALSE)
 * @param chunk_size Chunk size for large images (0 = auto: 10KB)
 * @param qos MQTT QoS level (0, 1, or 2)
 * @return AICAM_OK on success, error code otherwise
 */
/* AI-filter label gate: does a detection's class name pass the
 * comma-separated allowed list? Empty list = all labels allowed. An empty
 * detection name can never match a non-empty list. */
static aicam_bool_t ai_filter_label_ok(const char *labels_csv, const char *class_name)
{
    if (labels_csv == NULL || labels_csv[0] == '\0') {
        return AICAM_TRUE;
    }
    if (class_name == NULL || class_name[0] == '\0') {
        return AICAM_FALSE;
    }
    size_t name_len = strlen(class_name);
    const char *p = labels_csv;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == name_len && strncmp(p, class_name, len) == 0) {
            return AICAM_TRUE;
        }
        if (!comma) {
            break;
        }
        p = comma + 1;
    }
    return AICAM_FALSE;
}

aicam_result_t system_service_capture_and_upload_mqtt(aicam_bool_t enable_ai,
                                                     uint32_t chunk_size,
                                                     aicam_bool_t store_to_sd,
                                                     aicam_capture_trigger_t trigger_type,
                                                     aicam_bool_t *ai_filtered_out)
{
    if (ai_filtered_out) {
        *ai_filtered_out = AICAM_FALSE;
    }
    if (g_capture_in_progress || ota_is_upload_in_progress()) {
        LOG_SVC_WARN("Capture rejected: busy or OTA in progress");
        return AICAM_ERROR_BUSY;
    }
    g_capture_in_progress = AICAM_TRUE;

    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        LOG_SVC_ERROR("System service not initialized");
        g_capture_in_progress = AICAM_FALSE;
        return AICAM_ERROR_NOT_INITIALIZED;
    }

    // Record start time for total duration calculation (use uptime for accurate timing)
    uint64_t total_start_time = rtc_get_uptime_ms();
    uint64_t step_start_time, step_end_time, step_duration;

    /* AI master switch (capture settings, "capture AI participation"):
     * off = this capture runs WITHOUT AI inference, regardless of the
     * per-request enable_ai flag (web / button / MQTT remote all funnel
     * through here). The live preview pipeline and its always-on inference
     * are NOT touched by this switch.
     *
     * Wake/quick-snapshot already loaded NVS_KEY_IMAGE_AI_CAPTURE into
     * qs_snapshot_config_t — reuse that instead of device_service_camera_get_config()
     * (which tries CAM_CMD_GET_SENSOR_PARAM and WARN-spams when the sensor
     * is not ready yet). Non-QS captures read the same flag from json_config. */
    {
        aicam_bool_t ai_cap = AICAM_TRUE;
        if (quick_snapshot_is_init()) {
            qs_snapshot_config_t qs_cfg;
            if (quick_snapshot_wait_config(&qs_cfg) == AICAM_OK) {
                ai_cap = qs_cfg.ai_enabled ? AICAM_TRUE : AICAM_FALSE;
            }
        } else {
            image_config_t img_cfg;
            if (json_config_get_device_service_image_config(&img_cfg) == AICAM_OK) {
                ai_cap = img_cfg.ai_capture_enable;
            }
        }
        if (ai_cap == AICAM_FALSE) {
            enable_ai = AICAM_FALSE;
        }
    }

    LOG_SVC_INFO("========== Starting image capture and MQTT upload (AI: %s) ==========", 
                 enable_ai ? "enabled" : "disabled");

    // Check if this is an RTC wakeup (for fast capture)
    wakeup_source_type_t wakeup_source = system_service_get_wakeup_source_type();
    aicam_bool_t requires_time_optimized_mode = system_service_requires_time_optimized_mode(wakeup_source);

    // Step 1: Capture image with optional AI inference
    uint8_t *jpeg_buffer = NULL;
    uint8_t *jpeg_copy = NULL;
    int jpeg_size = 0;
    size_t jpeg_size_ret = 0;
    nn_result_t nn_result = {0};
    uint32_t frame_id = 0;
    aicam_result_t ret = AICAM_OK;

    step_start_time = rtc_get_uptime_ms();
    if (requires_time_optimized_mode) {
        LOG_SVC_INFO("[TIMING] Step 1: Capturing image using fast capture API (RTC wakeup)...");
        if (quick_snapshot_is_init()) {
            ret = quick_snapshot_wait_capture_jpeg(&jpeg_buffer, &jpeg_size_ret);
            jpeg_size = (int)jpeg_size_ret;
            if (ret == AICAM_OK && enable_ai) ret = quick_snapshot_wait_ai_result(&nn_result);
            if (ret == AICAM_OK) ret = quick_snapshot_get_frame_id(&frame_id);
        } else {
            ret = device_service_camera_capture_fast(&jpeg_buffer, &jpeg_size, enable_ai, &nn_result, &frame_id);
        }
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        
        if (ret != AICAM_OK) {
            LOG_SVC_ERROR("[TIMING] Step 1 FAILED (fast capture): %d (duration: %lu ms)", ret, (unsigned long)step_duration);
            g_capture_in_progress = AICAM_FALSE;
            return ret;
        }
        LOG_SVC_INFO("[TIMING] Step 1 COMPLETED (fast capture): Image captured - %u bytes, frame_id: %lu (duration: %lu ms)", 
                     jpeg_size, (unsigned long)frame_id, (unsigned long)step_duration);
    } else {
        LOG_SVC_INFO("[TIMING] Step 1: Capturing image...");
        ret = device_service_camera_capture(&jpeg_buffer, &jpeg_size, enable_ai, &nn_result, &frame_id);
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        
        if (ret != AICAM_OK) {
            LOG_SVC_ERROR("[TIMING] Step 1 FAILED: %d (duration: %lu ms)", ret, (unsigned long)step_duration);
            g_capture_in_progress = AICAM_FALSE;
            return ret;
        }
        LOG_SVC_INFO("[TIMING] Step 1 COMPLETED: Image captured - %u bytes, frame_id: %lu (duration: %lu ms)",
                     jpeg_size, (unsigned long)frame_id, (unsigned long)step_duration);
    }

    /* Capture/QS freeze under the nn mutex (nn_inference_frame_owned). QS
     * keeps its own snapshot in s_ai_result and only hands us a shallow
     * alias, so clone once more here for an independently owned copy.
     * device_service paths already return an owned result. */
    aicam_bool_t nn_owned = AICAM_FALSE;
    if (enable_ai && nn_result.is_valid) {
        if (requires_time_optimized_mode && quick_snapshot_is_init()) {
            nn_result_t qs_snap = nn_result;
            memset(&nn_result, 0, sizeof(nn_result));
            if (nn_result_deep_copy(&nn_result, &qs_snap) == 0) {
                nn_owned = AICAM_TRUE;
            } else {
                LOG_SVC_ERROR("AI result deep-copy failed - dropping AI payload for this capture");
            }
        } else {
            nn_owned = AICAM_TRUE;
        }
    }

    /* Route ALL modes through upload_coordinator. It handles:
     *   INSTANT    → persist + synchronous upload via upload_one_record()
     *   BATCH      → persist + kick when batch_count reached
     *   SCHEDULED  → persist + wait for schedule-minute flush
     *   LOCAL_ONLY → persist into local/, never upload
     * Previously INSTANT was excluded and fell through to a legacy
     * sd_write_file() path that created no records and never uploaded. */
    {
        capture_upload_config_t cu_cfg;
        (void)json_config_get_capture_upload_config(&cu_cfg);

        /* AI inference filter: drop the WHOLE capture (storage AND upload)
         * unless the model produced a detection whose confidence meets
         * ai_filter_threshold. This is the capture-settings gate, independent
         * of the debug-page inference threshold - which has already filtered
         * the detections inside nn_result, so the effective gate is the larger
         * of the two thresholds. */
        /* enable_ai == FALSE (master switch off): no inference ran, so the
         * filter has nothing to judge on - keep the capture instead of
         * dropping it. */
        if (cu_cfg.ai_filter_enable && enable_ai) {
            /* A detection passes when confidence >= threshold AND its label
             * is in ai_filter_labels (empty list = all). class_name fallback
             * mirrors the JSON serializer ("person" for MPE results that
             * carry no class name). */
            uint32_t best_conf = 0;
            aicam_bool_t pass = AICAM_FALSE;
            aicam_bool_t conf_semantics = AICAM_TRUE;
            if (!enable_ai || !nn_result.is_valid) {
                best_conf = 0;
            } else switch (nn_result.type) {
                case PP_TYPE_OD:
                    for (uint32_t i = 0; i < nn_result.od.nb_detect; i++) {
                        uint32_t c = (uint32_t)(nn_result.od.detects[i].conf * 100.0f + 0.5f);
                        if (c > best_conf) best_conf = c;
                        if (c >= cu_cfg.ai_filter_threshold &&
                            ai_filter_label_ok(cu_cfg.ai_filter_labels,
                                               nn_result.od.detects[i].class_name)) {
                            pass = AICAM_TRUE;
                        }
                    }
                    break;
                case PP_TYPE_MPE:
                    for (uint32_t i = 0; i < nn_result.mpe.nb_detect; i++) {
                        uint32_t c = (uint32_t)(nn_result.mpe.detects[i].conf * 100.0f + 0.5f);
                        if (c > best_conf) best_conf = c;
                        if (c >= cu_cfg.ai_filter_threshold &&
                            ai_filter_label_ok(cu_cfg.ai_filter_labels,
                                               nn_result.mpe.detects[i].class_name
                                                   ? nn_result.mpe.detects[i].class_name
                                                   : "person")) {
                            pass = AICAM_TRUE;
                        }
                    }
                    break;
                case PP_TYPE_ISEG:
                    for (uint32_t i = 0; i < nn_result.iseg.nb_detect; i++) {
                        uint32_t c = (uint32_t)(nn_result.iseg.detects[i].conf * 100.0f + 0.5f);
                        if (c > best_conf) best_conf = c;
                        if (c >= cu_cfg.ai_filter_threshold &&
                            ai_filter_label_ok(cu_cfg.ai_filter_labels,
                                               nn_result.iseg.detects[i].class_name)) {
                            pass = AICAM_TRUE;
                        }
                    }
                    break;
                default:
                    /* Classification/segmentation outputs carry no per-detect
                     * confidence - the filter has no meaning for them. */
                    conf_semantics = AICAM_FALSE;
                    break;
            }
            if (conf_semantics && !pass) {
                LOG_SVC_INFO("Capture dropped by AI filter: best conf %u%% (threshold %u%%, labels '%s')",
                             (unsigned)best_conf, (unsigned)cu_cfg.ai_filter_threshold,
                             cu_cfg.ai_filter_labels);
                if (ai_filtered_out) {
                    *ai_filtered_out = AICAM_TRUE;
                }
                if (jpeg_copy && jpeg_buffer == jpeg_copy) {
                    buffer_free(jpeg_buffer);
                } else if (jpeg_buffer) {
                    device_service_camera_free_jpeg_buffer(jpeg_buffer);
                }
                jpeg_buffer = NULL;
                jpeg_copy = NULL;
                if (nn_owned) {
                    nn_result_release(&nn_result);
                    nn_owned = AICAM_FALSE;
                }
                g_capture_in_progress = AICAM_FALSE;
                return AICAM_OK;
            }
        }

        /* Build metadata now so the coordinator can freeze it. */
        jpegc_params_t jpeg_enc_param = {0};
        (void)device_service_camera_get_jpeg_params(&jpeg_enc_param);

        mqtt_image_metadata_t metadata = {0};
        mqtt_service_generate_image_id(metadata.image_id, "cam01");
        metadata.timestamp = rtc_get_timeStamp();
        metadata.format    = MQTT_IMAGE_FORMAT_JPEG;
        metadata.width     = jpeg_enc_param.ImageWidth;
        metadata.height    = jpeg_enc_param.ImageHeight;
        metadata.size      = (uint32_t)jpeg_size;
        metadata.quality   = jpeg_enc_param.ImageQuality;
        metadata.trigger_type = trigger_type;

        /* AI result -> JSON (for persistence) + mqtt_ai_result_t (for upload) */
        char *ai_json = NULL;
        mqtt_ai_result_t mqtt_ai_result = {0};
        mqtt_ai_result_t *ai_result_ptr = NULL;
        if (enable_ai && nn_result.is_valid) {
            cJSON *ai_json_root = nn_create_ai_result_json(&nn_result);
            if (ai_json_root) {
                ai_json = cJSON_PrintUnformatted(ai_json_root);
                cJSON_Delete(ai_json_root);
            }
            /* Build MQTT AI result struct for upload */
            nn_model_info_t model_info = {0};
            uint32_t inference_time_ms = 0;
            if (quick_snapshot_is_init()) {
                (void)quick_snapshot_wait_ai_info(&model_info);
                (void)quick_snapshot_get_ai_inference_time_ms(&inference_time_ms);
            } else {
                (void)ai_service_get_model_info(&model_info);
            }
            if (mqtt_service_init_ai_result(&mqtt_ai_result, &nn_result,
                                            model_info.name, model_info.version,
                                            inference_time_ms) == AICAM_OK) {
                ai_result_ptr = &mqtt_ai_result;
            }
        }

        /* "Store AI result image" toggle. When disabled, skip the bounding-box
         * overlay JPEG entirely. Previously only the sleep/wake (quick_capture)
         * path honored capture_storage_ai; the runtime path generated it
         * unconditionally, so AI result images kept being saved after the user
         * turned the switch off. */
        image_config_t img_cfg = {0};
        aicam_bool_t store_ai = (json_config_get_device_service_image_config(&img_cfg) == AICAM_OK)
                                ? img_cfg.capture_storage_ai : AICAM_FALSE;

        /* AI inference JPEG (bounding-box overlay) - get from quick_snapshot
         * (pre-generated during fast capture) or generate on the fly. */
        uint8_t *inf_jpeg = NULL;
        uint32_t inf_jpeg_size = 0;
        if (store_ai && enable_ai && nn_result.is_valid &&
            (nn_result.od.nb_detect > 0 || nn_result.mpe.nb_detect > 0)) {
            if (quick_snapshot_is_init()) {
                size_t sz = 0;
                if (quick_snapshot_wait_ai_jpeg(&inf_jpeg, &sz) == AICAM_OK &&
                    inf_jpeg && sz > 0) {
                    inf_jpeg_size = (uint32_t)sz;
                }
            } else {
                (void)generate_inference_image(jpeg_buffer, (uint32_t)jpeg_size,
                                               &nn_result, &inf_jpeg,
                                               &inf_jpeg_size);
            }
        }

        wakeup_source_type_t ws = system_service_get_wakeup_source_type();
        aicam_result_t coord_ret = upload_coordinator_enqueue_capture(
            jpeg_buffer, (uint32_t)jpeg_size,
            inf_jpeg, inf_jpeg_size,
            ai_json,
            ai_result_ptr,
            &metadata, trigger_type, ws);

        /* Free inference JPEG (owned by quick_snapshot/jpegc - use camera free) */
        if (inf_jpeg) {
            device_service_camera_free_jpeg_buffer(inf_jpeg);
        }
        if (ai_json) cJSON_free(ai_json);
        if (ai_result_ptr) {
            mqtt_service_release_ai_result(&mqtt_ai_result);
            ai_result_ptr = NULL;
        }
        if (nn_owned) {
            nn_result_release(&nn_result);
            nn_owned = AICAM_FALSE;
        }
        if (jpeg_copy && jpeg_buffer == jpeg_copy) {
            buffer_free(jpeg_buffer);
        } else {
            device_service_camera_free_jpeg_buffer(jpeg_buffer);
        }
        jpeg_buffer = NULL; jpeg_copy = NULL;

        uint64_t total_duration = rtc_get_uptime_ms() - total_start_time;
        if (coord_ret == AICAM_OK) {
            LOG_SVC_INFO("========== Capture enqueued to upload coordinator (mode=%d), total=%lu ms",
                         cu_cfg.mode, (unsigned long)total_duration);
        } else {
            LOG_SVC_ERROR("Capture coordinator enqueue failed: %d (%lu ms)",
                          coord_ret, (unsigned long)total_duration);
        }
        g_capture_in_progress = AICAM_FALSE;
        return coord_ret;
    }

    //store image to sd card if sd card is connected
    if(store_to_sd && device_service_storage_is_sd_connected()){
        step_start_time = rtc_get_uptime_ms();
        LOG_SVC_INFO("[TIMING] Step 1.1: Storing images to SD card...");
        uint32_t timestamp = (uint32_t)rtc_get_timeStamp();
        char filename[64];
        
        // Step 1.1.1: Store original image
        snprintf(filename, sizeof(filename), "image_%lu_%lu.jpg", timestamp, (unsigned long)frame_id);
        ret = sd_write_file(jpeg_buffer, jpeg_size, filename);
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        
        if(ret != AICAM_OK){
            LOG_SVC_ERROR("[TIMING] Step 1.1.1 FAILED: Store original image to sd card failed: %d (duration: %lu ms)", 
                         ret, (unsigned long)step_duration);
        } else {
            LOG_SVC_INFO("[TIMING] Step 1.1.1 COMPLETED: Original image stored to SD card (duration: %lu ms)", 
                        (unsigned long)step_duration);
        }

        // Step 1.1.2: Generate and store inference image if AI is enabled and has detections
        if (enable_ai && nn_result.is_valid && 
            (nn_result.od.nb_detect > 0 || nn_result.mpe.nb_detect > 0)) {
            uint8_t *inference_jpeg = NULL;
            uint32_t inference_jpeg_size = 0;

            if (quick_snapshot_is_init()) {
                ret = quick_snapshot_wait_ai_jpeg(&inference_jpeg, &jpeg_size_ret);
                if (ret == AICAM_OK && inference_jpeg && jpeg_size_ret > 0) {
                    inference_jpeg_size = (uint32_t)jpeg_size_ret;
                    snprintf(filename, sizeof(filename), "image_%lu_%lu_inference.jpg", timestamp, (unsigned long)frame_id);
                    aicam_result_t inference_ret = sd_write_file(inference_jpeg, inference_jpeg_size, filename);
                    step_end_time = rtc_get_uptime_ms();
                    step_duration = step_end_time - step_start_time;
                    
                    if (inference_ret != AICAM_OK) {
                        LOG_SVC_ERROR("[TIMING] Step 1.1.2 FAILED: Store inference image to sd card failed: %d (duration: %lu ms)", 
                                    inference_ret, (unsigned long)step_duration);
                    } else {
                        LOG_SVC_INFO("[TIMING] Step 1.1.2 COMPLETED: Inference image stored to SD card (duration: %lu ms)", 
                                    (unsigned long)step_duration);
                    }
                    
                    // Free inference JPEG buffer
                    device_service_camera_free_jpeg_buffer(inference_jpeg);
                } else {
                    LOG_SVC_WARN("[TIMING] Step 1.1.2 SKIPPED: Failed to generate inference image: %d (duration: %lu ms)", 
                                ret, (unsigned long)step_duration);
                }
            } else {
                jpeg_copy = buffer_calloc(1, jpeg_size);
                if (!jpeg_copy) {
                    LOG_SVC_WARN("Failed to allocate JPEG copy buffer");
                } else {
                    memcpy(jpeg_copy, jpeg_buffer, jpeg_size);
                }

                if (jpeg_copy) {
                    device_service_camera_free_jpeg_buffer(jpeg_buffer);
                    jpeg_buffer = jpeg_copy;
                    
                    step_start_time = rtc_get_uptime_ms();
                    LOG_SVC_INFO("[TIMING] Step 1.1.2: Generating inference image...");
                    ret = generate_inference_image(jpeg_buffer, jpeg_size, &nn_result, 
                                            &inference_jpeg, &inference_jpeg_size);
                    step_end_time = rtc_get_uptime_ms();
                    step_duration = step_end_time - step_start_time;
                    
                    if (ret == AICAM_OK && inference_jpeg && inference_jpeg_size > 0) {
                        snprintf(filename, sizeof(filename), "image_%lu_%lu_inference.jpg", timestamp, (unsigned long)frame_id);
                        aicam_result_t inference_ret = sd_write_file(inference_jpeg, inference_jpeg_size, filename);
                        step_end_time = rtc_get_uptime_ms();
                        step_duration = step_end_time - step_start_time;
                        
                        if (inference_ret != AICAM_OK) {
                            LOG_SVC_ERROR("[TIMING] Step 1.1.2 FAILED: Store inference image to sd card failed: %d (duration: %lu ms)", 
                                        inference_ret, (unsigned long)step_duration);
                        } else {
                            LOG_SVC_INFO("[TIMING] Step 1.1.2 COMPLETED: Inference image stored to SD card (duration: %lu ms)", 
                                        (unsigned long)step_duration);
                        }
                        
                        // Free inference JPEG buffer
                        device_service_camera_free_jpeg_buffer(inference_jpeg);
                    } else {
                        LOG_SVC_WARN("[TIMING] Step 1.1.2 SKIPPED: Failed to generate inference image: %d (duration: %lu ms)", 
                                    ret, (unsigned long)step_duration);
                    }
                }
            }
        }

        // Step 1.1.3: Generate and store inference JSON file if AI is enabled and has detections
        if (enable_ai && nn_result.is_valid && 
            (nn_result.od.nb_detect > 0 || nn_result.mpe.nb_detect > 0)) {
            char *json_buffer = NULL;
            uint32_t json_size = 0;
            
            step_start_time = rtc_get_uptime_ms();
            LOG_SVC_INFO("[TIMING] Step 1.1.3: Generating inference JSON...");
            ret = generate_inference_json(&nn_result, &json_buffer, &json_size);
            step_end_time = rtc_get_uptime_ms();
            step_duration = step_end_time - step_start_time;
            
            if (ret == AICAM_OK && json_buffer && json_size > 0) {
                snprintf(filename, sizeof(filename), "image_%lu_%lu_inference.json", timestamp, (unsigned long)frame_id);
                aicam_result_t json_ret = sd_write_file((const uint8_t *)json_buffer, json_size, filename);
                step_end_time = rtc_get_uptime_ms();
                step_duration = step_end_time - step_start_time;
                
                if (json_ret != AICAM_OK) {
                    LOG_SVC_ERROR("[TIMING] Step 1.1.3 FAILED: Store inference JSON to sd card failed: %d (duration: %lu ms)", 
                                 json_ret, (unsigned long)step_duration);
                } else {
                    LOG_SVC_INFO("[TIMING] Step 1.1.3 COMPLETED: Inference JSON stored to SD card (duration: %lu ms)", 
                                (unsigned long)step_duration);
                }
                
                // Free JSON buffer (allocated by cJSON_Print)
                cJSON_free(json_buffer);
            } else {
                LOG_SVC_WARN("[TIMING] Step 1.1.3 SKIPPED: Failed to generate inference JSON: %d (duration: %lu ms)", 
                            ret, (unsigned long)step_duration);
            }
        }
        
        LOG_SVC_INFO("[TIMING] Step 1.1 COMPLETED: All SD card storage operations finished");
    }

    // Validate capture result
    if (!jpeg_buffer) {
        LOG_SVC_ERROR("[TIMING] Validation FAILED: jpeg_buffer is NULL");
        g_capture_in_progress = AICAM_FALSE;
        return AICAM_ERROR;
    }
    if (jpeg_size == 0) {
        LOG_SVC_ERROR("[TIMING] Validation FAILED: jpeg_size is 0");
        if (jpeg_copy && jpeg_buffer == jpeg_copy) {
            buffer_free(jpeg_buffer);
        } else {
            device_service_camera_free_jpeg_buffer(jpeg_buffer);
        }
        jpeg_buffer = NULL;
        jpeg_copy = NULL;
        g_capture_in_progress = AICAM_FALSE;
        return AICAM_ERROR;
    }

    // Step 2: Prepare metadata
    step_start_time = rtc_get_uptime_ms();
    LOG_SVC_INFO("[TIMING] Step 2: Preparing metadata...");
    jpegc_params_t jpeg_enc_param = {0};
    ret = device_service_camera_get_jpeg_params(&jpeg_enc_param);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("[TIMING] Step 2 FAILED: Failed to get jpeg parameters: %d", ret);
        if (jpeg_copy && jpeg_buffer == jpeg_copy) {
            buffer_free(jpeg_buffer);
        } else {
            device_service_camera_free_jpeg_buffer(jpeg_buffer);
        }
        jpeg_buffer = NULL;
        jpeg_copy = NULL;
        g_capture_in_progress = AICAM_FALSE;
        return ret;
    }

    mqtt_image_metadata_t metadata = {0};
    mqtt_service_generate_image_id(metadata.image_id, "cam01");
    metadata.timestamp = rtc_get_timeStamp();
    metadata.format = MQTT_IMAGE_FORMAT_JPEG;
    metadata.width = jpeg_enc_param.ImageWidth;
    metadata.height = jpeg_enc_param.ImageHeight;
    metadata.size = (uint32_t)jpeg_size;
    metadata.quality = jpeg_enc_param.ImageQuality;
    metadata.trigger_type = trigger_type;
    step_end_time = rtc_get_uptime_ms();
    step_duration = step_end_time - step_start_time;
    LOG_SVC_INFO("[TIMING] Step 2 COMPLETED: Metadata prepared (duration: %lu ms)", 
                 (unsigned long)step_duration);

    // Step 3: Prepare AI result (if enabled and valid)
    step_start_time = rtc_get_uptime_ms();
    LOG_SVC_INFO("[TIMING] Step 3: Preparing AI result...");
    mqtt_ai_result_t mqtt_ai_result = {0};
    mqtt_ai_result_t *ai_result_ptr = NULL;
    
    if (enable_ai && nn_result.is_valid) {
        nn_model_info_t model_info = {0};
        aicam_result_t ai_info_ret = ai_service_get_model_info(&model_info);
        if (ai_info_ret != AICAM_OK) {
            LOG_SVC_ERROR("[TIMING] Step 3 WARNING: Failed to get AI model info: %d, using defaults", ai_info_ret);
            // Use default values if model info retrieval fails
            strncpy(model_info.name, "unknown", sizeof(model_info.name) - 1);
            strncpy(model_info.version, "1.0", sizeof(model_info.version) - 1);
        }
        
        LOG_SVC_INFO("[TIMING] Step 3: Initializing AI result (model: %s, version: %s)...", 
                     model_info.name, model_info.version);
        aicam_result_t ai_result_ret = mqtt_service_init_ai_result(&mqtt_ai_result, &nn_result, 
                                                                    model_info.name, model_info.version, 50);
        if (ai_result_ret != AICAM_OK) {
            LOG_SVC_ERROR("[TIMING] Step 3 WARNING: Failed to init AI result: %d, continuing without AI result", 
                         ai_result_ret);
            ai_result_ptr = NULL;
        } else {
            ai_result_ptr = &mqtt_ai_result;
        }
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        LOG_SVC_INFO("[TIMING] Step 3 COMPLETED: AI inference result %s (duration: %lu ms)", 
                     ai_result_ptr ? "included" : "failed", (unsigned long)step_duration);
    } else {
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        LOG_SVC_INFO("[TIMING] Step 3 COMPLETED: AI result skipped (duration: %lu ms)", 
                     (unsigned long)step_duration);
    }

    aicam_result_t upload_result = AICAM_ERROR;
    aicam_bool_t mqtt_uploaded = AICAM_FALSE;
    aicam_bool_t webhook_succeeded = AICAM_FALSE;
    aicam_bool_t mqtt_available = mqtt_service_is_running();
    aicam_bool_t metadata_only = (mqtt_service_get_report_content() == MQTT_REPORT_CONTENT_METADATA_ONLY);

    step_start_time = rtc_get_uptime_ms();

    if (!mqtt_available) {
        LOG_SVC_INFO("[TIMING] Step 3.1 SKIPPED: MQTT service not running - skip to webhook/SD");
    } else if (g_fast_fail_mqtt_policy) {
        if (!mqtt_service_is_connected()) {
            LOG_SVC_INFO("[TIMING] Step 3.1 FAST-FAIL: MQTT not connected - skip MQTT, try webhook/SD");
            mqtt_available = AICAM_FALSE;
        }
    } else {
        LOG_SVC_INFO("[TIMING] Step 3.1: Checking MQTT network connection...");
        uint32_t current_flags = service_get_ready_flags();
        LOG_SVC_INFO("[TIMING] Step 3.1: Current service flags: 0x%08X, MQTT_NET_CONNECTED: %s",
                     current_flags, (current_flags & MQTT_NET_CONNECTED) ? "YES" : "NO");
        aicam_result_t result = service_wait_for_ready(MQTT_NET_CONNECTED, AICAM_TRUE, 40000);
        if (result != AICAM_OK) {
            LOG_SVC_INFO("[TIMING] Step 3.1 FAILED: MQTT network not ready: %d - skip MQTT, try webhook/SD", result);
            LOG_SVC_INFO("[TIMING] Step 3.1: Final service flags: 0x%08X", service_get_ready_flags());
            mqtt_available = AICAM_FALSE;
        }
    }

    step_end_time = rtc_get_uptime_ms();
    step_duration = step_end_time - step_start_time;
    LOG_SVC_INFO("[TIMING] Step 3.1 COMPLETED: duration: %lu ms", (unsigned long)step_duration);

    // Step 4: Check MQTT connection and upload
    step_start_time = rtc_get_uptime_ms();
    if (mqtt_available && mqtt_service_is_connected()) {
        LOG_SVC_INFO("[TIMING] MQTT connected - publishing report");
        
        // Determine upload method based on image size
        const uint32_t size_threshold = 1024 * 1024; // 1MB
        int mqtt_result;
        uint64_t upload_start_time = rtc_get_uptime_ms();
        
        if (metadata_only) {
            // Metadata-only report - metadata + AI result without the image payload
            LOG_SVC_INFO("[TIMING] Report content is metadata_only - publishing without image");
            mqtt_result = mqtt_service_publish_ai_result(
                NULL, // Use default topic
                &metadata,
                ai_result_ptr,
                -1 // Use default QoS
            );
            uint64_t upload_end_time = rtc_get_uptime_ms();
            uint64_t upload_duration = upload_end_time - upload_start_time;

            if (mqtt_result >= 0) {
                LOG_SVC_INFO("[TIMING] Metadata-only report published successfully (msg_id: %d, upload duration: %lu ms)",
                            mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_OK;
                mqtt_uploaded = AICAM_TRUE;
            } else {
                LOG_SVC_ERROR("[TIMING] Metadata-only report publish failed: %d (upload duration: %lu ms)",
                             mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_ERROR;
            }
        } else if (jpeg_size < size_threshold) {
            // Small image - single upload
            LOG_SVC_INFO("[TIMING] Using single upload (size: %u bytes)", jpeg_size);
            mqtt_result = mqtt_service_publish_image_with_ai(
                NULL, // Use default topic
                jpeg_buffer,
                jpeg_size,
                &metadata,
                ai_result_ptr
            );
            uint64_t upload_end_time = rtc_get_uptime_ms();
            uint64_t upload_duration = upload_end_time - upload_start_time;

            if (mqtt_result >= 0) {
                LOG_SVC_INFO("[TIMING] Image uploaded successfully (msg_id: %d, upload duration: %lu ms)",
                            mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_OK;
                mqtt_uploaded = AICAM_TRUE;
            } else {
                LOG_SVC_ERROR("[TIMING] Image upload failed: %d (upload duration: %lu ms)", 
                             mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_ERROR;
            }
        } else {
            // Large image - chunked upload
            uint32_t actual_chunk_size = (chunk_size > 0) ? chunk_size : (100 * 1024); // Default 100KB
            LOG_SVC_INFO("[TIMING] Using chunked upload (size: %u bytes, chunk: %u bytes)", 
                        jpeg_size, actual_chunk_size);
            
            mqtt_result = mqtt_service_publish_image_chunked(
                NULL,
                jpeg_buffer,
                jpeg_size,
                &metadata,
                ai_result_ptr,
                actual_chunk_size
            );
            uint64_t upload_end_time = rtc_get_uptime_ms();
            uint64_t upload_duration = upload_end_time - upload_start_time;

            if (mqtt_result > 0) {
                LOG_SVC_INFO("[TIMING] Image uploaded in %d chunks (upload duration: %lu ms)",
                            mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_OK;
                mqtt_uploaded = AICAM_TRUE;
            } else {
                LOG_SVC_ERROR("[TIMING] Chunked upload failed: %d (upload duration: %lu ms)", 
                             mqtt_result, (unsigned long)upload_duration);
                upload_result = AICAM_ERROR;
            }
        }
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        LOG_SVC_INFO("[TIMING] Step 4 COMPLETED: MQTT upload finished (duration: %lu ms)",
                     (unsigned long)step_duration);
    } else {
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        LOG_SVC_INFO("[TIMING] Step 4 SKIPPED: MQTT not available (duration: %lu ms)",
                     (unsigned long)step_duration);
    }

    // Step 4.5: Webhook push (non-blocking, fire-and-forget)
    {
        aicam_bool_t wh_enabled = webhook_service_is_enabled();
        LOG_SVC_INFO("[TIMING] Step 4.5: webhook enabled=%d, jpeg_buffer=%p, jpeg_copy=%p",
                     wh_enabled, (void *)jpeg_buffer, (void *)jpeg_copy);

        if (wh_enabled && jpeg_buffer) {
            /* Webhook task uses buffer_free() to release jpeg_data, so the buffer
             * must be a buffer_calloc allocation.  If jpeg_buffer is still the
             * camera driver's buffer (jpeg_copy == NULL), make a heap copy and
             * return the camera buffer immediately. */
            if (!jpeg_copy) {
                LOG_SVC_INFO("[TIMING] Step 4.5: copying jpeg (%d bytes) for webhook push", jpeg_size);
                uint8_t *wh_buf = buffer_calloc(1, jpeg_size);
                if (wh_buf) {
                    memcpy(wh_buf, jpeg_buffer, jpeg_size);
                    device_service_camera_free_jpeg_buffer(jpeg_buffer);
                    jpeg_buffer = wh_buf;
                    jpeg_copy = wh_buf;
                } else {
                    LOG_SVC_WARN("Webhook: failed to copy jpeg for push (size=%d)", jpeg_size);
                }
            }

            // Only push if buffer is confirmed to be a buffer_calloc allocation
            LOG_SVC_INFO("[TIMING] Step 4.5: buffer check: jpeg_buffer=%p, jpeg_copy=%p, equal=%d",
                         (void *)jpeg_buffer, (void *)jpeg_copy,
                         (jpeg_buffer && jpeg_copy && jpeg_buffer == jpeg_copy));
            if (jpeg_buffer && jpeg_copy && jpeg_buffer == jpeg_copy) {
                aicam_result_t wh_ret = webhook_service_push_capture(
                    jpeg_buffer, (uint32_t)jpeg_size, &metadata, ai_result_ptr);
                LOG_SVC_INFO("[TIMING] Step 4.5: push_capture returned %d", wh_ret);
                if (wh_ret == AICAM_OK) {
                    // Ownership transferred to webhook task - skip cleanup in Step 5
                    jpeg_buffer = NULL;
                    upload_result = AICAM_OK;
                    webhook_succeeded = AICAM_TRUE;
                }
            }
        } else {
            LOG_SVC_INFO("[TIMING] Step 4.5 SKIPPED: enabled=%d, jpeg_buffer=%p",
                         wh_enabled, (void *)jpeg_buffer);
        }
    }

    // Step 4.6: Wait for webhook push to complete (needed for sleep wake-up)
    if (!jpeg_buffer && webhook_service_is_enabled()) {
        step_start_time = rtc_get_uptime_ms();
        /* Worst case: 10s network wait + 15s HTTP timeout = 25s */
        aicam_result_t wh_wait = webhook_service_wait_pending(30000);
        step_end_time = rtc_get_uptime_ms();
        step_duration = step_end_time - step_start_time;
        LOG_SVC_INFO("[TIMING] Step 4.6: Webhook wait %s (duration: %lu ms)",
                     wh_wait == AICAM_OK ? "completed" : "timed out",
                     (unsigned long)step_duration);
    } else if (jpeg_buffer) {
        LOG_SVC_INFO("[TIMING] Step 4.6 SKIPPED: push was not queued (jpeg_buffer=%p)", (void *)jpeg_buffer);
    }

    // Step 5: Cleanup
    step_start_time = rtc_get_uptime_ms();
    LOG_SVC_INFO("[TIMING] Step 5: Cleaning up...");
    if (jpeg_buffer) {
        if (jpeg_copy && jpeg_buffer == jpeg_copy) {
            buffer_free(jpeg_buffer);
        } else {
            device_service_camera_free_jpeg_buffer(jpeg_buffer);
        }
    }
    jpeg_buffer = NULL;
    jpeg_copy = NULL;
    step_end_time = rtc_get_uptime_ms();
    step_duration = step_end_time - step_start_time;
    LOG_SVC_INFO("[TIMING] Step 5 COMPLETED: Cleanup finished (duration: %lu ms)", 
                 (unsigned long)step_duration);

    // Step 6: Wait for MQTT publish confirmation (only if MQTT upload was performed)
    if (mqtt_uploaded) {
        step_start_time = rtc_get_uptime_ms();
        LOG_SVC_INFO("[TIMING] Step 6: Waiting for publish confirmation...");

        // Calculate dynamic timeout based on the size actually published
        // Base timeout: 5s + 2s per 10KB of data
        // (metadata-only reports are KB-scale JSON, covered by the base timeout)
        uint32_t published_size = metadata_only ? 0 : jpeg_size;
        uint32_t puback_timeout = 5000 + (published_size / 10240) * 2000;
        if (puback_timeout > 60000) {
            puback_timeout = 60000;  // Cap at 60 seconds max
        }
        LOG_SVC_DEBUG("[TIMING] PUBACK timeout: %u ms (based on %u bytes)", puback_timeout, published_size);

        if(mqtt_service_wait_for_event(MQTT_EVENT_PUBLISHED, AICAM_TRUE, puback_timeout) != AICAM_OK){
            LOG_SVC_ERROR("[TIMING] Step 6 FAILED: Wait for published event failed");
            if (!webhook_succeeded) {
                upload_result = AICAM_ERROR;
            }
        } else {
            step_end_time = rtc_get_uptime_ms();
            step_duration = step_end_time - step_start_time;
            LOG_SVC_INFO("[TIMING] Step 6 COMPLETED: Publish confirmation received (duration: %lu ms)",
                         (unsigned long)step_duration);
        }
    }

    // Calculate and print total duration
    uint64_t total_end_time = rtc_get_uptime_ms();
    uint64_t total_duration = total_end_time - total_start_time;

    printf("task end time %lu ms\r\n", (unsigned long)total_end_time);
    
    if (upload_result == AICAM_OK) {
        LOG_SVC_INFO("========== Image capture and upload completed successfully ==========");
        LOG_SVC_INFO("[TIMING] TOTAL DURATION: %lu ms (%.2f seconds)", 
                     (unsigned long)total_duration, total_duration / 1000.0f);
    } else {
        LOG_SVC_ERROR("========== Image capture and upload failed: %d ==========", upload_result);
        LOG_SVC_ERROR("[TIMING] TOTAL DURATION: %lu ms (%.2f seconds)", 
                     (unsigned long)total_duration, total_duration / 1000.0f);
    }

    g_capture_in_progress = AICAM_FALSE;
    return upload_result;
}

/**
 * @brief PIR status command: Show PIR sensor status and configuration
 * @param argc Argument count
 * @param argv Argument vector
 * @return 0 on success, negative on error
 */
static int pir_status_cmd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        LOG_SVC_ERROR("System service not initialized");
        return -1;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    // Get PIR value
    uint32_t pir_value = u0_module_get_pir_value_ex();
    
    // Get wakeup flag
    uint32_t wakeup_flag = u0_module_get_wakeup_flag_ex();
    
    // Get work config
    work_mode_config_t work_config;
    aicam_result_t ret = system_controller_get_work_config(controller, &work_config);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get work config: %d", ret);
        return -1;
    }
    
    // Get wakeup source config
    wakeup_source_config_t pir_wakeup_config;
    ret = system_service_get_wakeup_source_config(WAKEUP_SOURCE_PIR, &pir_wakeup_config);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get PIR wakeup source config: %d", ret);
        return -1;
    }
    
    LOG_SVC_INFO("=== PIR Sensor Status ===");
    LOG_SVC_INFO("Current PIR value: %u (1=motion detected)", pir_value);
    LOG_SVC_INFO("PIR trigger enabled: %s", work_config.pir_trigger.enable ? "YES" : "NO");
    LOG_SVC_INFO("Wakeup source enabled: %s", pir_wakeup_config.enabled ? "YES" : "NO");
    LOG_SVC_INFO("Low power supported: %s", pir_wakeup_config.low_power_supported ? "YES" : "NO");
    LOG_SVC_INFO("Full speed supported: %s", pir_wakeup_config.full_speed_supported ? "YES" : "NO");
    LOG_SVC_INFO("Debounce time: %u ms", pir_wakeup_config.debounce_ms);
    
    // Check wakeup flags
    if (wakeup_flag & PWR_WAKEUP_FLAG_VALID) {
        LOG_SVC_INFO("Last wakeup flag: 0x%08X", wakeup_flag);
        if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_RISING) {
            LOG_SVC_INFO("  - PIR rising edge wakeup");
        }
        if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_FALLING) {
            LOG_SVC_INFO("  - PIR falling edge wakeup");
        }
        if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_HIGH) {
            LOG_SVC_INFO("  - PIR high level wakeup");
        }
        if (wakeup_flag & PWR_WAKEUP_FLAG_PIR_LOW) {
            LOG_SVC_INFO("  - PIR low level wakeup");
        }
    } else {
        LOG_SVC_INFO("No valid wakeup flag (cold boot)");
    }
    
    // Get power mode
    power_mode_config_t power_config;
    ret = system_controller_get_power_config(controller, &power_config);
    if (ret == AICAM_OK) {
        LOG_SVC_INFO("Current power mode: %s", 
                     power_config.current_mode == POWER_MODE_LOW_POWER ? "LOW_POWER" : "FULL_SPEED");
    }
    
    LOG_SVC_INFO("=========================");
    
    return 0;
}

/**
 * @brief PIR test command: Test PIR sensor reading
 * @param argc Argument count
 * @param argv Argument vector
 * @return 0 on success, negative on error
 */
static int pir_test_cmd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    
    LOG_SVC_INFO("=== PIR Sensor Test ===");
    LOG_SVC_INFO("Reading PIR value (from cache)...");
    uint32_t pir_value_cache = u0_module_get_pir_value_ex();
    LOG_SVC_INFO("PIR value (cache): %u", pir_value_cache);
    
    LOG_SVC_INFO("Reading PIR value (from U0 chip)...");
    uint32_t pir_value = 0;
    int ret = u0_module_get_pir_value(&pir_value);
    if (ret == 0) {
        LOG_SVC_INFO("PIR value (U0): %u", pir_value);
    } else {
        LOG_SVC_ERROR("Failed to read PIR value from U0: %d", ret);
        return -1;
    }
    
    LOG_SVC_INFO("PIR test completed");
    LOG_SVC_INFO("======================");
    
    return 0;
}

/**
 * @brief PIR configuration command: Configure PIR sensor parameters
 * @param argc Argument count
 * @param argv Argument vector
 * @return 0 on success, negative on error
 */
static int pir_cfg_cmd(int argc, char **argv)
{
    if (argc < 2) {
        LOG_SVC_INFO("Usage: pir_cfg [sensitivity] [ignore_time] [pulse_count] [window_time]");
        LOG_SVC_INFO("  sensitivity:  Sensitivity level (recommended >30, default: 77 = outdoor 40%%)");
        LOG_SVC_INFO("  ignore_time:  Ignore time after interrupt (0-15, default: 7 = 4s)");
        LOG_SVC_INFO("  pulse_count:  Pulse count register 0-3 (actual pulses = value+1; default: 1 = 2 pulses)");
        LOG_SVC_INFO("  window_time:  Window time (0-3, default: 1 = 4s)");
        LOG_SVC_INFO("Example: pir_cfg 77 7 1 1");
        return 0;
    }
    
    ms_bridging_pir_cfg_t pir_cfg = {0};
    
    // Parse arguments
    if (argc >= 2) {
        pir_cfg.sensitivity_level = (uint8_t)atoi(argv[1]);
    }
    if (argc >= 3) {
        pir_cfg.ignore_time_s = (uint8_t)atoi(argv[2]);
    }
    if (argc >= 4) {
        pir_cfg.pulse_count = (uint8_t)atoi(argv[3]);
    }
    if (argc >= 5) {
        pir_cfg.window_time_s = (uint8_t)atoi(argv[4]);
    }
    
    // Set default values if not provided (室外抗干扰 / first web preset)
    if (pir_cfg.sensitivity_level == 0) pir_cfg.sensitivity_level = 77;
    if (pir_cfg.ignore_time_s == 0 && argc < 3) pir_cfg.ignore_time_s = 7;
    if (pir_cfg.pulse_count == 0 && argc < 4) pir_cfg.pulse_count = 1;
    if (pir_cfg.window_time_s == 0 && argc < 5) pir_cfg.window_time_s = 1;
    
    pir_cfg.motion_enable = 1;
    pir_cfg.interrupt_src = 0;
    pir_cfg.volt_select = 0;
    pir_cfg.reserved1 = 0;
    pir_cfg.reserved2 = 0;
    
    LOG_SVC_INFO("Configuring PIR sensor:");
    LOG_SVC_INFO("  Sensitivity: %u", pir_cfg.sensitivity_level);
    LOG_SVC_INFO("  Ignore time: %u (%.1f seconds)", pir_cfg.ignore_time_s, 
                 0.5 + 0.5 * pir_cfg.ignore_time_s);
    LOG_SVC_INFO("  Pulse count: %u", pir_cfg.pulse_count);
    LOG_SVC_INFO("  Window time: %u (%.0f seconds)", pir_cfg.window_time_s, 
                 2.0 + 2.0 * pir_cfg.window_time_s);
    
    int ret = u0_module_cfg_pir(&pir_cfg);
    if (ret == 0) {
        LOG_SVC_INFO("PIR sensor configured successfully");
    } else {
        LOG_SVC_ERROR("Failed to configure PIR sensor: %d", ret);
        return -1;
    }
    
    return 0;
}

/**
 * @brief PIR wakeup test command: Test PIR wakeup configuration
 * @param argc Argument count
 * @param argv Argument vector
 * @return 0 on success, negative on error
 */
static int pir_wakeup_test_cmd(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        LOG_SVC_ERROR("System service not initialized");
        return -1;
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    LOG_SVC_INFO("=== PIR Wakeup Test ===");
    
    // Check current configuration
    work_mode_config_t work_config;
    aicam_result_t ret = system_controller_get_work_config(controller, &work_config);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get work config: %d", ret);
        return -1;
    }
    
    wakeup_source_config_t pir_wakeup_config;
    ret = system_service_get_wakeup_source_config(WAKEUP_SOURCE_PIR, &pir_wakeup_config);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get PIR wakeup source config: %d", ret);
        return -1;
    }
    
    power_mode_config_t power_config;
    ret = system_controller_get_power_config(controller, &power_config);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to get power config: %d", ret);
        return -1;
    }
    
    LOG_SVC_INFO("Current configuration:");
    LOG_SVC_INFO("  PIR trigger enabled: %s", work_config.pir_trigger.enable ? "YES" : "NO");
    LOG_SVC_INFO("  Wakeup source enabled: %s", pir_wakeup_config.enabled ? "YES" : "NO");
    LOG_SVC_INFO("  Power mode: %s", 
                 power_config.current_mode == POWER_MODE_LOW_POWER ? "LOW_POWER" : "FULL_SPEED");
    LOG_SVC_INFO("  Low power supported: %s", pir_wakeup_config.low_power_supported ? "YES" : "NO");
    LOG_SVC_INFO("  Full speed supported: %s", pir_wakeup_config.full_speed_supported ? "YES" : "NO");
    
    // Check if PIR wakeup would be enabled
    bool would_be_enabled = false;
    if (power_config.current_mode == POWER_MODE_LOW_POWER) {
        would_be_enabled = (work_config.pir_trigger.enable &&
                           pir_wakeup_config.enabled &&
                           pir_wakeup_config.low_power_supported);
    } else {
        would_be_enabled = (work_config.pir_trigger.enable &&
                           pir_wakeup_config.enabled &&
                           pir_wakeup_config.full_speed_supported);
    }
    
    LOG_SVC_INFO("PIR wakeup would be enabled: %s", would_be_enabled ? "YES" : "NO");
    
    if (!would_be_enabled) {
        LOG_SVC_WARN("PIR wakeup is not enabled. Reasons:");
        if (!work_config.pir_trigger.enable) {
            LOG_SVC_WARN("  - PIR trigger is disabled in work mode config");
        }
        if (!pir_wakeup_config.enabled) {
            LOG_SVC_WARN("  - Wakeup source is disabled");
        }
        if (power_config.current_mode == POWER_MODE_LOW_POWER && !pir_wakeup_config.low_power_supported) {
            LOG_SVC_WARN("  - PIR is not supported in low power mode");
        }
        if (power_config.current_mode == POWER_MODE_FULL_SPEED && !pir_wakeup_config.full_speed_supported) {
            LOG_SVC_WARN("  - PIR is not supported in full speed mode");
        }
    }
    
    LOG_SVC_INFO("======================");
    
    return 0;
}

/**
 * @brief Sleep command: Enter sleep mode immediately
 * @param argc Argument count
 * @param argv Argument vector
 * @return 0 on success, negative on error
 */
static int sleep_cmd(int argc, char **argv)
{
    uint32_t sleep_duration = 0;
    
    if (!g_system_service_ctx.is_initialized || !g_system_service_ctx.controller) {
        LOG_SVC_ERROR("System service not initialized");
        return -1;
    }
    
    // Parse optional sleep duration argument
    if (argc >= 2) {
        sleep_duration = (uint32_t)atoi(argv[1]);
        if (sleep_duration == 0) {
            LOG_SVC_WARN("Invalid sleep duration, using 0 (no timing wakeup)");
        }
    }
    
    system_controller_t *controller = g_system_service_ctx.controller;
    
    // Get current configuration for logging
    power_mode_config_t power_config;
    aicam_result_t ret = system_controller_get_power_config(controller, &power_config);
    if (ret != AICAM_OK) {
        LOG_SVC_WARN("Failed to get power config: %d", ret);
    }
    
    work_mode_config_t work_config;
    ret = system_controller_get_work_config(controller, &work_config);
    if (ret != AICAM_OK) {
        LOG_SVC_WARN("Failed to get work config: %d", ret);
    }
    
    LOG_SVC_INFO("=== Entering Sleep Mode ===");
    LOG_SVC_INFO("Power mode: %s", 
                 power_config.current_mode == POWER_MODE_LOW_POWER ? "LOW_POWER" : "FULL_SPEED");
    LOG_SVC_INFO("PIR trigger enabled: %s", work_config.pir_trigger.enable ? "YES" : "NO");
    LOG_SVC_INFO("Remote trigger enabled: %s", work_config.remote_trigger.enable ? "YES" : "NO");
    LOG_SVC_INFO("Timer trigger enabled: %s", work_config.timer_trigger.enable ? "YES" : "NO");
    if (sleep_duration > 0) {
        LOG_SVC_INFO("Sleep duration: %u seconds", sleep_duration);
    } else {
        LOG_SVC_INFO("Sleep duration: 0 (no timing wakeup)");
    }
    LOG_SVC_INFO("===========================");
    
    // Enter sleep mode
    ret = system_service_enter_sleep(sleep_duration);
    if (ret != AICAM_OK) {
        LOG_SVC_ERROR("Failed to enter sleep mode: %d", ret);
        return -1;
    }
    
    // Note: System will sleep after this point, so this message may not be printed
    LOG_SVC_INFO("Sleep command executed successfully");
    
    return 0;
}

/**
 * @brief Register PIR debug commands
 */
void system_service_pir_debug_register_commands(void)
{
    static const debug_cmd_reg_t pir_debug_cmd_table[] = {
        { "pir_status", "Show PIR sensor status and configuration", pir_status_cmd },
        { "pir_test", "Test PIR sensor reading", pir_test_cmd },
        { "pir_cfg", "Configure PIR sensor parameters (usage: pir_cfg [sensitivity] [ignore_time] [pulse_count] [window_time])", pir_cfg_cmd },
        { "pir_wakeup_test", "Test PIR wakeup configuration", pir_wakeup_test_cmd },
        { "sleep", "Enter sleep mode immediately (usage: sleep [duration_seconds])", sleep_cmd },
    };
    
    for (int i = 0; i < (int)(sizeof(pir_debug_cmd_table) / sizeof(pir_debug_cmd_table[0])); i++) {
        debug_register_commands(&pir_debug_cmd_table[i], 1);
    }
    
    LOG_SVC_INFO("PIR debug commands registered");
}

