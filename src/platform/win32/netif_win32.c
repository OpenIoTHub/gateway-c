/*
 * 网络接口枚举与按接口收发组播（Windows）：供 mDNS 响应器在每个接口上通告网关。
 * 已做 MinGW 交叉编译验证，未在 Windows 上运行验证。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <iphlpapi.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_pal.h"

static IP_ADAPTER_ADDRESSES *get_adapters(void)
{
    ULONG size = 16 * 1024;
    IP_ADAPTER_ADDRESSES *list = NULL;
    int tries;

    for (tries = 0; tries < 4; tries++) {
        ULONG rc;
        free(list);
        list = (IP_ADAPTER_ADDRESSES *)malloc(size);
        if (!list) {
            return NULL;
        }
        rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                                  NULL, list, &size);
        if (rc == ERROR_SUCCESS) {
            return list;
        }
        if (rc != ERROR_BUFFER_OVERFLOW) {
            break;
        }
    }
    free(list);
    return NULL;
}

int oih_pal_netif_addrs(oih_netif_addr_t *out, int max)
{
    IP_ADAPTER_ADDRESSES *list = get_adapters(), *ad;
    int n = 0;

    if (!list) {
        return OIH_ERR;
    }
    for (ad = list; ad && n < max; ad = ad->Next) {
        IP_ADAPTER_UNICAST_ADDRESS *ua;
        if (ad->OperStatus != IfOperStatusUp || (ad->Flags & IP_ADAPTER_NO_MULTICAST)) {
            continue;
        }
        for (ua = ad->FirstUnicastAddress; ua && n < max; ua = ua->Next) {
            const struct sockaddr *sa = ua->Address.lpSockaddr;
            oih_netif_addr_t *e = &out[n];
            if (!sa) {
                continue;
            }
            memset(e, 0, sizeof(*e));
            if (sa->sa_family == AF_INET) {
                const struct sockaddr_in *in = (const struct sockaddr_in *)(const void *)sa;
                e->addr.family = OIH_AF_INET;
                memcpy(e->addr.ip, &in->sin_addr, 4);
                e->index = (uint32_t)ad->IfIndex;
            } else if (sa->sa_family == AF_INET6) {
                const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)(const void *)sa;
                e->addr.family = OIH_AF_INET6;
                memcpy(e->addr.ip, &in6->sin6_addr, 16);
                e->addr.scope_id = in6->sin6_scope_id;
                e->index = (uint32_t)ad->Ipv6IfIndex;
            } else {
                continue;
            }
            e->loopback = ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK;
            e->prefix_len = (uint8_t)ua->OnLinkPrefixLength;
            n++;
        }
    }
    free(list);
    return n;
}

int oih_pal_mac_address(uint8_t mac[6])
{
    static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    IP_ADAPTER_ADDRESSES *list = get_adapters(), *ad;
    int rc = OIH_ERR;

    if (!list) {
        return OIH_ERR;
    }
    for (ad = list; ad && rc != OIH_OK; ad = ad->Next) {
        if (ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK || ad->PhysicalAddressLength != 6 ||
            memcmp(ad->PhysicalAddress, zero, 6) == 0) {
            continue;
        }
        memcpy(mac, ad->PhysicalAddress, 6);
        rc = OIH_OK;
    }
    free(list);
    return rc;
}

int oih_sock_udp_join_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    SOCKET fd = (SOCKET)oih_sock_native(s);
    struct ip_mreq mreq;
    DWORD ttl = 255; /* mDNS 要求发出的组播报文 TTL 为 255 */

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group->ip, 4);
    memcpy(&mreq.imr_interface, ifaddr->ip, 4);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&mreq, sizeof(mreq)) != 0) {
        return OIH_ERR;
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof(ttl));
    return OIH_OK;
}

int oih_sock_udp_leave_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    SOCKET fd = (SOCKET)oih_sock_native(s);
    struct ip_mreq mreq;

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group->ip, 4);
    memcpy(&mreq.imr_interface, ifaddr->ip, 4);
    return setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, (const char *)&mreq, sizeof(mreq)) == 0 ? OIH_OK : OIH_ERR;
}

int oih_sock_udp_set_multicast_if(oih_sock_t *s, const oih_addr_t *ifaddr)
{
    SOCKET fd = (SOCKET)oih_sock_native(s);
    struct in_addr a;

    if (ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    memcpy(&a, ifaddr->ip, 4);
    return setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (const char *)&a, sizeof(a)) == 0 ? OIH_OK : OIH_ERR;
}
