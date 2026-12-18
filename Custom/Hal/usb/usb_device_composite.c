/**
 * @file    usb_device_composite.c
 * @brief   CherryUSB device on USB1_OTG_HS (J21 Type-C):
 *          - CDC-ACM virtual COM redirected to the debug log/console
 *          - RNDIS network adapter (lwip netif + DHCP server for the PC),
 *            only when the device starts with the RNDIS function active
 *
 * Role note (vs the host side): here the NE301 is the USB *device*. The PC
 * is the USB host: it sees one virtual COM port carrying the same
 * log/console as the USART2 debug UART, plus — when RNDIS is active — one
 * RNDIS NIC (shares the NE301's network via lwip IP forwarding; lwipopts
 * has IP_FORWARD=1).
 *
 * Boot policy (synced from NE302): usb_cherry_device_boot_start() runs at
 * boot and brings the CDC console up on every start; the RNDIS NIC is added
 * only on the configuration-mode path (see usb_dev_boot_task). The function
 * set can also be switched later via `usb_cherry_device_set_rndis()` or the
 * debug CLI: `usb device <init|deinit|status>`.
 */
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "cmsis_os2.h"
#include "stm32n6xx_hal.h"
#include "usb_cherry.h"
#include "usbd_core.h"
#include "usbd_rndis.h"
#include "usbd_cdc_acm.h"
#include "lwip/tcpip.h"
#include "lwip/netifapi.h"
#include "lwip/etharp.h"
#include "lwip/udp.h"
#include "lwip/timeouts.h"
#include "chip_id_mac.h"
#include "Log/debug.h"
#include "u0_module.h"
#include "system_service.h"
#include "json_config_mgr.h"
#include "netif_manager.h"   /* ud netif glue + LINK_UP/DOWN event reports */
#include "common_utils.h"    /* ALIGN_32 / IN_PSRAM for static thread stacks */

/* Routine bus/console chatter. Set to 1 to re-enable [USB-DEV] debug prints. */
#ifndef USB_DEV_VERBOSE
#define USB_DEV_VERBOSE 0
#endif
#if USB_DEV_VERBOSE
#define USB_DEV_DBG(...) printf(__VA_ARGS__)
#else
#define USB_DEV_DBG(...) do { } while (0)
#endif

/*!< RNDIS function endpoints */
#define RNDIS_IN_EP  0x81
#define RNDIS_OUT_EP 0x02
#define RNDIS_INT_EP 0x83

/*!< CDC-ACM (console) function endpoints */
#define CDC_IN_EP  0x85
#define CDC_OUT_EP 0x04
#define CDC_INT_EP 0x86

#define USBD_VID           0x0483
/* NOT 0x5740: ST's legacy VCP driver INF (stmcdc.inf 1.3.1) matches the
 * WHOLE DEVICE on USB\VID_0483&PID_5740. A hardware-id match outranks
 * usbccgp's USB\COMPOSITE, so on a PC with that driver installed the
 * composite device is claimed as a single COM port: no function split,
 * no RNDIS netif node, no error shown. 0x3010 is unregistered under this
 * VID (outside ST's demo and ST-Link ranges), so no vendor INF lists it
 * and Windows binds by interface class: usbccgp + netrndis + usbser. */
#define USBD_PID           0x3010
#define USBD_MAX_POWER     100
#define USBD_LANGID_STRING 1033

/*!< config descriptor size */
#define USB_CONFIG_SIZE (9 + CDC_RNDIS_DESCRIPTOR_LEN + CDC_ACM_DESCRIPTOR_LEN)

#ifdef CONFIG_USB_HS
#define CDC_MAX_MPS 512
#else
#define CDC_MAX_MPS 64
#endif

/* PC-facing subnet served by the RNDIS function (device = .1, DHCP pool). */

/* ==================== mini DHCP server (PC side) ====================
 *
 * Point-to-point link semantics: exactly one PC client. The shared
 * dhcpserver.c is a whitelist design for the AP path (station MACs are
 * registered at WiFi association; see handle_dhcp) and silently drops
 * unknown RNDIS MACs, so the composite device carries its own minimal
 * RFC2131 server: DISCOVER->OFFER, REQUEST->ACK/NAK, always broadcast.
 * ========================================================================= */

#define UDHCP_SERVER_PORT      67
#define UDHCP_CLIENT_PORT      68
/* Addressing is RUNTIME (see usb_dev_addr_from_config / g_ud_server_ip):
 *  - follow-AP mode (default): share the hotspot address (nm_wifi_ap_addr_plan
 *    — web-configurable, factory 192.168.10.10/24), single USB client leases
 *    .251 (outside the AP dhcpserver pool 100..250).
 *  - custom mode: usb_config.ip/netmask; the client leases <ip host+1>. */
#define UDHCP_LEASE_TIME_S     86400

/* defined below (netif section) */
static struct netif rndis_dev_netif;

#define DHCP_MSG_FIXED_LEN     236
#define DHCP_MAGIC_COOKIE      0x63538263ul

#define DHCPDISCOVER           1
#define DHCPOFFER              2
#define DHCPREQUEST            3
#define DHCPDECLINE            4
#define DHCPACK                5
#define DHCPNAK                6
#define DHCPRELEASE            7
#define DHCPINFORM             8

static struct udp_pcb *g_udhcp_pcb;
static osSemaphoreId_t g_rndis_tx_sem;
static osSemaphoreId_t g_cdc_console_sem; /* worker wait object (console + rndis rx) */

/* RNDIS netif addressing, resolved from usb_config at netif start:
 * server == netif IP (also router/DNS/server-id), client == the single
 * fixed lease for the USB PC. Follow-AP default: the hotspot plan
 * (factory 192.168.10.10/24), client .251. */
static ip4_addr_t g_ud_server_ip;
static ip4_addr_t g_ud_netmask;
static ip4_addr_t g_ud_client_ip;

static void put_ip4_bytes(uint8_t *dst, const ip4_addr_t *src)
{
    dst[0] = ip4_addr1(src);
    dst[1] = ip4_addr2(src);
    dst[2] = ip4_addr3(src);
    dst[3] = ip4_addr4(src);
}
/* fixed header of a bootp/dhcp message (236 bytes before the cookie) */
struct udhcp_msg {
    uint8_t op, htype, hlen, hops;
    uint8_t xid[4];
    uint16_t secs, flags;
    uint8_t ciaddr[4], yiaddr[4], siaddr[4], giaddr[4];
    uint8_t chaddr[16];
    uint8_t sname[64];
    uint8_t file[128];
};

/* Parse one DHCP option; returns length and sets *value on hit. */
static const uint8_t *udhcp_find_opt(const uint8_t *opts, uint16_t max, uint8_t opt_id, uint8_t *out_len)
{
    uint16_t i = 0;
    while (i + 1 < max) {
        uint8_t code = opts[i];
        if (code == 0) { i++; continue; }        /* pad */
        if (code == 255) break;                  /* end */
        uint8_t len = opts[i + 1];
        if (i + 2 + len > max) break;
        if (code == opt_id) {
            *out_len = len;
            return &opts[i + 2];
        }
        i = (uint16_t)(i + 2 + len);
    }
    return NULL;
}

static void udhcp_send_reply(struct udhcp_msg *req, uint8_t msg_type,
                             const uint8_t yiaddr[4], bool include_addr)
{
    /* reply on tcpip thread (udp recv context): reuse the request xid/chaddr */
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, DHCP_MSG_FIXED_LEN + 64, PBUF_RAM);
    if (p == NULL) return;

    uint8_t *out = (uint8_t *)p->payload;
    memset(out, 0, p->len);
    struct udhcp_msg *rsp = (struct udhcp_msg *)out;
    rsp->op = 2;                     /* BOOTREPLY */
    rsp->htype = req->htype;
    rsp->hlen = req->hlen;
    memcpy(rsp->xid, req->xid, 4);
    rsp->flags = req->flags;
    if (include_addr) memcpy(rsp->yiaddr, yiaddr, 4);
    /* siaddr: next-server — mirror the AP dhcpserver (some clients check it) */
    put_ip4_bytes(rsp->siaddr, &g_ud_server_ip);
    memcpy(rsp->chaddr, req->chaddr, 16);

    uint16_t o = DHCP_MSG_FIXED_LEN;
    out[o++] = 99; out[o++] = 130; out[o++] = 83; out[o++] = 99; /* cookie */
    /* 53: message type */
    out[o++] = 53; out[o++] = 1; out[o++] = msg_type;
    /* 54: server identifier */
    out[o++] = 54; out[o++] = 4;
    put_ip4_bytes(&out[o], &g_ud_server_ip); o += 4;
    if (include_addr) {
        /* 51: lease time */
        out[o++] = 51; out[o++] = 4;
        out[o++] = (uint8_t)(UDHCP_LEASE_TIME_S >> 24); out[o++] = (uint8_t)(UDHCP_LEASE_TIME_S >> 16);
        out[o++] = (uint8_t)(UDHCP_LEASE_TIME_S >> 8);  out[o++] = (uint8_t)(UDHCP_LEASE_TIME_S);
        /* 1: subnet mask */
        out[o++] = 1; out[o++] = 4;
        put_ip4_bytes(&out[o], &g_ud_netmask); o += 4;
        /* 3: router — the device itself */
        out[o++] = 3; out[o++] = 4;
        put_ip4_bytes(&out[o], &g_ud_server_ip); o += 4;
        /* 6: dns (the device itself) */
        out[o++] = 6; out[o++] = 4;
        put_ip4_bytes(&out[o], &g_ud_server_ip); o += 4;
    }
    out[o++] = 255; /* end */

    /* RFC 2131: a BOOTP message is at least 300 bytes. Windows silently
     * drops shorter replies — zero-pad (option 0 = PAD) up to the floor,
     * exactly like the AP-side dhcpserver does (see its send_packet). */
    uint16_t send_len = (o < 300) ? 300 : o;
    p->len = p->tot_len = send_len;

    ip_addr_t dst;
    IP4_ADDR(&dst, 255, 255, 255, 255);
    err_t send_err = udp_sendto(g_udhcp_pcb, p, &dst, UDHCP_CLIENT_PORT);
    if (send_err != ERR_OK) {
        printf("[USB-DEV] dhcp tx type=%u err=%d\r\n", msg_type, (int)send_err);
    }
    pbuf_free(p);
}

static void udhcp_recv(void *arg, struct udp_pcb *pcb, struct pbuf *p,
                       const ip_addr_t *addr, uint16_t port)
{
    (void)arg; (void)pcb; (void)addr; (void)port;

    uint8_t client_ip[4];
    put_ip4_bytes(client_ip, &g_ud_client_ip);

    if (p == NULL || p->len < DHCP_MSG_FIXED_LEN + 4) {
        if (p) pbuf_free(p);
        return;
    }

    struct udhcp_msg *req = (struct udhcp_msg *)p->payload;
    uint16_t opts_len = (uint16_t)(p->len - DHCP_MSG_FIXED_LEN - 4);
    const uint8_t *opts = p->payload + DHCP_MSG_FIXED_LEN + 4;

    uint8_t olen = 0;
    const uint8_t *v53 = udhcp_find_opt(opts, opts_len, 53, &olen);
    uint8_t msg_type = (v53 && olen >= 1) ? v53[0] : 0;
    const uint8_t *v50 = udhcp_find_opt(opts, opts_len, 50, &olen);
    const uint8_t *v54 = udhcp_find_opt(opts, opts_len, 54, &olen);

    switch (msg_type) {
        case DHCPDISCOVER:
            udhcp_send_reply(req, DHCPOFFER, client_ip, true);
            break;
        case DHCPREQUEST: {
            /* SELECTING names a server (54): must be us. RENEWING has no 54. */
            bool server_match = true;
            if (v54 && olen == 4) {
                server_match = (v54[0] == ip4_addr1(&g_ud_server_ip) &&
                                v54[1] == ip4_addr2(&g_ud_server_ip) &&
                                v54[2] == ip4_addr3(&g_ud_server_ip) &&
                                v54[3] == ip4_addr4(&g_ud_server_ip));
            }
            if (!server_match) {
                break; /* another server's client */
            }
            /* requested address (option 50) or ciaddr must be ours */
            bool addr_ok = false;
            if (v50 && olen == 4) {
                addr_ok = (memcmp(v50, client_ip, 4) == 0);
            } else if (req->ciaddr[0] | req->ciaddr[1] | req->ciaddr[2] | req->ciaddr[3]) {
                addr_ok = (memcmp(req->ciaddr, client_ip, 4) == 0);
            }
            if (addr_ok) {
                udhcp_send_reply(req, DHCPACK, client_ip, true);
            } else {
                udhcp_send_reply(req, DHCPNAK, NULL, false);
            }
            break;
        }
        case DHCPINFORM:
            udhcp_send_reply(req, DHCPACK, NULL, false);
            break;
        default:
            break; /* RELEASE / DECLINE: nothing to free (single slot) */
    }

    pbuf_free(p);
}

static void udhcp_start(void)
{
    LOCK_TCPIP_CORE();
    if (g_udhcp_pcb != NULL) {
        UNLOCK_TCPIP_CORE();
        return;
    }

    g_udhcp_pcb = udp_new();
    if (g_udhcp_pcb == NULL) {
        UNLOCK_TCPIP_CORE();
        printf("[USB-DEV] mini-dhcps: udp_new failed\r\n");
        return;
    }
    ip_set_option(g_udhcp_pcb, SOF_BROADCAST);
    /* The AP dhcpserver binds the SAME IP:port (shared-subnet plan: one web
     * address for hotspot + USB). udp_bind() rejects the duplicate unless
     * BOTH pcbs set SOF_REUSEADDR; incoming traffic is split by the
     * pcb->netif_idx set below. */
    ip_set_option(g_udhcp_pcb, SOF_REUSEADDR);
    /* Bind to THIS netif's address with pcb->netif_idx set: with the shared
     * subnet both port-67 servers bind the same IP (REUSEADDR above makes
     * that legal), and incoming datagrams are delivered only to the pcb
     * whose netif_idx matches the receiving netif — so this server answers
     * only USB clients, the AP dhcpserver only hotspot clients. */
    g_udhcp_pcb->netif_idx = (u8_t)(rndis_dev_netif.num + 1);
    if (udp_bind(g_udhcp_pcb, &rndis_dev_netif.ip_addr, UDHCP_SERVER_PORT) != ERR_OK) {
        udp_remove(g_udhcp_pcb);
        g_udhcp_pcb = NULL;
        UNLOCK_TCPIP_CORE();
        printf("[USB-DEV] mini-dhcps: bind failed\r\n");
        return;
    }
    udp_recv(g_udhcp_pcb, udhcp_recv, NULL);
    UNLOCK_TCPIP_CORE();
    {
        /* ip4addr_ntoa returns ONE shared static buffer — three calls in a
         * single printf would print the same (last) string three times. */
        char c_ip[16], s_ip[16], m_ip[16];
        strcpy(c_ip, ip4addr_ntoa(&g_ud_client_ip));
        strcpy(s_ip, ip4addr_ntoa(&g_ud_server_ip));
        strcpy(m_ip, ip4addr_ntoa(&g_ud_netmask));
        USB_DEV_DBG("[USB-DEV] mini-dhcps: serving %s (device %s/%s)\r\n", c_ip, s_ip, m_ip);
    }
}

static void udhcp_stop(void)
{
    LOCK_TCPIP_CORE();
    if (g_udhcp_pcb != NULL) {
        udp_disconnect(g_udhcp_pcb);
        udp_remove(g_udhcp_pcb);
        g_udhcp_pcb = NULL;
    }
    UNLOCK_TCPIP_CORE();
}

/* Runtime function-set selector: 1 = RNDIS NIC + CDC console (config-mode
 * boot path / CLI / "ud" netif), 0 = CDC console only (sleep fast-boot
 * path). Decides both the reported config descriptor and whether the RNDIS
 * interfaces/netif are registered at usbd_initialize time. */
static volatile uint8_t g_rndis_active;

static const uint8_t device_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xEF, 0x02, 0x01, USBD_VID, USBD_PID, 0x0100, 0x01)
};

/* Composite configuration: RNDIS (IAD, interfaces 0-1) + CDC-ACM (2-3) */
static const uint8_t config_descriptor_rndis_cdc[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE, 0x04, 0x01, USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    CDC_RNDIS_DESCRIPTOR_INIT(0x00, RNDIS_INT_EP, RNDIS_OUT_EP, RNDIS_IN_EP, CDC_MAX_MPS, 0x02),
    CDC_ACM_DESCRIPTOR_INIT(0x02, CDC_INT_EP, CDC_OUT_EP, CDC_IN_EP, CDC_MAX_MPS, 0x04)
};

/* Console-only configuration: CDC-ACM (interfaces 0-1).
 * Selected on the sleep fast-boot path, where the RNDIS NIC (and its lwip
 * netif + DHCP server + tx thread) must not come up — the CDC console is
 * the only function the wake cycle needs. */
#define USB_CONFIG_SIZE_CDC (9 + CDC_ACM_DESCRIPTOR_LEN)
static const uint8_t config_descriptor_cdc_only[] = {
    USB_CONFIG_DESCRIPTOR_INIT(USB_CONFIG_SIZE_CDC, 0x02, 0x01, USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    CDC_ACM_DESCRIPTOR_INIT(0x00, CDC_INT_EP, CDC_OUT_EP, CDC_IN_EP, CDC_MAX_MPS, 0x02)
};

static const uint8_t device_quality_descriptor[] = {
    0x0a,
    USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
    0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00,
};

static const char *string_descriptors[] = {
    (const char[]){ 0x09, 0x04 }, /* Langid,    index 0 */
    "NE301",                      /* Manufacturer, 1 */
    "NE301 USB Device",           /* Product,       2 (also RNDIS ifaces) */
    "NE301CDC0001",               /* Serial Number, 3 */
    "NE301 CDC Console",          /* CDC-ACM ifaces, 4 (str_idx in descriptor!) */
};

static const uint8_t *device_descriptor_callback(uint8_t speed)
{
    (void)speed;
    return device_descriptor;
}

static const uint8_t *config_descriptor_callback(uint8_t speed)
{
    (void)speed;
    return g_rndis_active ? config_descriptor_rndis_cdc : config_descriptor_cdc_only;
}

static const uint8_t *device_quality_descriptor_callback(uint8_t speed)
{
    (void)speed;
    return device_quality_descriptor;
}

static const char *string_descriptor_callback(uint8_t speed, uint8_t index)
{
    (void)speed;
    if (index >= (sizeof(string_descriptors) / sizeof(char *))) {
        return NULL;
    }
    return string_descriptors[index];
}

static const struct usb_descriptor composite_descriptor = {
    .device_descriptor_callback = device_descriptor_callback,
    .config_descriptor_callback = config_descriptor_callback,
    .device_quality_descriptor_callback = device_quality_descriptor_callback,
    .string_descriptor_callback = string_descriptor_callback
};

/* ==================== RNDIS lwip netif (PC side) ==================== */

static struct netif rndis_dev_netif = { .name = {'u', 'd'} };
/* Serializes init/deinit so concurrent web/CLI/netif callers cannot
 * osThreadNew onto the static PSRAM stacks while a previous worker is
 * still exiting (or double-create with the same stack_mem). */
static osMutexId_t g_usb_dev_life_mtx;
/* Set if Terminate failed while a static stack may still be owned — init
 * must refuse until a later deinit succeeds. */
static volatile uint8_t g_usb_dev_stack_held;
static volatile uint8_t g_usb_dev_tx_stack_held;
static volatile uint8_t g_dev_inited;
static volatile uint8_t g_dev_configured;
/* Set on first SET_CONFIGURATION this init cycle. Distinguishes healthy
 * first-time enum from sticky cfg:0 after a working life. Cleared on deinit. */
static volatile uint8_t g_dev_seen_configured;
/* Survives deinit/init (function switch, IP bounce, web toggle) so sticky
 * detection still arms after a controlled stop/start. */
static volatile uint8_t g_dev_ever_configured;
/* Deferred USB bus events: usbd_event_handler runs in DWC2 IRQ context.
 * printf + nm_report_netif_event (mutex + subscriber callbacks) must NOT
 * run there — under a Windows reset storm they delay EP0 setup handling
 * and the host keeps resetting forever ("device abnormal"). Worker drains
 * these bits. */
#define DEV_EVT_LINK_UP      (1u << 0)
#define DEV_EVT_LINK_DOWN    (1u << 1)
#define DEV_EVT_ARM_CDC      (1u << 2)
#define DEV_EVT_LOG_RESET    (1u << 3)
#define DEV_EVT_LOG_CFG      (1u << 4)
#define DEV_EVT_LOG_SUSPEND  (1u << 5)
#define DEV_EVT_LOG_RESUME   (1u << 6)
#define DEV_EVT_LOG_DISC     (1u << 7)
static volatile uint8_t g_dev_evt_pending;
/* Host stopped driving the bus (unplug-as-suspend, or host sleep): suppress
 * new transfers until RESUME/RESET. */
static volatile uint8_t g_dev_suspended;

/* Sticky cfg:0 detector (diagnose only — no auto SDIS / soft-reconnect).
 *
 * Host-side pauses (including VM USB ownership) can look like reset storms;
 * pulsing SDIS there fights the host and can break an otherwise healthy
 * session. Only dump after a long unconfigured window. */
#define DEV_STUCK_RESETS        8u
#define DEV_STUCK_WINDOW_MS     20000u
#define DEV_STUCK_UNCFG_MS      20000u
#define DEV_STUCK_COOLDOWN_MS   60000u
static uint8_t g_uncfg_reset_streak;
static uint32_t g_uncfg_reset_first_ms;
static uint32_t g_uncfg_since_ms; /* tick when we left configured (0 = configured) */
static uint32_t g_stuck_dump_cooldown_until_ms;
static volatile uint8_t g_rndis_tx_busy;
/* g_ud_client_ip (with the other runtime addresses at the top of the file)
 * is the fixed lease the mini DHCP server hands the USB PC. */

/*
 * Egress selection by SOURCE address. lwip's ip4_route() walks netif_list
 * and returns the FIRST netif whose subnet matches the destination — and
 * netif_add() puts new interfaces at the head, so whenever an uplink
 * (wl/wn/hw/ue) lands on the hotspot subnet (192.168.10.0/24), replies to
 * hotspot clients (e.g. 192.168.10.100) would egress the uplink and never
 * reach the client. lwip 2.2.1 also does NOT pin freshly accepted TCP
 * connections to the ingress netif (the listen pcb's netif_idx stays
 * NETIF_NO_INDEX), so web replies fall back to ip4_route() as well.
 * Wired into lwip via LWIP_HOOK_IP4_ROUTE_SRC (lwipopts.h); called from
 * ip4_route_src() with src, and from ip4_route() with src == NULL after
 * its own netif walk already failed:
 *   - dest == the USB PC lease and ud is running -> ud. Required in
 *     follow-AP mode where ud shares the hotspot subnet/address: the USB
 *     PC (.251) is ud's alone.
 *   - src set, not ANY, and owned by a netif (exact address match) that
 *     also has dest on its subnet -> that netif. Replies leave through
 *     the interface whose address was contacted, so the AP answers
 *     hotspot flows and an uplink answers its own. ud is skipped here:
 *     in follow-AP mode it mirrors the AP's address and the AP owns
 *     those flows.
 *   - everything else -> NULL (fall through to lwip's own logic).
 */
struct netif *usb_ud_ip4_route_hook(const ip4_addr_t *src, const ip4_addr_t *dest)
{
    struct netif *ud = &rndis_dev_netif;

    if (dest == NULL) {
        return NULL;
    }

    /* the single USB PC lease is always served on ud */
    if (g_dev_inited && netif_is_up(ud) && netif_is_link_up(ud) &&
        ip4_addr_cmp(dest, &g_ud_client_ip)) {
        return ud;
    }

    /* source-address steering: the netif that OWNS src (exact IP match,
     * not just subnet overlap) and has dest on its subnet */
    if (src != NULL && !ip4_addr_isany(src)) {
        for (struct netif *n = netif_list; n != NULL; n = n->next) {
            if (n == ud) {
                continue;
            }
            if (netif_is_up(n) && netif_is_link_up(n) &&
                !ip4_addr_isany_val(*netif_ip4_addr(n)) &&
                ip4_addr_cmp(src, netif_ip4_addr(n)) &&
                ip4_addr_netcmp(dest, netif_ip4_addr(n), netif_ip4_netmask(n))) {
                return n;
            }
        }
    }

    /* no exact source owner (or no source at all): lwip's own logic */
    return NULL;
}

/* Diagnostics for `usb device status` (IRQ-safe increments) */
static volatile uint32_t g_stat_rndis_rx_frames;
static volatile uint32_t g_stat_rndis_rx_bytes;
static volatile uint32_t g_stat_rndis_tx_frames;
static volatile uint32_t g_stat_rndis_tx_drop;
static volatile uint32_t g_stat_rx_ipv4, g_stat_rx_arp, g_stat_rx_ipv6, g_stat_rx_other;
static volatile uint32_t g_stat_rx_input_err;
static volatile uint32_t g_stat_in_done;
static volatile uint32_t g_stat_in_last_len;

/*
 * TX is queue-decoupled: linkoutput only enqueues a pbuf reference and
 * returns, so the tcpip thread never blocks on USB completion and lwip can
 * pipeline segments. A dedicated thread serializes the actual IN transfers
 * (the class has a single TX buffer) and owns the busy/claim dance.
 */
#define RNDIS_DEV_TX_QUEUE_DEPTH 64

static osMessageQueueId_t g_rndis_tx_queue;
static osThreadId_t g_rndis_tx_thread;
static volatile uint8_t g_rndis_tx_run;

/* Static PSRAM stacks: avoid the 64 KB StackBytePool (fragmentation +
 * deinit/init churn) and give diag/netif call chains real headroom. */
static uint8_t g_usb_dev_stack[4096] ALIGN_32 IN_PSRAM;
static uint8_t g_usb_dev_tx_stack[4096] ALIGN_32 IN_PSRAM;
static uint8_t g_usb_dev_boot_stack[4096] ALIGN_32 IN_PSRAM;

static const osThreadAttr_t rndis_dev_tx_attr = {
    .name = "usb_dev_tx",
    /* Keep BELOW the watchdog feeder (wdgTask ~32): at Realtime this
     * thread starved the IWDG feeder under sustained 20 Mbps traffic and
     * reset the board. AboveNormal held 16 Mbps safely. */
    .priority = (osPriority_t) osPriorityAboveNormal,
    .stack_mem = g_usb_dev_tx_stack,
    .stack_size = sizeof(g_usb_dev_tx_stack),
};

/* Wait up to total_ms for the IN completion token. Slice at 10 ms so
 * reset / suspend / deinit can abort the wait instead of blocking the
 * full window (deinit only gives ~500 ms before Terminate). */
static int rndis_dev_tx_wait_done(uint32_t total_ms)
{
    uint32_t waited = 0;

    while (waited < total_ms) {
        if (!g_rndis_tx_run || !g_dev_configured || g_dev_suspended) {
            return -1;
        }
        if (osSemaphoreAcquire(g_rndis_tx_sem, 10) == osOK) {
            return 0;
        }
        waited += 10u;
    }
    return -1;
}

static void rndis_dev_tx_abort_pending(void)
{
    (void)usbd_dwc2_ep_abort_xfer(0, RNDIS_IN_EP);
    usbd_rndis_tx_abort();
    g_rndis_tx_busy = 0;
    (void)osSemaphoreAcquire(g_rndis_tx_sem, 0);
}

static void rndis_dev_tx_worker(void *argument)
{
    (void)argument;
    struct pbuf *p;

    while (g_rndis_tx_run) {
        if (osMessageQueueGet(g_rndis_tx_queue, &p, NULL, osWaitForever) != osOK) continue;
        if (p == NULL) {
            /* Sentinel from rndis_dev_netif_stop — exit when stopped. */
            continue;
        }
        if (!g_dev_configured || g_dev_suspended) {
            g_stat_rndis_tx_drop++;
            pbuf_free(p);
            continue;
        }

        /* Drain any stale completion token, then submit and wait for THIS
         * transfer's completion. (A plain "wait if busy" pattern misfires:
         * with a max-count-1 semaphore, a leftover token makes the wait
         * pass immediately while busy is still set -> spurious drops ->
         * TCP collapse.) */
        (void)osSemaphoreAcquire(g_rndis_tx_sem, 0);
        g_rndis_tx_busy = 1;
        if (usbd_rndis_eth_tx(p) == 0) {
            g_stat_rndis_tx_frames++;
            if (rndis_dev_tx_wait_done(500) != 0) {
                /* Timeout, or reset/suspend/stop — drop the armed IN so
                 * deinit and the next frame are not blocked behind it. */
                rndis_dev_tx_abort_pending();
                g_stat_rndis_tx_drop++;
            }
        } else if (usbd_rndis_tx_pending() ||
                   usbd_dwc2_ep_xfer_pending(0, RNDIS_IN_EP)) {
            /* Class/HW still own a prior IN. Do NOT clear busy and walk on —
             * that left ep81:1 with rndis_tx:0 and every later packet BUSY. */
            if (rndis_dev_tx_wait_done(500) != 0) {
                rndis_dev_tx_abort_pending();
            } else {
                g_rndis_tx_busy = 0;
            }
            g_stat_rndis_tx_drop++;
        } else {
            g_rndis_tx_busy = 0;
            g_stat_rndis_tx_drop++;
        }
        pbuf_free(p); /* the class copies into its own TX buffer */
    }
}

static err_t rndis_dev_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    if (!g_dev_configured) return ERR_IF;
    if (g_rndis_tx_queue == NULL) return ERR_IF;

    pbuf_ref(p);
    if (osMessageQueuePut(g_rndis_tx_queue, &p, 0, 0) != osOK) {
        pbuf_free(p);
        g_stat_rndis_tx_drop++;
        return ERR_BUF; /* queue full: lwip retransmits */
    }
    return ERR_OK;
}

static err_t rndis_dev_netif_init(struct netif *netif)
{
    netif->hwaddr_len = ETH_HWADDR_LEN;
    netif_chip_id_get_mac(netif->hwaddr, NETIF_CHIP_MAC_USB_RNDIS);
    /* The host adopts the MAC we report via OID as ITS station address
     * (RNDIS behavior). Windows NDIS then drops any frame whose Ethernet
     * source equals its own MAC (loop detection) — so the netif (device
     * side) MUST transmit from a different MAC: flip the last bit.
     * (Same trick as upstream cdc_rndis_template: "device mac can't same
     * as host".) */
    netif->hwaddr[5] ^= 0x01;
#if LWIP_IPV4 && LWIP_ARP
    netif->output = etharp_output;
#endif
    netif->linkoutput = rndis_dev_linkoutput;
    netif->mtu = 1500;
    netif->flags |= NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
    return ERR_OK;
}

/* Class hooks: a frame arrived from the PC / previous TX completed.
 * The RX hook must wake the WORKER'S wait object (g_cdc_console_sem) —
 * nothing waits on g_rndis_rx_sem, and missing this wake capped the whole
 * link at one frame per 10 ms poll (~0.4 Mbps). */
void usbd_rndis_data_recv_done(uint32_t len)
{
    (void)len;
    if (g_cdc_console_sem != NULL) {
        osSemaphoreRelease(g_cdc_console_sem);
    }
}

void usbd_rndis_data_send_done(uint32_t len)
{
    g_stat_in_done++;
    g_stat_in_last_len = len;
    g_rndis_tx_busy = 0;
    if (g_rndis_tx_sem != NULL) {
        osSemaphoreRelease(g_rndis_tx_sem);
    }
}

/* Feeds PC frames into lwip; called from the usb device worker thread.
 * Drains everything buffered by the class (single rx slot at a time: the
 * class re-arms its OUT read inside eth_rx, so loop until empty). */
static void rndis_dev_input_poll(void)
{
    while (g_dev_configured) {
        struct pbuf *p = usbd_rndis_eth_rx();
        if (p == NULL) break;
        g_stat_rndis_rx_frames++;
        g_stat_rndis_rx_bytes += p->tot_len;

        if (p->len >= 14) {
            uint16_t ethtype = (uint16_t)((((uint8_t *)p->payload)[12] << 8) |
                                          ((uint8_t *)p->payload)[13]);
            if (ethtype == 0x0800) {
                g_stat_rx_ipv4++;
            } else if (ethtype == 0x0806) {
                g_stat_rx_arp++;
            } else if (ethtype == 0x86dd) {
                g_stat_rx_ipv6++;
            } else {
                g_stat_rx_other++;
            }
        } else {
            g_stat_rx_other++;
        }

        if (rndis_dev_netif.input != NULL) {
            if (rndis_dev_netif.input(p, &rndis_dev_netif) != ERR_OK) {
                g_stat_rx_input_err++;
                pbuf_free(p);
            }
        } else {
            g_stat_rx_input_err++;
            pbuf_free(p);
        }
    }
}

/*
 * Resolve the "ud" netif addressing from usb_config (web-configurable):
 *  - follow-AP (default): mirror the hotspot plan (nm_wifi_ap_addr_plan —
 *    web-configurable, factory 192.168.10.10/24), client .251 — one web
 *    address for hotspot + USB, client lease outside the AP dhcpserver
 *    pool (100..250).
 *  - custom: usb_config.ip/netmask; the client leases <ip host + 1>
 *    (stepping below the broadcast when needed), device = router/DNS.
 * Falls back to the follow-AP plan when the custom values don't parse.
 */
static void usb_dev_addr_from_config(ip4_addr_t *ip, ip4_addr_t *mask,
                                     ip4_addr_t *client)
{
    usb_config_t cfg;
    ip4_addr_t cip, cmask;

    if (json_config_get_usb_config(&cfg) == AICAM_OK &&
        cfg.follow_ap != AICAM_TRUE &&
        ip4addr_aton(cfg.ip, &cip) != 0 &&
        ip4addr_aton(cfg.netmask, &cmask) != 0) {
        uint32_t h_ip = lwip_ntohl(cip.addr);
        uint32_t h_mask = lwip_ntohl(cmask.addr);
        uint32_t hosts = ~h_mask;            /* all host bits */
        uint32_t host = h_ip & hosts;
        uint32_t net = h_ip & h_mask;

        if (nm_ipv4_usable_host(h_ip, h_mask)) {
            /* client = host + 1, or host - 1 when that would be broadcast
             * (compare against the host-bit set, not the subnet mask). */
            uint32_t chost = (host + 1 > hosts) ? (host - 1) : (host + 1);
            ip->addr = cip.addr;
            mask->addr = cmask.addr;
            client->addr = lwip_htonl(net | chost);
            return;
        }
        printf("[USB-DEV] invalid custom ip %s/%s, falling back to shared-AP\r\n",
               cfg.ip, cfg.netmask);
    }

    /* Follow-AP: mirror the hotspot plan (web-configurable; factory
     * 192.168.10.10/24). The client leases <plan ip, host octet .251>. */
    ip4_addr_t ap_ip, ap_mask, ap_client;
    if (nm_wifi_ap_addr_plan(&ap_ip, &ap_mask, &ap_client) == AICAM_OK) {
        ip->addr = ap_ip.addr;
        mask->addr = ap_mask.addr;
        client->addr = ap_client.addr;
        return;
    }

    /* unreachable: the plan always resolves (factory fallback) */
    IP4_ADDR(ip, 192, 168, 10, 10);       /* NETIF_WIFI_AP_DEFAULT_IP plan */
    IP4_ADDR(mask, 255, 255, 255, 0);
    IP4_ADDR(client, 192, 168, 10, 251);  /* outside the AP pool */
}

int usb_cherry_device_ip_config_valid(const char *ip, const char *netmask)
{
    ip4_addr_t a, m;
    if (ip == NULL || netmask == NULL) return 0;
    if (ip4addr_aton(ip, &a) == 0 || ip4addr_aton(netmask, &m) == 0) return 0;
    return nm_ipv4_usable_host(lwip_ntohl(a.addr), lwip_ntohl(m.addr));
}

static int rndis_dev_netif_stop(void);

static int rndis_dev_netif_start(void)
{
    ip_addr_t ipaddr, netmask, gw;

    g_rndis_tx_sem = osSemaphoreNew(1, 0, NULL);
    if (g_rndis_tx_sem == NULL) return -1;

    g_rndis_tx_queue = osMessageQueueNew(RNDIS_DEV_TX_QUEUE_DEPTH, sizeof(struct pbuf *), NULL);
    if (g_rndis_tx_queue == NULL) {
        osSemaphoreDelete(g_rndis_tx_sem);
        g_rndis_tx_sem = NULL;
        return -1;
    }
    g_rndis_tx_run = 1;
    g_rndis_tx_thread = osThreadNew(rndis_dev_tx_worker, NULL, &rndis_dev_tx_attr);
    if (g_rndis_tx_thread == NULL) {
        g_rndis_tx_run = 0;
        osMessageQueueDelete(g_rndis_tx_queue);
        g_rndis_tx_queue = NULL;
        osSemaphoreDelete(g_rndis_tx_sem);
        g_rndis_tx_sem = NULL;
        return -1;
    }

    if (netif_get_by_index(rndis_dev_netif.num + 1) == &rndis_dev_netif) return 0;

    usb_dev_addr_from_config(&g_ud_server_ip, &g_ud_netmask, &g_ud_client_ip);

    /* Follow-AP mode shares the hotspot address on purpose (one web address
     * for both links; duplicate IP on two netifs, egress disambiguated by
     * the route hook). Custom mode uses its own subnet. */
    ip_addr_copy_from_ip4(ipaddr, g_ud_server_ip);
    ip_addr_copy_from_ip4(netmask, g_ud_netmask);
    ip_addr_copy_from_ip4(gw, g_ud_server_ip);
    err_t err = netifapi_netif_add(&rndis_dev_netif, &ipaddr, &netmask, &gw, NULL,
                                   &rndis_dev_netif_init, &tcpip_input);
    if (err != ERR_OK) {
        /* Thread/queue already up — tear them down or the next start
         * reuses g_usb_dev_tx_stack under a still-live worker. */
        rndis_dev_netif_stop();
        return -1;
    }
    netifapi_netif_set_up(&rndis_dev_netif);
    netifapi_netif_set_link_up(&rndis_dev_netif);

    /* Hand out 192.168.20.100 to the PC via the mini DHCP server above. */
    udhcp_start();
    return 0;
}

static int rndis_dev_netif_stop(void)
{
    struct pbuf *p;

    if (g_rndis_tx_thread != NULL) {
        g_rndis_tx_run = 0;
        /* Wake WaitForever: if the queue is full, drop one entry so the
         * NULL sentinel can land (else we wait 500 ms and force-kill). */
        p = NULL;
        if (g_rndis_tx_queue != NULL) {
            while (osMessageQueuePut(g_rndis_tx_queue, &p, 0, 0) != osOK) {
                struct pbuf *drop = NULL;
                if (osMessageQueueGet(g_rndis_tx_queue, &drop, NULL, 0) != osOK) {
                    break;
                }
                if (drop != NULL) {
                    pbuf_free(drop);
                }
            }
        }
        for (int i = 0; i < 50; i++) {
            osThreadState_t st = osThreadGetState(g_rndis_tx_thread);
            if (st == osThreadTerminated || st == osThreadError) {
                break;
            }
            (void)osDelay(10);
        }
        if (osThreadTerminate(g_rndis_tx_thread) != osOK) {
            /* Thread may still be running on the static stack — do not
             * delete its queue/sem/netif; leave for a later deinit retry. */
            printf("[USB-DEV] rndis tx terminate failed; stack held\r\n");
            g_usb_dev_tx_stack_held = 1;
            return -1;
        }
        g_rndis_tx_thread = NULL;
        g_usb_dev_tx_stack_held = 0;
    }
    if (g_rndis_tx_queue != NULL) {
        while (osMessageQueueGet(g_rndis_tx_queue, &p, NULL, 0) == osOK) {
            if (p != NULL) pbuf_free(p);
        }
        osMessageQueueDelete(g_rndis_tx_queue);
        g_rndis_tx_queue = NULL;
    }
    if (g_rndis_tx_sem != NULL) {
        osSemaphoreDelete(g_rndis_tx_sem);
        g_rndis_tx_sem = NULL;
    }

    if (netif_get_by_index(rndis_dev_netif.num + 1) == &rndis_dev_netif) {
        udhcp_stop();
        netifapi_netif_set_link_down(&rndis_dev_netif);
        netifapi_netif_set_down(&rndis_dev_netif);
        (void)netifapi_netif_remove(&rndis_dev_netif);
    }
    return 0;
}

/* ==================== CDC-ACM console redirect ===================== */

#define CDC_CONSOLE_RING_SIZE 8192 /* power of two (mask arithmetic) */
#define CDC_CONSOLE_TX_CHUNK  512  /* one bulk-IN endpoint packet */

static struct {
    volatile uint32_t head;
    volatile uint32_t tail;
    uint8_t buf[CDC_CONSOLE_RING_SIZE];
} g_cdc_tx_ring, g_cdc_rx_ring;

static volatile uint8_t g_cdc_ep_tx_busy;
static osThreadId_t g_usb_dev_thread;
static volatile uint8_t g_usb_dev_thread_run;

static uint32_t ring_count(volatile uint32_t head, volatile uint32_t tail)
{
    return (head - tail) & (CDC_CONSOLE_RING_SIZE - 1);
}

static void ring_push(uint8_t *buf, volatile uint32_t *head, uint32_t tail, uint8_t c)
{
    uint32_t next = (*head + 1) & (CDC_CONSOLE_RING_SIZE - 1);
    if (next == tail) return; /* full: drop (log output is lossy by design) */
    buf[*head] = c;
    *head = next;
}

static uint8_t ring_pop(uint8_t *buf, volatile uint32_t *head, volatile uint32_t *tail)
{
    uint8_t c = buf[*tail];
    *tail = (*tail + 1) & (CDC_CONSOLE_RING_SIZE - 1);
    return c;
}

/*
 * Console tee — strong override of the weak hook in Gcc/Src/console.c.
 * Called from _write (printf/stdout: logs + command output) and from the
 * debug system's direct-UART sinks (per-keystroke echo). Any context
 * (incl. IRQ): only touches the tx ring under a short IRQ mask — printf
 * is legal from multiple threads and even USB IRQ handlers here.
 */
void usb_console_output_hook(const char *msg, int len)
{
    /* CONFIGURED-gated only: stream logs in real time as soon as the host
     * enumerates the device — no reader (DTR/rx) handshake. Producers never
     * block (ring push, drop on overflow); if the host is not actually
     * reading, the first chunk parks in g_cdc_ep_tx_busy and the ring
     * absorbs the backlog (lossy by design, like any console). */
    if (!g_dev_configured || g_dev_suspended) return;
    if (msg == NULL || len <= 0) return;

    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    for (int i = 0; i < len; i++) {
        ring_push(g_cdc_tx_ring.buf, &g_cdc_tx_ring.head, g_cdc_tx_ring.tail, (uint8_t)msg[i]);
    }
    __set_PRIMASK(primask);

    if (g_cdc_console_sem != NULL) {
        osSemaphoreRelease(g_cdc_console_sem);
    }
}

/* USB bulk OUT callback (IRQ context): queue PC keystrokes for the CLI. */
static void cdc_acm_bulk_out(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;
    /* read_buffer belongs to this function alone; reuse via static below. */
    static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t cdc_read_buffer[512];
    for (uint32_t i = 0; i < nbytes && i < sizeof(cdc_read_buffer); i++) {
        ring_push(g_cdc_rx_ring.buf, &g_cdc_rx_ring.head, g_cdc_rx_ring.tail, cdc_read_buffer[i]);
    }
    if (g_cdc_console_sem != NULL) {
        osSemaphoreRelease(g_cdc_console_sem);
    }
    usbd_ep_start_read(busid, CDC_OUT_EP, cdc_read_buffer, sizeof(cdc_read_buffer));
}

static void cdc_acm_bulk_in(uint8_t busid, uint8_t ep, uint32_t nbytes)
{
    (void)busid;
    (void)ep;
    (void)nbytes;
    g_cdc_ep_tx_busy = 0;
    if (g_cdc_console_sem != NULL) {
        osSemaphoreRelease(g_cdc_console_sem);
    }
}

static struct usbd_endpoint cdc_out_ep = {
    .ep_addr = CDC_OUT_EP,
    .ep_cb = cdc_acm_bulk_out
};

static struct usbd_endpoint cdc_in_ep = {
    .ep_addr = CDC_IN_EP,
    .ep_cb = cdc_acm_bulk_in
};

/* DTR means "a terminal is attached on the PC side" — informational only:
 * console tx is NOT reader-gated (logs stream from enumeration on), this
 * just logs the port open/close transitions. */
void usbd_cdc_acm_set_dtr(uint8_t busid, uint8_t intf, bool dtr)
{
    (void)busid;
    (void)intf;
    USB_DEV_DBG("[USB-DEV] console port %s\r\n", dtr ? "opened" : "closed");
}

/*
 * Worker thread: drains the RNDIS rx hook into lwip and shuttles the CDC
 * console rings (device->PC log bytes, PC->device keystrokes). Never calls
 * blocking USB APIs from IRQ context.
 */
static const osThreadAttr_t usb_dev_worker_attr = {
    .name = "usb_dev",
    .priority = (osPriority_t) osPriorityAboveNormal,
    .stack_mem = g_usb_dev_stack,
    .stack_size = sizeof(g_usb_dev_stack),
};

static void usb_dev_worker(void *argument)
{
    (void)argument;
    static USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t cdc_write_buffer[CDC_CONSOLE_TX_CHUNK];

    while (g_usb_dev_thread_run) {
        /* Fast path for RNDIS rx; everything else rides the same timeout. */
        (void)osSemaphoreAcquire(g_cdc_console_sem, 10);

        /* Drain bus events deferred from IRQ (see usbd_event_handler). */
        {
            uint32_t primask = __get_PRIMASK();
            __disable_irq();
            uint8_t pending = g_dev_evt_pending;
            g_dev_evt_pending = 0;
            __set_PRIMASK(primask);

            if (pending & DEV_EVT_LOG_CFG) {
                USB_DEV_DBG("[USB-DEV] bus0: configured\r\n");
                g_dev_seen_configured = 1;
                g_dev_ever_configured = 1;
                g_uncfg_reset_streak = 0;
                g_uncfg_reset_first_ms = 0;
                g_uncfg_since_ms = 0;
            }
            if (pending & DEV_EVT_LOG_RESET) {
                /* Bus reset is normal for enum and for VM USB handoff. */
                USB_DEV_DBG("[USB-DEV] bus0: reset (cfg=%u)\r\n",
                            (unsigned)g_dev_configured);
                if (!g_dev_configured) {
                    uint32_t now = HAL_GetTick();
                    if (g_uncfg_since_ms == 0u) {
                        g_uncfg_since_ms = now;
                    }
                    if ((int32_t)(now - g_stuck_dump_cooldown_until_ms) >= 0) {
                        if (g_uncfg_reset_streak == 0) {
                            g_uncfg_reset_first_ms = now;
                        }
                        if (g_uncfg_reset_streak < 255u) {
                            g_uncfg_reset_streak++;
                        }
                    }
                } else {
                    g_uncfg_reset_streak = 0;
                }
            }
            if ((pending & (DEV_EVT_LOG_DISC | DEV_EVT_LINK_DOWN)) &&
                !g_dev_configured && g_uncfg_since_ms == 0u) {
                g_uncfg_since_ms = HAL_GetTick();
            }
            if (pending & DEV_EVT_LOG_DISC) {
                USB_DEV_DBG("[USB-DEV] bus0: disconnected\r\n");
            }
            if (pending & DEV_EVT_LOG_SUSPEND) {
                USB_DEV_DBG("[USB-DEV] bus0: suspend\r\n");
            }
            if (pending & DEV_EVT_LOG_RESUME) {
                USB_DEV_DBG("[USB-DEV] bus0: resume\r\n");
            }
            /* CONFIGURED→UP and RESET/DISC→DOWN can both land in one drain
             * window. Report the post-window cfg once so a reset-last
             * storm cannot still emit LINK_UP after g_dev_configured=0. */
            if (pending & (DEV_EVT_LINK_DOWN | DEV_EVT_LINK_UP)) {
                nm_report_netif_event(NETIF_NAME_USB_DEV,
                                      g_dev_configured ? NETIF_EVT_LINK_UP
                                                       : NETIF_EVT_LINK_DOWN,
                                      NULL);
            }
            if ((pending & DEV_EVT_ARM_CDC) && g_dev_configured) {
                cdc_acm_bulk_out(0, CDC_OUT_EP, 0);
            }
        }

        /* Long cfg:0 after a successful life: dump once (no bounce). */
        if ((g_dev_seen_configured || g_dev_ever_configured) &&
            !g_dev_configured &&
            g_uncfg_reset_streak >= DEV_STUCK_RESETS &&
            g_uncfg_since_ms != 0u) {
            uint32_t now = HAL_GetTick();
            uint32_t streak_ms = now - g_uncfg_reset_first_ms;
            uint32_t uncfg_ms = now - g_uncfg_since_ms;
            if ((int32_t)(now - g_stuck_dump_cooldown_until_ms) >= 0 &&
                streak_ms >= DEV_STUCK_WINDOW_MS &&
                uncfg_ms >= DEV_STUCK_UNCFG_MS) {
                if (usbd_diag_enum_active(0)) {
                    /* Address assigned: host still mid-enum. */
                    g_uncfg_reset_streak = 0;
                    g_uncfg_reset_first_ms = 0;
                    g_uncfg_since_ms = now;
                } else {
                    printf("[USB-DEV] STUCK cfg:0 after %u resets, uncfg %lu ms "
                           "(streak %lu ms) - dumping EP0/DWC2\r\n",
                           (unsigned)g_uncfg_reset_streak,
                           (unsigned long)uncfg_ms,
                           (unsigned long)streak_ms);
                    usbd_diag_dump(0);
                    g_uncfg_reset_streak = 0;
                    g_uncfg_reset_first_ms = 0;
                    g_stuck_dump_cooldown_until_ms = now + DEV_STUCK_COOLDOWN_MS;
                }
            }
        }

        if (g_dev_configured && !g_dev_suspended) {
            /* Lost completion: software still owns the IN, controller does not.
             * Leaving these set is the silent "sus:0, counters frozen" hang —
             * host keeps the NIC and COM, every later transfer NAKs. */
            if (g_cdc_ep_tx_busy && !usbd_dwc2_ep_xfer_pending(0, CDC_IN_EP)) {
                g_cdc_ep_tx_busy = 0;
            }
            if (g_rndis_active && usbd_rndis_tx_pending() &&
                !usbd_dwc2_ep_xfer_pending(0, RNDIS_IN_EP)) {
                usbd_rndis_tx_abort();
                g_rndis_tx_busy = 0;
                if (g_rndis_tx_sem != NULL) {
                    (void)osSemaphoreRelease(g_rndis_tx_sem);
                }
            }
            /* OUT read dropped (clear-halt window, or eth_rx never re-armed). */
            if (g_rndis_active && !usbd_rndis_rx_pending() &&
                !usbd_dwc2_ep_xfer_pending(0, RNDIS_OUT_EP)) {
                usbd_rndis_kick_rx();
            }
            if (!usbd_dwc2_ep_xfer_pending(0, CDC_OUT_EP)) {
                cdc_acm_bulk_out(0, CDC_OUT_EP, 0);
            }
        }

        if (g_dev_configured) {
            /* Drain CLEAR_FEATURE-deferred OUT re-arms (see usb_dc_dwc2). */
            usbd_dwc2_service_out_rearms(0);
            rndis_dev_input_poll();
        }

        /* log bytes -> PC */
        if (g_dev_configured && !g_dev_suspended && !g_cdc_ep_tx_busy) {
            uint32_t n = ring_count(g_cdc_tx_ring.head, g_cdc_tx_ring.tail);
            if (n > 0) {
                if (n > CDC_CONSOLE_TX_CHUNK) n = CDC_CONSOLE_TX_CHUNK;
                for (uint32_t i = 0; i < n; i++) {
                    cdc_write_buffer[i] = ring_pop(g_cdc_tx_ring.buf, &g_cdc_tx_ring.head, &g_cdc_tx_ring.tail);
                }
                g_cdc_ep_tx_busy = 1;
                int ret = usbd_ep_start_write(0, CDC_IN_EP, cdc_write_buffer, n);
                if (ret != 0) {
                    g_cdc_ep_tx_busy = 0;
                }
            }
        }

        /* PC keystrokes -> debug CLI (debug_cmdline_input is the official
         * injection point and is ISR/context safe). */
        while (ring_count(g_cdc_rx_ring.head, g_cdc_rx_ring.tail) > 0) {
            uint8_t c = ring_pop(g_cdc_rx_ring.buf, &g_cdc_rx_ring.head, &g_cdc_rx_ring.tail);
            debug_cmdline_input((char)c);
        }
    }
}

/* ==================== device lifecycle ============================== */

static struct usbd_interface intf_rndis0;
static struct usbd_interface intf_rndis1;
static struct usbd_interface intf_acm0;
static struct usbd_interface intf_acm1;

static void usbd_event_handler(uint8_t busid, uint8_t event)
{
    /* IRQ context (DWC2 USBD_IRQHandler). Only touch atomics / flags here;
     * logging and netif fan-out run on usb_dev_worker. */
    (void)busid;
    uint8_t wake = 0;

    switch (event) {
        case USBD_EVENT_CONFIGURED:
            g_dev_configured = 1;
            g_dev_suspended = 0;
            /* RNDIS arms its first read in its class notify (also IRQ).
             * CDC OUT arm + LINK_UP + log are deferred. */
            g_dev_evt_pending |= (uint8_t)(DEV_EVT_LINK_UP | DEV_EVT_ARM_CDC | DEV_EVT_LOG_CFG);
            wake = 1;
            break;
        case USBD_EVENT_SUSPEND:
            /* Host stopped driving the bus: cable pulled (device IP sees
             * unplug as suspend) or host sleep. Stop NEW transfers; in-flight
             * ones complete (or die silently) — tx gates stay bounded. */
            g_dev_suspended = 1;
            g_dev_evt_pending |= DEV_EVT_LOG_SUSPEND;
            wake = 1;
            break;
        case USBD_EVENT_RESUME:
            g_dev_suspended = 0;
            g_dev_evt_pending |= DEV_EVT_LOG_RESUME;
            wake = 1;
            break;
        case USBD_EVENT_RESET:
            g_dev_configured = 0;
            g_dev_suspended = 0;
            g_cdc_ep_tx_busy = 0;
            g_rndis_tx_busy = 0;
            /* Coalesce: a reset storm only needs one LINK_DOWN + one log
             * once the worker runs. Suspend alone is NOT reported. */
            g_dev_evt_pending |= (uint8_t)(DEV_EVT_LINK_DOWN | DEV_EVT_LOG_RESET);
            wake = 1;
            break;
        case USBD_EVENT_DISCONNECTED:
            g_dev_configured = 0;
            g_dev_suspended = 0;
            g_cdc_ep_tx_busy = 0;
            g_rndis_tx_busy = 0;
            g_dev_evt_pending |= (uint8_t)(DEV_EVT_LINK_DOWN | DEV_EVT_LOG_DISC);
            wake = 1;
            break;
        default:
            break;
    }

    if (wake && g_cdc_console_sem != NULL) {
        (void)osSemaphoreRelease(g_cdc_console_sem);
    }
}

static int usb_dev_life_mtx_ensure(void)
{
    osMutexId_t created;

    if (g_usb_dev_life_mtx != NULL) {
        return 0;
    }
    created = osMutexNew(NULL);
    if (created == NULL) {
        return -1;
    }
    /* First publisher wins; loser frees its spare. IRQ-safe pointer swap
     * only — osMutexNew stays outside the critical section. */
    {
        uint32_t primask = __get_PRIMASK();
        __disable_irq();
        if (g_usb_dev_life_mtx == NULL) {
            g_usb_dev_life_mtx = created;
            created = NULL;
        }
        __set_PRIMASK(primask);
    }
    if (created != NULL) {
        (void)osMutexDelete(created);
    }
    return (g_usb_dev_life_mtx != NULL) ? 0 : -1;
}

static int usb_dev_life_lock(void)
{
    if (usb_dev_life_mtx_ensure() != 0) {
        return -1;
    }
    return (osMutexAcquire(g_usb_dev_life_mtx, osWaitForever) == osOK) ? 0 : -1;
}

static void usb_dev_life_unlock(void)
{
    if (g_usb_dev_life_mtx != NULL) {
        (void)osMutexRelease(g_usb_dev_life_mtx);
    }
}

int usb_cherry_device_init_ex(int with_rndis)
{
    int ret = 0;
    uint8_t mac[6] = {0};

    if (usb_dev_life_lock() != 0) {
        return -1;
    }

    if (g_dev_inited) {
        usb_dev_life_unlock();
        return 0;
    }

    if (g_usb_dev_stack_held || g_usb_dev_tx_stack_held) {
        printf("[USB-DEV] init refused: static stack still held "
               "(dev=%u tx=%u)\r\n",
               (unsigned)g_usb_dev_stack_held,
               (unsigned)g_usb_dev_tx_stack_held);
        usb_dev_life_unlock();
        return -1;
    }

    if (usb_cherry_osal_ensure() != 0) {
        usb_dev_life_unlock();
        return -1;
    }

    g_rndis_active = with_rndis ? 1 : 0;

    if (g_rndis_active) {
        if (rndis_dev_netif_start() != 0) {
            printf("[USB-DEV] rndis netif start failed\r\n");
            usb_dev_life_unlock();
            return -1;
        }
    }

    if (g_rndis_active) {
        netif_chip_id_get_mac(mac, NETIF_CHIP_MAC_USB_RNDIS);
    }

    g_cdc_console_sem = osSemaphoreNew(1, 0, NULL);
    if (g_cdc_console_sem == NULL) {
        rndis_dev_netif_stop();
        usb_dev_life_unlock();
        return -1;
    }

    g_usb_dev_thread_run = 1;
    g_usb_dev_thread = osThreadNew(usb_dev_worker, NULL, &usb_dev_worker_attr);
    if (g_usb_dev_thread == NULL) {
        g_usb_dev_thread_run = 0;
        osSemaphoreDelete(g_cdc_console_sem);
        g_cdc_console_sem = NULL;
        rndis_dev_netif_stop();
        usb_dev_life_unlock();
        return -1;
    }

    /* Console tee is installed at the UART emission points
     * (usb_console_output_hook in console.c / debug.c) — see above. */

    usbd_desc_register(0, &composite_descriptor);

    /* usbd_add_interface assigns interface numbers by registration order:
     * composite = RNDIS 0-1 + CDC 2-3, console-only = CDC 0-1 — matching
     * config_descriptor_rndis_cdc / config_descriptor_cdc_only above. */
    if (g_rndis_active) {
        /* RNDIS function — init_intf also registers its 3 endpoints. */
        usbd_add_interface(0, usbd_rndis_init_intf(&intf_rndis0, RNDIS_OUT_EP, RNDIS_IN_EP, RNDIS_INT_EP, mac));
        usbd_add_interface(0, usbd_rndis_init_intf(&intf_rndis1, RNDIS_OUT_EP, RNDIS_IN_EP, RNDIS_INT_EP, mac));
    }

    /* CDC-ACM console function + its data endpoints. */
    usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &intf_acm0));
    usbd_add_interface(0, usbd_cdc_acm_init_intf(0, &intf_acm1));
    usbd_add_endpoint(0, &cdc_out_ep);
    usbd_add_endpoint(0, &cdc_in_ep);

    ret = usbd_initialize(0, (uintptr_t)USB1_OTG_HS_BASE, usbd_event_handler);
    if (ret != 0) {
        printf("[USB-DEV] device init failed: %d\r\n", ret);
        /* deinit takes the same lock — drop ours first. */
        usb_dev_life_unlock();
        usb_cherry_device_deinit();
        return ret;
    }
    USB_DEV_DBG("[USB-DEV] started: %s\r\n",
                g_rndis_active ? "RNDIS + CDC console" : "CDC console only");
    g_dev_inited = 1;
    usb_dev_life_unlock();
    return 0;
}

int usb_cherry_device_init(void)
{
    return usb_cherry_device_init_ex(1);
}

int usb_cherry_device_apply_ip_config(void)
{
    /* Address change = re-register the netif + new DHCP values: bounce the
     * whole device (host re-enumerates and the PC re-leases). No-op when
     * not running; the boot task picks the config up on the next start.
     *
     * Always bounce when running — custom-mode IP edits must take effect
     * here. Callers that only care about follow-AP (e.g. AP address change)
     * must gate on usb_config.follow_ap themselves. */
    if (!g_dev_inited) {
        return 0;
    }
    int keep_rndis = g_rndis_active ? 1 : 0;
    usb_cherry_device_deinit();
    return usb_cherry_device_init_ex(keep_rndis);
}

int usb_cherry_device_set_rndis(int enable)
{
    if (enable) {
        if (g_dev_inited && g_rndis_active) {
            return 0;
        }
    } else {
        if (!g_dev_inited || !g_rndis_active) {
            return 0;
        }
    }
    /* Function set changes the reported config descriptor, so the device
     * must re-enumerate: usbd_desc_register() resets the interface table,
     * making a full deinit/init cycle safe. */
    usb_cherry_device_deinit();
    return usb_cherry_device_init_ex(enable ? 1 : 0);
}

int usb_cherry_device_rndis_is_active(void)
{
    return g_rndis_active;
}

int usb_cherry_device_deinit(void)
{
    if (usb_dev_life_lock() != 0) {
        return -1;
    }

    if (!g_dev_inited && !g_dev_configured && g_usb_dev_thread == NULL &&
        g_rndis_tx_thread == NULL) {
        usb_dev_life_unlock();
        return 0;
    }

    /* Stop workers BEFORE usbd_deinitialize so TX/OUT cannot race the
     * controller teardown. Always Terminate after clean exit: ThreadX
     * TX_COMPLETED does not free the CB; static stacks must not be reused
     * until Terminate succeeds. On Terminate failure leave resources
     * intact for a later deinit retry (thread may still be waiting on them). */
    if (g_usb_dev_thread != NULL) {
        g_usb_dev_thread_run = 0;
        if (g_cdc_console_sem != NULL) {
            (void)osSemaphoreRelease(g_cdc_console_sem);
        }
        for (int i = 0; i < 50; i++) {
            osThreadState_t st = osThreadGetState(g_usb_dev_thread);
            if (st == osThreadTerminated || st == osThreadError) {
                break;
            }
            (void)osDelay(10);
        }
        if (osThreadTerminate(g_usb_dev_thread) != osOK) {
            printf("[USB-DEV] worker terminate failed; stack held\r\n");
            g_usb_dev_stack_held = 1;
            usb_dev_life_unlock();
            return -1;
        }
        g_usb_dev_thread = NULL;
        g_usb_dev_stack_held = 0;
    }

    if (rndis_dev_netif_stop() != 0) {
        usb_dev_life_unlock();
        return -1;
    }

    usbd_deinitialize(0);
    g_dev_configured = 0;
    g_dev_inited = 0;
    g_dev_seen_configured = 0;
    g_uncfg_reset_streak = 0;
    g_uncfg_reset_first_ms = 0;
    g_uncfg_since_ms = 0;
    g_stuck_dump_cooldown_until_ms = 0;
    g_dev_evt_pending = 0;

    if (g_cdc_console_sem != NULL) {
        osSemaphoreDelete(g_cdc_console_sem);
        g_cdc_console_sem = NULL;
    }

    usb_dev_life_unlock();
    return 0;
}

int usb_cherry_device_is_inited(void)
{
    return g_dev_inited;
}

/* True when the given dotted-quad string equals the fixed IP leased to the
 * USB PC — lets the web API tell "this request arrived over the USB link"
 * now that the USB and hotspot paths share one address. */
int usb_cherry_device_request_from_client(const char *ip_str)
{
    ip4_addr_t addr;
    if (ip_str == NULL || !g_dev_inited) {
        return 0;
    }
    if (ip4addr_aton(ip_str, &addr) == 0) {
        return 0;
    }
    return ip4_addr_cmp(&addr, &g_ud_client_ip) ? 1 : 0;
}

void usb_cherry_device_diag(char *buf, int buflen)
{
    snprintf(buf, buflen,
             "cfg:%d seen:%u rst:%u sus:%d cdc_tx:%u rndis_tx:%u ep02:%d ep81:%d ep04:%d ep85:%d rx:%lu(ip4:%lu arp:%lu v6:%lu) tx:%lu drop:%lu indone:%lu inlen:%lu ip:%s",
             g_dev_configured,
             (unsigned)g_dev_seen_configured,
             (unsigned)g_uncfg_reset_streak,
             g_dev_suspended,
             (unsigned)g_cdc_ep_tx_busy,
             (unsigned)g_rndis_tx_busy,
             usbd_dwc2_ep_xfer_pending(0, RNDIS_OUT_EP),
             usbd_dwc2_ep_xfer_pending(0, RNDIS_IN_EP),
             usbd_dwc2_ep_xfer_pending(0, CDC_OUT_EP),
             usbd_dwc2_ep_xfer_pending(0, CDC_IN_EP),
             (unsigned long)g_stat_rndis_rx_frames,
             (unsigned long)g_stat_rx_ipv4,
             (unsigned long)g_stat_rx_arp,
             (unsigned long)g_stat_rx_ipv6,
             (unsigned long)g_stat_rndis_tx_frames,
             (unsigned long)g_stat_rndis_tx_drop,
             (unsigned long)g_stat_in_done,
             (unsigned long)g_stat_in_last_len,
             ip4addr_ntoa((const ip4_addr_t *)&rndis_dev_netif.ip_addr));
}

void usb_cherry_device_stuck_dump(void)
{
    /* Manual CLI: always dump when running and unconfigured. False-positive
     * cost is one log; missing a real wedge costs the crime scene. */
    if (!g_dev_inited || g_dev_configured) {
        return;
    }
    printf("[USB-DEV] manual dump (cfg:0 seen=%u ever=%u)\r\n",
           (unsigned)g_dev_seen_configured,
           (unsigned)g_dev_ever_configured);
    usbd_diag_dump(0);
}

/* ==================== boot-time start (wake-path aware) ============== */

/*
 * NE302 boot policy: the CDC console comes up on EVERY boot so logs are on
 * the virtual COM port from the start; the RNDIS NIC is added only on the
 * configuration-mode path. The wake source decides:
 *   - time-optimized wake (RTC / short press / PIR / IO = sleep fast-boot
 *     path): CDC console only — no lwip netif, DHCP server or tx thread.
 *   - everything else (cold boot, long press AP, remote wake = config
 *     mode path): full RNDIS + CDC composite.
 * Classification reuses system_service's canonical helpers; the U0 flag
 * cache is refreshed first so it reflects THIS boot (u0_module_register
 * ran earlier in driver_core_init).
 *
 * Master switch: usb_config.device_enable (web system settings; NE301
 * compiles the default OFF for power saving, NE302 keeps ON). OFF -> the
 * USB device side is not initialized AT ALL (no composite device, no DWC2
 * clocks/IRQ) — power saving. The boot task runs after
 * core_system_init, so the config manager is up when this reads it.
 */
static void usb_dev_boot_task(void *argument)
{
    (void)argument;

    usb_config_t usb_cfg;
    if (json_config_get_usb_config(&usb_cfg) == AICAM_OK &&
        usb_cfg.device_enable != AICAM_TRUE) {
        LOG_HAL_INFO("[USB-DEV] boot: disabled by config (usb.device_enable=0), skipping init");
        osThreadTerminate(osThreadGetId());
        return;
    }

    uint32_t flag = 0;
    (void)u0_module_get_wakeup_flag(&flag);

    wakeup_source_type_t src = system_service_get_wakeup_source_type();
    int fast_wake = (system_service_requires_time_optimized_mode(src) == AICAM_TRUE);

    int ret = usb_cherry_device_init_ex(!fast_wake);
    if (ret != 0) {
        printf("[USB-DEV] boot: wake src %d init failed: %d\r\n", (int)src, ret);
    } else {
        USB_DEV_DBG("[USB-DEV] boot: wake src %d (%s path) -> %s\r\n", (int)src,
                    fast_wake ? "fast-boot" : "config-mode",
                    fast_wake ? "CDC console" : "CDC console + RNDIS");
    }

    osThreadTerminate(osThreadGetId());
}

static const osThreadAttr_t usb_dev_boot_attr = {
    .name = "usbDevBoot",
    /* Low priority: must never delay the boot sequence (the fast-boot
     * path is latency-critical); the host polls the bus at its own pace. */
    .priority = (osPriority_t)osPriorityLow,
    .stack_mem = g_usb_dev_boot_stack,
    .stack_size = sizeof(g_usb_dev_boot_stack),
};

int usb_cherry_device_boot_start(void)
{
    /* Create the life mutex before any other task can race init/deinit. */
    if (usb_dev_life_mtx_ensure() != 0) {
        printf("[USB-DEV] life mutex create failed\r\n");
        return -1;
    }
    if (osThreadNew(usb_dev_boot_task, NULL, &usb_dev_boot_attr) == NULL) {
        printf("[USB-DEV] boot task create failed\r\n");
        return -1;
    }
    return 0;
}

/* ==================== netif_manager glue ("ud") ===================== */
/* netif_manager.h included at the top: the usbd event handler reports
 * LINK_UP/LINK_DOWN long before this glue section. */

static netif_state_t usb_dev_netif_state(void)
{
    if (netif_get_by_index(rndis_dev_netif.num + 1) != &rndis_dev_netif) return NETIF_STATE_DEINIT;
    if (!netif_is_link_up(&rndis_dev_netif)) return NETIF_STATE_DOWN;
    return NETIF_STATE_UP;
}

static int usb_dev_netif_info(netif_info_t *info)
{
    if (info == NULL) return AICAM_ERROR_INVALID_PARAM;
    info->host_name = NULL;
    info->if_name = NETIF_NAME_USB_DEV;
    info->type = NETIF_TYPE_ETH;
    info->state = usb_dev_netif_state();
    info->ip_mode = NETIF_IP_MODE_STATIC;
    snprintf(info->fw_version, sizeof(info->fw_version), "cherryusb-%s", "1.6.1");
    memcpy(info->if_mac, rndis_dev_netif.hwaddr, sizeof(info->if_mac));
    memcpy(info->ip_addr, &rndis_dev_netif.ip_addr, sizeof(info->ip_addr));
    memcpy(info->gw, &rndis_dev_netif.gw, sizeof(info->gw));
    memcpy(info->netmask, &rndis_dev_netif.netmask, sizeof(info->netmask));
    return AICAM_OK;
}

int usb_dev_netif_ctrl(const char *if_name, int cmd, void *param)
{
    int ret = AICAM_ERROR;

    if (if_name == NULL || strcmp(if_name, NETIF_NAME_USB_DEV) != 0) {
        return AICAM_ERROR_INVALID_PARAM;
    }

    switch ((netif_cmd_t)cmd) {
        case NETIF_CMD_INIT:
            /* "ud" IS the RNDIS function: on a fast-boot (CDC-only) start,
             * INIT upgrades the running device to the composite config. */
            if (usb_cherry_device_is_inited() && !usb_cherry_device_rndis_is_active()) {
                ret = usb_cherry_device_set_rndis(1);
            } else {
                ret = usb_cherry_device_init();
            }
            break;
        case NETIF_CMD_UP:
            /* The netif comes up together with the composite device. */
            ret = (usb_dev_netif_state() == NETIF_STATE_UP) ? AICAM_OK : AICAM_ERROR;
            break;
        case NETIF_CMD_DOWN:
        case NETIF_CMD_UNINIT:
            usb_cherry_device_deinit();
            ret = AICAM_OK;
            break;
        case NETIF_CMD_INFO:
            ret = usb_dev_netif_info((netif_info_t *)param);
            break;
        case NETIF_CMD_STATE:
            if (param == NULL) ret = AICAM_ERROR_INVALID_PARAM;
            else {
                *(netif_state_t *)param = usb_dev_netif_state();
                ret = AICAM_OK;
            }
            break;
        default:
            ret = AICAM_ERROR_NOT_SUPPORTED;
            break;
    }
    return ret;
}
