/*
 * oih_pal.h"网络接口"一节的 ESP-IDF 实现：接口地址枚举、硬件地址、按接口收发组播。
 * datagram 的链路本地发送和 mDNS 响应器都要用，固件始终编译本文件。
 */
#include "oih/oih_pal.h"

#include <string.h>

#include "sdkconfig.h"

#include "esp_mac.h"
#include "esp_netif.h"
#include "lwip/sockets.h"
#include "pal_esp.h"

/* 子网掩码（网络序的 4 字节）→ 前缀长度 */
static uint8_t mask_bits(const uint8_t *mask)
{
    uint8_t bits = 0;
    int i;
    for (i = 0; i < 4; i++) {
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
    esp_netif_t *nif = NULL;
    int n = 0;

    /* 接口只在启动阶段创建、此后不再销毁，因此可以不经 tcpip 线程直接遍历 */
    while (n < max && (nif = esp_netif_next_unsafe(nif)) != NULL) {
        esp_netif_ip_info_t info;
        int index;

        if (!esp_netif_is_netif_up(nif)) {
            continue;
        }
        index = esp_netif_get_netif_impl_index(nif);
        if (esp_netif_get_ip_info(nif, &info) == ESP_OK && info.ip.addr != 0) {
            oih_netif_addr_t *e = &out[n++];
            memset(e, 0, sizeof(*e));
            e->index = (uint32_t)(index > 0 ? index : 0);
            e->addr.family = OIH_AF_INET;
            memcpy(e->addr.ip, &info.ip.addr, 4); /* esp_ip4_addr_t 已是网络序 */
            e->prefix_len = mask_bits((const uint8_t *)&info.netmask.addr);
        }
#if CONFIG_LWIP_IPV6
        {
            esp_ip6_addr_t v6[CONFIG_LWIP_IPV6_NUM_ADDRESSES];
            int i, cnt = esp_netif_get_all_ip6(nif, v6);
            for (i = 0; i < cnt && n < max; i++) {
                oih_netif_addr_t *e = &out[n++];
                memset(e, 0, sizeof(*e));
                e->index = (uint32_t)(index > 0 ? index : 0);
                e->addr.family = OIH_AF_INET6;
                memcpy(e->addr.ip, v6[i].addr, 16);
                e->prefix_len = 64;
                if (e->addr.ip[0] == 0xFE && (e->addr.ip[1] & 0xC0) == 0x80) {
                    e->addr.scope_id = e->index; /* 链路本地地址 */
                }
            }
        }
#endif
    }
    return n;
}

int oih_pal_mac_address(uint8_t mac[6])
{
    static const uint8_t zero[6] = { 0, 0, 0, 0, 0, 0 };
    /* 出厂基准 MAC（也就是 Wi-Fi STA 的 MAC） */
    if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK || memcmp(mac, zero, 6) == 0) {
        return OIH_ERR;
    }
    return OIH_OK;
}

int oih_sock_udp_join_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    int fd = (int)oih_sock_native(s);
    uint8_t ttl = 255; /* mDNS 要求发出的组播报文 TTL 为 255 */

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    if (oih_esp_igmp_join(fd, group->ip, ifaddr->ip) != OIH_OK) {
        return OIH_ERR;
    }
    setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    return OIH_OK;
}

int oih_sock_udp_leave_group_on(oih_sock_t *s, const oih_addr_t *group, const oih_addr_t *ifaddr)
{
    int fd = (int)oih_sock_native(s);

    if (group->family != OIH_AF_INET || ifaddr->family != OIH_AF_INET) {
        return OIH_ERR;
    }
    return oih_esp_igmp_leave(fd, group->ip, ifaddr->ip);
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
