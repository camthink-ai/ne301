/**
 * @file json_config_mgr.h
 * @brief AI Camera JSON Configuration Management System Header File
 * @details JSON configuration management system based on storage interface, supporting parsing, saving, validation and other functions
 */

 #ifndef JSON_CONFIG_MGR_H
 #define JSON_CONFIG_MGR_H
 
 #include "aicam_types.h"
 #include "storage.h"
 #include <stdint.h>
 #include <stdbool.h>
 #include <stddef.h>
 #include "ms_mqtt_client.h"
 #include "netif_manager.h"
#include "isp_services.h"
 
 #ifdef __cplusplus
 extern "C" {
 #endif
 
 #define IO_TRIGGER_MAX 2
 #define MAX_TOPIC_LENGTH 128
 
 /* ==================== Configuration Data Structure Definitions ==================== */
 
 // Debug configuration structure
 typedef struct {
     aicam_bool_t ai_enabled;       // AI inference switch
     aicam_bool_t ai_1_active;      // AI_1 active switch
     uint32_t confidence_threshold;             // Confidence threshold 0-100
     uint32_t nms_threshold;                    // NMS threshold 0-100
     aicam_bool_t overlay_results;  // Draw AI results onto encoded frames
     uint32_t inference_interval_ms;            // AI inference pacing interval in ms (0 = every frame)
 } ai_debug_config_t;
 
typedef struct {
    // Basic device information
    char device_name[64];                    // Device name
    char mac_address[18];                    // MAC address
    char serial_number[32];                  // SN serial number
    char hardware_version[32];               // Hardware version
    char software_version[32];               // Software version
    char camera_module[64];                  // Camera module info
    char extension_modules[128];             // Extension modules (placeholder)
    char storage_card_info[128];             // Storage card info
    float storage_usage_percent;             // Storage usage percentage
    char power_supply_type[32];              // Power supply type (Battery/External)
    float battery_percent;                   // Battery percentage (only valid for battery power)
    char communication_type[64];             // Current communication type
} device_info_config_t;
 
 typedef struct {
     uint32_t pin_number; // or other identifier
     aicam_bool_t enable;
     aicam_bool_t input_enable;
     aicam_bool_t output_enable;
     aicam_trigger_type_t input_trigger_type;
     aicam_trigger_type_t output_trigger_type;
 } io_trigger_config_t;

/** What kind of device drives the PIR wake input. */
typedef enum {
    AICAM_PIR_DEVICE_PIR = 0,  /* Digital PIR conditioning IC: chip-level config
                                  (sensitivity/anti-jamming) applies, any INT
                                  pulse means motion */
    AICAM_PIR_DEVICE_IO  = 1,  /* Plain IO signal: no chip config, the wake edge
                                  comes from trigger_type only */
} aicam_pir_device_type_t;

 typedef struct {
     aicam_bool_t enable;
     uint32_t pin_number;
     aicam_trigger_type_t trigger_type;
     aicam_pir_device_type_t device_type;  // PIR chip vs plain IO signal on the wake input
     // PIR sensor configuration parameters (device_type == PIR only)
     uint8_t sensitivity_level;  // Sensitivity level (recommended >30, smaller value means more sensitive)
     uint8_t ignore_time_s;      // Ignore time after interrupt (0-15, actual time = 0.5 + 0.5 * value seconds)
     uint8_t pulse_count;        // Pulse count (1-4, actual count = value + 1)
     uint8_t window_time_s;      // Window time (0-3, actual time = 2 + 2 * value seconds)
     aicam_bool_t disable_in_preview;  // Disable PIR capture during preview (default: false)
} pir_trigger_config_t;
 
 typedef struct {
     aicam_bool_t enable;
     aicam_timer_capture_mode_t capture_mode;
     uint32_t interval_sec;
     uint32_t time_node_count;
     uint32_t time_node[10]; // 10 time nodes
     uint8_t weekdays[10]; // 0: all days, 1: Monday, 2: Tuesday, 3: Wednesday, 4: Thursday, 5: Friday, 6: Saturday, 7: Sunday
     aicam_timer_interval_mode_t interval_mode; // 0=normal (immediate), 1=scheduled (from start_time)
     uint32_t start_time;                       // Seconds since midnight, only for scheduled mode
     uint32_t end_time;                         // Seconds since midnight, scheduled mode daily window end.
                                                // Window is CLOSED [start, end]. May be < start_time (wraps
                                                // past midnight; 00:00 with start > 0 ends at midnight).
                                                // Only normal mode stores end == start (its full-day
                                                // representation); the scheduled API rejects an equal pair.
                                                // Legacy NVS without this key is migrated (one-shot) at
                                                // load to a full-day window (end = start - 60s).
     uint32_t anchor_time;                      // Normal interval mode: daily grid anchor, seconds since
                                                // midnight. The rolling window [anchor, anchor+24h)
                                                // crosses midnight — nodes keep flowing past 00:00
                                                // (anchor 11:00 with a 5h interval -> 11:00 16:00 21:00
                                                // 02:00 07:00, all one window); a new window opens at
                                                // the NEXT anchor instant, never at midnight. 0 = not
                                                // yet stamped (apply stamps it with the current
                                                // time-of-day); midnight is stored as 86400 so it is
                                                // not mistaken for unset. Identical math to scheduled
                                                // mode with a full-day window.
 } timer_trigger_config_t;

 typedef struct {
    aicam_bool_t enable;
 } remote_trigger_config_t;
 
 
 typedef struct {
     aicam_bool_t enable;
 } image_mode_config_t;

 typedef struct {
    io_trigger_config_t io_trigger[IO_TRIGGER_MAX];
    timer_trigger_config_t timer_trigger;
    pir_trigger_config_t pir_trigger;
    remote_trigger_config_t remote_trigger;
 } trigger_config_t;
 
typedef struct {
    aicam_bool_t enable;                    // Video stream mode enable
    char rtsp_server_url[256];              // RTSP URL (reserved)
    
    // RTMP configuration
    aicam_bool_t rtmp_enable;               // RTMP streaming enable
    char rtmp_url[256];                     // RTMP server URL
    char rtmp_stream_key[128];              // Stream key

    // RTSP server configuration
    aicam_bool_t rtsp_enable;               // RTSP service enable
    uint16_t rtsp_port;                     // RTSP listen port (default 554)
    char rtsp_auth_mode[16];                // Auth mode: "none" or "digest"
    char rtsp_username[64];                 // Auth username
    char rtsp_password[64];                 // Auth password
} video_stream_mode_config_t;
 
// Work mode configuration structure
typedef struct {
    aicam_work_mode_t work_mode;                  // Work mode
    image_mode_config_t image_mode;
    video_stream_mode_config_t video_stream_mode;
    io_trigger_config_t io_trigger[IO_TRIGGER_MAX];
    timer_trigger_config_t timer_trigger;
    pir_trigger_config_t pir_trigger;
    remote_trigger_config_t remote_trigger;
} work_mode_config_t;

/**
 * @brief Network scan result
 */
typedef struct {
    char ssid[32];                          // Network SSID
    char bssid[18];                         // Network BSSID
    char password[64];                      // Network password
    int32_t rssi;                           // Signal strength
    uint32_t channel;                       // WiFi channel
    wireless_security_t security;           // Security type
    aicam_bool_t connected;                 // Currently connected
    aicam_bool_t is_known;                  // Known network (previously connected)
    uint32_t last_connected_time;           // Last connection timestamp
} network_scan_result_t;


/**
 * @brief Cellular connection settings for persistent storage
 */
typedef struct {
    char apn[32];                           // APN (Access Point Name)
    char username[64];                      // APN username
    char password[64];                      // APN password
    char pin_code[16];                      // SIM PIN code
    uint8_t authentication;                 // Authentication type (0=None, 1=PAP, 2=CHAP, 3=Auto)
    aicam_bool_t enable_roaming;            // Enable roaming
    uint8_t operator;                       // Mobile operator (0=Auto, 1=CMCC, 2=CUCC, 3=CTCC, etc.)
    char plmn[8];                           // Manual PLMN code (MCC+MNC, 5-6 digits); empty = auto COPS=0
} cellular_config_persist_t;

/**
 * @brief PoE/Ethernet IP mode
 */
typedef enum {
    POE_IP_MODE_DHCP = 0,                   // DHCP mode (default)
    POE_IP_MODE_STATIC,                     // Static IP mode
} poe_ip_mode_t;

/**
 * @brief PoE/Ethernet connection status codes
 */
typedef enum {
    POE_STATUS_OFFLINE = 0,                 // PoE offline / not powered
    POE_STATUS_LINK_DOWN,                   // Cable not connected
    POE_STATUS_CONNECTING,                  // Connecting (DHCP in progress)
    POE_STATUS_CONNECTED,                   // Connected with valid IP
    POE_STATUS_DHCP_FAILED,                 // DHCP failed
    POE_STATUS_STATIC_CONFIG_ERROR,         // Static IP config error
    POE_STATUS_IP_CONFLICT,                 // IP address conflict detected
    POE_STATUS_GATEWAY_UNREACHABLE,         // Gateway unreachable
    POE_STATUS_DNS_ERROR,                   // DNS resolution error
    POE_STATUS_ERROR,                       // General error
} poe_status_code_t;

/**
 * @brief PoE/Ethernet configuration for persistent storage
 */
typedef struct {
    // IP Mode
    poe_ip_mode_t ip_mode;                  // IP mode (DHCP or Static)
    
    // Static IP configuration
    uint8_t ip_addr[4];                     // IPv4 address
    uint8_t netmask[4];                     // Subnet mask
    uint8_t gateway[4];                     // Default gateway
    uint8_t dns_primary[4];                 // Primary DNS server
    uint8_t dns_secondary[4];               // Secondary DNS server
    char hostname[32];                      // Hostname
    
    // DHCP settings
    uint32_t dhcp_timeout_ms;               // DHCP timeout in milliseconds
    uint32_t dhcp_retry_count;              // DHCP retry count (0 = infinite)
    uint32_t dhcp_retry_interval_ms;        // DHCP retry interval in milliseconds
    
    // Recovery settings
    uint32_t power_recovery_delay_ms;       // Delay after PoE power recovery (default: 5000)
    aicam_bool_t auto_reconnect;            // Auto reconnect on link up
    aicam_bool_t persist_last_ip;           // Persist last DHCP IP for quick recovery
    uint8_t last_dhcp_ip[4];                // Last DHCP assigned IP (for quick recovery)
    
    // Validation settings
    aicam_bool_t validate_gateway;          // Validate gateway reachability
    aicam_bool_t detect_ip_conflict;        // Detect IP address conflicts
    
    // Status (runtime, not persisted)
    poe_status_code_t last_status;          // Last status code
    uint32_t last_error_time;               // Last error timestamp
    char last_error_msg[64];                // Last error message
} poe_config_persist_t;

/* NTP server slot count (keep in sync with SNTP_MAX_SERVERS in lwipopts.h) */
#define NTP_SERVER_MAX_COUNT        4
/* Max NTP server name length incl. NUL (must also fit an IPv4/IPv6 literal) */
#define NTP_SERVER_NAME_MAX_LEN     64

/* Dotted-quad string + NUL for the web-configurable hotspot address */
#define WIFI_AP_IP_STR_LEN  16

/**
 * @brief NTP (SNTP) time-sync configuration for persistent storage
 */
typedef struct {
    aicam_bool_t enable;                    // NTP sync switch (AICAM_TRUE = sync enabled)
    uint8_t server_count;                   // Valid server entries (1..NTP_SERVER_MAX_COUNT)
    char servers[NTP_SERVER_MAX_COUNT][NTP_SERVER_NAME_MAX_LEN]; // Server names/IPs, empty slot = ""
} ntp_config_persist_t;

/**
 * @brief Network service configuration structure
 */
typedef struct {
    uint32_t ap_sleep_time;                 // AP sleep time in seconds
    char ssid[32];                          // AP SSID
    char password[64];                      // AP password
    /* Hotspot (ap netif) static address, web-configurable. Empty string =
     * the factory plan (NETIF_WIFI_AP_DEFAULT_IP/_MASK, 192.168.10.10/24);
     * anything else must pass nm_wifi_ap_addr_valid(). Applied at AP start
     * and mirrored by the USB "ud" follow-AP mode. */
    char wifi_ap_ip[WIFI_AP_IP_STR_LEN];      // AP IP, e.g. "192.168.20.10"
    char wifi_ap_netmask[WIFI_AP_IP_STR_LEN]; // AP netmask, e.g. "255.255.255.0"
    char wifi_country_code[NETIF_WIFI_COUNTRY_CODE_LEN]; // Legacy WiFi region (e.g. "us","cn"); applied at next boot
    network_scan_result_t known_networks[16]; // Known network configuration
    uint32_t known_network_count;           // Known network count
    
    // Communication type settings (values = communication_type_t in communication_service.h)
    uint32_t preferred_comm_type;           // 0=None, 1=WiFi, 2=HaLow, 3=Cellular, 4=PoE
    aicam_bool_t enable_auto_priority;      // Enable automatic priority-based switching
    
    // Cellular/4G settings
    cellular_config_persist_t cellular;     // Cellular configuration
    
    // PoE/Ethernet settings
    poe_config_persist_t poe;               // PoE configuration

    // Wi-Fi HaLow last-connected info (no "known networks" list)
    char halow_ssid[32];
    char halow_password[64];
    uint32_t halow_security;
    char halow_country_code[NETIF_HALOW_COUNTRY_CODE_LEN];
    char halow_bssid[18];
    /** @ref POE_IP_MODE_DHCP or @ref POE_IP_MODE_STATIC */
    uint32_t halow_ip_mode;
    uint8_t halow_ip_addr[4];
    uint8_t halow_netmask[4];
    uint8_t halow_gateway[4];
    /** HaLow TX power cap in dBm (0 = regulatory max). */
    uint16_t halow_tx_power_dbm;
    /** Foreground scan dwell time per channel (ms). */
    uint32_t halow_scan_dwell_ms;
    /** Fixed TX MCS 0..9, or -1 for automatic rate control. */
    int32_t halow_rc_mcs;
    /** TX bandwidth 1/2/4/8 MHz, or -1 for automatic. */
    int32_t halow_rc_bw_mhz;
    /** Guard interval: 0 short, 1 long, or -1 for automatic. */
    int32_t halow_rc_gi;
    /** HaLow chip power save: 0 disabled, 1 enabled. */
    uint8_t halow_ps_mode;
    /** Auto-learned HaLow S1G join channel for selective scan (0: off). Not user-facing. */
    uint8_t halow_join_channel;

    // NTP time-sync settings
    ntp_config_persist_t ntp;               // NTP configuration
} network_service_config_t;
 
 // Power mode configuration structure
 typedef struct {
     uint32_t current_mode;                 // Current power mode (0: low power, 1: full speed)
     uint32_t default_mode;                 // Default power mode
     uint32_t low_power_timeout_ms;         // Low power mode timeout in milliseconds
     uint64_t last_activity_time;           // Last activity timestamp
     uint32_t mode_switch_count;            // Mode switch counter
 } power_mode_config_t;

 // Log configuration structure
 typedef struct {
     uint32_t log_level;                      // Log level
     uint32_t log_file_size_kb;              // Log file size limit (KB)
     uint32_t log_file_count;                // Number of log files to keep
 } log_config_t;

 // MQTT configuration structure (Persistable - No Pointers)
/**
 * @brief MQTT base configuration for persistent storage
 * @note This structure contains no pointers and can be saved to NVS
 * @note Designed to map 1:1 with ms_mqtt_config_t structure
 */
typedef struct {
    // Basic connection (maps to ms_mqtt_config_t.base)
    uint8_t protocol_ver;                        // Protocol version (3 = 3.1, 4 = 3.1.1)
    char hostname[128];                          // Server hostname/IP
    uint16_t port;                               // Server port
    char client_id[64];                          // Client ID
    uint8_t clean_session;                       // Clean session flag
    uint16_t keepalive;                          // Keepalive interval (seconds)
    
    // Authentication (maps to ms_mqtt_config_t.authentication)
    char username[64];                           // Username
    char password[128];                          // Password
    
    // SSL/TLS configuration - CA certificate
    char ca_cert_path[128];                      // CA certificate file path (preferred)
    char ca_cert_data[128];                     // CA certificate data
    uint16_t ca_cert_len;                        // CA certificate length (0 = use strlen)
    
    // SSL/TLS configuration - Client certificate
    char client_cert_path[128];                  // Client certificate file path (preferred)
    char client_cert_data[128];                 // Client certificate data
    uint16_t client_cert_len;                    // Client certificate length (0 = use strlen)
    
    // SSL/TLS configuration - Client key
    char client_key_path[128];                   // Client key file path (preferred)
    char client_key_data[128];                  // Client key data
    uint16_t client_key_len;                     // Client key length (0 = use strlen)
    
    uint8_t verify_hostname;                     // Verify hostname in SSL
    
    // Last Will and Testament (maps to ms_mqtt_config_t.last_will)
    char lwt_topic[MAX_TOPIC_LENGTH];           // Last will topic
    char lwt_message[256];                       // Last will message
    uint16_t lwt_msg_len;                        // Last will message length (0 = use strlen)
    uint8_t lwt_qos;                            // Last will QoS (0-2)
    uint8_t lwt_retain;                         // Last will retain flag
    
    // Task parameters (maps to ms_mqtt_config_t.task)
    uint16_t task_priority;                      // Task priority
    uint32_t task_stack_size;                    // Task stack size
    
    // Network parameters (maps to ms_mqtt_config_t.network)
    uint8_t disable_auto_reconnect;              // Disable auto reconnect
    uint8_t outbox_limit;                        // Outbox limit
    uint16_t outbox_resend_interval_ms;          // Outbox resend interval (ms)
    uint16_t outbox_expired_timeout_ms;          // Outbox expired timeout (ms)
    uint16_t reconnect_interval_ms;              // Reconnect interval (ms)
    uint16_t timeout_ms;                         // Network timeout (ms)
    uint32_t buffer_size;                        // Default TX/RX buffer size
    uint32_t tx_buf_size;                        // TX buffer size (0 = use buffer_size)
    uint32_t rx_buf_size;                        // RX buffer size (0 = use buffer_size)
} mqtt_base_config_t;

/**
 * @brief Data report content mode
 * @note Selects what the capture/report flow publishes on the data report topic
 * @note Applies to the normal capture path; the Quick_Bootstrap fast-capture
 *       path builds its report independently and always sends the full report
 */
typedef enum {
    MQTT_REPORT_CONTENT_FULL = 0,           // Image + metadata + AI result
    MQTT_REPORT_CONTENT_METADATA_ONLY = 1,  // Metadata + AI result only, no image
} mqtt_report_content_t;

/**
 * @brief Extended MQTT service configuration
 * @note Combines base config with application-specific settings
 */
typedef struct {
    mqtt_base_config_t base_config;              // Persistable base configuration
    
    // Topic configuration
    char data_receive_topic[MAX_TOPIC_LENGTH];    // Data receive topic
    char data_report_topic[MAX_TOPIC_LENGTH];     // Data report topic
    char status_topic[MAX_TOPIC_LENGTH];          // Status topic
    char command_topic[MAX_TOPIC_LENGTH];         // Command topic
    
    // QoS configuration
    uint8_t data_receive_qos;                    // Data receive QoS (0-2)
    uint8_t data_report_qos;                     // Data report QoS (0-2)
    uint8_t status_qos;                          // Status QoS (0-2)
    uint8_t command_qos;                         // Command QoS (0-2)
    
    // Auto subscription
    aicam_bool_t auto_subscribe_receive;         // Auto subscribe to receive topic
    aicam_bool_t auto_subscribe_command;         // Auto subscribe to command topic
    
    // Message configuration
    aicam_bool_t enable_status_report;           // Enable status reporting
    uint32_t status_report_interval_ms;          // Status report interval (ms)
    aicam_bool_t enable_heartbeat;               // Enable heartbeat
    uint32_t heartbeat_interval_ms;              // Heartbeat interval (ms)
    uint8_t report_content;                      // Report content mode (mqtt_report_content_t)

    // Continuous AI telemetry
    aicam_bool_t telemetry_enabled;              // Publish AI results continuously
    char telemetry_topic[MAX_TOPIC_LENGTH];      // Telemetry topic
    uint8_t telemetry_qos;                       // Telemetry QoS (0-2)
    uint8_t telemetry_format;                    // Payload format (mqtt_telemetry_format_t)
    uint16_t telemetry_batch_ms;                 // Longest a beat waits in a batch (0 = off)
    uint16_t telemetry_batch_bytes;              // Batch payload cap in bytes
} mqtt_service_config_t;

/**
 * @brief Continuous AI telemetry payload format
 * @note Consumers distinguish the payloads on the wire by the first byte:
 *       '{' (0x7B) for JSON, a CBOR map header (0xA0-0xBF) for CBOR.
 */
typedef enum {
    MQTT_TELEMETRY_FORMAT_JSON = 0,              // cJSON text payload (default)
    MQTT_TELEMETRY_FORMAT_CBOR = 1               // Compact CBOR binary payload
} mqtt_telemetry_format_t;

/**
 * @brief Continuous AI telemetry batching
 * @note telemetry_batch_ms 0 keeps one beat per message; otherwise beats are
 *       batched into messages that close when the first beat is
 *       telemetry_batch_ms old or the next beat would pass
 *       telemetry_batch_bytes.
 */
#define MQTT_TELEMETRY_BATCH_MS_MIN          200U
#define MQTT_TELEMETRY_BATCH_MS_MAX          10000U
#define MQTT_TELEMETRY_BATCH_BYTES_MIN       512U
#define MQTT_TELEMETRY_BATCH_BYTES_MAX       16384U
#define MQTT_TELEMETRY_BATCH_BYTES_DEFAULT   5000U

/**
 * Stored in image_config_t.isp_mode. The value is the user-facing scene; the
 * board variant decides which built-in IQ table it maps to (see
 * camera_iq_profile_for_mode()):
 *   standard board: OUTDOOR(0) / INDOOR(1) / CUSTOM(255, user-uploaded profile)
 *   IR board:        OUTDOOR(0) = day outdoor / INDOOR(1) = day indoor /
 *                    NIGHT(2) / AUTO(3, switched by the day/night source —
 *                    daytime uses the scene in day_night_config_t.day_scene)
 * Legal sets are validated per board variant (json_config_isp_mode_legal()).
 */
#define IMAGE_ISP_MODE_OUTDOOR  0u   /* default; on IR boards this is DAY (outdoor) */
#define IMAGE_ISP_MODE_INDOOR   1u   /* standard board: indoor; IR board: DAY (indoor) */
#define IMAGE_ISP_MODE_CUSTOM   255u   /* 0xFF: standard board only, use isp_config_t from NVS when valid */
#define IMAGE_ISP_MODE_NIGHT    2u   /* IR board only: IR night IQ profile */
#define IMAGE_ISP_MODE_AUTO     3u   /* IR board only: auto-switch by day/night source */
#define IMAGE_ISP_MODE_DAY      IMAGE_ISP_MODE_OUTDOOR

//device service configuration structure
typedef struct {
    uint32_t brightness;                     // image brightness (0-100)
    uint32_t contrast;                       // image contrast (0-100)
    aicam_bool_t horizontal_flip;            // image horizontal flip
    aicam_bool_t vertical_flip;              // image vertical flip
    uint32_t isp_mode;                       // standard: OUTDOOR(0)/INDOOR(1)/CUSTOM(255); IR: DAY OUTDOOR(0)/DAY INDOOR(1)/NIGHT(2)/AUTO(3)
    uint32_t aec;                            // image auto exposure control (0=manual, 1=auto)
    uint32_t startup_skip_frames;            // frames to skip on camera startup for stabilization (1-300)
    uint32_t fast_capture_skip_frames;       // frames to skip for fast capture (number of skipped frames for snapshot capture)
    uint32_t fast_capture_resolution;       // 0: 1280x720, 1: 1920x1080, 2: 2688x1520
    uint32_t fast_capture_jpeg_quality;     // fast capture JPEG encoding quality (0-100)
    uint32_t runtime_capture_skip_frames;  // frames to drop before a runtime capture (0-30)
    uint32_t runtime_capture_jpeg_quality; // runtime capture JPEG quality (1-100)
    aicam_bool_t capture_disable_comm;      // after capture: local storage only (no comm upload)
    aicam_bool_t capture_storage_ai;        // capture extra save draw AI result picture to storage switch
    aicam_bool_t ai_capture_enable;         // AI master switch for captures: off = capture without
                                             // AI inference (no annotated image, no result filter);
                                             // also gates the sleep-wake quick-snapshot path
    uint32_t exposure_cap_us;               // motion-blur suppression: AE exposure ceiling in us (0 = sensor default; 10000 = anti-blur). Applied at camera_init and on config PUT
} image_config_t;

/**
 * @brief ISP (Image Signal Processor) configuration for persistent storage
 * @note Contains key ISP parameters that can be saved and restored
 * @note Matches ISP_IQParamTypeDef structure from STM32 ISP Library
 */

#define ISP_AWB_PROFILES_MAX        5    // ISP_AWB_COLORTEMP_REF
#define ISP_AWB_LABEL_MAX_LEN       32   // ISP_AWB_PROFILE_ID_MAX_LENGTH

typedef struct {
    aicam_bool_t valid;                      // Configuration validity flag

    // StatRemoval
    aicam_bool_t stat_removal_enable;
    uint32_t stat_removal_head_lines;        // 0-7
    uint32_t stat_removal_valid_lines;       // 0-4094

    // Demosaicing
    aicam_bool_t demosaic_enable;
    uint8_t demosaic_type;                   // Bayer pattern (0-4)
    uint8_t demosaic_peak;                   // 0-7
    uint8_t demosaic_line_v;                 // 0-7
    uint8_t demosaic_line_h;                 // 0-7
    uint8_t demosaic_edge;                   // 0-7

    // Contrast
    aicam_bool_t contrast_enable;
    uint32_t contrast_lut[9];                // LUM_0 to LUM_256 (0-394)

    // StatArea
    uint32_t stat_area_x;
    uint32_t stat_area_y;
    uint32_t stat_area_width;
    uint32_t stat_area_height;

    // SensorGain (static, when AEC disabled)
    uint32_t sensor_gain;                    // in mdB

    // SensorExposure (static, when AEC disabled)
    uint32_t sensor_exposure;                // in microseconds

    // BadPixelAlgo
    aicam_bool_t bad_pixel_algo_enable;
    uint32_t bad_pixel_algo_threshold;

    // BadPixelStatic
    aicam_bool_t bad_pixel_enable;
    uint8_t bad_pixel_strength;              // 0-7

    // BlackLevel
    aicam_bool_t black_level_enable;
    uint8_t black_level_r;                   // 0-255
    uint8_t black_level_g;                   // 0-255
    uint8_t black_level_b;                   // 0-255

    // AEC Algo
    aicam_bool_t aec_enable;
    int32_t aec_exposure_compensation;       // -4 to +4 EV
    uint32_t aec_anti_flicker_freq;          // 0, 50, 60

    // AWB Algo (complete 5 profiles)
    aicam_bool_t awb_enable;
    char awb_label[ISP_AWB_PROFILES_MAX][ISP_AWB_LABEL_MAX_LEN];
    uint32_t awb_ref_color_temp[ISP_AWB_PROFILES_MAX];
    uint32_t awb_gain_r[ISP_AWB_PROFILES_MAX];
    uint32_t awb_gain_g[ISP_AWB_PROFILES_MAX];
    uint32_t awb_gain_b[ISP_AWB_PROFILES_MAX];
    int32_t awb_ccm[ISP_AWB_PROFILES_MAX][3][3];  // Color Conversion Matrix
    uint8_t awb_ref_rgb[ISP_AWB_PROFILES_MAX][3];

    // ISP Gain (static, when AWB disabled)
    aicam_bool_t isp_gain_enable;
    uint32_t isp_gain_r;                     // 100000000 = 1.0x
    uint32_t isp_gain_g;
    uint32_t isp_gain_b;

    // Color Conversion (static, when AWB disabled)
    aicam_bool_t color_conv_enable;
    int32_t color_conv_matrix[3][3];         // 100000000 = 1.0x

    // Gamma
    aicam_bool_t gamma_enable;

    // Sensor Delay
    uint8_t sensor_delay;                    // frames

    // Lux Reference (for lux estimation calibration)
    uint32_t lux_hl_ref;                     // High lux reference
    uint32_t lux_hl_expo1;
    uint8_t lux_hl_lum1;
    uint32_t lux_hl_expo2;
    uint8_t lux_hl_lum2;
    uint32_t lux_ll_ref;                     // Low lux reference
    uint32_t lux_ll_expo1;
    uint8_t lux_ll_lum1;
    uint32_t lux_ll_expo2;
    uint8_t lux_ll_lum2;
    float lux_calib_factor;
} isp_config_t;

/**
 * @brief Light working modes
 */
typedef enum {
    LIGHT_MODE_OFF = 0,                      // light off
    LIGHT_MODE_ON,                           // light on
    LIGHT_MODE_AUTO,                         // auto light
    LIGHT_MODE_CUSTOM                        // custom light
} light_mode_t;

/**
 * @brief Light management configuration
 */
typedef struct {
    aicam_bool_t connected;                  // light connected status
    light_mode_t mode;                       // work mode
    uint32_t start_hour;                     // custom mode start time (hour)
    uint32_t start_minute;                   // custom mode start time (minute)
    uint32_t end_hour;                       // custom mode end time (hour)
    uint32_t end_minute;                     // custom mode end time (minute)
    uint32_t brightness_level;               // brightness level (0-100)
    aicam_bool_t auto_trigger_enabled;       // auto trigger enabled
    uint32_t light_threshold;                // light threshold
    aicam_bool_t fill_light_while_streaming; // keep the light in sync with this config while the
                                             // device runs (regardless of stream viewers); runtime
                                             // captures no longer flash it; wakeup path unaffected
} light_config_t;

/**
 * ISP-statistics auto source (lux/avgL/exposure/gain). Product UI now uses
 * time + ambient light only; keep the code behind this switch so it can be
 * revived without resurrecting deleted NVS keys / API shapes.
 * 0 = compiled out of export/import, HTTP, NVS round-trip and runtime.
 */
#ifndef DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
#define DAY_NIGHT_ISP_STATS_SOURCE_ENABLE  0
#endif

/**
 * @brief Day/Night auto-switch judgment source (IR board only)
 */
typedef enum {
    DAY_NIGHT_SOURCE_TIME         = 0,  // custom time range
    DAY_NIGHT_SOURCE_LIGHT_SENSOR = 1,  // ambient light sensor (ADC percent)
#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
    DAY_NIGHT_SOURCE_ISP_STATS    = 2,  // ISP statistics (lux/avgL/exposure/gain)
#endif
} day_night_source_t;

#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
#define DAY_NIGHT_SOURCE_MAX  DAY_NIGHT_SOURCE_ISP_STATS
#else
#define DAY_NIGHT_SOURCE_MAX  DAY_NIGHT_SOURCE_LIGHT_SENSOR
/* Legacy NVS / export numeric value when ISP source was still shipped. */
#define DAY_NIGHT_SOURCE_ISP_STATS_LEGACY  2u
#endif

/**
 * @brief Day/Night configuration (IR board only)
 * @note The active mode (day/night/auto) is stored in image_config_t.isp_mode
 *       (IMAGE_ISP_MODE_DAY/NIGHT/AUTO). This struct holds the daytime IQ
 *       scene, the auto-switch source selection, per-source
 *       thresholds/schedule and IR light intensity. Dormant on standard
 *       boards (no runtime effect).
 */
typedef struct {
    day_night_source_t auto_source;          // judgment source when mode == AUTO

    /* Daytime IQ scene: which IR day profile (outdoor / indoor) is used while
       in DAY. IMAGE_ISP_MODE_OUTDOOR (0, default) or IMAGE_ISP_MODE_INDOOR (1).
       In a manual day mode it follows isp_mode; in AUTO it selects the profile
       used for the daytime. */
    uint8_t  day_scene;

    /* TIME source */
    uint32_t time_start_hour;                 // night window start (hour 0-23)
    uint32_t time_start_minute;               // night window start (minute 0-59)
    uint32_t time_end_hour;                   // night window end (hour 0-23)
    uint32_t time_end_minute;                 // night window end (minute 0-59)

    /* LIGHT_SENSOR source (0-100; lower = darker) */
    uint8_t  light_sensor_night_threshold;   // <= enter night
    uint8_t  light_sensor_day_threshold;     // >= return to day (hysteresis)

#if DAY_NIGHT_ISP_STATS_SOURCE_ENABLE
    /* ISP_STATS source */
    uint32_t isp_night_enter_lux;            // lux EMA <= -> night
    uint32_t isp_day_enter_lux;              // lux EMA >= -> day
    uint32_t isp_night_enter_exposure_us;    // us
    uint32_t isp_night_enter_gain_mdb;       // milli-dB
    uint8_t  isp_night_enter_avgl;           // average L (0-255)
    uint32_t isp_day_enter_exposure_us;      // us
    uint32_t isp_day_enter_gain_mdb;         // milli-dB
    uint8_t  isp_day_enter_avgl;             // average L (0-255)
    uint8_t  isp_ema_alpha_num;              // EMA smoothing numerator
    uint8_t  isp_ema_alpha_den;              // EMA smoothing denominator
#endif

    /* IR light */
    uint8_t  ir_brightness;                  // IR light intensity when night (0-100)
} day_night_config_t;

typedef struct {
    image_config_t image_config;
    light_config_t light_config;
    isp_config_t isp_config;
    day_night_config_t day_night_config;
} device_service_config_t;

/* ==================== USB Configuration ==================== */

#define USB_IP_STR_LEN 16    /* dotted quad + NUL */

typedef struct {
    aicam_bool_t device_enable;   /* Master switch for the USB device (CDC
                                   * console + RNDIS NIC). OFF (default is
                                   * ON): nothing on the USB device side is
                                   * initialized at boot — no composite
                                   * device, no DWC2 IRQ, saves power. The
                                   * host sees no enumeration at all. */
    /* RNDIS ("ud") netif addressing. follow_ap = TRUE (default): share the
     * hotspot address (nm_wifi_ap_addr_plan — web-configurable, factory
     * 192.168.10.10/24) — one web address for both links, the USB PC leases
     * .251 (outside the AP DHCP pool). FALSE: use the static ip/netmask
     * below; the USB PC then leases <ip host+1> with the device as
     * router/DNS. */
    aicam_bool_t follow_ap;
    char ip[USB_IP_STR_LEN];        /* device IP, e.g. "192.168.20.1" */
    char netmask[USB_IP_STR_LEN];   /* e.g. "255.255.255.0" */
} usb_config_t;

typedef struct {
    uint32_t session_timeout_ms;                       // Session timeout in milliseconds
    aicam_bool_t enable_session_timeout;               // Enable session timeout
    char admin_password[64];                           // Admin password (default: "hicamthink")
} auth_mgr_config_t;

/* ==================== Webhook Configuration ==================== */

#define WEBHOOK_URL_MAX_LEN     256
#define WEBHOOK_SECRET_MAX_LEN  128

typedef struct {
    aicam_bool_t enable;                          // Webhook enable switch
    char url[WEBHOOK_URL_MAX_LEN];                // HTTP(S) push URL
    char auth_type[16];                           // "none" | "bearer" | "basic" | "custom"
    char secret[WEBHOOK_SECRET_MAX_LEN];          // Auth token/credentials
} webhook_config_t;

/* ==================== Capture Upload Configuration ==================== */

/** Capture-mode: when the device wakes/triggers a snapshot, how should the result be uploaded. */
typedef enum {
    CAPTURE_MODE_INSTANT    = 0,  /* Snap-and-upload, retry queue available */
    CAPTURE_MODE_BATCH      = 1,  /* Accumulate N, then flush */
    CAPTURE_MODE_SCHEDULED  = 2,  /* Flush at scheduled minutes-of-day */
    CAPTURE_MODE_LOCAL_ONLY = 3,  /* Store only, no upload */
} capture_mode_t;

/** Capture storage target. */
typedef enum {
    CAPTURE_STORE_AUTO  = 0, /* Prefer SD, fall back to internal flash */
    CAPTURE_STORE_FLASH = 1,
    CAPTURE_STORE_SD    = 2,
    CAPTURE_STORE_NONE  = 3, /* In-memory only (INSTANT mode only, no retry possible) */
} capture_storage_t;

/** Behavior when the chosen storage is full. */
typedef enum {
    STORAGE_POLICY_WRAP = 0, /* Delete oldest sent/local/failed/pending until enough free */
    STORAGE_POLICY_STOP = 1, /* Reject this capture and raise alarm */
} storage_policy_t;

/** Upload protocol selection (per-record, derived from this config at enqueue time). */
typedef enum {
    UPLOAD_PROTO_MQTT    = 0,
    UPLOAD_PROTO_WEBHOOK = 1,
} upload_proto_t;

#define CAPTURE_SCHEDULE_MAX_NODES  8
#define CAPTURE_UPLOAD_CFG_VERSION  1

typedef struct {
    uint32_t          version;            /* schema version */
    capture_mode_t    mode;
    capture_storage_t storage;
    storage_policy_t  policy;
    upload_proto_t    upload_protocol;

    /* Retry (mode != LOCAL_ONLY, storage != NONE) */
    aicam_bool_t      retry_enable;
    uint8_t           retry_max_attempts;     /* default 5; >max → marked failed */

    /* Batch (mode == BATCH) */
    uint16_t          batch_count;            /* default 10, range 1..50 */

    /* Schedule (mode == SCHEDULED) */
    uint8_t           schedule_node_count;
    uint16_t          schedule_minutes[CAPTURE_SCHEDULE_MAX_NODES]; /* 0..1439 */

    /* Housekeeping */
    uint32_t          keep_sent_hours;        /* 0 = delete on upload success;
                                               * CAPUP_KEEP_SENT_MAX_HOURS =
                                               * keep forever (delete only on
                                               * full / count cap); default = max */
    uint32_t          max_pending_records;    /* hard cap on queue length; default 200 */

    /* Internal-flash (littlefs) record cap - the TOTAL across all states
     * (pending + sent + failed + local). Range CAPUP_FLASH_RECORDS_MIN..
     * _MAX, default = CAPUP_FLASH_RECORDS_DEFAULT. A large live tree slows
     * the per-boot full-tree alloc scan and the count sweeps (longer wake
     * captures, higher average power); SD storage has no such limitation.
     * Web-configurable. */
    uint32_t          flash_max_records;

    /* Wake-capture network: which netif to bring up on the wake path.
     * Values = communication_type_t (communication_service.h).
     * COMM_TYPE_NONE (0) = default (use system comm-pref logic, init all). */
    uint32_t          upload_comm_type;

/* AI filter allowed-labels buffer: comma-separated class names, "" = all.
 * Sized for a handful of typical COCO-length names. */
#define CAPUP_AI_FILTER_LABELS_MAX  (256u)

    /* AI inference filter: gate the whole capture (storage AND upload) on the
     * model having a result. INDEPENDENT of ai_debug.confidence_threshold
     * (that one filters detections inside post-processing; this one decides
     * whether the capture is kept at all). */
    aicam_bool_t      ai_filter_enable;        /* default FALSE */
    uint8_t           ai_filter_threshold;     /* 1..100, default 50; capture is
                                                  kept only when the best
                                                  detection confidence*100 >=
                                                  this value */
    /* Allowed result labels, comma-separated class names ("person,car").
     * Empty (default) = all labels pass. Only consulted while
     * ai_filter_enable is set; matched case-sensitively against detection
     * class_name strings (see system_service capture gate). */
    char              ai_filter_labels[CAPUP_AI_FILTER_LABELS_MAX];
} capture_upload_config_t;

/* Upper bound of keep_sent_hours. A value >= this means "keep forever": no
 * age-based purge at all - records are deleted ONLY by the storage-full or
 * record-count-limit cleanup. This protects history on user-swapped SD cards
 * (a time purge must not delete records it didn't create just for being old).
 * 0 keeps its original meaning: delete immediately after a successful upload.
 * Overflow audit: the only arithmetic on this field is
 * (uint64_t)keep_sent_hours * 3600 in purge_old_sent - 72000h * 3600 =
 * 259,200,000s, fits uint32 (let alone the uint64 it's computed in). */
#define CAPUP_KEEP_SENT_MAX_HOURS  (72000u)   /* ~= 8.2 years; sentinel = keep forever */

/* Internal-flash total record cap: range and default. The cap counts ALL
 * record states combined; units without the NVS key yet (and 0/out-of-range
 * writes) get the default. */
#define CAPUP_FLASH_RECORDS_MIN     (16u)
#define CAPUP_FLASH_RECORDS_MAX     (256u)
#define CAPUP_FLASH_RECORDS_DEFAULT (32u)

/* AI inference filter threshold range/default (percent). */
#define CAPUP_AI_FILTER_TH_MIN      (1u)
#define CAPUP_AI_FILTER_TH_MAX      (100u)
#define CAPUP_AI_FILTER_TH_DEFAULT  (50u)


/* ==================== Video Stream Parameters ==================== */

/** Live video stream (preview/RTSP/RTMP) resolution preset. */
typedef enum {
    STREAM_RES_PIPE2 = 0, /* Encode frames straight from the AI pipe (pipe2):
                           * resolution follows the active model input; pipe1
                           * stays free for still capture. */
    STREAM_RES_720P  = 1, /* 1280x720 via pipe1 */
    STREAM_RES_1080P = 2, /* 1920x1080 via pipe1 */
} stream_resolution_t;

#define VSTREAM_CFG_VERSION        (1u)

/* H.264 VBR target bitrate, kbps. 256k keeps PIPE2/low-res usable, 8192k is a
 * conservative ceiling for 1080p so an I-frame can't chronically overflow the
 * 292KB VENC output buffer (QP escape ladder is the backstop, not the plan). */
#define VSTREAM_BITRATE_MIN_KBPS     (256u)
#define VSTREAM_BITRATE_MAX_KBPS     (8192u)
#define VSTREAM_BITRATE_DEFAULT_KBPS (2000u)

/* Keyframe (IDR) interval in seconds; legal values 1/2/4. */
#define VSTREAM_GOP_SEC_MIN          (1u)
#define VSTREAM_GOP_SEC_MAX          (4u)
#define VSTREAM_GOP_SEC_DEFAULT      (1u)

typedef struct {
    uint32_t version;         /* schema version */
    uint8_t  resolution;      /* stream_resolution_t */
    uint32_t bitrate_kbps;    /* H.264 VBR target bitrate */
    uint8_t  gop_sec;         /* keyframe interval, seconds (1/2/4) */
} video_stream_param_t;

// RTMP config is now part of video_stream_mode_config_t
// These macros are kept for compatibility
#define RTMP_CONFIG_MAX_URL_LENGTH         256
#define RTMP_CONFIG_MAX_STREAM_KEY_LENGTH  128
 
 // Global configuration structure 
 typedef struct {
     uint32_t config_version;               // Configuration version number
     uint32_t magic_number;                 // Magic number for configuration validity verification
     uint32_t checksum;                     // Configuration checksum
     uint64_t timestamp;                    // Configuration timestamp
     
    log_config_t log_config;
    ai_debug_config_t ai_debug;
    work_mode_config_t work_mode_config;
    power_mode_config_t power_mode_config; // Power mode configuration
    device_info_config_t device_info;
    device_service_config_t device_service;
    usb_config_t usb_config;               // USB device configuration
    network_service_config_t network_service;
    mqtt_service_config_t mqtt_service;
    auth_mgr_config_t auth_mgr;
    webhook_config_t webhook_config;
    capture_upload_config_t capture_upload; /* Capture/upload mode, storage, retry, schedule */
    video_stream_param_t video_stream;      /* Live stream resolution/bitrate/gop */
    // RTMP config is now in work_mode_config.video_stream_mode
 } aicam_global_config_t;
 
 /* ==================== JSON Configuration Manager Parameter Definitions ==================== */
 
 #define JSON_CONFIG_FILE_PATH_PRIMARY    "/config/aicam_config.json"
 #define JSON_CONFIG_FILE_PATH_BACKUP     "/config/aicam_config_backup.json"
 #define JSON_CONFIG_FILE_PATH_DEFAULT    "/config/aicam_config_default.json"
 
 #define JSON_CONFIG_MAX_FILE_SIZE        (32 * 1024)    // 32KB max configuration file size
 #define JSON_CONFIG_MAX_BUFFER_SIZE      (16 * 1024)    // 16KB JSON buffer size
 #define JSON_CONFIG_MAX_KEY_LENGTH       128             // Maximum key name length
 #define JSON_CONFIG_MAX_VALUE_LENGTH     512             // Maximum value length
 
/* Config schema version. v2 (v4.3.1): timer daily-lattice fields, RTMP/RTSP
 * stream settings, webhook + capture-upload sections, sys-clock (work
 * frequency) round-trip on config export/import, import merge-onto-
 * current semantics (absent keys keep device values; device_info and
 * runtime-state fields export-only). Older files (v1) still import — the
 * version gate only rejects files NEWER than this firmware. */
#define JSON_CONFIG_VERSION_CURRENT      2
 #define JSON_CONFIG_MAGIC_NUMBER         0x41494341      // "AICA"
 
 /* ==================== JSON Configuration Manager Status and Options ==================== */
 
 typedef struct {
     aicam_bool_t validate_json_syntax;      // Validate JSON syntax
     aicam_bool_t validate_data_types;       // Validate data types
     aicam_bool_t validate_value_ranges;     // Validate value ranges
     aicam_bool_t validate_checksum;         // Validate checksum
     aicam_bool_t strict_mode;               // Strict mode
 } json_config_validation_options_t;
 
 /* ==================== JSON Configuration Manager API Interface ==================== */
 
 /**
  * @brief Initialize JSON configuration manager
  * @details Initialize storage interface, load default configuration, create necessary directory structure
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_mgr_init(void);
 
 /**
  * @brief Deinitialize JSON configuration manager
  * @details Save current configuration, release resources
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_mgr_deinit(void);
 
 /**
  * @brief Load JSON configuration from file
  * @param file_path Configuration file path, NULL means use default path
  * @param config Output configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_load_from_file(const char *file_path, aicam_global_config_t *config);
 
 /**
  * @brief Save configuration to JSON file
  * @param file_path Configuration file path, NULL means use default path
  * @param config Configuration structure pointer to save
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_save_to_file(const char *file_path, aicam_global_config_t *config);
 
 /**
  * @brief Parse configuration from JSON string
  * @param json_string JSON string
  * @param config Output configuration structure pointer
  * @param validation_options Validation options, NULL means use default validation
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_parse_from_string(const char *json_string, 
                                              aicam_global_config_t *config,
                                              const json_config_validation_options_t *validation_options);
 
 /**
  * @brief Serialize configuration to JSON string
  * @param config Configuration structure pointer
  * @param json_buffer Output JSON string buffer
  * @param buffer_size Buffer size
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_serialize_to_string(const aicam_global_config_t *config,
                                                char *json_buffer,
                                                size_t buffer_size);
 
 /**
  * @brief Load default configuration
  * @param config Output configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_load_default(aicam_global_config_t *config);
 
 /**
  * @brief Validate configuration data validity
  * @param config Configuration structure pointer to validate
  * @param validation_options Validation options
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_validate(const aicam_global_config_t *config,
                                     const json_config_validation_options_t *validation_options);
 
 /**
  * @brief Calculate configuration checksum
  * @param config Configuration structure pointer
  * @param checksum Output checksum
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_calculate_checksum(const aicam_global_config_t *config, uint32_t *checksum);
 
 /**
  * @brief Create configuration backup
  * @param source_path Source configuration file path, NULL means use default path
  * @param backup_path Backup file path, NULL means use default backup path
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_create_backup(const char *source_path, const char *backup_path);
 
 /**
  * @brief Restore configuration from backup
  * @param backup_path Backup file path, NULL means use default backup path
  * @param target_path Target configuration file path, NULL means use default path
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_restore_from_backup(const char *backup_path, const char *target_path);
 
 /**
  * @brief Reset configuration to default values
  * @param file_path Configuration file path, NULL means use default path
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_reset_to_default(const char *file_path);
 
 /**
  * @brief Get configuration
  * @param config Configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_get_config(aicam_global_config_t *config);
 
 /**
  * @brief Set configuration
  * @param config Configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_set_config(aicam_global_config_t *config);

 /**
  * @brief Get log configuration
  * @param log_config Log configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_get_log_config(log_config_t *log_config);

 /**
  * @brief Set log configuration
  * @param log_config Log configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_set_log_config(log_config_t *log_config);

 /**
  * @brief Get work mode configuration
  * @param config Configuration structure pointer
  * @param work_mode_config Work mode configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_get_work_mode_config(work_mode_config_t *work_mode_config);
 
 /**
  * @brief Set work mode configuration
  * @param config Configuration structure pointer
  * @param work_mode_config Work mode configuration structure pointer
  * @return aicam_result_t Operation result
  */
 aicam_result_t json_config_set_work_mode_config(work_mode_config_t *work_mode_config);

/**
 * @brief Get device info configuration
 * @param device_info_config Device info configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_device_info_config(device_info_config_t *device_info_config);

/**
 * @brief Set device info configuration
 * @param device_info_config Device info configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_device_info_config(device_info_config_t *device_info_config);

/**
 * @brief Update device MAC address and generate device name if needed
 * @param mac_address MAC address string (format: "XX:XX:XX:XX:XX:XX")
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_update_device_mac_address(const char *mac_address);

/**
 * @brief Get network service configuration
 * @param network_service_config Network service configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_network_service_config(network_service_config_t *network_service_config);

/**
 * @brief Get the web-configurable hotspot address (wifi_ap_ip/netmask).
 *        Focused read for callers that cannot afford a full
 *        network_service_config_t copy (e.g. route-adjacent contexts);
 *        returns raw stored strings — empty means the factory plan.
 * @param ip Output buffer (WIFI_AP_IP_STR_LEN bytes)
 * @param netmask Output buffer (WIFI_AP_IP_STR_LEN bytes)
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_wifi_ap_addr(char ip[WIFI_AP_IP_STR_LEN],
                                            char netmask[WIFI_AP_IP_STR_LEN]);

/**
 * @brief Set network service configuration
 * @param network_service_config Network service configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_network_service_config(network_service_config_t *network_service_config);

/**
 * @brief Get device admin password
 * @param password_buffer Output buffer for password
 * @param buffer_size Size of password buffer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_device_password(char *password_buffer, size_t buffer_size);

/**
 * @brief Set device admin password
 * @param password New admin password
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_device_password(const char *password);

/**
 * @brief Get AI_1 active status
 * @return aicam_bool_t AI_1 active status
 */
aicam_bool_t json_config_get_ai_1_active(void);

/**
 * @brief Set AI_1 active status
 * @param ai_1_active AI_1 active status
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_ai_1_active(aicam_bool_t ai_1_active);

/**
 * @brief Persist AI pipe input size to NVS when it differs from stored values
 * @param input_width Model input width (must be non-zero)
 * @param input_height Model input height (must be non-zero)
 * @return aicam_result_t AICAM_OK if already matching or write succeeded
 */
aicam_result_t json_config_sync_ai_pipe_nvs_from_input_size(uint32_t input_width, uint32_t input_height);

/* ==================== Power Mode Configuration API ==================== */

/**
 * @brief Get power mode configuration
 * @param config Pointer to store power mode configuration
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_power_mode_config(power_mode_config_t *config);

/**
 * @brief Set power mode configuration
 * @param config Power mode configuration to set
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_power_mode_config(const power_mode_config_t *config);

/**
 * @brief Set confidence threshold
 * @param confidence_threshold Confidence threshold
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_confidence_threshold(uint32_t confidence_threshold);

/**
 * @brief Set NMS threshold
 * @param nms_threshold NMS threshold
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_nms_threshold(uint32_t nms_threshold);

/**
 * @brief Get confidence threshold
 * @return confidence threshold
 */
uint32_t json_config_get_confidence_threshold(void);

/**
 * @brief Get NMS threshold
 * @return NMS threshold
 */
uint32_t json_config_get_nms_threshold(void);

/**
 * @brief Set AI overlay results flag
 * @param overlay_results Draw AI results onto encoded frames
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_overlay_results(aicam_bool_t overlay_results);

/**
 * @brief Get AI overlay results flag
 * @return AI overlay results flag
 */
aicam_bool_t json_config_get_overlay_results(void);

/**
 * @brief Set AI inference pacing interval
 * @param interval_ms Interval in milliseconds (0 = process every frame)
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_inference_interval_ms(uint32_t interval_ms);

/**
 * @brief Get AI inference pacing interval
 * @return Interval in milliseconds (0 = process every frame)
 */
uint32_t json_config_get_inference_interval_ms(void);


/**
 * @brief Get mqtt service configuration
 * @param mqtt_service_config Mqtt service configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_mqtt_service_config(mqtt_service_config_t *mqtt_service_config);

/**
 * @brief Set mqtt service configuration
 * @param mqtt_service_config Mqtt service configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_mqtt_service_config(const mqtt_service_config_t *mqtt_service_config);

/**
 * @brief Get the MQTT client id as a NUL-terminated copy
 */
void json_config_get_mqtt_client_id(char *client_id, size_t size);

/**
 * @brief Get device service image configuration
 * @param image_config Image configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_device_service_image_config(image_config_t *image_config);

/**
 * @brief Set device service image configuration
 * @param image_config Image configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_device_service_image_config(const image_config_t *image_config);

/**
 * @brief Whether an isp_mode value is legal on this board variant
 * @param isp_mode Candidate image_config_t.isp_mode
 * @return AICAM_TRUE when the mode belongs to the board's legal set
 *         (standard: OUTDOOR/INDOOR/CUSTOM; IR: OUTDOOR (day outdoor) /
 *         INDOOR (day indoor) / NIGHT / AUTO)
 */
aicam_bool_t json_config_isp_mode_legal(uint32_t isp_mode);

/**
 * @brief Get device service light configuration
 * @param light_config Light configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_device_service_light_config(light_config_t *light_config);

/**
 * @brief Set device service light configuration
 * @param light_config Light configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_device_service_light_config(const light_config_t *light_config);

/**
 * @brief Get day/night configuration (IR board feature; dormant on standard)
 * @param day_night_config Day/Night configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_day_night_config(day_night_config_t *day_night_config);

/**
 * @brief Set day/night configuration (IR board feature; dormant on standard)
 * @param day_night_config Day/Night configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_day_night_config(const day_night_config_t *day_night_config);
/**
 * @brief Get USB device configuration
 * @param usb_config USB configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_usb_config(usb_config_t *usb_config);

/**
 * @brief Set USB device configuration (persisted to NVS immediately)
 * @param usb_config USB configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_usb_config(const usb_config_t *usb_config);

/**
 * @brief Get ISP configuration
 * @param isp_config ISP configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_isp_config(isp_config_t *isp_config);

/**
 * @brief Set ISP configuration
 * @param isp_config ISP configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_isp_config(const isp_config_t *isp_config);

/**
 * @brief Convert ISP parameter to ISP configuration
 * @param isp_param ISP parameter structure pointer
 * @param isp_config ISP configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_isp_param_to_config(ISP_IQParamTypeDef *isp_param, isp_config_t *isp_config);

/**
 * @brief Convert ISP configuration to ISP parameter
 * @param isp_config ISP configuration structure pointer
 * @param isp_param ISP parameter structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_config_to_isp_param(isp_config_t *isp_config, ISP_IQParamTypeDef *isp_param);

/* ==================== PoE Configuration API ==================== */

/**
 * @brief Get PoE configuration
 * @param poe_config PoE configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_poe_config(poe_config_persist_t *poe_config);

/**
 * @brief Set PoE configuration
 * @param poe_config PoE configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_poe_config(const poe_config_persist_t *poe_config);

/**
 * @brief Get PoE IP mode
 * @return poe_ip_mode_t IP mode
 */
poe_ip_mode_t json_config_get_poe_ip_mode(void);

/* ==================== NTP Configuration API ==================== */

/**
 * @brief Get NTP time-sync configuration
 * @param ntp_config NTP configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_ntp_config(ntp_config_persist_t *ntp_config);

/**
 * @brief Set NTP time-sync configuration (persists to NVS; the caller applies
 *        it at runtime via nm_sntp_apply_config())
 * @param ntp_config NTP configuration structure pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_ntp_config(const ntp_config_persist_t *ntp_config);

/**
 * @brief Set PoE IP mode
 * @param mode IP mode
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_poe_ip_mode(poe_ip_mode_t mode);

/**
 * @brief Save PoE last DHCP IP for quick recovery
 * @param ip_addr IP address (4 bytes)
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_save_poe_last_dhcp_ip(const uint8_t *ip_addr);

/**
 * @brief Save the auto-learned HaLow join channel (selective scan hint)
 * @param channel S1G channel number (0 disables selective scan)
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_save_halow_join_channel(uint8_t channel);

/**
 * @brief Get PoE status code string
 * @param status Status code
 * @return const char* Status string
 */
const char* poe_status_code_to_string(poe_status_code_t status);

/* ==================== Video Stream Mode Configuration API ==================== */

/**
 * @brief Get video stream mode configuration (includes RTMP)
 * @param config Video stream mode configuration pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_get_video_stream_mode(video_stream_mode_config_t *config);

/**
 * @brief Set video stream mode configuration (includes RTMP)
 * @param config Video stream mode configuration pointer
 * @return aicam_result_t Operation result
 */
aicam_result_t json_config_set_video_stream_mode(const video_stream_mode_config_t *config);

/**
 * @brief Get webhook configuration
 */
aicam_result_t json_config_get_webhook_config(webhook_config_t *config);

/**
 * @brief Set webhook configuration
 */
aicam_result_t json_config_set_webhook_config(const webhook_config_t *config);

/**
 * @brief Get capture-upload configuration
 */
aicam_result_t json_config_get_capture_upload_config(capture_upload_config_t *config);

/**
 * @brief Set capture-upload configuration (persisted to NVS)
 */
aicam_result_t json_config_set_capture_upload_config(const capture_upload_config_t *config);

/**
 * @brief Fill capture-upload struct with safe defaults
 */
void json_config_capture_upload_defaults(capture_upload_config_t *config);

/**
 * @brief Get live video stream parameters (resolution/bitrate/gop)
 */
aicam_result_t json_config_get_video_stream_param(video_stream_param_t *config);

/**
 * @brief Set live video stream parameters (persisted to NVS)
 */
aicam_result_t json_config_set_video_stream_param(const video_stream_param_t *config);

/**
 * @brief Fill video stream parameter struct with safe defaults
 */
void json_config_video_stream_defaults(video_stream_param_t *config);

/**
 * @brief Get the persisted AI-pipe (pipe2) input size in pixels
 * @param width Output width (defaults to 224 when never synced)
 * @param height Output height
 */
void json_config_get_ai_pipe_size(uint32_t *width, uint32_t *height);

/**
 * @brief Create the LittleFS certificate directory (/certs) if it is missing
 */
void json_config_ensure_cert_dir(void);

/**
 * @brief Get webhook custom CA certificate (from LittleFS file)
 * @param cert_data Output buffer (caller must free with buffer_free). NULL if no cert.
 * @param cert_len Output length (0 if no cert)
 */
aicam_result_t json_config_get_webhook_ca_cert(char **cert_data, size_t *cert_len);

/**
 * @brief Save webhook custom CA certificate to LittleFS, store path in NVS
 * @param cert_data PEM data
 * @param cert_len Length of PEM data
 */
aicam_result_t json_config_set_webhook_ca_cert(const char *cert_data, size_t cert_len);

/**
 * @brief Delete webhook custom CA certificate (file + NVS path)
 */
aicam_result_t json_config_delete_webhook_ca_cert(void);

 /* ==================== Convenient Access Macro Definitions ==================== */
 
// Macros for quick access to debug configuration
#define JSON_CONFIG_GET_AI_ENABLE(config)      ((config)->ai_debug.ai_enabled)
#define JSON_CONFIG_GET_AI_1_ACTIVE(config)    ((config)->ai_debug.ai_1_active)
#define JSON_CONFIG_GET_CONFIDENCE(config)     ((config)->ai_debug.confidence_threshold)
#define JSON_CONFIG_GET_NMS_THRESHOLD(config)  ((config)->ai_debug.nms_threshold)
#define JSON_CONFIG_GET_OVERLAY_RESULTS(config) ((config)->ai_debug.overlay_results)
#define JSON_CONFIG_GET_INFER_INTERVAL(config) ((config)->ai_debug.inference_interval_ms)

// Macros for quick access to power mode configuration
#define JSON_CONFIG_GET_POWER_MODE(config)     ((config)->power_mode_config.current_mode)
#define JSON_CONFIG_GET_DEFAULT_POWER_MODE(config) ((config)->power_mode_config.default_mode)
#define JSON_CONFIG_GET_POWER_TIMEOUT(config)  ((config)->power_mode_config.low_power_timeout_ms)
#define JSON_CONFIG_GET_LAST_ACTIVITY(config)  ((config)->power_mode_config.last_activity_time)
#define JSON_CONFIG_GET_MODE_SWITCH_COUNT(config) ((config)->power_mode_config.mode_switch_count)

 // Macros for quick access to device info configuration
 #define JSON_CONFIG_GET_DEVICE_INFO_NAME(config)    ((config)->device_info.device_name)
 #define JSON_CONFIG_GET_DEVICE_INFO_FW_VER(config)  ((config)->device_info.software_version) // Corrected from firmware_version
 #define JSON_CONFIG_GET_DEVICE_INFO_HW_VER(config)  ((config)->device_info.hardware_version)
 #define JSON_CONFIG_GET_DEVICE_INFO_SERIAL(config)  ((config)->device_info.serial_number)
 
 // Macros for quick access to work mode configuration
 #define JSON_CONFIG_GET_WORK_MODE(config)      ((config)->work_mode_config.work_mode)
 // (FIXED) PIR trigger is a direct child of work_mode_config
 #define JSON_CONFIG_GET_PIR_ENABLE(config)     ((config)->work_mode_config.pir_trigger.enable)

 // Macros for quick access to IO trigger array
 // (FIXED) IO trigger is a direct child of work_mode_config
 #define JSON_CONFIG_GET_IO_TRIGGER_ENABLE(config, index)     ((config)->work_mode_config.io_trigger[index].enable)
 #define JSON_CONFIG_GET_IO_TRIGGER_PIN(config, index)        ((config)->work_config.io_trigger[index].pin_number)
 #define JSON_CONFIG_GET_IO_TRIGGER_INPUT_ENABLE(config, index) ((config)->work_mode_config.io_trigger[index].input_enable)
 #define JSON_CONFIG_GET_IO_TRIGGER_OUTPUT_ENABLE(config, index) ((config)->work_mode_config.io_trigger[index].output_enable)
 #define JSON_CONFIG_GET_IO_TRIGGER_INPUT_TYPE(config, index) ((config)->work_mode_config.io_trigger[index].input_trigger_type)
 #define JSON_CONFIG_GET_IO_TRIGGER_OUTPUT_TYPE(config, index) ((config)->work_mode_config.io_trigger[index].output_trigger_type)
 
 #ifdef __cplusplus
 }
 #endif
 
 #endif // JSON_CONFIG_MGR_H