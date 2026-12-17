/*
 * 网络接口枚举与按接口收发组播（POSIX）：供 mDNS 响应器在每个接口上通告网关。
 * Linux / Android（API 24 起有 getifaddrs）/ macOS / *BSD。
 */
#if !defined(_GNU_SOURCE) && defined(__linux__)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "oih/oih_pal.h"

#include <string.h>

#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>

#if defined(__linux__)
#include <linux/if_packet.h>
#else
#include <net/if_dl.h>
#endif

/* 子网掩码 → 前缀长度 */
static uint8_t mask_bits(const uint8_t *mask, size_t len)
{
    uint8_t bits = 0;
    size_t i;
    for (i = 0; i < len; i++) {
        uint8_t b = mask[i];
        while (b & 0x80) {
            bits++;
            b = (uint8_t)(b << 1);
        }
        if (mask[i] != 0xFF) {
            break;
        }
    }
    return bits;
}

int oih_pal_netif_addrs(oih_netif_addr_t *out, int max)
{
    struct ifaddrs *list = NULL, *it;
    int n = 0;

    if (getifaddrs(&list) != 0) {
        return OIH_ERR;
    }
    for (it = list; it && n < max; it = it->ifa_next) {
        oih_netif_addr_t *e = &out[n];
        if (!it->ifa_addr || !(it->ifa_flags & IFF_UP) || !(it->ifa_flags & IFF_MULTICAST)) {
            continue;
        }
        memset(e, 0, sizeof(*e));
        if (it->ifa_addr->sa_family == AF_INET) {
            const struct sockaddr_in *in = (const struct sockaddr_in *)(const void *)it->ifa_addr;
            e->addr.family = OIH_AF_INET;
            memcpy(e->addr.ip, &in->sin_addr, 4);
        } else if (it->ifa_addr->sa_family == AF_INET6) {
            const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)(const void *)it->ifa_addr;
            e->addr.family = OIH_AF_INET6;
            memcpy(e->addr.ip, &in6->sin6_addr, 16);
            e->addr.scope_id = in6->sin6_scope_id;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
            /* KAME 系内核把链路本地地址的接口索引嵌在第 3、4 字节里，这里还原成标准形式 */
            if (e->addr.ip[0] == 0xFE && (e->addr.ip[1] & 0xC0) == 0x80 && (e->addr.ip[2] || e->addr.ip[3])) {
                if (e->addr.scope_id == 0) {
                    e->addr.scope_id = ((uint32_t)e->addr.ip[2] << 8) | e->addr.ip[3];
                }
                e->addr.ip[2] = 0;
                e->addr.ip[3] = 0;
            }
#endif
        } else {
            continue;
        }
        e->index = (uint32_t)if_nametoindex(it->ifa_name);
        e->loopback = (it->ifa_flags & IFF_LOOPBACK) != 0;
        if (it->ifa_netmask && it->ifa_netmask->sa_family == it->ifa_addr->sa_family) {
            e->prefix_len = e->addr.family == OIH_AF_INET
                                ? mask_bits((const uint8_t *)&((const struct sockaddr_in *)(const void *)
                                                                   it->ifa_netmask)->sin_addr, 4)
                                : mask_bits((const uint8_t *)&((const struct sockaddr_in6 *)(const void *)
                                                                   it->ifa_netmask)->sin6_addr, 16);
        }
        n++;
    }
    freeifaddrs(list);
    return n;
}

int oih_pal_mac_address(uint8_t mac[6])
{
    static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    struct ifaddrs *list = NULL, *it;
    int rc = OIH_ERR;

    if (getifaddrs(&list) != 0) {
        return OIH_ERR;
    }
    for (it = list; it && rc != OIH_OK; it = it->ifa_next) {
        const uint8_t *hw = NULL;
        if (!it->ifa_addr || (it->ifa_flags & IFF_LOOPBACK)) {
            continue;
        }
#if defined(__linux__)
        if (it->ifa_addr->sa_family == AF_PACKET) {
            const struct sockaddr_ll *ll = (const struct sockaddr_ll *)(const void *)it->ifa_addr;
            if (ll->sll_halen == 6) {
                hw = ll->sll_addr;
            }
        }
#else
        if (it->ifa_addr->sa_family == AF_LINK) {
            const struct sockaddr_dl *dl = (const struct sockaddr_dl *)(const void *)it->ifa_addr;
            if (dl->sdl_alen == 6) {
                hw = (const uint8_t *)LLADDR(dl);
            }
        }
#endif
        if (hw && memcmp(hw, zero, 6) != 0) {
            memcpy(mac, hw, 6);
            rc = OIH_OK;
        }
    }
    freeifaddrs(list);
    return rc;
}

int oih_sock_udp_join_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    int fd = (int)oih_sock_native(s);
    struct ip_mreq mreq;
    unsigned char ttl = 255; /* mDNS 要求发出的组播报文 TTL 为 255 */

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group->ip, 4);
    memcpy(&mreq.imr_interface, ifaddr->ip, 4);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        return OIH_ERR;
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    return OIH_OK;
}

int oih_sock_udp_leave_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    int fd = (int)oih_sock_native(s);
    struct ip_mreq mreq;

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group->ip, 4);
    memcpy(&mreq.imr_interface, ifaddr->ip, 4);
    return setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq)) == 0 ? OIH_OK : OIH_ERR;
}

int oih_sock_udp_set_multicast_if(oih_sock_t *s, const oih_addr_t *ifaddr)
{
    int fd = (int)oih_sock_native(s);
    struct in_addr a;

    if (ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memcpy(&a, ifaddr->ip, 4);
    return setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &a, sizeof(a)) == 0 ? OIH_OK : OIH_ERR;
}
