/*
 * net_interfaces.c - this computer's IPv4 networks: where the LAN search broadcasts, and which addresses a lobby can
 * be found at (docs/architecture/network.md, "Network changes while the game runs").
 *
 * The set is read from the system for every search, and once a second while a UDP socket is open, so a VPN switched on
 * or a cable pulled out is noticed, logged and answered: NET_LocalAddresses's serial changes, at which the LAN list
 * searches again and the host's lobby names its new addresses (issue #2902). The sockets need nothing: both bind
 * 0.0.0.0, which takes an address that appears later. Main thread only.
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#undef DrawText
#undef PlaySound
#else
#include <arpa/inet.h>
#if !defined(__EMSCRIPTEN__) && !defined(__ANDROID__) && !defined(__SWITCH__)
#include <sys/socket.h>
#include <netinet/in.h>
#include <ifaddrs.h>
#include <net/if.h>
#endif
#endif
#include "common.h"

#define NET_WATCH_MSEC 1000 // ms; how often the networks are read while a UDP socket is open, well under 1 ms each
#define NET_LINK_LOCAL 0xA9FEu // 169.254/16's first two bytes: an adapter that got no address from its network

static struct {
    netInterface_t list[NET_MAX_INTERFACES]; /* sorted by address, as last read */
    uint32_t count;
    uint32_t serial; /* 0 until the first read, then one more for each change */
    uint32_t msec;   /* until the next read */
    uint32_t (*hook)(netInterface_t *out, uint32_t max);
} net_watch;

void NET_SetInterfaceHook(uint32_t (*hook)(netInterface_t *out, uint32_t max)) {
    memset(&net_watch, 0, sizeof(net_watch));
    net_watch.hook = hook;
}

#if defined(_WIN32) || (!defined(__EMSCRIPTEN__) && !defined(__ANDROID__) && !defined(__SWITCH__))
static uint32_t NET_AddInterface(netInterface_t *out, uint32_t count, uint32_t max, netInterface_t const *add) {
    static bool warned;
    if (!add->addr || !add->broadcast) return count;
    if (count < max) {
        out[count] = *add;
        return count + 1;
    }
    if (!warned) fprintf(stderr, "NET_AddInterface: more than %u networks, ignoring the rest\n", (unsigned)max);
    warned = true;
    return count;
}
#endif

/* Every IPv4 network that is up and takes broadcasts, which is how the LAN list finds games. A point-to-point tunnel
 * has no broadcast, so no search crosses it and no lobby can be found at its address. */
static uint32_t NET_SystemInterfaces(netInterface_t *out, uint32_t max) {
    uint32_t count = 0;
#ifdef _WIN32
    /* One entry more than the engine keeps, so NET_AddInterface logs the overflow. The call fails outright when the
     * buffer is too small: with the former 16 entries a PC with more networks searched 255.255.255.255 only, which
     * Windows sends through a single adapter. */
    static INTERFACE_INFO list[NET_MAX_INTERFACES + 1];
    DWORD bytes = 0;
    SOCKET const sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET || WSAIoctl(sock, SIO_GET_INTERFACE_LIST, NULL, 0, list, sizeof(list), &bytes, NULL, NULL)) {
        static int last;
        int const error = WSAGetLastError();
        if (error != last) fprintf(stderr, "NET_SystemInterfaces: cannot read the networks: %d\n", error);
        last = error, bytes = 0;
    }
    if (sock != INVALID_SOCKET) closesocket(sock);
    FOR_LOOP(i, (uint32_t)(bytes / sizeof(list[0]))) {
        u_long const flags = list[i].iiFlags;
        if ((flags & (IFF_UP | IFF_BROADCAST)) != (IFF_UP | IFF_BROADCAST) || (flags & IFF_LOOPBACK)) continue;
        if (list[i].iiAddress.Address.sa_family != AF_INET) continue;
        uint32_t const ip = list[i].iiAddress.AddressIn.sin_addr.s_addr, mask = list[i].iiNetmask.AddressIn.sin_addr.s_addr;
        count = NET_AddInterface(out, count, max, &(netInterface_t){ .addr = ip, .broadcast = mask && mask != 0xFFFFFFFFu ?
            (ip & mask) | ~mask : list[i].iiBroadcastAddress.AddressIn.sin_addr.s_addr });
    }
#elif !defined(__EMSCRIPTEN__) && !defined(__ANDROID__) && !defined(__SWITCH__)
    /* IFF_RUNNING: the cable is in, or the bridge has a member. Docker's idle bridges hold an address without it. */
    unsigned const want = IFF_UP | IFF_BROADCAST | IFF_RUNNING;
    struct ifaddrs *ifas = NULL;
    if (getifaddrs(&ifas)) {
        static int last;
        if (errno != last) fprintf(stderr, "NET_SystemInterfaces: cannot read the networks: %d\n", errno);
        last = errno;
        return 0;
    }
    for (struct ifaddrs *ifa = ifas; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        if ((ifa->ifa_flags & want) != want || (ifa->ifa_flags & IFF_LOOPBACK)) continue;
        uint32_t const ip = ((struct sockaddr_in const *)ifa->ifa_addr)->sin_addr.s_addr;
        uint32_t bcast = 0;
        if (ifa->ifa_broadaddr && ifa->ifa_broadaddr->sa_family == AF_INET)
            bcast = ((struct sockaddr_in const *)ifa->ifa_broadaddr)->sin_addr.s_addr;
        else if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
            uint32_t const mask = ((struct sockaddr_in const *)ifa->ifa_netmask)->sin_addr.s_addr;
            if (mask && mask != 0xFFFFFFFFu) bcast = (ip & mask) | ~mask;
        }
        count = NET_AddInterface(out, count, max, &(netInterface_t){ .addr = ip, .broadcast = bcast });
    }
    freeifaddrs(ifas);
#else
    (void)out, (void)max;
#endif
    return count;
}

static uint32_t NET_ReadInterfaces(netInterface_t *out, uint32_t max) {
    return net_watch.hook ? net_watch.hook(out, max) : NET_SystemInterfaces(out, max);
}

uint32_t NET_AddBroadcastAddr(uint32_t *out, uint32_t count, uint32_t max, uint32_t addr_be) {
    if (!out || count >= max || !addr_be) return count;
    if ((ntohl(addr_be) >> 24) == 127u) return count;
    FOR_LOOP(i, count)
        if (out[i] == addr_be) return count;
    out[count++] = addr_be;
    return count;
}

/* The directed subnet broadcast of each network and, always, 255.255.255.255, so LAN discovery reaches peers even on
 * docked Steam Decks (Ethernet + Wi-Fi), VPNs, or multi-homed hosts. Read now, not from the watch: a search right
 * after a VPN comes up already covers it. */
uint32_t NET_BroadcastTargets(uint32_t *out, uint32_t max) {
    netInterface_t list[NET_MAX_INTERFACES];
    uint32_t const n = NET_ReadInterfaces(list, NET_MAX_INTERFACES);
    uint32_t count = 0;
    FOR_LOOP(i, n) count = NET_AddBroadcastAddr(out, count, max ? max - 1 : 0, list[i].broadcast);
    return NET_AddBroadcastAddr(out, count, max, htonl(INADDR_BROADCAST));
}

static int NET_CompareInterfaces(void const *a, void const *b) {
    netInterface_t const *x = a, *y = b;
    uint32_t const p = ntohl(x->addr), q = ntohl(y->addr), r = ntohl(x->broadcast), s = ntohl(y->broadcast);
    return p != q ? (p < q ? -1 : 1) : r != s ? (r < s ? -1 : 1) : 0;
}

static void NET_LogInterfaces(void) {
    fprintf(stderr, "NET: %s", net_watch.serial ? "the network changed, this computer is now at" : "this computer is at");
    FOR_LOOP(i, net_watch.count) {
        uint8_t const *ip = (uint8_t const *)&net_watch.list[i].addr;
        fprintf(stderr, " %u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    }
    fprintf(stderr, "%s\n", net_watch.count ? "" : " no network");
}

/* The system lists the networks in no fixed order, so they are compared sorted. */
static void NET_UpdateInterfaces(void) {
    netInterface_t list[NET_MAX_INTERFACES];
    uint32_t const count = NET_ReadInterfaces(list, NET_MAX_INTERFACES);

    net_watch.msec = NET_WATCH_MSEC;
    qsort(list, count, sizeof(list[0]), NET_CompareInterfaces);
    if (net_watch.serial && count == net_watch.count && !memcmp(list, net_watch.list, count * sizeof(list[0]))) return;
    memcpy(net_watch.list, list, count * sizeof(list[0]));
    net_watch.count = count;
    NET_LogInterfaces();
    net_watch.serial++;
}

/* Once per client frame (a dedicated server has no list or lobby screen to tell). Without a UDP socket (menus, single player) nothing is read; the networks then count as
 * unread, so the next lobby starts from what they are, not from a change that came while nobody was looking. */
void NET_WatchInterfaces(uint32_t msec) {
    if (!NET_IsConfigured(NS_CLIENT) && !NET_IsConfigured(NS_SERVER)) net_watch.msec = 0;
    else if (net_watch.msec > msec) net_watch.msec -= msec;
    else NET_UpdateInterfaces();
}

uint32_t NET_LocalAddresses(string_t out, uint32_t size) {
    bool routed = false;
    uint32_t used = 0;

#if defined(__EMSCRIPTEN__) || defined(__ANDROID__) || defined(__SWITCH__)
    if (!net_watch.hook) {
        if (out && size) out[0] = '\0';
        return 0;
    }
#endif
    if (!net_watch.serial || !net_watch.msec) NET_UpdateInterfaces();
    if (!out || !size) return net_watch.serial;
    out[0] = '\0';
    FOR_LOOP(i, net_watch.count) routed |= ntohl(net_watch.list[i].addr) >> 16 != NET_LINK_LOCAL;
    FOR_LOOP(i, net_watch.count) {
        uint8_t const *ip = (uint8_t const *)&net_watch.list[i].addr;
        char text[20];
        /* A 169.254 address only serves two PCs on one cable; beside a real one it is an unused adapter. */
        if (routed && ntohl(net_watch.list[i].addr) >> 16 == NET_LINK_LOCAL) continue;
        int const length = snprintf(text, sizeof(text), "%s%u.%u.%u.%u", used ? ", " : "", ip[0], ip[1], ip[2], ip[3]);
        if (used + (uint32_t)length >= size) break; /* whole addresses only; the log names them all */
        memcpy(out + used, text, (size_t)length + 1), used += (uint32_t)length;
    }
    return net_watch.serial;
}
