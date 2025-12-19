/**
 * (C) 2007-22 - ntop.org and contributors
 * (C) 2024 - Android adaptation for MAUI integration
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not see see <http://www.gnu.org/licenses/>
 *
 */

/**
 * @file tuntap_android.c
 * @brief Android TUN/TAP implementation for VpnService integration
 *
 * This implementation is designed for Android's VpnService where:
 * - The TUN file descriptor is provided externally by Android's VpnService
 * - IP configuration is handled by VpnService.Builder, not by ioctl
 * - No device creation is needed (Android creates it)
 */

#ifdef __ANDROID__

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/ioctl.h>
#include <pthread.h>
#include <android/log.h>

#include "n2n.h"

/* ============================================
 * IP-to-MAC Address Resolution Table
 * ============================================
 * Since Android TUN devices work at Layer 3 (IP only) but n2n works at
 * Layer 2 (Ethernet), we need to maintain a mapping of IP addresses to
 * MAC addresses. We learn these mappings from incoming packets.
 */

#define IP_MAC_TABLE_SIZE 256
#define IP_MAC_ENTRY_TIMEOUT 300 /* seconds */

typedef struct {
    uint32_t ip;
    uint8_t mac[6];
    time_t last_seen;
    int valid;
} ip_mac_entry_t;

static ip_mac_entry_t g_ip_mac_table[IP_MAC_TABLE_SIZE];
static pthread_mutex_t g_ip_mac_mutex = PTHREAD_MUTEX_INITIALIZER;

/**
 * @brief Learn a MAC address for an IP from incoming packet
 */
static void learn_ip_mac(uint32_t ip, const uint8_t *mac) {
    if (ip == 0 || ip == 0xFFFFFFFF) return;

    /* Don't learn multicast MACs */
    if (mac[0] & 0x01) return;

    pthread_mutex_lock(&g_ip_mac_mutex);

    int free_slot = -1;
    int oldest_slot = 0;
    time_t oldest_time = g_ip_mac_table[0].last_seen;
    time_t now = time(NULL);

    for (int i = 0; i < IP_MAC_TABLE_SIZE; i++) {
        if (g_ip_mac_table[i].valid && g_ip_mac_table[i].ip == ip) {
            /* Update existing entry */
            memcpy(g_ip_mac_table[i].mac, mac, 6);
            g_ip_mac_table[i].last_seen = now;
            pthread_mutex_unlock(&g_ip_mac_mutex);
            return;
        }
        if (!g_ip_mac_table[i].valid && free_slot < 0) {
            free_slot = i;
        }
        if (g_ip_mac_table[i].last_seen < oldest_time) {
            oldest_time = g_ip_mac_table[i].last_seen;
            oldest_slot = i;
        }
    }

    /* Add new entry */
    int slot = (free_slot >= 0) ? free_slot : oldest_slot;
    g_ip_mac_table[slot].ip = ip;
    memcpy(g_ip_mac_table[slot].mac, mac, 6);
    g_ip_mac_table[slot].last_seen = now;
    g_ip_mac_table[slot].valid = 1;

    __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap",
        "Learned MAC %02X:%02X:%02X:%02X:%02X:%02X for IP %d.%d.%d.%d",
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
        (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);

    pthread_mutex_unlock(&g_ip_mac_mutex);
}

/**
 * @brief Clear all entries in the IP-MAC table
 * Should be called when stopping/restarting the edge to prevent stale mappings
 */
void tuntap_android_clear_ip_mac_table(void) {
    pthread_mutex_lock(&g_ip_mac_mutex);
    memset(g_ip_mac_table, 0, sizeof(g_ip_mac_table));
    __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap", "IP-MAC table cleared");
    pthread_mutex_unlock(&g_ip_mac_mutex);
}

/**
 * @brief Lookup MAC address for an IP
 * @return 1 if found, 0 if not found
 */
static int lookup_ip_mac(uint32_t ip, uint8_t *mac_out) {
    pthread_mutex_lock(&g_ip_mac_mutex);

    time_t now = time(NULL);

    for (int i = 0; i < IP_MAC_TABLE_SIZE; i++) {
        if (g_ip_mac_table[i].valid &&
            g_ip_mac_table[i].ip == ip &&
            (now - g_ip_mac_table[i].last_seen) < IP_MAC_ENTRY_TIMEOUT) {
            memcpy(mac_out, g_ip_mac_table[i].mac, 6);
            pthread_mutex_unlock(&g_ip_mac_mutex);
            return 1;
        }
    }

    pthread_mutex_unlock(&g_ip_mac_mutex);
    return 0;
}

/**
 * @brief Attach an external file descriptor to a tuntap_dev structure
 *
 * This function is designed for Android's VpnService integration where
 * the TUN file descriptor is provided by the Android framework rather
 * than being created by the application.
 *
 * @param device       - [inout] device info holder
 * @param external_fd  - file descriptor from Android's VpnService
 * @param device_ip    - IP address string (for internal tracking)
 * @param device_mask  - netmask string (for internal tracking)
 * @param device_mac   - MAC address string (optional, can be NULL)
 * @param mtu          - MTU value
 *
 * @return 0 on success, negative on error
 */
int tuntap_open_android(tuntap_dev *device,
                        int external_fd,
                        const char *device_ip,
                        const char *device_mask,
                        const char *device_mac,
                        int mtu) {

    if (!device || external_fd < 0) {
        traceEvent(TRACE_ERROR, "tuntap_open_android: invalid parameters");
        return -1;
    }

    memset(device, 0, sizeof(tuntap_dev));

    // Use the provided file descriptor
    device->fd = external_fd;

    // Set TUN fd to non-blocking mode
    // Android's TUN fd from VpnService doesn't work correctly with select()
    // in blocking mode - select() often doesn't detect data availability.
    // Non-blocking mode allows us to always try reading and handle EAGAIN.
    int flags = fcntl(external_fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(external_fd, F_SETFL, flags | O_NONBLOCK);
        traceEvent(TRACE_DEBUG, "Set TUN fd=%d to non-blocking mode", external_fd);
    } else {
        traceEvent(TRACE_WARNING, "Failed to get TUN fd flags: %s", strerror(errno));
    }

    // Set MTU
    device->mtu = mtu;

    // Parse and store IP address
    if (device_ip && device_ip[0]) {
        device->ip_addr = inet_addr(device_ip);
    }

    // Parse and store netmask
    if (device_mask && device_mask[0]) {
        device->device_mask = inet_addr(device_mask);
    }

    // Handle MAC address
    if (device_mac && device_mac[0]) {
        str2mac(device->mac_addr, device_mac);
    } else {
        // Generate random MAC
        memrnd(device->mac_addr, N2N_MAC_SIZE);
        device->mac_addr[0] &= ~0x01; // Clear multicast bit
        device->mac_addr[0] |= 0x02;  // Set locally-assigned bit
    }

    // Set device name (Android VPN interfaces are usually tun0)
    strncpy(device->dev_name, "tun0", sizeof(device->dev_name) - 1);
    device->dev_name[sizeof(device->dev_name) - 1] = '\0';

    // Interface index is not used on Android
    device->if_idx = 0;

    traceEvent(TRACE_NORMAL, "Android TUN device attached: fd=%d, ip=%s, mtu=%d",
               external_fd, device_ip ? device_ip : "none", mtu);

    return 0;
}

/**
 * @brief Standard tuntap_open - redirects to Android implementation
 *
 * For Android builds, this function is a wrapper that reports an error
 * since Android requires use of tuntap_open_android() with an external FD.
 */
int tuntap_open(tuntap_dev *device,
                char *dev,
                const char *address_mode,
                char *device_ip,
                char *device_mask,
                const char *device_mac,
                int mtu,
                int metric) {

    traceEvent(TRACE_ERROR, "tuntap_open: Use tuntap_open_android() on Android");
    return -1;
}

/**
 * @brief Read from TUN device
 *
 * Android VpnService provides a TUN device (Layer 3, IP only).
 * n2n expects TAP-like behavior (Layer 2, Ethernet frames).
 * We need to add a fake Ethernet header to outgoing packets.
 */
int tuntap_read(struct tuntap_dev *tuntap, unsigned char *buf, int len) {
    if (!tuntap || tuntap->fd < 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-tuntap",
            "tuntap_read: invalid tuntap=%p or fd=%d", tuntap, tuntap ? tuntap->fd : -999);
        return -1;
    }

    /* Reserve space for Ethernet header (14 bytes) */
    const int ETH_HEADER_SIZE = 14;

    if (len < ETH_HEADER_SIZE + 20) { /* Minimum: eth header + IP header */
        __android_log_print(ANDROID_LOG_ERROR, "N2N-tuntap",
            "tuntap_read: buffer too small len=%d", len);
        return -1;
    }

    /* Read IP packet after the Ethernet header space */
    int nread = read(tuntap->fd, buf + ETH_HEADER_SIZE, len - ETH_HEADER_SIZE);
    if (nread < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            /* Non-blocking read with no data - this is normal, don't log */
            return -1;
        }
        __android_log_print(ANDROID_LOG_ERROR, "N2N-tuntap",
            "TUN read error: %s (errno=%d), fd=%d", strerror(errno), errno, tuntap->fd);
        return -1;
    }
    if (nread == 0) {
        /* EOF - TUN device closed */
        __android_log_print(ANDROID_LOG_WARN, "N2N-tuntap", "TUN read returned 0 (EOF), fd=%d", tuntap->fd);
        return -1;
    }

    /* Debug: log what we read */
    unsigned char *ip = buf + ETH_HEADER_SIZE;
    if (nread >= 20 && (ip[0] >> 4) == 4) {
        uint32_t dst_ip = (ip[16] << 24) | (ip[17] << 16) | (ip[18] << 8) | ip[19];

        /* Log packets with destination 0.0.0.0 but don't drop them here.
         * These are typically DHCP or routing discovery packets.
         * Let the edge code handle them (it will discard routed packets to 0.0.0.0) */
        if (dst_ip == 0) {
            __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap",
                "TUN read packet to 0.0.0.0 (DHCP/discovery), passing through");
        }

        const char *proto_name = "?";
        switch(ip[9]) {
            case 1: proto_name = "ICMP"; break;
            case 6: proto_name = "TCP"; break;
            case 17: proto_name = "UDP"; break;
        }
        __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap",
            "TUN read %d bytes: %d.%d.%d.%d -> %d.%d.%d.%d %s",
            nread,
            ip[12], ip[13], ip[14], ip[15],  /* src IP */
            ip[16], ip[17], ip[18], ip[19],  /* dst IP */
            proto_name);
    }

    /* Build fake Ethernet header */
    unsigned char *ip_packet = buf + ETH_HEADER_SIZE;
    unsigned char *eth_header = buf;

    /* Determine destination MAC from IP destination address */
    /* For simplicity, use broadcast MAC for multicast/broadcast IPs, */
    /* otherwise use a deterministic MAC based on the dest IP */
    uint32_t dest_ip = 0;
    if (nread >= 20 && (ip_packet[0] >> 4) == 4) { /* IPv4 */
        dest_ip = (ip_packet[16] << 24) | (ip_packet[17] << 16) |
                  (ip_packet[18] << 8) | ip_packet[19];
    }

    /* Check if broadcast or multicast */
    int is_broadcast = (dest_ip == 0xFFFFFFFF) ||
                       ((dest_ip & 0xF0000000) == 0xE0000000) || /* multicast 224.x.x.x */
                       ((dest_ip & ~ntohl(tuntap->device_mask)) == ~ntohl(tuntap->device_mask));

    if (is_broadcast) {
        /* Broadcast MAC */
        memset(eth_header, 0xFF, 6);
    } else {
        /* Try to lookup the real MAC from our learned table */
        if (!lookup_ip_mac(dest_ip, eth_header)) {
            /* Not found - use broadcast to trigger peer discovery */
            /* The supernode will relay to all peers in the community */
            memset(eth_header, 0xFF, 6);
            __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap",
                "No MAC for IP %d.%d.%d.%d, using broadcast",
                (dest_ip >> 24) & 0xFF, (dest_ip >> 16) & 0xFF,
                (dest_ip >> 8) & 0xFF, dest_ip & 0xFF);
        }
    }

    /* Source MAC: our device MAC */
    memcpy(eth_header + 6, tuntap->mac_addr, 6);

    /* EtherType: IPv4 = 0x0800 (network byte order) */
    eth_header[12] = 0x08;
    eth_header[13] = 0x00;

    return nread + ETH_HEADER_SIZE;
}

/**
 * @brief Write to TUN device
 *
 * n2n sends Ethernet frames (Layer 2), but Android's TUN device
 * expects raw IP packets (Layer 3). Strip the Ethernet header.
 * Also learn MAC-to-IP mappings from incoming packets.
 */
int tuntap_write(struct tuntap_dev *tuntap, unsigned char *buf, int len) {
    if (!tuntap || tuntap->fd < 0) {
        return -1;
    }

    const int ETH_HEADER_SIZE = 14;

    if (len <= ETH_HEADER_SIZE) {
        return -1; /* Packet too small */
    }

    /* Check EtherType - only handle IPv4 (0x0800) */
    uint16_t ethertype = (buf[12] << 8) | buf[13];
    if (ethertype != 0x0800) {
        /* Not IPv4, drop silently (ARP, IPv6, etc. not supported on TUN) */
        return len; /* Pretend we wrote it */
    }

    /* Skip Ethernet header, write only IP packet */
    unsigned char *ip_packet = buf + ETH_HEADER_SIZE;
    int ip_len = len - ETH_HEADER_SIZE;

    /* Learn source MAC from source IP in incoming packets */
    if (ip_len >= 20 && (ip_packet[0] >> 4) == 4) { /* IPv4 */
        /* Source IP is at offset 12-15 in IP header */
        uint32_t src_ip = (ip_packet[12] << 24) | (ip_packet[13] << 16) |
                          (ip_packet[14] << 8) | ip_packet[15];
        /* Source MAC is at offset 6-11 in Ethernet header */
        learn_ip_mac(src_ip, buf + 6);

        /* Debug: log what we're writing */
        const char *proto_name = "?";
        switch(ip_packet[9]) {
            case 1: proto_name = "ICMP"; break;
            case 6: proto_name = "TCP"; break;
            case 17: proto_name = "UDP"; break;
        }
        __android_log_print(ANDROID_LOG_DEBUG, "N2N-tuntap",
            "TUN write %d bytes: %d.%d.%d.%d -> %d.%d.%d.%d %s",
            ip_len,
            ip_packet[12], ip_packet[13], ip_packet[14], ip_packet[15],  /* src IP */
            ip_packet[16], ip_packet[17], ip_packet[18], ip_packet[19],  /* dst IP */
            proto_name);
    }

    int nwritten = write(tuntap->fd, ip_packet, ip_len);
    if (nwritten < 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-tuntap",
            "TUN write failed: %s (errno=%d)", strerror(errno), errno);
    }
    if (nwritten > 0) {
        return nwritten + ETH_HEADER_SIZE; /* Report full frame size */
    }
    return nwritten;
}

/**
 * @brief Close TUN device
 *
 * Note: On Android, the file descriptor is owned by VpnService,
 * so we should NOT close it here. The Android side will close it.
 */
void tuntap_close(struct tuntap_dev *tuntap) {
    if (tuntap) {
        // Don't close the fd - Android VpnService owns it
        // Just mark it as invalid
        tuntap->fd = -1;
    }
}

/**
 * @brief Get current IP address
 *
 * On Android, the IP is set via VpnService.Builder and doesn't change
 * dynamically like on Linux. This function is a no-op.
 */
void tuntap_get_address(struct tuntap_dev *tuntap) {
    // No-op on Android - IP is managed by VpnService
}

#endif /* __ANDROID__ */
