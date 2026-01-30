/**
 * n2n Android Implementation
 *
 * Implementation of the simplified Android API for n2n edge client.
 *
 * (C) 2024 - Android adaptation for MAUI integration
 * Based on n2n (C) 2007-22 - ntop.org and contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 */

#ifdef __ANDROID__

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <android/log.h>

#include "n2n_android.h"
#include "n2n.h"

/* External functions from tuntap_android.c */
extern int tuntap_open_android(tuntap_dev *device,
                               int external_fd,
                               const char *device_ip,
                               const char *device_mask,
                               const char *device_mac,
                               int mtu);
extern void tuntap_android_clear_ip_mac_table(void);

/* Helper function to validate IPv4 address format */
static int is_valid_ipv4(const char *ip) {
    if (!ip || ip[0] == '\0') return 0;

    int octets[4];
    int count = sscanf(ip, "%d.%d.%d.%d", &octets[0], &octets[1], &octets[2], &octets[3]);
    if (count != 4) return 0;

    for (int i = 0; i < 4; i++) {
        if (octets[i] < 0 || octets[i] > 255) return 0;
    }

    /* Don't accept 0.0.0.0 as valid */
    if (octets[0] == 0 && octets[1] == 0 && octets[2] == 0 && octets[3] == 0) return 0;

    return 1;
}

/* ============================================================================
 * Internal State
 * ============================================================================ */

static struct {
    /* Edge instance */
    n2n_edge_t *edge;
    n2n_edge_conf_t conf;
    tuntap_dev device;

    /* Thread management */
    pthread_t edge_thread;
    pthread_mutex_t mutex;
    bool thread_running;
    bool keep_running;

    /* Status */
    n2n_android_status_t status;
    char error_message[N2N_ANDROID_ERROR_SIZE];
    time_t start_time;

    /* Callbacks */
    n2n_status_callback_t status_callback;
    void *status_callback_data;
    n2n_error_callback_t error_callback;
    void *error_callback_data;
    n2n_log_callback_t log_callback;
    void *log_callback_data;
    n2n_socket_callback_t socket_callback;
    void *socket_callback_data;
    n2n_ip_assigned_callback_t ip_assigned_callback;
    void *ip_assigned_callback_data;
    int last_notified_socket;

    /* Auto IP state */
    bool ip_request_in_progress;
    char assigned_ip[N2N_ANDROID_IP_SIZE];
    char assigned_netmask[N2N_ANDROID_IP_SIZE];

    /* Statistics */
    uint64_t tx_packets;
    uint64_t rx_packets;
    uint64_t tx_bytes;
    uint64_t rx_bytes;

    /* Initialization flag */
    bool initialized;
} g_state = {0};

/* ============================================================================
 * Internal Functions
 * ============================================================================ */

static void set_status(n2n_android_status_t new_status) {
    pthread_mutex_lock(&g_state.mutex);
    n2n_android_status_t old_status = g_state.status;
    g_state.status = new_status;
    pthread_mutex_unlock(&g_state.mutex);

    if (old_status != new_status && g_state.status_callback) {
        g_state.status_callback(new_status, g_state.status_callback_data);
    }
}

static void set_error(int code, const char *message) {
    pthread_mutex_lock(&g_state.mutex);
    strncpy(g_state.error_message, message, N2N_ANDROID_ERROR_SIZE - 1);
    g_state.error_message[N2N_ANDROID_ERROR_SIZE - 1] = '\0';
    pthread_mutex_unlock(&g_state.mutex);

    if (g_state.error_callback) {
        g_state.error_callback(code, message, g_state.error_callback_data);
    }

    set_status(N2N_STATUS_ERROR);
}

/* Pipe for redirecting stdout to logcat */
static int g_stdout_pipe[2] = {-1, -1};
static pthread_t g_stdout_thread;
static bool g_stdout_thread_running = false;

/* Thread that reads from pipe and sends to logcat */
static void* stdout_to_logcat_thread(void *arg) {
    char buf[512];
    ssize_t n;

    while (g_stdout_thread_running) {
        n = read(g_stdout_pipe[0], buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            /* Remove trailing newline if present */
            if (n > 0 && buf[n-1] == '\n') buf[n-1] = '\0';
            if (buf[0] != '\0') {
                __android_log_print(ANDROID_LOG_DEBUG, "N2N-edge", "%s", buf);
            }
        } else if (n <= 0) {
            break;
        }
    }
    return NULL;
}

/* Start redirecting stdout to logcat */
static void start_stdout_redirect(void) {
    if (g_stdout_thread_running) return;

    if (pipe(g_stdout_pipe) == -1) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Failed to create pipe");
        return;
    }

    /* Redirect stdout to our pipe */
    dup2(g_stdout_pipe[1], STDOUT_FILENO);
    setvbuf(stdout, NULL, _IOLBF, 0); /* Line buffered */

    g_stdout_thread_running = true;
    pthread_create(&g_stdout_thread, NULL, stdout_to_logcat_thread, NULL);
}

/* Stop stdout redirect */
static void stop_stdout_redirect(void) {
    if (!g_stdout_thread_running) return;

    g_stdout_thread_running = false;

    /* Write something to unblock the read */
    write(g_stdout_pipe[1], "\n", 1);

    pthread_join(g_stdout_thread, NULL);

    close(g_stdout_pipe[0]);
    close(g_stdout_pipe[1]);
    g_stdout_pipe[0] = -1;
    g_stdout_pipe[1] = -1;
}

/* Edge callbacks */
static void on_sn_registration_updated(n2n_edge_t *eee, time_t now, const n2n_sock_t *sn) {
    char sn_str[64] = "unknown";
    if (sn) {
        snprintf(sn_str, sizeof(sn_str), "%u.%u.%u.%u:%u",
                 sn->addr.v4[0], sn->addr.v4[1], sn->addr.v4[2], sn->addr.v4[3],
                 sn->port);
    }
    __android_log_print(ANDROID_LOG_INFO, "N2N-native",
        "Registration SUCCESS with supernode %s, sn_wait should be 0 now", sn_str);
    set_status(N2N_STATUS_CONNECTED);
}

static void on_main_loop_period(n2n_edge_t *eee, time_t now) {
    n2n_socket_callback_t socket_cb = NULL;
    void *socket_cb_data = NULL;
    int current_sock = -1;
    int last_sock = -1;
    static time_t last_status_log = 0;
    static int last_sn_wait = -1;

    /* Update stats periodically */
    pthread_mutex_lock(&g_state.mutex);
    if (eee) {
        g_state.tx_packets = eee->stats.tx_p2p + eee->stats.tx_sup + eee->stats.tx_sup_broadcast;
        g_state.rx_packets = eee->stats.rx_p2p + eee->stats.rx_sup + eee->stats.rx_sup_broadcast;

        /* Check if socket changed and notify callback */
        current_sock = eee->sock;
        last_sock = g_state.last_notified_socket;
        if (current_sock >= 0 && current_sock != last_sock && g_state.socket_callback) {
            g_state.last_notified_socket = current_sock;
            socket_cb = g_state.socket_callback;
            socket_cb_data = g_state.socket_callback_data;
        }
    }
    pthread_mutex_unlock(&g_state.mutex);

    /* Call socket callback outside of mutex to avoid deadlock */
    if (socket_cb && current_sock >= 0) {
        __android_log_print(ANDROID_LOG_INFO, "N2N-native",
            "Socket changed: %d -> %d, notifying callback for protection",
            last_sock, current_sock);
        socket_cb(current_sock, socket_cb_data);
    }

    /* Log sn_wait state changes and periodic status for debugging */
    if (eee) {
        /* Log immediately when sn_wait changes */
        if (eee->sn_wait != last_sn_wait) {
            __android_log_print(ANDROID_LOG_INFO, "N2N-native",
                "sn_wait changed: %d -> %d (0=connected, 1=waiting for registration)",
                last_sn_wait, eee->sn_wait);
            last_sn_wait = eee->sn_wait;
        }

        /* Periodic status log every 10 seconds */
        if (now - last_status_log >= 10) {
            __android_log_print(ANDROID_LOG_DEBUG, "N2N-native",
                "Status: sn_wait=%d, sock=%d, tx=%llu, rx=%llu, sup_attempts=%u",
                eee->sn_wait, eee->sock,
                (unsigned long long)(eee->stats.tx_p2p + eee->stats.tx_sup),
                (unsigned long long)(eee->stats.rx_p2p + eee->stats.rx_sup),
                (unsigned int)eee->sup_attempts);
            last_status_log = now;
        }
    }
}

/* External function from edge_utils.c - creates the UDP socket */
extern int supernode_connect(n2n_edge_t *eee);

/* Edge loop thread function */
static void* edge_thread_func(void *arg) {
    int rc;

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Edge thread started");
    set_status(N2N_STATUS_CONNECTING);

    /* Initialize supernode connection and create socket BEFORE entering main loop.
     * This is critical because:
     * 1. run_edge_loop() expects the socket to exist
     * 2. We need to notify Android to protect the socket from VPN routing
     * 3. Without this, the first ~10 seconds of connection attempts fail
     */
    g_state.edge->last_sup = 0;
    g_state.edge->curr_sn = g_state.edge->conf.supernodes;
    if (g_state.edge->curr_sn == NULL) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "No supernodes configured");
        set_error(-8, "No supernodes configured");
        set_status(N2N_STATUS_ERROR);
        return NULL;
    }
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Calling supernode_connect to create initial socket");
    rc = supernode_connect(g_state.edge);
    if (rc != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "supernode_connect failed: %d", rc);
        set_error(rc, "Failed to connect to supernode");
        set_status(N2N_STATUS_ERROR);
        return NULL;
    }
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "supernode_connect succeeded, sock=%d", g_state.edge->sock);

    /* Now enter the main edge loop */
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Entering run_edge_loop");
    rc = run_edge_loop(g_state.edge);

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "run_edge_loop exited with rc=%d", rc);

    if (rc != 0 && g_state.keep_running) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Edge loop terminated unexpectedly: %d", rc);
        set_error(rc, "Edge loop terminated unexpectedly");
    }

    /* Cleanup */
    pthread_mutex_lock(&g_state.mutex);
    g_state.thread_running = false;
    pthread_mutex_unlock(&g_state.mutex);

    set_status(N2N_STATUS_STOPPED);

    return NULL;
}

/* ============================================================================
 * Public API Implementation
 * ============================================================================ */

int n2n_android_init(void) {
    if (g_state.initialized) {
        return 0; /* Already initialized */
    }

    memset(&g_state, 0, sizeof(g_state));

    if (pthread_mutex_init(&g_state.mutex, NULL) != 0) {
        return -1;
    }

    /* Redirect stdout (n2n trace output) to logcat */
    start_stdout_redirect();

    g_state.status = N2N_STATUS_STOPPED;
    g_state.initialized = true;

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "n2n_android_init complete");

    return 0;
}

void n2n_android_cleanup(void) {
    if (!g_state.initialized) return;

    /* Stop if running */
    if (g_state.thread_running) {
        n2n_android_stop();
    }

    /* Stop stdout redirect */
    stop_stdout_redirect();

    pthread_mutex_destroy(&g_state.mutex);
    g_state.initialized = false;

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "n2n_android_cleanup complete");
}

void n2n_android_config_defaults(n2n_android_config_t *config) {
    if (!config) return;

    memset(config, 0, sizeof(n2n_android_config_t));

    config->mtu = 1400;
    config->local_port = 0;  /* Auto */
    config->encryption = N2N_ENCRYPTION_TWOFISH;
    config->ip_mode = N2N_IP_MODE_STATIC;  /* Default: user-defined IP */
    config->allow_p2p = true;
    config->allow_routing = false;
    config->header_encryption = false;
    config->compression = false;
    config->register_interval = 20;
    config->register_ttl = 1;

    strncpy(config->netmask, "255.255.255.0", N2N_ANDROID_IP_SIZE);
}

int n2n_android_validate_config(const n2n_android_config_t *config,
                                 char *error_buf, size_t error_buf_size) {
    if (!config) {
        if (error_buf) snprintf(error_buf, error_buf_size, "Config is NULL");
        return -1;
    }

    if (strlen(config->community) == 0) {
        if (error_buf) snprintf(error_buf, error_buf_size, "Community name is required");
        return -2;
    }

    if (strlen(config->supernode) == 0) {
        if (error_buf) snprintf(error_buf, error_buf_size, "Supernode address is required");
        return -3;
    }

    /* IP address is required for static mode, optional for auto mode */
    if (config->ip_mode == N2N_IP_MODE_STATIC && strlen(config->ip_address) == 0) {
        if (error_buf) snprintf(error_buf, error_buf_size, "IP address is required for static mode");
        return -4;
    }

    if (config->mtu < 100 || config->mtu > 65535) {
        if (error_buf) snprintf(error_buf, error_buf_size, "MTU must be between 100 and 65535");
        return -5;
    }

    return 0;
}

int n2n_android_start(const n2n_android_config_t *config, int tun_fd) {
    int rc;
    char error_buf[256];

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "n2n_android_start called");

    if (!g_state.initialized) {
        set_error(-1, "Library not initialized");
        return -1;
    }

    pthread_mutex_lock(&g_state.mutex);
    if (g_state.thread_running) {
        pthread_mutex_unlock(&g_state.mutex);
        set_error(-2, "Edge already running");
        return -2;
    }
    pthread_mutex_unlock(&g_state.mutex);

    /* Validate config */
    rc = n2n_android_validate_config(config, error_buf, sizeof(error_buf));
    if (rc != 0) {
        set_error(rc, error_buf);
        return rc;
    }

    if (tun_fd < 0) {
        set_error(-6, "Invalid TUN file descriptor");
        return -6;
    }

    __android_log_print(ANDROID_LOG_INFO, "N2N-native",
        "Config: community=%s, supernode=%s, ip=%s, tun_fd=%d",
        config->community, config->supernode, config->ip_address, tun_fd);

    set_status(N2N_STATUS_STARTING);

    /* Set trace level for debugging */
    setTraceLevel(4); /* DEBUG level */

    /* Initialize edge configuration */
    edge_init_conf_defaults(&g_state.conf);

    /* Copy community name */
    memset(g_state.conf.community_name, 0, sizeof(g_state.conf.community_name));
    strncpy((char*)g_state.conf.community_name, config->community,
            sizeof(g_state.conf.community_name) - 1);

    /* Set encryption key */
    if (strlen(config->secret_key) > 0) {
        g_state.conf.encrypt_key = strdup(config->secret_key);
    }

    /* Set encryption algorithm */
    traceEvent(TRACE_NORMAL, "n2n_android_start: config->encryption = %d (raw bytes: 0x%08X)",
               config->encryption, *(uint32_t*)&config->encryption);
    __android_log_print(ANDROID_LOG_INFO, "N2N-native",
        "Encryption enum value: %d, expected AES=2, Twofish=1", config->encryption);
    switch (config->encryption) {
        case N2N_ENCRYPTION_NONE:
            g_state.conf.transop_id = N2N_TRANSFORM_ID_NULL;
            break;
        case N2N_ENCRYPTION_AES:
            g_state.conf.transop_id = N2N_TRANSFORM_ID_AES;
            break;
        case N2N_ENCRYPTION_CHACHA20:
            g_state.conf.transop_id = N2N_TRANSFORM_ID_CHACHA20;
            break;
        case N2N_ENCRYPTION_SPECK:
            g_state.conf.transop_id = N2N_TRANSFORM_ID_SPECK;
            break;
        case N2N_ENCRYPTION_TWOFISH:
        default:
            g_state.conf.transop_id = N2N_TRANSFORM_ID_TWOFISH;
            break;
    }
    traceEvent(TRACE_NORMAL, "n2n_android_start: transop_id set to %d", g_state.conf.transop_id);

    /* Set options */
    g_state.conf.allow_p2p = config->allow_p2p ? 1 : 0;
    g_state.conf.allow_routing = config->allow_routing ? 1 : 0;
    g_state.conf.header_encryption = config->header_encryption ? 1 : 0;
    g_state.conf.compression = config->compression ? 1 : 0;
    g_state.conf.local_port = config->local_port;
    g_state.conf.register_interval = config->register_interval;
    g_state.conf.register_ttl = config->register_ttl;

    /* Set IP mode - allows auto IP to work even if called directly */
    if (config->ip_mode == N2N_IP_MODE_AUTO) {
        g_state.conf.tuntap_ip_mode = TUNTAP_IP_MODE_SN_ASSIGN;
    } else {
        g_state.conf.tuntap_ip_mode = TUNTAP_IP_MODE_STATIC;
    }

    /* Add supernode */
    rc = edge_conf_add_supernode(&g_state.conf, config->supernode);
    if (rc != 0) {
        set_error(-7, "Failed to add supernode");
        edge_term_conf(&g_state.conf);
        return -7;
    }

    /* Add backup supernode if specified */
    if (strlen(config->supernode2) > 0) {
        edge_conf_add_supernode(&g_state.conf, config->supernode2);
    }

    /* Verify configuration */
    rc = edge_verify_conf(&g_state.conf);
    if (rc != 0) {
        set_error(-8, "Configuration verification failed");
        edge_term_conf(&g_state.conf);
        return -8;
    }

    /* Open TUN device with Android-provided file descriptor */
    rc = tuntap_open_android(&g_state.device,
                             tun_fd,
                             config->ip_address,
                             config->netmask,
                             strlen(config->mac_address) > 0 ? config->mac_address : NULL,
                             config->mtu);
    if (rc != 0) {
        set_error(-9, "Failed to attach TUN device");
        edge_term_conf(&g_state.conf);
        return -9;
    }

    /* Initialize edge */
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Initializing edge...");
    g_state.edge = edge_init(&g_state.conf, &rc);
    if (!g_state.edge) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "edge_init failed with rc=%d", rc);
        set_error(-10, "Failed to initialize edge");
        tuntap_close(&g_state.device);
        edge_term_conf(&g_state.conf);
        return -10;
    }
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Edge initialized successfully");

    /* Set up the device in the edge structure */
    memcpy(&g_state.edge->device, &g_state.device, sizeof(tuntap_dev));

    /* Set keep_running flag */
    g_state.keep_running = true;
    g_state.edge->keep_running = &g_state.keep_running;

    /* Set callbacks */
    n2n_edge_callbacks_t callbacks = {0};
    callbacks.sn_registration_updated = on_sn_registration_updated;
    callbacks.main_loop_period = on_main_loop_period;
    edge_set_callbacks(g_state.edge, &callbacks);

    /* Reset socket tracking so first socket will be notified */
    g_state.last_notified_socket = -1;

    /* Record start time */
    g_state.start_time = time(NULL);

    /* Start edge thread */
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Starting edge thread...");
    g_state.thread_running = true;
    rc = pthread_create(&g_state.edge_thread, NULL, edge_thread_func, NULL);
    if (rc != 0) {
        g_state.thread_running = false;
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "pthread_create failed: %d", rc);
        set_error(-11, "Failed to create edge thread");
        edge_term(g_state.edge);
        g_state.edge = NULL;
        tuntap_close(&g_state.device);
        edge_term_conf(&g_state.conf);
        return -11;
    }
    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Edge thread started successfully");

    return 0;
}

/* External functions for IP request bootstrap */
extern void send_register_super(n2n_edge_t *eee);
extern int fetch_and_eventually_process_data(n2n_edge_t *eee, int sock,
                                              uint8_t *pktbuf, uint16_t *expected, uint16_t *position,
                                              time_t now);

int n2n_android_request_ip(const n2n_android_config_t *config) {
    n2n_edge_conf_t ip_conf;
    n2n_edge_t *ip_edge = NULL;
    int rc;
    time_t now;
    fd_set socket_mask;
    struct timeval wait_time;
    uint8_t pktbuf[N2N_PKT_BUF_SIZE];
    uint16_t expected = 0, position = 0;
    int max_attempts = 5;
    int attempt = 0;

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "n2n_android_request_ip called");

    if (!g_state.initialized) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Library not initialized");
        return -1;
    }

    pthread_mutex_lock(&g_state.mutex);
    if (g_state.thread_running) {
        pthread_mutex_unlock(&g_state.mutex);
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Edge already running");
        return -2;
    }
    if (g_state.ip_request_in_progress) {
        pthread_mutex_unlock(&g_state.mutex);
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "IP request already in progress");
        return -3;
    }
    g_state.ip_request_in_progress = true;
    pthread_mutex_unlock(&g_state.mutex);

    /* Basic config validation (relaxed - IP can be empty) */
    if (!config || strlen(config->community) == 0 || strlen(config->supernode) == 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Invalid config for IP request");
        g_state.ip_request_in_progress = false;
        return -4;
    }

    __android_log_print(ANDROID_LOG_INFO, "N2N-native",
        "Requesting IP from supernode: %s, community: %s",
        config->supernode, config->community);

    /* Initialize edge configuration */
    edge_init_conf_defaults(&ip_conf);

    /* Copy community name */
    memset(ip_conf.community_name, 0, sizeof(ip_conf.community_name));
    strncpy((char*)ip_conf.community_name, config->community,
            sizeof(ip_conf.community_name) - 1);

    /* Set encryption key */
    if (strlen(config->secret_key) > 0) {
        ip_conf.encrypt_key = strdup(config->secret_key);
    }

    /* Set encryption algorithm */
    switch (config->encryption) {
        case N2N_ENCRYPTION_NONE:
            ip_conf.transop_id = N2N_TRANSFORM_ID_NULL;
            break;
        case N2N_ENCRYPTION_AES:
            ip_conf.transop_id = N2N_TRANSFORM_ID_AES;
            break;
        case N2N_ENCRYPTION_CHACHA20:
            ip_conf.transop_id = N2N_TRANSFORM_ID_CHACHA20;
            break;
        case N2N_ENCRYPTION_SPECK:
            ip_conf.transop_id = N2N_TRANSFORM_ID_SPECK;
            break;
        case N2N_ENCRYPTION_TWOFISH:
        default:
            ip_conf.transop_id = N2N_TRANSFORM_ID_TWOFISH;
            break;
    }

    /* Set IP mode to request from supernode */
    ip_conf.tuntap_ip_mode = TUNTAP_IP_MODE_SN_ASSIGN;

    /* Set other options */
    ip_conf.allow_p2p = config->allow_p2p ? 1 : 0;
    ip_conf.header_encryption = config->header_encryption ? 1 : 0;
    ip_conf.local_port = config->local_port;
    ip_conf.register_interval = config->register_interval;
    ip_conf.register_ttl = config->register_ttl;

    /* Add supernode */
    rc = edge_conf_add_supernode(&ip_conf, config->supernode);
    if (rc != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Failed to add supernode");
        edge_term_conf(&ip_conf);
        g_state.ip_request_in_progress = false;
        return -5;
    }

    /* Add backup supernode if specified */
    if (strlen(config->supernode2) > 0) {
        edge_conf_add_supernode(&ip_conf, config->supernode2);
    }

    /* Verify configuration */
    rc = edge_verify_conf(&ip_conf);
    if (rc != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "Configuration verification failed");
        edge_term_conf(&ip_conf);
        g_state.ip_request_in_progress = false;
        return -6;
    }

    /* Initialize edge */
    ip_edge = edge_init(&ip_conf, &rc);
    if (!ip_edge) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "edge_init failed with rc=%d", rc);
        edge_term_conf(&ip_conf);
        g_state.ip_request_in_progress = false;
        return -7;
    }

    /* Connect to supernode */
    ip_edge->last_sup = 0;
    ip_edge->curr_sn = ip_edge->conf.supernodes;
    rc = supernode_connect(ip_edge);
    if (rc != 0) {
        __android_log_print(ANDROID_LOG_ERROR, "N2N-native", "supernode_connect failed: %d", rc);
        edge_term(ip_edge);
        edge_term_conf(&ip_conf);
        g_state.ip_request_in_progress = false;
        return -8;
    }

    /* Notify socket callback for protection */
    if (ip_edge->sock >= 0 && g_state.socket_callback) {
        __android_log_print(ANDROID_LOG_INFO, "N2N-native",
            "IP request: notifying socket %d for protection", ip_edge->sock);
        g_state.socket_callback(ip_edge->sock, g_state.socket_callback_data);
        /* Small delay to ensure VPN protection takes effect before sending traffic */
        usleep(10000);  /* 10ms */
    }

    __android_log_print(ANDROID_LOG_INFO, "N2N-native", "Sending REGISTER_SUPER to request IP");

    /* Bootstrap loop to get IP from supernode */
    while (attempt < max_attempts) {
        now = time(NULL);

        /* Send REGISTER_SUPER */
        ip_edge->sn_wait = 1;
        send_register_super(ip_edge);
        __android_log_print(ANDROID_LOG_DEBUG, "N2N-native", "Sent REGISTER_SUPER attempt %d", attempt + 1);

        /* Wait for response */
        time_t attempt_start = now;
        while (ip_edge->sn_wait && (time(NULL) - attempt_start) < 3) {
            FD_ZERO(&socket_mask);
            FD_SET(ip_edge->sock, &socket_mask);
            wait_time.tv_sec = 1;
            wait_time.tv_usec = 0;

            if (select(ip_edge->sock + 1, &socket_mask, NULL, NULL, &wait_time) > 0) {
                if (FD_ISSET(ip_edge->sock, &socket_mask)) {
                    fetch_and_eventually_process_data(ip_edge, ip_edge->sock,
                                                       pktbuf, &expected, &position,
                                                       time(NULL));
                }
            }
        }

        /* Check if IP was assigned */
        if (!ip_edge->sn_wait) {
            /* IP assigned! Get it from tuntap_priv_conf */
            const char *assigned_ip = ip_edge->tuntap_priv_conf.ip_addr;
            const char *assigned_netmask = ip_edge->tuntap_priv_conf.netmask;

            __android_log_print(ANDROID_LOG_INFO, "N2N-native",
                "IP assigned by supernode: %s/%s",
                assigned_ip[0] ? assigned_ip : "(empty)",
                assigned_netmask[0] ? assigned_netmask : "(empty)");

            if (is_valid_ipv4(assigned_ip)) {
                /* Store assigned IP/netmask */
                pthread_mutex_lock(&g_state.mutex);
                strncpy(g_state.assigned_ip, assigned_ip, N2N_ANDROID_IP_SIZE - 1);
                g_state.assigned_ip[N2N_ANDROID_IP_SIZE - 1] = '\0';
                strncpy(g_state.assigned_netmask, assigned_netmask, N2N_ANDROID_IP_SIZE - 1);
                g_state.assigned_netmask[N2N_ANDROID_IP_SIZE - 1] = '\0';
                pthread_mutex_unlock(&g_state.mutex);

                /* Call IP assigned callback */
                if (g_state.ip_assigned_callback) {
                    g_state.ip_assigned_callback(assigned_ip, assigned_netmask,
                                                  g_state.ip_assigned_callback_data);
                }

                /* Cleanup and return success */
                edge_term(ip_edge);
                edge_term_conf(&ip_conf);  /* edge_term_conf frees encrypt_key */
                g_state.ip_request_in_progress = false;
                return 0;
            }
        }

        attempt++;
        __android_log_print(ANDROID_LOG_WARN, "N2N-native",
            "IP request attempt %d failed, retrying...", attempt);
    }

    /* Failed to get IP */
    __android_log_print(ANDROID_LOG_ERROR, "N2N-native",
        "Failed to get IP from supernode after %d attempts", max_attempts);

    edge_term(ip_edge);
    edge_term_conf(&ip_conf);  /* edge_term_conf frees encrypt_key */
    g_state.ip_request_in_progress = false;
    return -9;
}

int n2n_android_stop(void) {
    if (!g_state.initialized) {
        return 0; /* Not initialized, nothing to stop */
    }

    pthread_mutex_lock(&g_state.mutex);
    if (!g_state.thread_running) {
        pthread_mutex_unlock(&g_state.mutex);
        return 0; /* Already stopped */
    }
    g_state.keep_running = false; /* Signal stop while holding mutex */
    pthread_mutex_unlock(&g_state.mutex);

    set_status(N2N_STATUS_DISCONNECTING);

    /* Wait for thread to finish */
    pthread_join(g_state.edge_thread, NULL);

    /* Cleanup */
    if (g_state.edge) {
        edge_term(g_state.edge);
        g_state.edge = NULL;
    }

    tuntap_close(&g_state.device);

    /* Clear IP-MAC table to prevent stale mappings on reconnect */
    tuntap_android_clear_ip_mac_table();

    /* Note: edge_term_conf frees encrypt_key internally, so don't free it here */
    g_state.conf.encrypt_key = NULL; /* Just clear our pointer */
    edge_term_conf(&g_state.conf);

    /* Reset stats */
    g_state.tx_packets = 0;
    g_state.rx_packets = 0;
    g_state.tx_bytes = 0;
    g_state.rx_bytes = 0;
    g_state.start_time = 0;

    set_status(N2N_STATUS_STOPPED);

    return 0;
}

n2n_android_status_t n2n_android_get_status(void) {
    n2n_android_status_t status;
    pthread_mutex_lock(&g_state.mutex);
    status = g_state.status;
    pthread_mutex_unlock(&g_state.mutex);
    return status;
}

int n2n_android_get_stats(n2n_android_stats_t *stats) {
    if (!stats) return -1;

    memset(stats, 0, sizeof(n2n_android_stats_t));

    pthread_mutex_lock(&g_state.mutex);

    if (g_state.edge) {
        stats->tx_p2p = g_state.edge->stats.tx_p2p;
        stats->rx_p2p = g_state.edge->stats.rx_p2p;
        stats->tx_supernode = g_state.edge->stats.tx_sup + g_state.edge->stats.tx_sup_broadcast;
        stats->rx_supernode = g_state.edge->stats.rx_sup + g_state.edge->stats.rx_sup_broadcast;
        stats->tx_packets = g_state.tx_packets;
        stats->rx_packets = g_state.rx_packets;
        stats->tx_bytes = g_state.tx_bytes;
        stats->rx_bytes = g_state.rx_bytes;

        /* Count connected peers */
        struct peer_info *peer;
        stats->connected_peers = 0;
        for (peer = g_state.edge->known_peers; peer != NULL; peer = peer->hh.next) {
            stats->connected_peers++;
        }
    }

    if (g_state.start_time > 0) {
        stats->uptime_seconds = time(NULL) - g_state.start_time;
    }

    pthread_mutex_unlock(&g_state.mutex);

    return 0;
}

const char* n2n_android_get_error(void) {
    return g_state.error_message;
}

bool n2n_android_is_running(void) {
    bool running;
    pthread_mutex_lock(&g_state.mutex);
    running = g_state.thread_running;
    pthread_mutex_unlock(&g_state.mutex);
    return running;
}

void n2n_android_set_status_callback(n2n_status_callback_t callback, void *user_data) {
    if (!g_state.initialized) return;
    pthread_mutex_lock(&g_state.mutex);
    g_state.status_callback = callback;
    g_state.status_callback_data = callback ? user_data : NULL;
    pthread_mutex_unlock(&g_state.mutex);
}

void n2n_android_set_error_callback(n2n_error_callback_t callback, void *user_data) {
    if (!g_state.initialized) return;
    pthread_mutex_lock(&g_state.mutex);
    g_state.error_callback = callback;
    g_state.error_callback_data = callback ? user_data : NULL;
    pthread_mutex_unlock(&g_state.mutex);
}

void n2n_android_set_log_callback(n2n_log_callback_t callback, void *user_data) {
    if (!g_state.initialized) return;
    pthread_mutex_lock(&g_state.mutex);
    g_state.log_callback = callback;
    g_state.log_callback_data = callback ? user_data : NULL;
    pthread_mutex_unlock(&g_state.mutex);
}

void n2n_android_set_socket_callback(n2n_socket_callback_t callback, void *user_data) {
    if (!g_state.initialized) return;
    pthread_mutex_lock(&g_state.mutex);
    g_state.socket_callback = callback;
    g_state.socket_callback_data = callback ? user_data : NULL;
    g_state.last_notified_socket = -1;
    pthread_mutex_unlock(&g_state.mutex);
}

void n2n_android_set_ip_assigned_callback(n2n_ip_assigned_callback_t callback, void *user_data) {
    if (!g_state.initialized) return;
    pthread_mutex_lock(&g_state.mutex);
    g_state.ip_assigned_callback = callback;
    g_state.ip_assigned_callback_data = callback ? user_data : NULL;
    pthread_mutex_unlock(&g_state.mutex);
}

int n2n_android_get_assigned_ip(char *ip_buf, size_t ip_buf_size,
                                 char *netmask_buf, size_t netmask_buf_size) {
    if (!g_state.initialized || !ip_buf || ip_buf_size == 0) {
        return -1;
    }

    pthread_mutex_lock(&g_state.mutex);
    if (g_state.assigned_ip[0] == '\0') {
        pthread_mutex_unlock(&g_state.mutex);
        return -1; /* No IP assigned yet */
    }

    strncpy(ip_buf, g_state.assigned_ip, ip_buf_size - 1);
    ip_buf[ip_buf_size - 1] = '\0';

    if (netmask_buf && netmask_buf_size > 0) {
        strncpy(netmask_buf, g_state.assigned_netmask, netmask_buf_size - 1);
        netmask_buf[netmask_buf_size - 1] = '\0';
    }
    pthread_mutex_unlock(&g_state.mutex);

    return 0;
}

void n2n_android_set_log_level(int level) {
    setTraceLevel(level);
}

const char* n2n_android_get_version(void) {
    return "3.0.0-android";
}

int n2n_android_get_socket(void) {
    int sock = -1;
    pthread_mutex_lock(&g_state.mutex);
    if (g_state.edge && g_state.thread_running) {
        sock = g_state.edge->sock;
    }
    pthread_mutex_unlock(&g_state.mutex);
    return sock;
}

void n2n_android_notify_socket_created(int socket_fd) {
    n2n_socket_callback_t socket_cb = NULL;
    void *socket_cb_data = NULL;
    int last_sock = -1;
    int has_callback = 0;

    __android_log_print(ANDROID_LOG_INFO, "N2N-native",
        "n2n_android_notify_socket_created called with fd=%d", socket_fd);

    if (socket_fd < 0) {
        __android_log_print(ANDROID_LOG_WARN, "N2N-native",
            "notify_socket_created: invalid fd %d, ignoring", socket_fd);
        return;
    }

    pthread_mutex_lock(&g_state.mutex);
    last_sock = g_state.last_notified_socket;
    has_callback = (g_state.socket_callback != NULL);
    __android_log_print(ANDROID_LOG_DEBUG, "N2N-native",
        "notify_socket_created: last=%d, new=%d, has_callback=%d",
        last_sock, socket_fd, has_callback);
    /* IMPORTANT: Always notify for protection, even if fd number is the same.
     * After socket close+reopen, OS may reuse the same fd number but it's a
     * NEW socket that needs protection. The callback is idempotent (Protect()
     * can be called multiple times safely). */
    if (g_state.socket_callback) {
        g_state.last_notified_socket = socket_fd;
        socket_cb = g_state.socket_callback;
        socket_cb_data = g_state.socket_callback_data;
    }
    pthread_mutex_unlock(&g_state.mutex);

    /* Call socket callback outside of mutex to avoid deadlock */
    if (socket_cb) {
        __android_log_print(ANDROID_LOG_INFO, "N2N-native",
            "Socket fd=%d (was %d), notifying callback for VPN protection",
            socket_fd, last_sock);
        socket_cb(socket_fd, socket_cb_data);
    } else {
        __android_log_print(ANDROID_LOG_WARN, "N2N-native",
            "notify_socket_created: NO callback registered for fd=%d! Socket will not be protected!", socket_fd);
    }
}

#endif /* __ANDROID__ */
