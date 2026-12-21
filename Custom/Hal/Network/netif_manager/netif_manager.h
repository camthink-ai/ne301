#ifndef __NETIF_MANAGER_H__
#define __NETIF_MANAGER_H__

#ifdef __cplusplus
    extern "C" {
#endif

#include "lwip/netif.h"
#include "lwip/netifapi.h"
#include "lwip/dns.h"

#define NETIF_LWIP_FRAME_ALIGNMENT          (60)
#define NETIF_MAX_TRANSFER_UNIT             (1500)
#define NETIF_DEFAULT_DNS_SERVER1           (0x08080808)    // 8.8.8.8
#define NETIF_DEFAULT_DNS_SERVER2           (0x050505DF)    // 223.5.5.5

#define NETIF_WIFI_STA_DEFAULT_SSID         "CAMTHINK_DEV"
#define NETIF_WIFI_STA_DEFAULT_PW           "12345678."
#define NETIF_WIFI_STA_DEFAULT_DHCP_TIMEOUT (15000)
#define NETIF_WIFI_STA_DEFAULT_IP           0xC86EA8C0      // 192.168.110.200
#define NETIF_WIFI_STA_DEFAULT_MASK         0x00FFFFFF      // 255.255.255.0
#define NETIF_WIFI_STA_DEFAULT_GW           0x016EA8C0      // 192.168.110.1

#define NETIF_WIFI_AP_DEFAULT_SSID          ""
#define NETIF_WIFI_AP_DEFAULT_PW            ""
#define NETIF_WIFI_AP_DEFAULT_IP            0x0A0AA8C0      // 192.168.10.10
#define NETIF_WIFI_AP_DEFAULT_MASK          0x00FFFFFF      // 255.255.255.0
#define NETIF_WIFI_AP_DEFAULT_GW            0x0A0AA8C0      // 192.168.10.10
#define NETIF_WIFI_AP_DEFAULT_CLIENT_NUM    (3)
#define NETIF_WIFI_AP_MAX_CLIENT_NUM        (5)

#define NETIF_ETH_WAN_IS_ENABLE             (1)
#define NETIF_ETH_WAN_DEFAULT_DHCP_TIMEOUT  (15000)
#define NETIF_ETH_WAN_DEFAULT_IP_MODE       (NETIF_IP_MODE_DHCP)
#define NETIF_ETH_WAN_DEFAULT_IP            {192, 168, 60, 232}
#define NETIF_ETH_WAN_DEFAULT_MASK          {255, 255, 255, 0}
#define NETIF_ETH_WAN_DEFAULT_GW            {192, 168, 60, 1}
#define NETIF_ETH_WAN_MACRAW_SEND_TIMEOUT   (20)
#define NETIF_ETH_WAN_WAIT_IR_TIMEOUT       (100)
#define NETIF_ETH_WAN_SBUF_CHANGE_IDLE_TIME (10)
#define NETIF_ETH_WAN_W5500_FW_VERSION      (0x04) ///< W5500 firmware version 0.4

#define NETIF_4G_CAT1_IS_ENABLE             (1)
#define NETIF_4G_CAT1_INIT_TIMEOUT_MS       (10000)
#define NETIF_4G_CAT1_CNT_TIMEOUT_MS        (20000)
#define NETIF_4G_CAT1_EXIT_TIMEOUT_MS       (10000)
#define NETIF_4G_CAT1_EXIT_DELAY_MS         (500)
#define NETIF_4G_CAT1_PPP_INTERVAL_MS       (1000)
#define NETIF_4G_CAT1_PPP_SEND_TIMEOUT      (50)
#define NETIF_4G_CAT1_TRY_CNT               (3)

/* USB RNDIS netif ("ue"): 4G modem uplink over CherryUSB host RNDIS.
 * The modem must be in RNDIS usbnet mode (Quectel AT+QCFG). */
#define NETIF_USB_RNDIS_IS_ENABLE            (1)
#define NETIF_USB_RNDIS_ACTIVATE_TIMEOUT_MS  (30000)
#define NETIF_USB_RNDIS_DHCP_TIMEOUT_MS      (30000)
#define NETIF_USB_RNDIS_UP_TIMEOUT_MS        (3000)
#define NETIF_USB_RNDIS_STABLE_TIME_MS       (3000)
#define NETIF_USB_RNDIS_DEFAULT_IP_MODE      (NETIF_IP_MODE_DHCP)
#define NETIF_USB_RNDIS_DEFAULT_IP           {192, 168, 10, 100}
#define NETIF_USB_RNDIS_DEFAULT_MASK         {255, 255, 255, 0}
#define NETIF_USB_RNDIS_DEFAULT_GW           {192, 168, 10, 1}
#if defined(STM32N6_DK_BOARD)
    #define NETIF_USB_RNDIS_IS_CAT1_MODULE       (0)
#else
    /* Production board: the USB net device is the on-board EG912U CAT1
     * modem — init it over the AT UART (identity/SIM/signal, RNDIS mode). */
    #define NETIF_USB_RNDIS_IS_CAT1_MODULE       (1)
#endif

#ifndef NETIF_WIFI_HALOW_IS_ENABLE
#define NETIF_WIFI_HALOW_IS_ENABLE            (1)
#endif
#define NETIF_WIFI_HALOW_DEFAULT_TX_PWR       (0)
#define NETIF_WIFI_HALOW_DEFAULT_SCAN_DWELL   (30)
#if NETIF_WIFI_HALOW_IS_ENABLE
#define NETIF_WIFI_HALOW_DEFAULT_SSID         ""
#define NETIF_WIFI_HALOW_DEFAULT_PW           ""
#define NETIF_WIFI_HALOW_DEFAULT_COUNTRY      "US"
#define NETIF_WIFI_HALOW_DEFAULT_IP           {192, 168, 12, 199}
#define NETIF_WIFI_HALOW_DEFAULT_MASK         {255, 255, 255, 0}
#define NETIF_WIFI_HALOW_DEFAULT_GW           {192, 168, 12, 1}
#define NETIF_WIFI_HALOW_DEFAULT_IP_MODE      (NETIF_IP_MODE_DHCP)
#define NETIF_WIFI_HALOW_MAX_SCAN_DWELL       (300)
/** 1: scan de-dup by BSSID+SSID+freq+bw; 0 (default): BSSID+SSID only */
#ifndef NETIF_WIFI_HALOW_SCAN_DEDUP_BY_FREQ_BW
#define NETIF_WIFI_HALOW_SCAN_DEDUP_BY_FREQ_BW  (0)
#endif
#endif

#define NETIF_NAME_STR_FMT                  "%c%c%d"
#define NETIF_NAME_PARAMETER(netif)          (netif)->name[0], (netif)->name[1], (netif)->num
#define NETIF_NAME_LOCAL                    "lo"
#define NETIF_NAME_WIFI_STA                 "wl"
#define NETIF_NAME_WIFI_AP                  "ap"
#define NETIF_NAME_WIFI_HALOW               "hw"
#define NETIF_NAME_ETH_WAN                  "wn"
#define NETIF_NAME_4G_CAT1                  "4g"
#define NETIF_NAME_USB_RNDIS                "ue"
#ifndef NETIF_USB_DEV_IS_ENABLE
#define NETIF_USB_DEV_IS_ENABLE              (1)
#endif
#define NETIF_NAME_USB_DEV                  "ud"
#if NETIF_ETH_WAN_IS_ENABLE
#define NETIF_DEFAULT_NETIF_NAME            NETIF_NAME_ETH_WAN
#else
#define NETIF_DEFAULT_NETIF_NAME            NETIF_NAME_WIFI_STA
#endif

#define NETIF_MAC_STR_FMT                   "%02x:%02x:%02x:%02x:%02x:%02x"
#define NETIF_MAC_SCAN_STR_FMT              "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx"
#define NETIF_MAC_PARAMETER(mac)            mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]
#define NETIF_MAC_IS_MULTICAST(mac)         (mac[0] & 0x01)
#define NETIF_MAC_IS_BROADCAST(mac)         ((mac[0] & mac[1] & mac[2] & mac[3] & mac[4] & mac[5]) == 0xFF)
#define NETIF_MAC_IS_ZERO(mac)              (!(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]))
#define NETIF_MAC_IS_UNICAST(mac)           ((!NETIF_MAC_IS_ZERO(mac)) && (!NETIF_MAC_IS_BROADCAST(mac)) && (!NETIF_MAC_IS_MULTICAST(mac)))

#define NETIF_IPV4_STR_FMT                  "%d.%d.%d.%d"
#define NETIF_IPV4_PARAMETER(ip)           	ip[0], ip[1], ip[2], ip[3]
#define NETIF_IPV4_IS_ZERO(ip)              (!(ip[0] | ip[1] | ip[2] | ip[3]))

#define NETIF_HOST_NAME_SIZE                (33)
#define NETIF_SSID_VALUE_SIZE               (33)
#define NETIF_PW_VALUE_SIZE                 (65)
#define NETIF_FW_VERSION_SIZE               (65)

/// @brief Network interface type
typedef enum {
    NETIF_TYPE_LOCAL = 0,                   // Local
    NETIF_TYPE_WIRELESS,                    // Wireless
    NETIF_TYPE_ETH,                         // Ethernet
    NETIF_TYPE_4G,                          // 4G
    NETIF_TYPE_MAX,
} netif_type_t;

/// @brief Network interface state
typedef enum {
    NETIF_STATE_DEINIT = 0,                 // Not initialized
    NETIF_STATE_DOWN,                       // Disabled
    NETIF_STATE_UP,                         // Enabled
    NETIF_STATE_MAX,                        
} netif_state_t;

/// @brief Network interface IP mode
typedef enum {
    NETIF_IP_MODE_STATIC = 0,               // Static address
    NETIF_IP_MODE_DHCP,                     // DHCP client
    NETIF_IP_MODE_DHCPS,                    // DHCP server
    NETIF_IP_MODE_MAX,
} netif_ip_mode_t;

/// @brief Network interface operation command
typedef enum {
    NETIF_CMD_CFG = 0,                      // Configuration command (requires upper layer to DOWN/UP)
    NETIF_CMD_CFG_EX,                       // Configuration command (extended, automatically DOWN/UP)
    NETIF_CMD_INIT,                         // Initialization command
    NETIF_CMD_UP,                           // Enable command
    NETIF_CMD_INFO,                         // Get information command
    NETIF_CMD_STATE,                        // Get state command
    NETIF_CMD_DOWN,                         // Disable command
    NETIF_CMD_UNINIT,                       // Destroy command
    NETIF_CMD_MAX,
} netif_cmd_t;

/// @brief Wireless security type
typedef enum {
  WIRELESS_OPEN = 0,                        ///< Wi-Fi Open security type
  WIRELESS_WPA,                             ///< Wi-Fi WPA security type
  WIRELESS_WPA2,                            ///< Wi-Fi WPA2 security type
  WIRELESS_WEP,                             ///< Wi-Fi WEP security type
  WIRELESS_WPA_ENTERPRISE,                  ///< Wi-Fi WPA enterprise security type
  WIRELESS_WPA2_ENTERPRISE,                 ///< Wi-Fi WPA2 enterprise security type
  WIRELESS_WPA_WPA2_MIXED,                  ///< Wi-Fi WPA/WPA2 mixed security type that supports both WPA and WPA2
  WIRELESS_WPA3,                            ///< Wi-Fi WPA3 security type
  WIRELESS_WPA3_TRANSITION,                 ///< Wi-Fi WPA3 Transition security type (not currently supported in AP mode)
  WIRELESS_WPA3_ENTERPRISE,                 ///< Wi-Fi WPA3 enterprise security type
  WIRELESS_WPA3_TRANSITION_ENTERPRISE,      ///< Wi-Fi WPA3 Transition enterprise security type
  WIRELESS_OWE,                             ///< Wi-Fi OWE (HaLow / WPA3)
  WIRELESS_SAE,                             ///< Wi-Fi SAE (HaLow / WPA3)
  WIRELESS_SECURITY_MAX,
  WIRELESS_SECURITY_UNKNOWN = 0xFFFF,       ///< Wi-Fi Unknown Security type
} wireless_security_t;

/// @brief Wireless encryption method
typedef enum {
  WIRELESS_DEFAULT_ENCRYPTION = 0,          ///< Default Wi-Fi encryption
  WIRELESS_NO_ENCRYPTION,                   ///< Wi-Fi with no Encryption (not currently supported in STA mode)
  WIRELESS_WEP_ENCRYPTION,                  ///< Wi-Fi with WEP Encryption (not currently supported in STA mode)
  WIRELESS_TKIP_ENCRYPTION,                 ///< Wi-Fi with TKIP Encryption (not currently supported in STA mode)
  WIRELESS_CCMP_ENCRYPTION,                 ///< Wi-Fi with CCMP Encryption
  WIRELESS_EAP_TLS_ENCRYPTION,              ///< Wi-Fi with Enterprise TLS Encryption
  WIRELESS_EAP_TTLS_ENCRYPTION,             ///< Wi-Fi with Enterprise TTLS Encryption
  WIRELESS_EAP_FAST_ENCRYPTION,             ///< Wi-Fi with Enterprise FAST Encryption
  WIRELESS_PEAP_MSCHAPV2_ENCRYPTION,        ///< Wi-Fi with Enterprise PEAP Encryption
  WIRELESS_EAP_LEAP_ENCRYPTION,             ///< Wi-Fi with Enterprise LEAP Encryption
  WIRELESS_ENCRYPTION_MAX
} wireless_encryption_t;

#pragma pack(push, 1)
/// @brief Wireless configuration
typedef struct
{
    uint8_t bssid[6];                       // BSSID (only for wireless network cards)
    char ssid[NETIF_SSID_VALUE_SIZE];       // SSID
    char pw[NETIF_PW_VALUE_SIZE];           // PASSWORD
    wireless_security_t security;           // Wireless security type
    wireless_encryption_t encryption;       // Wireless encryption
    uint8_t channel;                        // Channel (0: auto, others: specified)
    uint8_t max_client_num;                 // Maximum client count (only for AP network cards)
} wireless_config_t;

/** HaLow regdomain code buffer size (matches @ref MMWLAN_COUNTRY_CODE_LEN). */
#define NETIF_HALOW_COUNTRY_CODE_LEN        (16U)
/** Legacy WiFi region string buffer size ("world" + NUL, with headroom). */
#define NETIF_WIFI_COUNTRY_CODE_LEN         (8U)

#if NETIF_WIFI_HALOW_IS_ENABLE
/// @brief HaLow (mmx108) extended wireless configuration
typedef struct {
    char country_code[NETIF_HALOW_COUNTRY_CODE_LEN];  ///< Regdomain code (e.g. "US", "AU_2020")
    uint16_t tx_power_dbm;                  ///< TX power cap (0 = use regdomain max only)
    uint8_t ps_mode;                        ///< MMWLAN_PS_DISABLED / MMWLAN_PS_ENABLED
    uint8_t pmf_mode;                       ///< MMWLAN_PMF_REQUIRED / MMWLAN_PMF_DISABLED
    uint32_t scan_dwell_ms;                 ///< Foreground scan dwell time per channel
    uint8_t ndp_probe_enabled;              ///< NDP probe for internal/scan config
    uint16_t bgscan_short_interval_s;
    int8_t bgscan_signal_threshold_dbm;
    uint16_t bgscan_long_interval_s;
    int8_t rc_mcs;                          ///< TX MCS 0..9, or -1 (rate control default)
    int8_t rc_bw_mhz;                       ///< TX BW 1/2/4/8 MHz, or -1 (default)
    int8_t rc_gi;                           ///< GI: 0 short, 1 long, or -1 (default)
    uint8_t join_channel;                   ///< Auto-learned S1G channel for join selective scan (0: off)
} halow_wireless_config_t;
#endif

/// @brief Cellular configuration
typedef struct {
    char apn[32];                           // APN (Access Point Name)
    char user[64];                          // APN username
    char passwd[64];                        // APN password
    uint8_t apn_context_id;                 // APN context ID (read only) (0: Auto, others: specified)
    uint8_t authentication;                 // APN authentication
    uint8_t is_enable_roam;                 // Enable roaming
    uint8_t isp_selected;                   // ISP selected (0: Auto, 1: China Mobile, 2: China Unicom, 3: China Telecom, 4: American Verizon)
    char plmn[8];                           // Manual PLMN code (MCC+MNC, 5-6 digits); empty = auto COPS=0
    char pin[32];                           // SIM PIN
    char puk[32];                           // SIM PUK
    uint8_t ppp_context_id;                 // PPP context ID (0: Auto, others: specified)
    char ppp_pre_at_cmds[8][64];           // PPP pre-AT command list (8 commands, 64 characters each)
} cellular_config_t;

/// @brief Cellular information
typedef struct {
    int csq_value;                       // Signal strength value (0~31, 99: no signal)
    int ber_value;                       // Bit error rate value
    int csq_level;                       // Signal strength level (0~5)
    int rssi;                            // Received Signal Strength Indicator
    char model_name[64];                 // Device model name
    char imei[32];                       // Device IMEI
    char imsi[32];                       // SIM card IMSI
    char iccid[32];                      // SIM card ICCID
    char sim_status[32];                 // SIM card status
    char operator[32];                   // Current network operator name
    char version[32];                    // Firmware version
    char plmn_id[8];                     // Current network PLMN ID
    char cell_id[32];                    // Current cell ID
    char lac[32];                        // Location area code
    char network_type[16];               // Network type
    char registration_status[64];        // Network registration status
} cellular_info_t;

/// @brief Wireless scan information
typedef struct {
    int rssi;                               ///< RSSI value of the AP
    char ssid[NETIF_SSID_VALUE_SIZE];       ///< SSID of the AP
    uint8_t bssid[6];                       ///< BSSID of the AP
    uint8_t channel;                        ///< Channel number of the AP (legacy Wi-Fi)
    uint8_t security;                       ///< Security mode of the AP
    uint32_t channel_freq_hz;               ///< Center frequency (Hz), for HaLow S1G
    uint8_t bw_mhz;                         ///< Channel bandwidth (MHz), for HaLow S1G
} wireless_scan_info_t;

/// @brief Wireless scan result
typedef struct {
    uint8_t scan_count;                     ///< Number of available scan results
    wireless_scan_info_t *scan_info;        ///< Scan infos
} wireless_scan_result_t;
#pragma pack(pop)

/// @brief Wireless scan callback
typedef void (*wireless_scan_callback_t)(int recode, wireless_scan_result_t *scan_result);

/// @brief AP client (station) association event, reported by AP-capable netifs
typedef enum {
    NETIF_AP_CLIENT_CONNECTED    = 0,    ///< A station associated with our AP
    NETIF_AP_CLIENT_DISCONNECTED = 1,    ///< A station left our AP
} netif_ap_client_event_t;

/// @brief AP client event callback. Invoked in the netif driver's event
///        context — keep it short and non-blocking (store a timestamp / set
///        a flag; no netif calls, no waits).
/// @param event Association event kind
/// @param mac_addr Station MAC, 6 bytes, only valid during the call
typedef void (*netif_ap_client_event_cb_t)(netif_ap_client_event_t event,
                                           const uint8_t mac_addr[6]);

/// @brief Network interface event, fanned out by nm_report_netif_event().
///        IF_* come from controlled nm up/down paths (CLI / web / service),
///        LINK_* come from the drivers' own link monitoring (cable pulled,
///        router gone, USB unplug, firmware self-heal).
typedef enum {
    NETIF_EVT_IF_UP = 0,                ///< Controlled UP completed (nm up / CFG_EX auto-up, incl. service reconnect)
    NETIF_EVT_IF_DOWN,                  ///< Controlled DOWN/UNINIT completed (user-intended shutdown)
    NETIF_EVT_LINK_UP,                  ///< Link recovered autonomously (driver self-heal, USB plug-in)
    NETIF_EVT_LINK_DOWN,                ///< Link lost unexpectedly (cable pulled, router off, USB unplug)
    NETIF_EVT_AP_STA_CONNECTED,         ///< AP-mode station associated (data = const uint8_t mac[6])
    NETIF_EVT_AP_STA_DISCONNECTED,      ///< AP-mode station left (data = const uint8_t mac[6])
    NETIF_EVT_MAX,
} netif_event_id_t;

/// @brief Netif event callback. Invoked in the reporting driver's context
///        (SDK event thread, ISR thread, USB thread...) — keep it short and
///        non-blocking (update a flag / set an event; no netif calls, no
///        waits). data is only valid during the call.
/// @param if_name Interface name ("wl"/"ap"/"hw"/"wn"/"4g"/"ue"/"ud")
/// @param event Event kind
/// @param data Event payload (AP_STA_*: const uint8_t mac[6], else NULL)
/// @param user_ctx Context registered with nm_subscribe_netif_event()
typedef void (*netif_event_cb_t)(const char *if_name, netif_event_id_t event,
                                 const void *data, void *user_ctx);

/// @brief Network interface status
typedef struct {
    const char *if_name;                    // Network interface name
    char *host_name;                        // Host name
    netif_state_t state;                    // Network interface state
    netif_type_t type;                      // Network interface type
    
    int rssi;                               // RSSI (only for wireless/4G network interface)
    cellular_info_t cellular_info;          // Cellular information (only for 4G network interface)
    cellular_config_t cellular_cfg;         // Cellular configuration (only for 4G network interface)
    wireless_config_t wireless_cfg;         // Wireless configuration (only for wireless network interface)
#if NETIF_WIFI_HALOW_IS_ENABLE
    halow_wireless_config_t halow_cfg;      // HaLow extended config (only for hw netif)
#endif

    char fw_version[NETIF_FW_VERSION_SIZE]; // Firmware version
    uint8_t if_mac[6];                      // Network interface MAC address
    netif_ip_mode_t ip_mode;                // IP mode
    uint8_t ip_addr[4];                     // IP address
    uint8_t netmask[4];                     // Netmask address
    uint8_t gw[4];                          // Gateway address
} netif_info_t;

/// @brief Network interface configuration
typedef struct {
    char *host_name;                        // Host name

    cellular_config_t cellular_cfg;         // Cellular configuration (only for 4G network interface)
    wireless_config_t wireless_cfg;         // Wireless configuration (only for wireless network interface)
#if NETIF_WIFI_HALOW_IS_ENABLE
    halow_wireless_config_t halow_cfg;      // HaLow extended config (only for hw netif)
#endif

    uint8_t diy_mac[6];                     // Custom MAC address (all zeros means use default MAC address).
                                            // NOTE: currently IGNORED by the SI91x WiFi AP/STA netifs — their MAC
                                            // comes from the boot config (factory burn) and the FW's STA+1 AP
                                            // derivation; a per-interface sl_wifi_set_mac_address is rejected by
                                            // the FW once the concurrent profile exists (raw status 0x21). To be
                                            // revisited if vendor FW enables per-interface MAC programming.
    netif_ip_mode_t ip_mode;                // IP mode
    uint8_t ip_addr[4];                     // IP address
    uint8_t netmask[4];                     // Netmask address
    uint8_t gw[4];                          // Gateway address
} netif_config_t;

/// @brief Network interface control interface
/// @param if_name Network interface name
/// @param cmd Command
/// @param param Parameter
/// @return Error code
int netif_manager_ctrl(const char *if_name, netif_cmd_t cmd, void *param);

/// @brief Register network interface manager commands
/// @param None
void netif_manager_register_commands(void);

/// @brief Register network interface manager to system
/// @param None
void netif_manager_register(void);

/// @brief Unregister network interface manager
/// @param None
void netif_manager_unregister(void);

/// @brief Get network interface information list
/// @param netif_info_list Pointer to pointer of information list (needs external release)
/// @return Less than 0: failure, greater than or equal to 0: number of network interfaces
int nm_get_netif_list(netif_info_t **netif_info_list);

/// @brief Free network interface information list
/// @param netif_info_list Information list pointer
void nm_free_netif_list(netif_info_t *netif_info_list);

/// @brief Get network interface state
/// @param if_name Network interface name
/// @return Network interface state
netif_state_t nm_get_netif_state(const char *if_name);

/// @brief Get network interface information
/// @param if_name Network interface name
/// @param netif_info Network interface information pointer
/// @return Error code
int nm_get_netif_info(const char *if_name, netif_info_t *netif_info);

/// @brief Print network interface information
/// @param if_name Network interface name (if not empty, use it first)
/// @param netif_info Network interface information pointer
void nm_print_netif_info(const char *if_name, netif_info_t *netif_info);

/// @brief Get network interface configuration
/// @param if_name Network interface name
/// @param netif_cfg Network interface configuration pointer
/// @return Error code
int nm_get_netif_cfg(const char *if_name, netif_config_t *netif_cfg);

/// @brief Set network interface configuration (better call nm_get_netif_cfg before setting)
/// @param if_name Network interface name
/// @param netif_cfg Network interface configuration pointer
/// @return Error code
int nm_set_netif_cfg(const char *if_name, netif_config_t *netif_cfg);

/// @brief Check whether @p ip_h is a usable host under @p mask_h
///        (both host byte order).
///        Rejects: zero mask, discontinuous mask (must be contiguous
///        leading 1s then 0s), zero network prefix, network address
///        (host bits all 0), and directed broadcast (host bits all 1).
/// @return 1 usable, 0 invalid
int nm_ipv4_usable_host(uint32_t ip_h, uint32_t mask_h);

/// @brief Validate a static IPv4 IP/mask[/gateway] triplet (octet arrays).
///        IP must pass nm_ipv4_usable_host. When @p gw is non-NULL it must
///        also be a usable host under the same mask and share the subnet.
/// @return 1 valid, 0 invalid
int nm_ipv4_static_config_valid(const uint8_t ip[4], const uint8_t mask[4],
                                const uint8_t gw[4]);

/// @brief Validate a hotspot (AP) address plan as stored in the network
///        service config (dotted-quad strings).
///        Requirements: both parse; netmask non-zero, contiguous and no
///        longer than /24 (the AP DHCP pool is the plan's first three
///        octets + host octets 100..250, which must stay inside the
///        subnet — see dhcpserver.c); IP itself a usable host address
///        (not the network / directed broadcast address).
///        Empty strings are NOT valid (they mean "factory plan").
/// @param ip_str Dotted-quad IP string
/// @param mask_str Dotted-quad netmask string
/// @return 1 valid, 0 invalid
int nm_wifi_ap_addr_valid(const char *ip_str, const char *mask_str);

/// @brief Resolve the hotspot (AP) addressing plan: the persisted
///        wifi_ap_ip/netmask (web-configurable) when valid, else the
///        factory plan (NETIF_WIFI_AP_DEFAULT_IP/_MASK, 192.168.10.10/24).
///        Single source of truth for the AP address across boot apply,
///        the web API and the USB "ud" follow-AP mode.
/// @param ip_out Resolved AP IP (non-NULL)
/// @param mask_out Resolved AP netmask (non-NULL)
/// @param client_out Optional (NULL allowed): the fixed lease handed to the
///        USB PC in follow-AP mode — the plan's first three octets with
///        host octet .251 (outside the AP DHCP pool), stepped to .252 when
///        it would collide with the AP IP itself.
/// @return Error code (0 = success)
int nm_wifi_ap_addr_plan(ip4_addr_t *ip_out, ip4_addr_t *mask_out,
                         ip4_addr_t *client_out);

/// @brief Initialize network interface
/// @param if_name Network interface name
/// @return Error code
int nm_ctrl_netif_init(const char *if_name);

/// @brief Start network interface
/// @param if_name Network interface name
/// @return Error code
int nm_ctrl_netif_up(const char *if_name);

/// @brief Stop network interface
/// @param if_name Network interface name
/// @return Error code
int nm_ctrl_netif_down(const char *if_name);

/// @brief Deinitialize network interface
/// @param if_name Network interface name
/// @return Error code
int nm_ctrl_netif_deinit(const char *if_name);

/// @brief Get default network interface name
/// @param None
/// @return Default network interface name
const char *nm_get_default_netif_name(void);

/// @brief Get default network interface information
/// @param netif_info Default network interface information
/// @return Error code
int nm_ctrl_get_default_netif_info(netif_info_t *netif_info);

/// @brief Set default network interface
/// @param if_name Network interface name
/// @return Error code
int nm_ctrl_set_default_netif(const char *if_name);

/// @brief Get configured default network interface name (but may not be the one in use)
/// @param None
/// @return Default network interface name
const char *nm_get_set_default_netif_name(void);

/// @brief Set DNS server (maximum number is DNS_MAX_SERVERS)
/// @param idx DNS server index
/// @param dns_server DNS server address
/// @return Error code
int nm_ctrl_set_dns_server(int idx, uint8_t *dns_server);

/* NTP server name row size for nm_sntp_apply_config(). Must stay equal to
 * NTP_SERVER_NAME_MAX_LEN in json_config_mgr.h — a _Static_assert in
 * netif_manager.c enforces it at compile time. */
#define NM_SNTP_SERVER_NAME_MAX_LEN     64

/// @brief Apply an NTP configuration to the lwIP SNTP client at runtime:
///        stop SNTP, re-point the server table (names are copied into a
///        persistent buffer — lwIP stores pointers, not strings), restart
///        polling when enabled. An enable/restart fires one sync immediately.
/// @param servers Server name rows (empty first char = unused slot); NULL only allowed when count is 0
/// @param count Number of rows (clamped to SNTP_MAX_SERVERS)
/// @param enable Non-zero to run the SNTP client, 0 to stop it
/// @return 0 on success, negative on invalid params
int nm_sntp_apply_config(const char servers[][NM_SNTP_SERVER_NAME_MAX_LEN], uint8_t count, int enable);

/// @brief Whether the lwIP SNTP client is currently running
/// @return 1 if running, 0 otherwise
int nm_sntp_is_running(void);

/// @brief Get DNS server (maximum number is DNS_MAX_SERVERS)
/// @param idx DNS server index
/// @param dns_server DNS server address
/// @return Error code
int nm_ctrl_get_dns_server(int idx, uint8_t *dns_server);

/// @brief Wireless scan (default interface: Wi-Fi STA wl)
/// @param callback Callback function
/// @return Error code
int nm_wireless_start_scan(wireless_scan_callback_t callback);

/// @brief Wireless scan on specified interface (wl/ap/hw)
int nm_wireless_start_scan_ex(const char *if_name, wireless_scan_callback_t callback);

/// @brief Get wireless scan result (default: wl)
wireless_scan_result_t *nm_wireless_get_scan_result(void);

/// @brief Get wireless scan result for specified interface
wireless_scan_result_t *nm_wireless_get_scan_result_ex(const char *if_name);

/// @brief Update wireless scan result (default: wl)
int nm_wireless_update_scan_result(uint32_t timeout);

/// @brief Update wireless scan result for specified interface
int nm_wireless_update_scan_result_ex(const char *if_name, uint32_t timeout);

/// @brief Like nm_wireless_update_scan_result_ex; full_channel selects softAP
///        tear-down (1) vs same-channel keep-AP scan (0). HaLow ignores the flag.
int nm_wireless_update_scan_result_mode(const char *if_name, uint32_t timeout, int full_channel);

/// @brief Re-home WiFi softAP onto channel when UP and mismatched.
int nm_wifi_ap_align_to_channel(uint8_t channel);

/// @brief Print wireless scan result
/// @param if_name Interface name (NULL for legacy Wi-Fi channel print)
/// @param scan_result Scan result
void nm_print_wireless_scan_result(const char *if_name, wireless_scan_result_t *scan_result);

/// @brief Subscribe to AP client connect/disconnect events. Every registered
///        callback is invoked for each event; the same callback may not be
///        registered twice.
/// @param cb Callback (non-NULL)
/// @return AICAM_OK on success, negative aicam_result_t otherwise
int nm_subscribe_ap_client_event(netif_ap_client_event_cb_t cb);

/// @brief Remove an AP client event subscription
/// @param cb Previously registered callback
/// @return AICAM_OK on success, negative aicam_result_t otherwise
int nm_unsubscribe_ap_client_event(netif_ap_client_event_cb_t cb);

/// @brief Internal: fan an AP client event out to all subscribers. Called by
///        the AP-capable netif implementation (sl_net_netif) from its SDK
///        event handler — not part of the application API.
/// @param event Association event kind
/// @param mac_addr Station MAC, 6 bytes
void nm_report_ap_client_event(netif_ap_client_event_t event, const uint8_t mac_addr[6]);

/// @brief Subscribe to generic netif events (link up/down, controlled
///        up/down, AP station join/leave). Every registered callback is
///        invoked for each event; the same callback may not be registered
///        twice. Callbacks run in the reporting driver's context.
/// @param cb Callback (non-NULL)
/// @param user_ctx Opaque context passed back to the callback (may be NULL)
/// @return AICAM_OK on success, negative aicam_result_t otherwise
int nm_subscribe_netif_event(netif_event_cb_t cb, void *user_ctx);

/// @brief Remove a netif event subscription
/// @param cb Previously registered callback
/// @return AICAM_OK on success, negative aicam_result_t otherwise
int nm_unsubscribe_netif_event(netif_event_cb_t cb, void *user_ctx);

/// @brief Internal: fan a netif event out to all subscribers. Called by the
///        netif manager (controlled up/down transitions) and by the drivers
///        (link monitoring) — not part of the application API.
/// @param if_name Interface name
/// @param event Event kind
/// @param data Event payload (AP_STA_*: const uint8_t mac[6], else NULL)
void nm_report_netif_event(const char *if_name, netif_event_id_t event, const void *data);

#ifdef __cplusplus
}
#endif

#endif /* __NETIF_MANAGER_H__ */
