#ifndef MDNS_RESPONDER_H
#define MDNS_RESPONDER_H

#include <Arduino.h>
#include <IPAddress.h>

class UdpContext;
struct netif;

/**
 * 轻量 RFC 6762 (mDNS) + RFC 4795 (LLMNR) 应答器。
 *
 * 设计要点：
 *  1. mDNS（5353）与 LLMNR（5355）各仅使用一个 UdpContext 绑定 INADDR_ANY，
 *     并在所有处于 UP 状态的 netif（STA + SoftAP）上开启 NETIF_FLAG_IGMP 并加入组播组，
 *     彻底避免双 WiFiUDP 绑定 5353 导致的 ERR_USE 冲突以及 SoftAP 缺 IGMP 标志问题。
 *  2. 收到查询时通过 UdpContext::getInputNetif() 精确判断来源接口，返回对应接口的 IPv4
 *     （STA 查询回 STA IP，AP 查询回 SoftAP IP），即使路由器网段与 AP 同为 192.168.4.x 也不错乱。
 *  3. 严格遵守 RFC 6762：
 *     - 标准 mDNS 组播响应：ID=0、QDCOUNT=0、CLASS=IN+cache-flush(0x8001)、IP TTL=255，
 *       并在 Additional（或仅查 AAAA 时的 Answer）携带 NSEC 否定记录（仅置 A 位），
 *       避免 macOS/iOS/Windows/Linux 等待 AAAA 超时；
 *     - Legacy 单播查询（源端口 != 5353）：回显 queryId 与单条 Question，CLASS=0x0001（无 cache-flush），TTL=10s；
 *     - 完整支持 DNS 名称压缩指针与多问题报文解析。
 *  4. 严格遵守 RFC 4795（LLMNR）：响应 flags=0x8000（绝不置 Conflict 位 0x04）、CLASS=0x0001、TTL=30s。
 *  5. 完全在主循环（CONT 上下文）轮询处理，不注册 lwIP onRx 回调，避免 SYS 上下文阻塞引发硬件看门狗。
 */
class MDNSResponder {
public:
    static void start();
    static void handle();
    static void rebind();
    static bool running();
    static void stop();

private:
    static UdpContext* mdns_ctx_;
    static UdpContext* llmnr_ctx_;
    static IPAddress sta_ip_;
    static IPAddress ap_ip_;
    static bool ap_was_on_;
    static char hostname_[13];   // 最长 10 字符（EEPROM_HOSTNAME_MAX_LEN）+ NUL
    static bool started_;
    static unsigned long last_check_ms_;
    static uint8_t announce_left_;
    static unsigned long next_announce_ms_;
    static unsigned long last_mcast_reply_ms_;

    static void releaseSockets();
    static void joinGroupAllNetifs(const IPAddress& group);
    static void leaveGroupAllNetifs(const IPAddress& group);
    static void processSocket(UdpContext* ctx, bool isMdns);
    static void handleQuery(UdpContext* ctx, const uint8_t* buf, int len,
                            netif* inNetif, const IPAddress& ifIp,
                            const IPAddress& remoteIp, uint16_t remotePort,
                            bool isMdns);

    // 解码偏移 off 处的 DNS 名字（完整支持压缩指针），返回是否匹配目标名，
    // 并将 *nextOff 推进到该名字之后的 QTYPE 位置。解码失败返回 -1，不匹配返回 0，匹配返回 1。
    static int matchDnsName(const uint8_t* buf, int len, int off, int* nextOff, bool withLocal);
    static int encodeWireName(uint8_t* out, int maxLen, bool withLocal);

    // 构造并发送标准 RFC 6762 mDNS 响应（组播或 QU 单播）
    static void sendMdnsStandard(UdpContext* ctx, netif* outNetif, const IPAddress& ifIp,
                                 const IPAddress& destIp, uint16_t destPort,
                                 bool isMulticast, bool includeAInAnswer);
    // 构造并发送 RFC 6762 Section 6.7 Legacy 单播响应，或 RFC 4795 LLMNR 单播响应
    static void sendUnicastLegacyOrLlmnr(UdpContext* ctx, const IPAddress& ifIp,
                                         const IPAddress& remoteIp, uint16_t remotePort,
                                         bool isMdns, uint16_t queryId,
                                         uint16_t qType, uint16_t qClass, bool hasAnswer);
    // 发送主动通告（所有活跃接口）
    static void sendAnnouncements();
};

#endif
