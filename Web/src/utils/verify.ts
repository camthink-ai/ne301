const IPV4_RE = /^(?:25[0-5]|2[0-4]\d|1?\d{1,2})(?:\.(?:25[0-5]|2[0-4]\d|1?\d{1,2})){3}$/;

const isValidMqttHost = (host: string) => {
    const value = host.trim();
    if (!value) return false;

    // 支持 IPv4
    const ipv4 = IPV4_RE;

    // 支持域名（允许中划线，段长 1-63）
    const hostname = /^(?!-)[A-Za-z0-9-]{1,63}(?:\.(?!-)[A-Za-z0-9-]{1,63})*$/;

    return ipv4.test(value) || hostname.test(value);
};

const isValidHostname = (hostname: string) => {
    const value = hostname.trim();
    if (!value) return false;
    const hostnameRegex = /^(?!-)[A-Za-z0-9-]{1,63}(?:\.(?!-)[A-Za-z0-9-]{1,63})*$/;
    return hostnameRegex.test(value);
};

/** Dotted-quad IPv4 with each octet in 0..255 (format only). */
const isValidPoeIp = (ip: string) => {
    const value = ip.trim();
    if (!value) return false;
    return IPV4_RE.test(value);
};

const parseIpv4 = (ip: string): number[] | null => {
    const value = ip.trim();
    if (!IPV4_RE.test(value)) return null;
    return value.split('.').map((o) => Number(o));
};

const ipv4ToUint32 = (octets: number[]): number => (((octets[0] << 24) >>> 0) + (octets[1] << 16) + (octets[2] << 8) + octets[3]) >>> 0;

/** Non-zero contiguous mask (leading 1s then 0s). */
const isValidNetmask = (mask: string): boolean => {
    const octets = parseIpv4(mask);
    if (!octets) return false;
    const m = ipv4ToUint32(octets);
    if (m === 0) return false;
    const inv = (~m) >>> 0;
    return ((inv + 1) & inv) === 0;
};

/**
 * Usable host under mask: contiguous non-zero mask, non-zero network prefix,
 * not network address / directed broadcast. Matches device nm_ipv4_usable_host.
 */
const isUsableHostIp = (ip: string, mask: string): boolean => {
    const ipOctets = parseIpv4(ip);
    const maskOctets = parseIpv4(mask);
    if (!ipOctets || !maskOctets) return false;
    const hIp = ipv4ToUint32(ipOctets);
    const hMask = ipv4ToUint32(maskOctets);
    if (hMask === 0) return false;
    const inv = (~hMask) >>> 0;
    if (((inv + 1) & inv) !== 0) return false;
    const host = (hIp & inv) >>> 0;
    const net = (hIp & hMask) >>> 0;
    return net !== 0 && host !== 0 && host !== inv;
};

const isSameSubnet = (a: string, b: string, mask: string): boolean => {
    const aOctets = parseIpv4(a);
    const bOctets = parseIpv4(b);
    const maskOctets = parseIpv4(mask);
    if (!aOctets || !bOctets || !maskOctets) return false;
    const m = ipv4ToUint32(maskOctets);
    return ((ipv4ToUint32(aOctets) & m) >>> 0) === ((ipv4ToUint32(bOctets) & m) >>> 0);
};

/** Static IP + contiguous mask + usable gateway in the same subnet. */
const isValidStaticIpv4Config = (ip: string, mask: string, gateway: string): boolean => {
    if (!isUsableHostIp(ip, mask)) return false;
    if (!isUsableHostIp(gateway, mask)) return false;
    return isSameSubnet(ip, gateway, mask);
};

/**
 * WiFi AP plan: usable host, contiguous mask, and mask ≤ /24 (last octet 0)
 * so the fixed DHCP pool 100..250 stays inside the subnet.
 */
const isValidWifiApAddr = (ip: string, mask: string): boolean => {
    if (!isUsableHostIp(ip, mask)) return false;
    const maskOctets = parseIpv4(mask);
    return !!maskOctets && maskOctets[3] === 0;
};

export {
    isValidMqttHost,
    isValidPoeIp,
    isValidHostname,
    isValidNetmask,
    isUsableHostIp,
    isSameSubnet,
    isValidStaticIpv4Config,
    isValidWifiApAddr,
};
