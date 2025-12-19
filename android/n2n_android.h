/**
 * n2n Android API
 *
 * Simplified C API for integrating n2n edge client with Android applications.
 * Designed for use with C# MAUI via P/Invoke.
 *
 * (C) 2024 - Android adaptation for MAUI integration
 * Based on n2n (C) 2007-22 - ntop.org and contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#ifndef N2N_ANDROID_H
#define N2N_ANDROID_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * Constants
 * ============================================================================ */

#define N2N_ANDROID_COMMUNITY_SIZE    20
#define N2N_ANDROID_KEY_SIZE          256
#define N2N_ANDROID_IP_SIZE           16
#define N2N_ANDROID_MAC_SIZE          18
#define N2N_ANDROID_HOST_SIZE         256
#define N2N_ANDROID_ERROR_SIZE        256

/* ============================================================================
 * Enumerations
 * ============================================================================ */

/**
 * @brief Edge connection status
 */
typedef enum {
    N2N_STATUS_STOPPED       = 0,  /**< Edge is not running */
    N2N_STATUS_STARTING      = 1,  /**< Edge is initializing */
    N2N_STATUS_CONNECTING    = 2,  /**< Connecting to supernode */
    N2N_STATUS_CONNECTED     = 3,  /**< Connected and running */
    N2N_STATUS_DISCONNECTING = 4,  /**< Shutting down */
    N2N_STATUS_ERROR         = 5   /**< Error state */
} n2n_android_status_t;

/**
 * @brief Encryption algorithms
 */
typedef enum {
    N2N_ENCRYPTION_NONE      = 0,  /**< No encryption (not recommended) */
    N2N_ENCRYPTION_TWOFISH   = 1,  /**< Twofish (default) */
    N2N_ENCRYPTION_AES       = 2,  /**< AES-CBC */
    N2N_ENCRYPTION_CHACHA20  = 3,  /**< ChaCha20 */
    N2N_ENCRYPTION_SPECK     = 4   /**< Speck (lightweight) */
} n2n_android_encryption_t;

/**
 * @brief IP address assignment mode
 */
typedef enum {
    N2N_IP_MODE_STATIC       = 0,  /**< Static IP address (user-defined) */
    N2N_IP_MODE_AUTO         = 1   /**< Automatic IP from supernode */
} n2n_android_ip_mode_t;

/* ============================================================================
 * Configuration Structure
 * ============================================================================ */

/**
 * @brief Configuration for n2n edge client
 *
 * All string fields should be null-terminated.
 */
typedef struct {
    /* Network identification */
    char community[N2N_ANDROID_COMMUNITY_SIZE];  /**< Community name (virtual network) */
    char secret_key[N2N_ANDROID_KEY_SIZE];       /**< Encryption key/password */

    /* Supernode configuration */
    char supernode[N2N_ANDROID_HOST_SIZE];       /**< Primary supernode "host:port" */
    char supernode2[N2N_ANDROID_HOST_SIZE];      /**< Backup supernode (optional) */

    /* Local network configuration */
    char ip_address[N2N_ANDROID_IP_SIZE];        /**< Local IP address */
    char netmask[N2N_ANDROID_IP_SIZE];           /**< Network mask */
    char mac_address[N2N_ANDROID_MAC_SIZE];      /**< MAC address (optional, auto if empty) */
    char _padding[2];                            /**< Explicit padding for alignment */

    /* Connection options */
    int mtu;                                      /**< MTU size (default: 1400) */
    int local_port;                              /**< Local UDP port (0 = auto) */
    n2n_android_encryption_t encryption;         /**< Encryption algorithm */
    n2n_android_ip_mode_t ip_mode;               /**< IP assignment mode (static or auto) */

    /* Behavior flags */
    bool allow_p2p;                              /**< Allow peer-to-peer connections */
    bool allow_routing;                          /**< Accept routed packets */
    bool header_encryption;                      /**< Enable header encryption */
    bool compression;                            /**< Enable compression */

    /* Advanced options */
    int register_interval;                       /**< Supernode registration interval (seconds) */
    int register_ttl;                            /**< Registration TTL for NAT traversal */

} n2n_android_config_t;

/* ============================================================================
 * Statistics Structure
 * ============================================================================ */

/**
 * @brief Runtime statistics
 */
typedef struct {
    uint64_t tx_packets;          /**< Packets sent */
    uint64_t rx_packets;          /**< Packets received */
    uint64_t tx_bytes;            /**< Bytes sent */
    uint64_t rx_bytes;            /**< Bytes received */
    uint32_t tx_p2p;              /**< P2P packets sent */
    uint32_t rx_p2p;              /**< P2P packets received */
    uint32_t tx_supernode;        /**< Packets sent via supernode */
    uint32_t rx_supernode;        /**< Packets received via supernode */
    uint32_t connected_peers;     /**< Number of connected peers */
    int64_t  uptime_seconds;      /**< Connection uptime in seconds */
} n2n_android_stats_t;

/* ============================================================================
 * Callback Types
 * ============================================================================ */

/**
 * @brief Status change callback
 * @param status New status
 * @param user_data User-provided context
 */
typedef void (*n2n_status_callback_t)(n2n_android_status_t status, void *user_data);

/**
 * @brief Error callback
 * @param error_code Error code
 * @param error_message Human-readable error message
 * @param user_data User-provided context
 */
typedef void (*n2n_error_callback_t)(int error_code, const char *error_message, void *user_data);

/**
 * @brief Log callback
 * @param level Log level (0=error, 1=warning, 2=normal, 3=info, 4=debug)
 * @param message Log message
 * @param user_data User-provided context
 */
typedef void (*n2n_log_callback_t)(int level, const char *message, void *user_data);

/**
 * @brief Socket created callback
 *
 * Called when a new UDP socket is created or recreated (e.g., on supernode reconnection).
 * On Android, you MUST protect this socket using VpnService.protect() to avoid routing loops.
 *
 * @param socket_fd The new socket file descriptor
 * @param user_data User-provided context
 */
typedef void (*n2n_socket_callback_t)(int socket_fd, void *user_data);

/**
 * @brief IP address assigned callback
 *
 * Called when an IP address has been assigned by the supernode (auto IP mode).
 * Use this to configure the VPN interface with the assigned IP before calling n2n_android_start().
 *
 * @param ip_address The assigned IP address (e.g., "10.128.0.5")
 * @param netmask The assigned network mask (e.g., "255.255.255.0")
 * @param user_data User-provided context
 */
typedef void (*n2n_ip_assigned_callback_t)(const char *ip_address, const char *netmask, void *user_data);

/* ============================================================================
 * Main API Functions
 * ============================================================================ */

/**
 * @brief Initialize the n2n library
 *
 * Must be called before any other n2n functions.
 * Thread-safe: Yes
 *
 * @return 0 on success, negative on error
 */
int n2n_android_init(void);

/**
 * @brief Clean up the n2n library
 *
 * Call when completely done with n2n.
 * Thread-safe: Yes
 */
void n2n_android_cleanup(void);

/**
 * @brief Get default configuration values
 *
 * Initializes config structure with sensible defaults.
 *
 * @param config Configuration structure to fill
 */
void n2n_android_config_defaults(n2n_android_config_t *config);

/**
 * @brief Start the edge client
 *
 * Starts the n2n edge client with the provided configuration.
 * The TUN file descriptor must be provided by Android's VpnService.
 *
 * Thread-safe: Yes (but only one edge can run at a time)
 *
 * @param config Configuration for the edge client
 * @param tun_fd TUN file descriptor from VpnService.Establish()
 * @return 0 on success, negative on error
 */
int n2n_android_start(const n2n_android_config_t *config, int tun_fd);

/**
 * @brief Stop the edge client
 *
 * Gracefully stops the running edge client.
 * Thread-safe: Yes
 *
 * @return 0 on success, negative on error
 */
int n2n_android_stop(void);

/**
 * @brief Request IP address from supernode (auto IP mode)
 *
 * Connects to the supernode to request an automatic IP address assignment.
 * This function is used when ip_mode is set to N2N_IP_MODE_AUTO.
 *
 * Flow for auto IP:
 * 1. Set up socket callback (to protect the socket from VPN)
 * 2. Set up IP assigned callback (to receive the assigned IP)
 * 3. Call n2n_android_request_ip() with config (ip_address can be empty)
 * 4. Wait for IP assigned callback with the assigned IP and netmask
 * 5. Create VPN interface with the assigned IP
 * 6. Call n2n_android_start() with the config (now with IP) and TUN fd
 *
 * Thread-safe: Yes (but only one request at a time)
 *
 * @param config Configuration (ip_address can be empty for auto mode)
 * @return 0 on success and IP will be delivered via callback,
 *         negative on error
 */
int n2n_android_request_ip(const n2n_android_config_t *config);

/**
 * @brief Get current status
 *
 * Thread-safe: Yes
 *
 * @return Current status
 */
n2n_android_status_t n2n_android_get_status(void);

/**
 * @brief Get statistics
 *
 * Thread-safe: Yes
 *
 * @param stats Statistics structure to fill
 * @return 0 on success, negative on error
 */
int n2n_android_get_stats(n2n_android_stats_t *stats);

/**
 * @brief Get last error message
 *
 * Thread-safe: Yes
 *
 * @return Error message string (valid until next error)
 */
const char* n2n_android_get_error(void);

/**
 * @brief Check if edge is running
 *
 * Thread-safe: Yes
 *
 * @return true if running, false otherwise
 */
bool n2n_android_is_running(void);

/* ============================================================================
 * Callback Registration
 * ============================================================================ */

/**
 * @brief Set status change callback
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User context passed to callback
 */
void n2n_android_set_status_callback(n2n_status_callback_t callback, void *user_data);

/**
 * @brief Set error callback
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User context passed to callback
 */
void n2n_android_set_error_callback(n2n_error_callback_t callback, void *user_data);

/**
 * @brief Set log callback
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User context passed to callback
 */
void n2n_android_set_log_callback(n2n_log_callback_t callback, void *user_data);

/**
 * @brief Set socket created callback
 *
 * IMPORTANT: Register this callback before calling n2n_android_start().
 * The callback will be called:
 * - Once when the initial socket is created
 * - Each time the socket is recreated (e.g., on supernode reconnection)
 *
 * On Android, you MUST protect each socket using VpnService.protect() to avoid
 * routing loops where n2n traffic gets sent back through the VPN tunnel.
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User context passed to callback
 */
void n2n_android_set_socket_callback(n2n_socket_callback_t callback, void *user_data);

/**
 * @brief Set IP address assigned callback
 *
 * Register this callback before calling n2n_android_request_ip() to receive
 * the IP address assigned by the supernode.
 *
 * @param callback Callback function (NULL to disable)
 * @param user_data User context passed to callback
 */
void n2n_android_set_ip_assigned_callback(n2n_ip_assigned_callback_t callback, void *user_data);

/**
 * @brief Set log level
 *
 * @param level Log level (0=error only, 4=debug)
 */
void n2n_android_set_log_level(int level);

/* ============================================================================
 * Utility Functions
 * ============================================================================ */

/**
 * @brief Get library version string
 *
 * @return Version string (e.g., "3.0.0")
 */
const char* n2n_android_get_version(void);

/**
 * @brief Validate configuration
 *
 * Checks configuration for errors before starting.
 *
 * @param config Configuration to validate
 * @param error_buf Buffer for error message (can be NULL)
 * @param error_buf_size Size of error buffer
 * @return 0 if valid, negative error code if invalid
 */
int n2n_android_validate_config(const n2n_android_config_t *config,
                                 char *error_buf, size_t error_buf_size);

/**
 * @brief Get the UDP socket file descriptor
 *
 * Returns the socket used for n2n communication. This socket should be
 * protected from the VPN using VpnService.protect() to avoid routing loops.
 *
 * Thread-safe: Yes
 *
 * @return Socket file descriptor, or -1 if not running
 */
int n2n_android_get_socket(void);

/**
 * @brief Get the last assigned IP address (auto IP mode)
 *
 * Returns the IP address that was last assigned by the supernode.
 * Use this after n2n_android_request_ip() returns successfully.
 *
 * Thread-safe: Yes
 *
 * @param ip_buf Buffer to store the IP address
 * @param ip_buf_size Size of the IP buffer
 * @param netmask_buf Buffer to store the netmask (can be NULL)
 * @param netmask_buf_size Size of the netmask buffer
 * @return 0 on success, -1 if no IP has been assigned
 */
int n2n_android_get_assigned_ip(char *ip_buf, size_t ip_buf_size,
                                 char *netmask_buf, size_t netmask_buf_size);

/**
 * @brief Notify that a new socket was created (internal use)
 *
 * Called by n2n core code when a new UDP socket is created.
 * This triggers the socket callback to allow for VPN protection.
 *
 * @param socket_fd The new socket file descriptor
 */
void n2n_android_notify_socket_created(int socket_fd);

#ifdef __cplusplus
}
#endif

#endif /* N2N_ANDROID_H */
