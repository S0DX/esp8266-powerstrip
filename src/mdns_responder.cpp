#include "mdns_responder.h"
#include "wifi_mgr.h"
#include "config.h"
#include "log_buffer.h"

#include <ESP8266WiFi.h>
#include <lwip/opt.h>
#include <lwip/udp.h>
#include <lwip/igmp.h>
#include <lwip/netif.h>
#include <lwip/inet.h>
#include <include/UdpContext.h>
#include <ctype.h>

extern "C" IRAM_ATTR void esp_schedule();

static const IPAddress MDNS_ADDR(224, 0, 0, 251);
static const uint16_t MDNS_PORT = 5353;
static const IPAddress LLMNR_ADDR(224, 0, 0, 252);
static const uint16_t LLMNR_PORT = 5355;

UdpContext* MDNSResponder::mdns_ctx_ = nullptr;
UdpContext* MDNSResponder::llmnr_ctx_ = nullptr;
IPAddress MDNSResponder::sta_ip_(0U);
IPAddress MDNSResponder::ap_ip_(0U);
bool MDNSResponder::ap_was_on_ = false;
char MDNSResponder::hostname_[13] = "power";
bool MDNSResponder::started_ = false;
unsigned long MDNSResponder::last_check_ms_ = 0;
uint8_t MDNSResponder::announce_left_ = 0;
unsigned long MDNSResponder::next_announce_ms_ = 0;
unsigned long MDNSResponder::last_mcast_reply_ms_ = 0;

void MDNSResponder::joinGroupAllNetifs(const IPAddress& group) {
    ip_addr_t grp = IPADDR4_INIT((uint32_t)group);
    for (netif* pNetIf = netif_list; pNetIf; pNetIf = pNetIf->next) {
        if (netif_is_up(pNetIf) && IPAddress(pNetIf->ip_addr).isSet()) {
            // SoftAP 接口默认未开启 NETIF_FLAG_IGMP，必须补齐并启动 IGMP 才能收到 224.0.0.251/252 组播
            if (!(pNetIf->flags & NETIF_FLAG_IGMP)) {
                pNetIf->flags |= NETIF_FLAG_IGMP;
                igmp_start(pNetIf);
            }
            igmp_joingroup_netif(pNetIf, ip_2_ip4(&grp));
        }
    }
}

void MDNSResponder::leaveGroupAllNetifs(const IPAddress& group) {
    ip_addr_t grp = IPADDR4_INIT((uint32_t)group);
    for (netif* pNetIf = netif_list; pNetIf; pNetIf = pNetIf->next) {
        if (netif_is_up(pNetIf) && (pNetIf->flags & NETIF_FLAG_IGMP)) {
            igmp_leavegroup_netif(pNetIf, ip_2_ip4(&grp));
        }
    }
}

void MDNSResponder::releaseSockets() {
    if (mdns_ctx_) {
        mdns_ctx_->disconnect();
        mdns_ctx_->unref();
        mdns_ctx_ = nullptr;
        leaveGroupAllNetifs(MDNS_ADDR);
    }
    if (llmnr_ctx_) {
        llmnr_ctx_->disconnect();
        llmnr_ctx_->unref();
        llmnr_ctx_ = nullptr;
        leaveGroupAllNetifs(LLMNR_ADDR);
    }
}

void MDNSResponder::start() {
    String h = WiFiManager::getHostname();
    if (h.length() == 0) h = "power";
    strncpy(hostname_, h.c_str(), sizeof(hostname_) - 1);
    hostname_[sizeof(hostname_) - 1] = '\0';
    started_ = true;
    rebind();
    DBG_SERIAL_PRINTF("[mDNS] responder started for %s.local / %s (LLMNR) (mdns=%s llmnr=%s sta=%s ap=%s)\n",
        hostname_, hostname_,
        mdns_ctx_ ? "on" : "off",
        llmnr_ctx_ ? "on" : "off",
        sta_ip_.isSet() ? sta_ip_.toString().c_str() : "none",
        (ap_was_on_ && ap_ip_.isSet()) ? ap_ip_.toString().c_str() : "off");
}

void MDNSResponder::stop() {
    releaseSockets();
    started_ = false;
    announce_left_ = 0;
    sta_ip_ = IPAddress(0U);
    ap_ip_ = IPAddress(0U);
    ap_was_on_ = false;
    DBG_SERIAL_PRINTF("[mDNS] responder stopped\n");
}

bool MDNSResponder::running() {
    return started_ && (mdns_ctx_ != nullptr);
}

void MDNSResponder::rebind() {
    if (!started_) return;

    // 同步最新域名（修改域名后直接 rebind 也能生效）
    String h = WiFiManager::getHostname();
    if (h.length() > 0) {
        strncpy(hostname_, h.c_str(), sizeof(hostname_) - 1);
        hostname_[sizeof(hostname_) - 1] = '\0';
    }

    releaseSockets();

    sta_ip_ = WiFi.localIP();
    ap_was_on_ = (WiFi.getMode() & WIFI_AP) != 0;
    ap_ip_ = ap_was_on_ ? WiFi.softAPIP() : IPAddress(0U);
    last_check_ms_ = millis();

    bool hasAnyIp = sta_ip_.isSet() || (ap_was_on_ && ap_ip_.isSet());
    if (!hasAnyIp) return;

    // 1. mDNS 单 socket 监听 0.0.0.0:5353，所有活跃接口加入 224.0.0.251
    joinGroupAllNetifs(MDNS_ADDR);
    mdns_ctx_ = new UdpContext;
    if (mdns_ctx_) {
        mdns_ctx_->ref();
#if SO_REUSE
        if (mdns_ctx_->pcb()) ip_set_option(mdns_ctx_->pcb(), SOF_REUSEADDR);
#endif
        if (mdns_ctx_->listen(IPAddress(0U), MDNS_PORT)) {
            mdns_ctx_->setMulticastTTL(255);  // RFC 6762 Section 11: 必须为 255
            // 仅投递轻量化唤醒事件（绝不在 SYS 上下文发包/阻塞），使休眠中的 esp_delay 秒醒应答 mDNS
            mdns_ctx_->onRx([]() { esp_schedule(); });
        } else {
            DBG_SERIAL_PRINTF("[mDNS] Failed to bind UDP port 5353\n");
            mdns_ctx_->unref();
            mdns_ctx_ = nullptr;
        }
    }

    // 2. LLMNR 单 socket 监听 0.0.0.0:5355，所有活跃接口加入 224.0.0.252
    joinGroupAllNetifs(LLMNR_ADDR);
    llmnr_ctx_ = new UdpContext;
    if (llmnr_ctx_) {
        llmnr_ctx_->ref();
#if SO_REUSE
        if (llmnr_ctx_->pcb()) ip_set_option(llmnr_ctx_->pcb(), SOF_REUSEADDR);
#endif
        if (llmnr_ctx_->listen(IPAddress(0U), LLMNR_PORT)) {
            llmnr_ctx_->setMulticastTTL(1);   // RFC 4795: LLMNR 链路本地 TTL=1
            llmnr_ctx_->onRx([]() { esp_schedule(); });
        } else {
            DBG_SERIAL_PRINTF("[mDNS] Failed to bind LLMNR UDP port 5355\n");
            llmnr_ctx_->unref();
            llmnr_ctx_ = nullptr;
        }
    }

    // 触发 3 次非阻塞主动通告，加速局域网设备缓存更新
    if (mdns_ctx_) {
        announce_left_ = 3;
        next_announce_ms_ = millis();
    }
}

void MDNSResponder::handle() {
    if (!started_) return;

    unsigned long now = millis();

    // 每 2 秒检查一次接口变化（DHCP 换 IP / AP 开关 / 之前绑定失败重试）
    if (now - last_check_ms_ >= 2000) {
        last_check_ms_ = now;
        IPAddress curSta = WiFi.localIP();
        bool curApOn = (WiFi.getMode() & WIFI_AP) != 0;
        IPAddress curAp = curApOn ? WiFi.softAPIP() : IPAddress(0U);
        bool hasAnyIp = curSta.isSet() || (curApOn && curAp.isSet());

        bool changed = ((uint32_t)curSta != (uint32_t)sta_ip_) ||
                       (curApOn != ap_was_on_) ||
                       ((uint32_t)curAp != (uint32_t)ap_ip_) ||
                       (hasAnyIp && !mdns_ctx_);
        if (changed) {
            rebind();
        }
    }

    // 非阻塞主动通告（间隔 500ms / 1000ms）
    if (announce_left_ > 0 && mdns_ctx_ && (long)(now - next_announce_ms_) >= 0) {
        sendAnnouncements();
        announce_left_--;
        next_announce_ms_ = now + (announce_left_ == 2 ? 500UL : 1000UL);
    }

    if (mdns_ctx_) processSocket(mdns_ctx_, true);
    if (llmnr_ctx_) processSocket(llmnr_ctx_, false);
}

int MDNSResponder::encodeWireName(uint8_t* out, int maxLen, bool withLocal) {
    int hlen = (int)strlen(hostname_);
    if (hlen <= 0 || hlen > 10) return -1;
    int need = 1 + hlen + (withLocal ? 6 : 0) + 1;
    if (need > maxLen) return -1;
    int p = 0;
    out[p++] = (uint8_t)hlen;
    for (int i = 0; i < hlen; i++) {
        out[p++] = (uint8_t)tolower((unsigned char)hostname_[i]);
    }
    if (withLocal) {
        out[p++] = 5;
        out[p++] = 'l'; out[p++] = 'o'; out[p++] = 'c'; out[p++] = 'a'; out[p++] = 'l';
    }
    out[p++] = 0;
    return p;
}

// 完整支持 RFC 1035 压缩指针的 DNS 名字匹配器
// 返回值：1=匹配目标名，0=合法名字但不匹配，-1=报文格式异常
int MDNSResponder::matchDnsName(const uint8_t* buf, int len, int off, int* nextOff, bool withLocal) {
    int cur = off;
    int afterName = -1;
    int jumps = 0;
    int hlen = (int)strlen(hostname_);
    if (hlen <= 0 || hlen > 10) return -1;

    int labelIdx = 0;
    bool matched = true;

    while (cur < len) {
        uint8_t b = buf[cur];
        if (b == 0) {
            if (afterName < 0) afterName = cur + 1;
            break;
        }
        if ((b & 0xC0) == 0xC0) {
            if (cur + 1 >= len) return -1;
            if (afterName < 0) afterName = cur + 2;
            int ptr = ((int)(b & 0x3F) << 8) | buf[cur + 1];
            if (ptr < 12 || ptr >= len) return -1;
            if (++jumps > 8) return -1;
            cur = ptr;
            continue;
        }
        if ((b & 0xC0) != 0) return -1;  // 非法保留位
        int l = (int)b;
        if (cur + 1 + l > len) return -1;

        if (matched) {
            if (labelIdx == 0) {
                if (l != hlen) {
                    matched = false;
                } else {
                    for (int i = 0; i < l; i++) {
                        if (tolower((unsigned char)buf[cur + 1 + i]) !=
                            tolower((unsigned char)hostname_[i])) {
                            matched = false;
                            break;
                        }
                    }
                }
            } else if (withLocal && labelIdx == 1) {
                static const char kLocal[5] = {'l', 'o', 'c', 'a', 'l'};
                if (l != 5) {
                    matched = false;
                } else {
                    for (int i = 0; i < 5; i++) {
                        if (tolower((unsigned char)buf[cur + 1 + i]) != kLocal[i]) {
                            matched = false;
                            break;
                        }
                    }
                }
            } else {
                matched = false;
            }
        }
        labelIdx++;
        cur += 1 + l;
    }

    if (afterName < 0) return -1;
    *nextOff = afterName;

    int expectedLabels = withLocal ? 2 : 1;
    return (matched && labelIdx == expectedLabels) ? 1 : 0;
}

void MDNSResponder::sendMdnsStandard(UdpContext* ctx, netif* outNetif, const IPAddress& ifIp,
                                     const IPAddress& destIp, uint16_t destPort,
                                     bool isMulticast, bool includeAInAnswer) {
    if (!ctx || !ifIp.isSet()) return;

    uint8_t wireName[24];
    int nameLen = encodeWireName(wireName, sizeof(wireName), true);
    if (nameLen <= 0) return;

    uint8_t pkt[160];
    memset(pkt, 0, sizeof(pkt));

    // RFC 6762 Section 6 & 18.1: 组播/标准 mDNS 响应 ID=0、QR=1、AA=1、QDCOUNT=0
    pkt[0] = 0x00; pkt[1] = 0x00;
    pkt[2] = 0x84; pkt[3] = 0x00;
    pkt[4] = 0x00; pkt[5] = 0x00;  // QDCOUNT = 0
    pkt[6] = 0x00; pkt[7] = 0x01;  // ANCOUNT = 1
    pkt[8] = 0x00; pkt[9] = 0x00;  // NSCOUNT = 0
    pkt[10] = 0x00; pkt[11] = 0x01; // ARCOUNT = 1

    auto appendA = [&](int& pos) {
        memcpy(pkt + pos, wireName, nameLen); pos += nameLen;
        pkt[pos++] = 0x00; pkt[pos++] = 0x01;  // TYPE = A (1)
        pkt[pos++] = 0x80; pkt[pos++] = 0x01;  // CLASS = IN + cache-flush
        pkt[pos++] = 0x00; pkt[pos++] = 0x00; pkt[pos++] = 0x00; pkt[pos++] = 120; // TTL = 120s
        pkt[pos++] = 0x00; pkt[pos++] = 0x04;  // RDLENGTH = 4
        pkt[pos++] = ifIp[0];
        pkt[pos++] = ifIp[1];
        pkt[pos++] = ifIp[2];
        pkt[pos++] = ifIp[3];
    };

    // RFC 6762 Section 6.1: NSEC 记录声明本域名仅存在 A(1) 记录，不存在 AAAA(28)
    auto appendNsec = [&](int& pos) {
        memcpy(pkt + pos, wireName, nameLen); pos += nameLen;
        pkt[pos++] = 0x00; pkt[pos++] = 0x2F;  // TYPE = NSEC (47)
        pkt[pos++] = 0x80; pkt[pos++] = 0x01;  // CLASS = IN + cache-flush
        pkt[pos++] = 0x00; pkt[pos++] = 0x00; pkt[pos++] = 0x00; pkt[pos++] = 120; // TTL = 120s
        uint16_t rdlen = (uint16_t)(nameLen + 3);
        pkt[pos++] = (uint8_t)(rdlen >> 8);
        pkt[pos++] = (uint8_t)(rdlen & 0xFF);
        memcpy(pkt + pos, wireName, nameLen); pos += nameLen; // Next Domain Name
        pkt[pos++] = 0x00; // Window Block 0
        pkt[pos++] = 0x01; // Bitmap Length 1 byte
        pkt[pos++] = 0x40; // Bit 1 = Type A (1)
    };

    int pos = 12;
    if (includeAInAnswer) {
        appendA(pos);     // Answer: A
        appendNsec(pos);  // Additional: NSEC (no AAAA)
    } else {
        appendNsec(pos);  // Answer: NSEC (negative proof for AAAA)
        appendA(pos);     // Additional: A (proactively warms client cache)
    }

    if (isMulticast) {
        // 同时更新 mcast_ifindex 与 mcast_ip4（outNetif 为空时自动清零 mcast_ifindex，防止残留上次接口）
        ctx->setMulticastInterface(outNetif);
        ctx->setMulticastInterface(ifIp);
        ctx->setMulticastTTL(255);
    }

    ctx->append(reinterpret_cast<const char*>(pkt), pos);
    ip_addr_t dst = IPADDR4_INIT((uint32_t)destIp);
    ctx->send(&dst, destPort);
}

void MDNSResponder::sendUnicastLegacyOrLlmnr(UdpContext* ctx, const IPAddress& ifIp,
                                             const IPAddress& remoteIp, uint16_t remotePort,
                                             bool isMdns, uint16_t queryId,
                                             uint16_t qType, uint16_t qClass, bool hasAnswer) {
    if (!ctx || !ifIp.isSet() || remotePort == 0) return;

    uint8_t wireName[24];
    int nameLen = encodeWireName(wireName, sizeof(wireName), isMdns);
    if (nameLen <= 0) return;

    uint8_t pkt[128];
    memset(pkt, 0, sizeof(pkt));

    pkt[0] = (uint8_t)(queryId >> 8);
    pkt[1] = (uint8_t)(queryId & 0xFF);
    // mDNS Legacy: QR=1, AA=1 (0x8400)
    // LLMNR (RFC 4795 Section 2.1.1): QR=1, C=0, TC=0, T=0 (0x8000 — 绝不能设 0x04 Conflict 位!)
    pkt[2] = isMdns ? 0x84 : 0x80;
    pkt[3] = 0x00;
    pkt[4] = 0x00; pkt[5] = 0x01;  // QDCOUNT = 1
    pkt[6] = 0x00; pkt[7] = hasAnswer ? 1 : 0;  // ANCOUNT

    int pos = 12;
    // 回显单条匹配问题
    memcpy(pkt + pos, wireName, nameLen); pos += nameLen;
    pkt[pos++] = (uint8_t)(qType >> 8);
    pkt[pos++] = (uint8_t)(qType & 0xFF);
    pkt[pos++] = (uint8_t)((qClass & 0x7FFF) >> 8);
    pkt[pos++] = (uint8_t)(qClass & 0xFF);

    if (hasAnswer) {
        pkt[pos++] = 0xC0; pkt[pos++] = 0x0C;  // 压缩指针指向 offset 12 的问题名
        pkt[pos++] = 0x00; pkt[pos++] = 0x01;  // TYPE = A
        // Legacy mDNS (RFC 6762 §6.7) 与 LLMNR (RFC 4795) 均禁止置 cache-flush 位！
        pkt[pos++] = 0x00; pkt[pos++] = 0x01;  // CLASS = IN (0x0001)
        uint32_t ttl = isMdns ? 10UL : 30UL;   // RFC 6762 §6.7: <=10s; RFC 4795 §2.8: 30s
        pkt[pos++] = (uint8_t)(ttl >> 24);
        pkt[pos++] = (uint8_t)(ttl >> 16);
        pkt[pos++] = (uint8_t)(ttl >> 8);
        pkt[pos++] = (uint8_t)(ttl & 0xFF);
        pkt[pos++] = 0x00; pkt[pos++] = 0x04;  // RDLENGTH = 4
        pkt[pos++] = ifIp[0];
        pkt[pos++] = ifIp[1];
        pkt[pos++] = ifIp[2];
        pkt[pos++] = ifIp[3];
    }

    ctx->append(reinterpret_cast<const char*>(pkt), pos);
    ip_addr_t dst = IPADDR4_INIT((uint32_t)remoteIp);
    ctx->send(&dst, remotePort);
}

void MDNSResponder::sendAnnouncements() {
    if (!mdns_ctx_) return;
    for (netif* pNetIf = netif_list; pNetIf; pNetIf = pNetIf->next) {
        if (netif_is_up(pNetIf) && IPAddress(pNetIf->ip_addr).isSet()) {
            IPAddress ip(pNetIf->ip_addr);
            sendMdnsStandard(mdns_ctx_, pNetIf, ip, MDNS_ADDR, MDNS_PORT, true, true);
        }
    }
}

void MDNSResponder::handleQuery(UdpContext* ctx, const uint8_t* buf, int len,
                                netif* inNetif, const IPAddress& ifIp,
                                const IPAddress& remoteIp, uint16_t remotePort,
                                bool isMdns) {
    if (len < 12) return;
    // 只处理标准查询（QR=0, OPCODE=0）
    if ((buf[2] & 0xF8) != 0) return;

    uint16_t queryId = ((uint16_t)buf[0] << 8) | buf[1];
    uint16_t qdcount = ((uint16_t)buf[4] << 8) | buf[5];
    if (qdcount == 0 || qdcount > 16) return;

    bool wantA = false;
    bool wantAaaa = false;
    bool wantQu = false;
    uint16_t matchedQType = 1;
    uint16_t matchedQClass = 1;

    int off = 12;
    for (uint16_t qi = 0; qi < qdcount && off < len; qi++) {
        int nextOff = 0;
        int m = matchDnsName(buf, len, off, &nextOff, isMdns);
        if (m < 0 || nextOff + 4 > len) break;

        uint16_t qt = ((uint16_t)buf[nextOff] << 8) | buf[nextOff + 1];
        uint16_t qc = ((uint16_t)buf[nextOff + 2] << 8) | buf[nextOff + 3];
        off = nextOff + 4;

        if (m == 1) {
            uint16_t baseClass = qc & 0x7FFF;
            if (baseClass != 1 && baseClass != 255) continue;  // 仅应答 IN / ANY
            if (qt == 1 || qt == 255) {
                wantA = true;
                matchedQType = qt;
                matchedQClass = qc;
                if (qc & 0x8000) wantQu = true;
            } else if (qt == 28) {
                wantAaaa = true;
                if (!wantA) {
                    matchedQType = qt;
                    matchedQClass = qc;
                }
                if (qc & 0x8000) wantQu = true;
            }
        }
    }

    if (!wantA && !wantAaaa) return;

    // 命中本机域名查询：提前唤醒 WiFi 到 NONE_SLEEP，确保浏览器紧随其后的 TCP/HTTP 连接零休眠延迟
    WiFiManager::noteActivity();

    // 精确命中日志（限流 1.5s）
    {
        static unsigned long lastHit = 0;
        if (millis() - lastHit > 1500) {
            lastHit = millis();
            log_buffer_printf_force("[MDNS] HIT %s%s from %s:%u -> %s (%s%s)",
                hostname_, isMdns ? ".local" : "(LLMNR)",
                remoteIp.toString().c_str(), remotePort,
                ifIp.toString().c_str(),
                wantA ? "A" : "", wantAaaa ? (wantA ? "+AAAA" : "AAAA") : "");
        }
    }

    if (isMdns) {
        if (remotePort != MDNS_PORT) {
            // RFC 6762 Section 6.7: Legacy 单播查询
            sendUnicastLegacyOrLlmnr(ctx, ifIp, remoteIp, remotePort, true,
                                     queryId, matchedQType, matchedQClass, wantA);
        } else {
            // RFC 6762 Section 5.4 / 6: 标准 mDNS 查询（源端口 5353）
            if (wantQu) {
                sendMdnsStandard(ctx, inNetif, ifIp, remoteIp, remotePort, false, wantA);
            }
            // 始终发送（或按 200ms 轻限流发送）组播应答，确保所有监听器与缓存即时更新
            unsigned long now = millis();
            if (!wantQu || (now - last_mcast_reply_ms_ >= 200)) {
                last_mcast_reply_ms_ = now;
                sendMdnsStandard(ctx, inNetif, ifIp, MDNS_ADDR, MDNS_PORT, true, wantA);
            }
        }
    } else {
        // LLMNR（RFC 4795）：单播应答给查询者
        sendUnicastLegacyOrLlmnr(ctx, ifIp, remoteIp, remotePort, false,
                                 queryId, matchedQType, matchedQClass, wantA);
    }

    DBG_SERIAL_PRINTF("[mDNS] %s%s -> %s (%s, from %s:%u)\n",
        hostname_, isMdns ? ".local" : " (LLMNR)",
        ifIp.toString().c_str(), isMdns ? "mDNS" : "LLMNR",
        remoteIp.toString().c_str(), remotePort);
}

void MDNSResponder::processSocket(UdpContext* ctx, bool isMdns) {
    // 每次循环最多排空 8 个排队 UDP 包，防止局域网广播突发导致查询被丢弃或延迟
    static uint8_t buf[256];
    for (int iter = 0; iter < 8; iter++) {
        if (!ctx->next()) break;

        size_t pktSize = ctx->getSize();
        if (pktSize < 12) {
            ctx->flush();
            continue;
        }
        size_t toRead = pktSize > sizeof(buf) ? sizeof(buf) : pktSize;
        size_t got = ctx->read(reinterpret_cast<char*>(buf), toRead);
        if (pktSize > toRead) ctx->flush();
        if (got < 12) continue;

        IPAddress remoteIp = ctx->getRemoteAddress();
        uint16_t remotePort = ctx->getRemotePort();
        netif* inNetif = ctx->getInputNetif();

        // 从 lwIP input_netif 精确获取接收接口 IP，无需靠网段猜测
        IPAddress ifIp(0U);
        if (inNetif && IPAddress(inNetif->ip_addr).isSet()) {
            ifIp = IPAddress(inNetif->ip_addr);
        } else {
            // 兜底：若无法获取 input_netif，按 AP/STA 判断
            if (ap_was_on_ && ap_ip_.isSet() &&
                remoteIp[0] == ap_ip_[0] && remoteIp[1] == ap_ip_[1] && remoteIp[2] == ap_ip_[2]) {
                ifIp = ap_ip_;
            } else if (sta_ip_.isSet()) {
                ifIp = sta_ip_;
            } else if (ap_was_on_ && ap_ip_.isSet()) {
                ifIp = ap_ip_;
            }
        }
        if (!ifIp.isSet()) continue;

        // 忽略本机自己发出的组播包
        if (remoteIp == ifIp) continue;

        handleQuery(ctx, buf, (int)got, inNetif, ifIp, remoteIp, remotePort, isMdns);
    }
}
