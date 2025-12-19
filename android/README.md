# n2n Android Library

This is the Android-specific implementation of n2n, designed for integration with Android VpnService via .NET MAUI or other JNI-based frameworks.

## Quick Start

```c
// 1. Initialize
n2n_android_init();

// 2. Configure
n2n_android_config_t config;
n2n_android_config_defaults(&config);
strcpy(config.community, "mynetwork");
strcpy(config.secret_key, "mysecretkey");
strcpy(config.supernode, "supernode.example.com:7777");
strcpy(config.ip_address, "10.0.0.5");  // Or use auto IP mode

// 3. Set socket callback (REQUIRED for Android)
n2n_android_set_socket_callback(my_socket_callback, NULL);

// 4. Start with TUN fd from VpnService
n2n_android_start(&config, tun_fd);

// 5. When done
n2n_android_stop();
n2n_android_cleanup();
```

## Overview

The Android version of n2n operates differently from the standard Linux/Windows implementations due to Android's VPN architecture constraints:

- **Standard n2n**: Creates and manages its own TAP/TUN device (Layer 2)
- **Android n2n**: Receives a TUN file descriptor from Android's VpnService (Layer 3 only)

This fundamental difference requires special handling for ARP, MAC address resolution, and packet framing.

## Architecture

```mermaid
flowchart TB
    subgraph APP["Android Application (.NET MAUI / Java)"]
        subgraph VPN["VpnService"]
            TUN["TUN Device<br/>(Layer 3)"]
            PROT["Socket<br/>Protection"]
            CB["Callbacks<br/>(Status, Socket, Error)"]
        end
    end

    subgraph NATIVE["Native Library (libn2n_android.so)"]
        subgraph TUNTAP["tuntap_android.c"]
            L2L3["L2/L3 Bridge"]
            IPMAC["IP-MAC Table"]
            ARPH["ARP Handling"]
        end

        subgraph N2NAPI["n2n_android.c"]
            INIT["Init/Start/Stop"]
            CALLBACKS["Callbacks"]
            SOCKNOTIFY["Socket Notify"]
        end

        subgraph EDGE["edge_utils.c"]
            ROUTING["Packet Routing"]
            PEERMGMT["Peer Management"]
            ARPRESP["ARP Response"]
        end

        UDP["UDP Socket<br/>(to supernode)"]
    end

    TUN <--> L2L3
    PROT <--> SOCKNOTIFY
    CB <--> CALLBACKS

    L2L3 <--> ROUTING
    IPMAC <--> ROUTING
    ARPH <--> ARPRESP

    N2NAPI <--> EDGE
    EDGE <--> UDP
```

### Data Flow

```mermaid
sequenceDiagram
    participant App as Android App
    participant VPN as VpnService
    participant Native as libn2n_android
    participant SN as Supernode
    participant Peer as Remote Peer

    App->>VPN: Start VPN
    VPN->>VPN: Create TUN interface
    VPN->>Native: n2n_android_start(config, tun_fd)
    Native->>Native: Create UDP socket
    Native-->>VPN: Socket callback (fd)
    VPN->>VPN: Protect(fd)
    Native->>SN: REGISTER_SUPER
    SN-->>Native: REGISTER_SUPER_ACK
    Native->>SN: Gratuitous ARP (broadcast)

    loop Packet Exchange
        Peer->>SN: Encrypted packet
        SN->>Native: Encrypted packet
        Native->>Native: Decrypt + Strip ETH header
        Native->>VPN: Write IP packet to TUN
        VPN->>App: Deliver to app

        App->>VPN: Send IP packet
        VPN->>Native: Read from TUN
        Native->>Native: Add ETH header + Encrypt
        Native->>SN: Encrypted packet
        SN->>Peer: Encrypted packet
    end
```

### ARP Handling Flow

```mermaid
sequenceDiagram
    participant Peer as Remote Peer
    participant SN as Supernode
    participant Native as libn2n_android
    participant TUN as TUN Device

    Note over Peer: Peer's ARP cache expires
    Peer->>SN: ARP Request (Who has 10.0.0.123?)
    SN->>Native: ARP Request (broadcast)
    Native->>Native: Check: Is target IP ours?

    alt Target IP matches our IP
        Native->>Native: Build ARP Reply
        Native->>SN: ARP Reply (10.0.0.123 is at MAC)
        SN->>Peer: ARP Reply
        Note over Peer: Peer updates ARP cache
    else Target IP not ours
        Native->>Native: Drop packet (not for us)
    end

    Note over Native: Every ~20 seconds
    Native->>SN: Gratuitous ARP (broadcast)
    SN->>Peer: Gratuitous ARP
    Note over Peer: Peer refreshes ARP cache
```

## Key Differences from Standard n2n

### 1. TUN Device Management

| Aspect | Standard n2n | Android n2n |
|--------|--------------|-------------|
| Device creation | Creates TAP/TUN device | Receives FD from VpnService |
| Layer | Layer 2 (Ethernet frames) | Layer 3 (IP packets only) |
| ARP handling | OS handles ARP | Must handle ARP in native code |
| IP configuration | Via ioctl | Via VpnService.Builder |

### 2. Socket Protection

Android requires sockets to be "protected" from the VPN to avoid routing loops. The native library notifies the application whenever a socket is created so it can call `VpnService.Protect()`.

### 3. ARP Protocol Handling

Since Android TUN is Layer 3 only, it cannot handle ARP packets. The native library:
- Maintains an IP-to-MAC address mapping table
- Responds to ARP requests from peers
- Sends periodic gratuitous ARPs to keep mappings fresh

## Files

### Core Android Files

| File | Description |
|------|-------------|
| `n2n_android.c` | Main Android API - init, start, stop, callbacks |
| `n2n_android.h` | Public header for integration |
| `tuntap_android.c` | TUN device handling with L2/L3 bridging |
| `CMakeLists.txt` | Build configuration |
| `build.sh` | Build script for all architectures |

### Modified Core Files

| File | Changes |
|------|---------|
| `edge_utils.c` | ARP request handling, periodic gratuitous ARPs, Android-specific select() handling |

## Building

### Prerequisites

- Android NDK (tested with NDK 27)
- CMake 3.10+
- Linux build environment

### Build Commands

```bash
cd android
./build.sh
```

This builds for all Android architectures:
- `arm64-v8a` (64-bit ARM)
- `armeabi-v7a` (32-bit ARM)
- `x86` (Intel 32-bit, for emulators)
- `x86_64` (Intel 64-bit, for emulators)

Output is placed in `android/output/lib/<arch>/libn2n_android.so`

## API Reference

### Initialization

```c
int n2n_android_init(void);
```
Initialize the n2n library. Call once at application startup.

### Configuration

```c
typedef struct n2n_android_config {
    char community[N2N_COMMUNITY_SIZE];  // Community name
    char secret_key[N2N_AUTH_PW_SIZE];   // Encryption key
    char supernode[N2N_EDGE_SN_HOST_SIZE]; // Supernode address (host:port)
    char ip_address[N2N_NETMASK_STR_SIZE]; // Local IP address (empty for auto mode)
    char netmask[N2N_NETMASK_STR_SIZE];    // Network mask
    char mac_address[N2N_MACNAMSIZ];       // MAC address (optional)
    int mtu;                               // MTU (default: 1400)
    n2n_android_encryption_t encryption;   // Encryption algorithm
    n2n_android_ip_mode_t ip_mode;         // IP mode: N2N_IP_MODE_STATIC or N2N_IP_MODE_AUTO
    int allow_p2p;                         // Enable P2P connections
    int allow_routing;                     // Enable packet routing
    int register_interval;                 // Supernode re-registration interval
    int local_port;                        // Local UDP port (0=auto)
} n2n_android_config_t;

// IP assignment modes
typedef enum {
    N2N_IP_MODE_STATIC = 0,  // User-defined IP address
    N2N_IP_MODE_AUTO   = 1   // Automatic IP from supernode
} n2n_android_ip_mode_t;

// Encryption algorithms
typedef enum {
    N2N_ENCRYPTION_NONE      = 0,  // No encryption (not recommended)
    N2N_ENCRYPTION_TWOFISH   = 1,  // Twofish (default)
    N2N_ENCRYPTION_AES       = 2,  // AES-CBC
    N2N_ENCRYPTION_CHACHA20  = 3,  // ChaCha20
    N2N_ENCRYPTION_SPECK     = 4   // Speck (lightweight)
} n2n_android_encryption_t;
```

### Starting the Edge

```c
int n2n_android_start(const n2n_android_config_t *config, int tun_fd);
```
Start the n2n edge with the given configuration and TUN file descriptor.

### Stopping the Edge

```c
int n2n_android_stop(void);
```
Stop the running edge.

### Cleanup

```c
void n2n_android_cleanup(void);
```
Clean up resources. Call at application shutdown.

### Status

```c
n2n_android_status_t n2n_android_get_status(void);
int n2n_android_is_running(void);
int n2n_android_get_socket(void);
```

### Callbacks

```c
// Status changes (connecting, connected, disconnected, error)
typedef void (*n2n_android_status_callback)(n2n_android_status_t status, void *user_data);
void n2n_android_set_status_callback(n2n_android_status_callback cb, void *user_data);

// Error notifications
typedef void (*n2n_android_error_callback)(int error_code, const char *message, void *user_data);
void n2n_android_set_error_callback(n2n_android_error_callback cb, void *user_data);

// Log messages
typedef void (*n2n_android_log_callback)(int level, const char *message, void *user_data);
void n2n_android_set_log_callback(n2n_android_log_callback cb, void *user_data);

// Socket creation (IMPORTANT: must call VpnService.Protect() on this socket!)
typedef void (*n2n_android_socket_callback)(int socket_fd, void *user_data);
void n2n_android_set_socket_callback(n2n_android_socket_callback cb, void *user_data);

// IP address assigned by supernode (for auto IP mode)
typedef void (*n2n_ip_assigned_callback_t)(const char *ip_address, const char *netmask, void *user_data);
void n2n_android_set_ip_assigned_callback(n2n_ip_assigned_callback_t cb, void *user_data);
```

### Auto IP Address Assignment

The Android version supports automatic IP address assignment from the supernode, similar to native n2n.

```c
// Request IP from supernode (call before n2n_android_start)
int n2n_android_request_ip(const n2n_android_config_t *config);

// Get the assigned IP after request completes
int n2n_android_get_assigned_ip(char *ip_buf, size_t ip_buf_size,
                                 char *netmask_buf, size_t netmask_buf_size);
```

**Flow for Auto IP Mode:**

```mermaid
sequenceDiagram
    participant App as Android App
    participant Native as libn2n_android
    participant SN as Supernode

    App->>Native: Set socket callback
    App->>Native: Set IP assigned callback
    App->>Native: n2n_android_request_ip(config)
    Native->>SN: REGISTER_SUPER (no IP)
    SN-->>Native: REGISTER_SUPER_ACK (with IP)
    Native-->>App: IP assigned callback(ip, netmask)
    Note over App: Create VPN with assigned IP
    App->>Native: n2n_android_start(config_with_ip, tun_fd)
    Note over Native: Normal VPN operation
```

## Integration Example (.NET MAUI)

### P/Invoke Declarations

```csharp
[DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
public static extern int n2n_android_init();

[DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
public static extern int n2n_android_start(ref N2nConfig config, int tunFd);

[DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
public static extern int n2n_android_stop();

[DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
public static extern void n2n_android_set_socket_callback(SocketCallback callback, IntPtr userData);
```

### VpnService Implementation

```csharp
public class N2nVpnService : VpnService
{
    public void StartVpn(N2nConfiguration config)
    {
        // 1. Build VPN interface
        var builder = new Builder(this)
            .SetSession("N2N VPN")
            .SetMtu(config.Mtu)
            .AddAddress(config.IpAddress, 24)
            .AddRoute("10.0.0.0", 24)
            .SetBlocking(true);

        var vpnInterface = builder.Establish();
        int tunFd = vpnInterface.DetachFd();

        // 2. Set up socket callback for protection
        N2nNative.n2n_android_set_socket_callback((fd, _) => {
            Protect(fd);  // CRITICAL: Prevents routing loops
        }, IntPtr.Zero);

        // 3. Start n2n
        var nativeConfig = config.ToNative();
        N2nNative.n2n_android_start(ref nativeConfig, tunFd);
    }
}
```

### Auto IP Mode Example

```csharp
public class N2nVpnService : VpnService
{
    private string _assignedIp;
    private string _assignedNetmask;
    private TaskCompletionSource<bool> _ipAssignedTcs;

    // Callback delegate for IP assignment
    [UnmanagedFunctionPointer(CallingConvention.Cdecl)]
    public delegate void IpAssignedCallback(string ip, string netmask, IntPtr userData);

    [DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
    public static extern int n2n_android_request_ip(ref N2nConfig config);

    [DllImport("n2n_android", CallingConvention = CallingConvention.Cdecl)]
    public static extern void n2n_android_set_ip_assigned_callback(IpAssignedCallback callback, IntPtr userData);

    public async Task StartVpnWithAutoIp(N2nConfiguration config)
    {
        // 1. Set up callbacks
        N2nNative.n2n_android_set_socket_callback((fd, _) => {
            Protect(fd);  // Protect socket during IP request
        }, IntPtr.Zero);

        _ipAssignedTcs = new TaskCompletionSource<bool>();
        N2nNative.n2n_android_set_ip_assigned_callback((ip, netmask, _) => {
            _assignedIp = ip;
            _assignedNetmask = netmask;
            _ipAssignedTcs.TrySetResult(true);
        }, IntPtr.Zero);

        // 2. Request IP from supernode (ip_address can be empty)
        var requestConfig = config.ToNative();
        requestConfig.ip_mode = N2N_IP_MODE_AUTO;
        int rc = N2nNative.n2n_android_request_ip(ref requestConfig);
        if (rc != 0) throw new Exception($"Failed to request IP: {rc}");

        // 3. Wait for IP assignment
        await _ipAssignedTcs.Task;

        // 4. Create VPN with assigned IP
        int prefixLength = NetmaskToPrefixLength(_assignedNetmask);
        var builder = new Builder(this)
            .SetSession("N2N VPN")
            .SetMtu(config.Mtu)
            .AddAddress(_assignedIp, prefixLength)
            .AddRoute("10.0.0.0", 8)  // Adjust based on your network
            .SetBlocking(true);

        var vpnInterface = builder.Establish();
        int tunFd = vpnInterface.DetachFd();

        // 5. Start n2n with the assigned IP
        var startConfig = config.ToNative();
        startConfig.ip_address = _assignedIp;
        startConfig.netmask = _assignedNetmask;
        startConfig.ip_mode = N2N_IP_MODE_STATIC;  // Now we have the IP
        N2nNative.n2n_android_start(ref startConfig, tunFd);
    }

    private int NetmaskToPrefixLength(string netmask)
    {
        var parts = netmask.Split('.');
        int prefix = 0;
        foreach (var part in parts)
        {
            byte b = byte.Parse(part);
            while (b != 0) { prefix += b & 1; b >>= 1; }
        }
        return prefix;
    }
}
```

## Technical Details

### Layer 2/Layer 3 Bridging

n2n operates at Layer 2 (Ethernet), but Android's TUN is Layer 3 (IP only). The bridging works as follows:

**Outgoing packets (TUN → n2n):**
1. Read raw IP packet from TUN
2. Look up destination MAC from IP-MAC table
3. Prepend fake Ethernet header
4. Send through n2n as Ethernet frame

**Incoming packets (n2n → TUN):**
1. Receive Ethernet frame from n2n
2. Learn source IP-MAC mapping
3. Strip Ethernet header
4. Write IP packet to TUN

### ARP Handling

Since the TUN device cannot handle ARP:

1. **ARP Requests**: When a peer sends an ARP request for our IP, we intercept it in `handle_PACKET()` and generate an ARP reply.

2. **Gratuitous ARPs**: We periodically broadcast gratuitous ARPs (every ~20 seconds during re-registration) to keep our MAC-IP mapping fresh in peers' caches.

3. **IP-MAC Table**: We maintain a learned IP-MAC mapping table from incoming packets.

### Non-blocking TUN Handling

Android's VPN framework has quirks with `select()` not properly detecting data on TUN file descriptors. The solution:

1. Set TUN FD to non-blocking mode via `fcntl()`
2. Always try to read from TUN when any FD is ready (not just when select() indicates TUN is ready)
3. Handle `EAGAIN` gracefully for empty reads

## Troubleshooting

### VPN stops working after ~10 seconds

This was caused by ARP cache expiration. Fixed by:
- Responding to ARP requests
- Sending periodic gratuitous ARPs

### Socket not protected error / Routing loop

Ensure you call `VpnService.Protect()` on the socket FD provided by the socket callback.

### TUN read/write errors

Check that:
- The TUN FD is valid (from `VpnService.Builder.Establish().DetachFd()`)
- VPN permissions are granted
- No other VPN is active

### Connection drops when switching networks

The socket callback may be called multiple times if the socket is recreated. Always protect new sockets.

### Auto IP not working

Check that:
- The supernode supports auto IP assignment (configured with IP pool)
- Socket callback is registered before calling `n2n_android_request_ip()`
- The socket is being protected (check logs for socket protection messages)
- Firewall allows UDP traffic to the supernode

### Auto IP timeout

The `n2n_android_request_ip()` function has a 15-second timeout (5 attempts × 3 seconds each). If it times out:
- Verify supernode is reachable
- Check that the supernode has available IPs in its pool
- Ensure no network issues between device and supernode

## Changelog

### v1.1.0 - Auto IP Support (2024)

- Added automatic IP address assignment from supernode
- New `n2n_android_request_ip()` function for requesting IP before VPN creation
- New `n2n_android_get_assigned_ip()` function to retrieve assigned IP
- New IP assigned callback for async notification
- Added `ip_mode` configuration option (STATIC or AUTO)
- Updated documentation with auto IP flow and examples

### v1.0.0 - Initial Android Adaptation (2024)

- Initial Android port with VpnService integration
- Layer 2/Layer 3 bridging for TUN devices
- IP-MAC address resolution table
- Socket notification callbacks for VPN protection
- ARP request/reply handling
- Periodic gratuitous ARP broadcasts
- Non-blocking TUN with select() workaround
- Status, error, and log callbacks
- Support for all Android architectures (arm64-v8a, armeabi-v7a, x86, x86_64)

## License

This code is licensed under GPLv3, same as the original n2n project.

## References

- [n2n Project](https://github.com/ntop/n2n)
- [Android VpnService](https://developer.android.com/reference/android/net/VpnService)
- [TUN/TAP Devices](https://www.kernel.org/doc/html/latest/networking/tuntap.html)
