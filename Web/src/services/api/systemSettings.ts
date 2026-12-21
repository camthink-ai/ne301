import request from '../request';

interface SetWifiReq {
    interface: string;
    ssid: string;
    password: string;
    ap_sleep_time?: number;
    bssid: string;
}
interface SetWifiConfigReq {
    interface: string;
    ssid: string;
    password: string;
    ap_sleep_time: number;
    /* Hotspot static addressing (dotted quad). Both must be sent together;
     * the server rejects invalid plans. */
    ip_address?: string;
    netmask?: string;
}
interface DeleteWifiReq {
    ssid: string;
    bssid: string;
}

// authentication: 0=None, 1=PAP, 2=CHAP
export interface SetCellularReq {
    apn?: string;
    username?: string;
    password?: string;
    pin_code?: string;
    authentication?: number;
    enable_roaming?: boolean;
    operator?: number;
    plmn?: string;
    save?: boolean;
}

interface atCmdCellularReq {
    command?: string;
    timeout_ms?: number;
}

interface SwitchNetworkTypeReq {
    type: string;
    timeout_ms?: number;

}

interface SetPoeConfigReq {
    ip_mode?: "static" | "dhcp";
    ip_address?: string;
    netmask?: string;
    gateway?: string;
    dns_primary?: string;
    dns_secondary?: string;
    hostname?: string;
    dhcp_timeout_ms?: number;
    dhcp_retry_count?: number;
    auto_reconnect?: boolean;
    validate_gateway?: boolean;
    detect_ip_conflict?: boolean;
}

interface ValidatePoeConfigReq {
    ip_address?: string;
    netmask?: string;
    gateway?: string;
    dns_primary?: string;
    dns_secondary?: string;
    hostname?: string;
    check_gateway?: boolean;
    check_conflict?: boolean;
}

const systemSettings = {
    restartDevice: ({ delaySeconds }: { delaySeconds: number }) => request.post('/api/v1/system/restart', { delay_seconds: delaySeconds }),
    /** Low-power only: arm immediate sleep (skips the 90 s web-idle wait). */
    enterSleep: () => request.post('/api/v1/system/sleep'),
    getNetworkStatusReq: (config?: { skipErrorToast?: boolean; signal?: AbortSignal }) => request.get('/api/v1/system/network/status', config),
    cancelAutoReconnectReq: (data: { type: 'wifi' | 'halow' | 'cellular' | 'poe' }) => request.post('/api/v1/system/network/reconnect/cancel', data),
    // common
    getNetworkTypesReq: () => request.get('/api/v1/system/network/comm/types'),
    switchNetworkTypeReq: (data: SwitchNetworkTypeReq) => request.post('/api/v1/system/network/comm/switch', data),
    /** preferred_type "none" = auto; otherwise pin that type as manual. */
    setPreferredCommTypeReq: (data: { preferred_type: string; auto_priority?: boolean }) => request.post('/api/v1/system/network/comm/prefer', data),

    // wifi
    getNetworkSTAReq: (config?: { skipErrorToast?: boolean; signal?: AbortSignal }) => request.get('/api/v1/system/network/wifi/sta', config),
    getAPConfigReq: () => request.get('/api/v1/system/network/wifi/ap'),
    scanWifi: () => request.post('/api/v1/system/network/wifi/scan'),
    setWifi: (data: SetWifiReq) => request.post('/api/v1/system/network/wifi', data),
    setWifiConfig: (data: SetWifiConfigReq) => request.post('/api/v1/system/network/wifi/config', data),
    deleteWifi: (data: DeleteWifiReq) => request.post('/api/v1/system/network/wifi/delete', data),
    disconnectWifi: (data: { interface: string }) => request.post('/api/v1/system/network/wifi/disconnect', data),
    getWifiRegionReq: () => request.get('/api/v1/system/network/wifi/region'),
    setWifiRegionReq: (data: { region: string }) => request.put('/api/v1/system/network/wifi/region', data),
    getWifiInfoReq: () => request.get('/api/v1/system/network/wifi/info'),

    // cellular
    getCellularStatusReq: () => request.get('/api/v1/system/network/cellular/status'),
    setCellularReq: (data: SetCellularReq) => request.post('/api/v1/system/network/cellular/settings', data),
    getCellularInfoReq: () => request.get('/api/v1/system/network/cellular/info'),
    connectCellularReq: () => request.post('/api/v1/system/network/cellular/connect'),
    disconnectCellularReq: () => request.post('/api/v1/system/network/cellular/disconnect'),
    saveCellularReq: (data: SetCellularReq) => request.post('/api/v1/system/network/cellular/settings', data),
    refreshCellularReq: () => request.post('/api/v1/system/network/cellular/refresh'),
    atCmdCellularReq: (data: atCmdCellularReq) => request.post('/api/v1/system/network/cellular/at', data),

    // poe
    getPoeInfoReq: () => request.get('/api/v1/system/network/poe/info'),
    getPoeStatusReq: () => request.get('/api/v1/system/network/poe/status'),
    getPoeConfigReq: () => request.get('/api/v1/system/network/poe/config'),
    setPoeConfigReq: (data: SetPoeConfigReq) => request.post('/api/v1/system/network/poe/config', data),
    validatePoeConfigReq: (data: ValidatePoeConfigReq) => request.post('/api/v1/system/network/poe/validate', data),
    applyPoeConfigReq: () => request.post('/api/v1/system/network/poe/apply'),
    savePoeConfigReq: () => request.post('/api/v1/system/network/poe/save'),
    connectPoeReq: () => request.post('/api/v1/system/network/poe/connect'),
    disconnectPoeReq: () => request.post('/api/v1/system/network/poe/disconnect'),

    // halow
    getHalowStaReq: () => request.get('/api/v1/system/network/halow/sta'),
    getHalowInfoReq: () => request.get('/api/v1/system/network/halow/info'),
    getHalowRegionReq: () => request.get('/api/v1/system/network/halow/region'),
    setHalowRegionReq: (data: { region: string }) => request.put('/api/v1/system/network/halow/region', data),
    scanHalow: () => request.post('/api/v1/system/network/halow/scan', {}),
    setHalow: (data: {
        interface: string;
        ssid: string;
        bssid: string;
        password: string;
        region?: string;
        use_saved_password?: boolean;
    }) => request.post('/api/v1/system/network/halow', data),
    disconnectHalow: (data: { interface?: string }) => request.post('/api/v1/system/network/halow/disconnect', data),
    deleteHalow: () => request.post('/api/v1/system/network/halow/delete', {}),
    getHalowIpReq: () => request.get('/api/v1/system/network/halow/ip'),
    getHalowRadioReq: () => request.get('/api/v1/system/network/halow/radio'),
    setHalowRadioReq: (data: {
        tx_power_dbm?: number;
        scan_dwell_ms?: number;
        rate_mcs?: number;
        rate_bw_mhz?: number;
        rate_gi?: number;
        ps_mode?: number;
    }) => request.put('/api/v1/system/network/halow/radio', data),
    setHalowIpReq: (data: {
        ip_mode: 'dhcp' | 'static';
        ip_address?: string;
        netmask?: string;
        gateway?: string;
    }) => request.post('/api/v1/system/network/halow/ip', data),

    // usb (system settings: master switch + RNDIS addressing for the USB device)
    getUsbStatusReq: (config?: { skipErrorToast?: boolean; signal?: AbortSignal }) => request.get('/api/v1/device/usb', config),
    /** config carries optional axios options; USB-link requests pass
     *  skipErrorToast — a network error there is often the expected outcome
     *  (the NIC bounces while the request is in flight). */
    setUsbConfigReq: (data: {
        enabled: boolean;
        follow_ap?: boolean;
        ip_address?: boolean | string;
        netmask?: string;
    }, config?: { skipErrorToast?: boolean }) => request.post('/api/v1/device/usb/config', data, config),
}

export default systemSettings;