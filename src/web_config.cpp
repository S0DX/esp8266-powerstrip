#include "web_config.h"
#include "relay_log.h"
#include "wifi_mgr.h"
#include "gpio_mgr.h"
#include "config.h"
#include "energy_mgr.h"
#include "log_buffer.h"
#include "index_html_gz.h"
#include <sys/time.h>
#include "sy7t609.h"
#include "mqtt_mgr.h"
#include "time_mgr.h"
#include <EEPROM.h>
#include <stdarg.h>
#include <WiFiClient.h>
#include <Updater.h>
#include <StreamString.h>
#include <DNSServer.h>

std::unique_ptr<ESP8266WebServer> WebConfigServer::server_;
std::unique_ptr<DNSServer> dnsServer_;
void (*WebConfigServer::save_callback_)(const char*, const char*) = nullptr;

// ===== 崩溃现场捕获（诊断用）=====
// custom_crash_callback 是 core 的 weak 钩子（core_esp8266_postmortem.cpp），
// 异常时在重启前被调用。把 rst_info 寄存器现场和栈顶快照写入 RTC 用户区
// word 24 起（CrashLogRTC 占 word 0-21，测试区 word 100，互不冲突），
// 重启后经 /api/crashdump 读出，用 addr2line 对 firmware.elf 解码定位。
#define CRASH_DUMP_RTC_OFFSET 24
#define CRASH_DUMP_MAGIC      0xD15EA5E5

struct CrashDumpRTC {
    uint32_t magic;
    uint32_t reason;
    uint32_t exccause;
    uint32_t epc1, epc2, epc3;
    uint32_t excvaddr;
    uint32_t depc;
    uint32_t sp;
    uint32_t stack[20];
};

extern "C" void custom_crash_callback(struct rst_info* rst_info, uint32_t stack, uint32_t stack_end) {
    static CrashDumpRTC d;
    d.magic = CRASH_DUMP_MAGIC;
    if (rst_info) {
        d.reason = rst_info->reason;
        d.exccause = rst_info->exccause;
        d.epc1 = rst_info->epc1;
        d.epc2 = rst_info->epc2;
        d.epc3 = rst_info->epc3;
        d.excvaddr = rst_info->excvaddr;
        d.depc = rst_info->depc;
    } else {
        d.reason = d.exccause = d.epc1 = d.epc2 = d.epc3 = d.excvaddr = d.depc = 0;
    }
    d.sp = stack;
    int n = 0;
    // 4 字节对齐且严格限定在 ESP8266 DRAM 区间内，避免崩溃现场读到非法地址触发二次异常/HWDT
    uint32_t p = (stack + 3u) & ~3u;
    if (p >= 0x3FFE8000u && stack_end <= 0x40000000u && p <= stack_end) {
        for (; p + 4u <= stack_end && n < 20; p += 4u) {
            d.stack[n++] = *(const uint32_t*)p;
        }
    }
    for (; n < 20; n++) d.stack[n] = 0;
    ESP.rtcUserMemoryWrite(CRASH_DUMP_RTC_OFFSET, (uint32_t*)&d, sizeof(d));
}

static String jsonEscape(const char* src) {
    String out;
    if (!src) return out;
    out.reserve(strlen(src) + 4);
    for (const char* p = src; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            out += '\\';
            out += (char)c;
        } else if (c == '\n') {
            out += "\\n";
        } else if (c == '\r') {
            out += "\\r";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c >= 32) {
            out += (char)c;
        }
    }
    return out;
}

// P0: Web 请求优先级机制
volatile bool WebConfigServer::web_request_active_ = false;
unsigned long WebConfigServer::web_request_start_ = 0;
volatile bool WebConfigServer::http_ota_active_ = false;
unsigned long WebConfigServer::http_ota_last_ms_ = 0;

static const char OTA_FORM_HTML[] PROGMEM =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>固件更新</title></head><body style='font-family:sans-serif;padding:20px'>"
    "<h3>手动上传固件 (.bin)</h3>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='file' name='firmware' accept='.bin,.bin.gz' required><br><br>"
    "<input type='submit' value='开始刷写'></form></body></html>";

static bool ota_auth_ok = false;
static bool ota_started = false;
static size_t ota_written = 0;
static char ota_error[96] = {0};

static void setOtaError(const char* customMsg = nullptr) {
    if (customMsg && customMsg[0]) {
        strncpy(ota_error, customMsg, sizeof(ota_error) - 1);
        ota_error[sizeof(ota_error) - 1] = '\0';
        return;
    }
    StreamString str;
    Update.printError(str);
    str.trim();
    strncpy(ota_error, str.length() ? str.c_str() : "Update failed", sizeof(ota_error) - 1);
    ota_error[sizeof(ota_error) - 1] = '\0';
}

// /api/status 使用静态缓冲区，避免 1600 字节大数组压在栈上导致栈溢出
static char status_buf[2048];

// 页面发送缓冲：4 对齐 RAM 中转。lwIP precache 对源数据做 word 级访问，
// PROGMEM 奇数基址会触发 EXCCAUSE=3 LoadStoreError 直接崩机（实测
// INDEX_HTML_GZ 基址 0x4025A165），必须先拷入对齐 RAM 再交给 WiFiClient。
static uint8_t page_send_buf[1024] __attribute__((aligned(4)));

// ===== 请求级诊断日志（手机端卡死排查用）=====
// 关键 handler 进出打点，环形缓冲最近 24 条，/api/reqlog 读取。
// tag 约定：pg-in/pg-out=页面 rl-in/rl-out=继电器 st-in/st-out=状态
#define REQ_LOG_N 64
struct ReqLogEntry { uint32_t t; char tag[6]; };
static ReqLogEntry req_log[REQ_LOG_N];
static uint8_t req_log_idx = 0;
static void log_req(const char* tag) {
    WiFiManager::noteActivity();   // 有 Web 活动 → 自适应休眠保持唤醒
    strncpy(req_log[req_log_idx].tag, tag, 5);
    req_log[req_log_idx].tag[5] = 0;
    req_log[req_log_idx].t = millis();
    req_log_idx = (uint8_t)((req_log_idx + 1) % REQ_LOG_N);
}

// P0: Web 请求优先级机制实现
bool WebConfigServer::isWebRequestActive() {
    // 超时保护：50ms 后自动清除（防止死锁导致主循环永久跳过 SY7T609 读取）
    if (web_request_active_ && millis() - web_request_start_ > 50) {
        web_request_active_ = false;
    }
    return web_request_active_;
}

bool WebConfigServer::isOtaUpdating() {
    // 30s 无新数据块自动超时清除，防止异常断连锁死状态
    if (http_ota_active_ && millis() - http_ota_last_ms_ > 30000UL) {
        http_ota_active_ = false;
    }
    return http_ota_active_;
}

void WebConfigServer::markWebRequestStart() {
    web_request_active_ = true;
    web_request_start_ = millis();
}

void WebConfigServer::markWebRequestEnd() {
    web_request_active_ = false;
}

// P0: 关键 API 列表（WiFi 扫描期间仍需响应）
bool WebConfigServer::isCriticalApi(const String& uri) {
    return uri == "/" || uri == "/api/status" || uri == "/api/debug" ||
           uri == "/api/meter" || uri == "/api/relay" ||
           uri.startsWith("/api/connect") || uri == "/api/now";
}


void WebConfigServer::init() {
    server_ = std::make_unique<ESP8266WebServer>(WEB_SERVER_PORT);
    dnsServer_ = std::make_unique<DNSServer>();

    // 加固版 Web OTA 端点（替代默认 ESP8266HTTPUpdateServer）：
    // - 刷写期间禁用休眠/扫描/计量，持续喂狗并维护继电器 10ms 脉冲；
    // - 刷写前先刷盘未提交 EEPROM，校验 ESP8266 固件魔数 (0xE9 / gzip 0x1F8B)；
    // - 失败时严格返回 HTTP 500 JSON（修复原库失败也返回 HTTP 200 导致前端误报成功的问题）。
    server_->on("/update", HTTP_GET, []() {
        WiFiManager::noteActivity();
        if (!server_->authenticate("admin", "admin")) {
            return server_->requestAuthentication();
        }
        server_->send_P(200, PSTR("text/html; charset=UTF-8"), OTA_FORM_HTML);
    });
    server_->on("/update", HTTP_OPTIONS, []() {
        server_->sendHeader("Access-Control-Allow-Headers", "*");
        server_->sendHeader("Access-Control-Allow-Origin", "*");
        server_->send(200, "text/plain", "ok");
    });
    server_->on("/update", HTTP_POST, []() {
        http_ota_active_ = false;
        server_->sendHeader("Access-Control-Allow-Headers", "*");
        server_->sendHeader("Access-Control-Allow-Origin", "*");
        if (!ota_auth_ok) {
            return server_->requestAuthentication();
        }
        if (ota_error[0] != '\0' || Update.hasError() || ota_written < 65536u) {
            if (ota_error[0] == '\0') {
                setOtaError(ota_written < 65536u ? "Firmware file too small or empty" : nullptr);
            }
            String resp = "{\"ok\":false,\"error\":\"" + jsonEscape(ota_error) + "\"}";
            server_->send(500, "application/json", resp);
            DBG_PRINTF("[OTA-HTTP] Failed: %s\n", ota_error);
            return;
        }
        char resp[128];
        snprintf(resp, sizeof(resp), "{\"ok\":true,\"size\":%u,\"msg\":\"Update Success! Rebooting...\"}",
                 (unsigned)ota_written);
        server_->client().setNoDelay(true);
        server_->send(200, "application/json", resp);
        delay(150);
        server_->client().stop();
        ESP.wdtFeed();
        ESP.restart();
    }, []() {
        HTTPUpload& upload = server_->upload();
        if (upload.status == UPLOAD_FILE_START) {
            ota_error[0] = '\0';
            ota_started = false;
            ota_written = 0;
            ota_auth_ok = server_->authenticate("admin", "admin");
            if (!ota_auth_ok) return;

            http_ota_active_ = true;
            http_ota_last_ms_ = millis();
            WiFiManager::noteActivity();
            WiFiManager::boostTxPower();
            if (WiFi.scanComplete() >= 0) WiFi.scanDelete();
            // 写 Flash 之前先把内存里挂起的 EEPROM 配置安全落盘
            GPIOManager::flushPendingEEPROM(true);
            ESP.wdtFeed();

            uint32_t maxSketchSpace = (ESP.getFreeSketchSpace() - 0x1000u) & 0xFFFFF000u;
            if (!Update.begin(maxSketchSpace, U_FLASH)) {
                setOtaError();
                http_ota_active_ = false;
                DBG_PRINTF("[OTA-HTTP] Update.begin failed: %s\n", ota_error);
            } else {
                ota_started = true;
                DBG_PRINTF("[OTA-HTTP] Start: %s (free=%u)\n", upload.filename.c_str(), (unsigned)maxSketchSpace);
            }
        } else if (ota_auth_ok && upload.status == UPLOAD_FILE_WRITE && ota_started && ota_error[0] == '\0') {
            http_ota_last_ms_ = millis();
            ESP.wdtFeed();
            GPIOManager::handleEnablePulse();
            WiFiManager::noteActivity();
            if (ota_written == 0 && upload.currentSize >= 2) {
                bool isRawBin = (upload.buf[0] == 0xE9);
                bool isGzipBin = (upload.buf[0] == 0x1F && upload.buf[1] == 0x8B);
                if (!isRawBin && !isGzipBin) {
                    setOtaError("Invalid ESP8266 firmware header");
                    Update.end(false);
                    ota_started = false;
                    http_ota_active_ = false;
                    return;
                }
            }
            if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
                setOtaError();
                Update.end(false);
                ota_started = false;
                http_ota_active_ = false;
            } else {
                ota_written += upload.currentSize;
            }
        } else if (ota_auth_ok && upload.status == UPLOAD_FILE_END) {
            ESP.wdtFeed();
            if (ota_started && ota_error[0] == '\0') {
                if (ota_written < 65536u) {
                    setOtaError("Firmware file too small");
                    Update.end(false);
                } else if (!Update.end(true)) {
                    setOtaError();
                } else {
                    DBG_PRINTF("[OTA-HTTP] Success: %u bytes\n", (unsigned)ota_written);
                }
            }
            ota_started = false;
            http_ota_active_ = false;
        } else if (ota_auth_ok && upload.status == UPLOAD_FILE_ABORTED) {
            if (ota_started) {
                Update.end(false);
            }
            setOtaError("Upload aborted");
            ota_started = false;
            http_ota_active_ = false;
        }
        esp_yield();
    });

    // 启动 DNS 服务器，实现 Captive Portal (强制门户) 拦截所有域名解析请求重定向到 ESP
    dnsServer_->start(53, "*", WiFi.softAPIP());

    server_->on("/", HTTP_GET, []() {
        log_req("pg-in");
        // 不做 302 缓存穿透：302 响应会让浏览器 bfcache 失效，
        // 表现为切回前台/前进后退时"整页刷新"。改用 no-cache 头 + 可选 ?v= 手动强刷。
        WiFiManager::boostTxPower();  // P1: 页面访问时临时提升功率
        // 用 no-cache（每次使用前验证）而不用 no-store：
        // no-store 会让浏览器 bfcache 失效，切后台再回来必然整页重新加载（闪动）
        server_->sendHeader("Cache-Control", "no-cache, must-revalidate");
        server_->sendHeader("Content-Encoding", "gzip");
        server_->setContentLength(sizeof(INDEX_HTML_GZ));
        server_->send(200, "text/html; charset=UTF-8", "");
        // 分块可靠发送：每块拷入 4 对齐 RAM 缓冲规避 lwIP 奇地址 word 访问崩溃，
        // 使用无回绕超时判断、限制单次写入超时并在发送中维护继电器脉冲与喂狗。
        {
            const size_t total = sizeof(INDEX_HTML_GZ);
            const uint32_t startMs = millis();
            WiFiClient client = server_->client();
            client.setTimeout(2000);
            size_t sent = 0;
            uint8_t failures = 0;
            while (sent < total && failures < 3 && client.connected() && (millis() - startMs) < 15000UL) {
                size_t chunk = total - sent > sizeof(page_send_buf) ? sizeof(page_send_buf) : total - sent;
                memcpy_P(page_send_buf, (const uint8_t*)INDEX_HTML_GZ + sent, chunk);
                size_t n = client.write(page_send_buf, chunk);
                if (n == 0) {
                    if (++failures >= 3) break;
                    delay(2);
                    GPIOManager::handleEnablePulse();
                    ESP.wdtFeed();
                    continue;
                }
                failures = 0;
                sent += n;
                GPIOManager::handleEnablePulse();
                yield();
                ESP.wdtFeed();
            }
            log_req("pg-out");
        }
        delay(1);
    });

    // iOS Captive Portal 检测端点：返回 200 HTML 页面并自动跳转到配置页。
    // 若返回 "Success" 或 302 重定向，iOS 某些版本会判定已联网而不弹出门户。
    server_->on("/hotspot-detect.html", HTTP_GET, []() {
        server_->sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
        server_->sendHeader("Pragma", "no-cache");
        server_->sendHeader("Expires", "-1");
        String portalUrl = String("http://") + WiFi.softAPIP().toString() + "/";
        String html = "<!DOCTYPE html><html><head><meta charset='UTF-8'>";
        html += "<meta http-equiv='refresh' content='0; url=" + portalUrl + "'>";
        html += "<title>WiFi 配置</title></head><body>";
        html += "<p style='font-family:-apple-system,sans-serif;text-align:center;padding-top:40px'>";
        html += "请打开 <a href='" + portalUrl + "'>配置页面</a>";
        html += "</p></body></html>";
        server_->send(200, "text/html; charset=UTF-8", html);
    });

    // Android Captive Portal 检测：期望 204，返回 302 让 Android 判定为门户并弹窗
    // 覆盖 clients3.google.com / connectivitycheck.gstatic.com 等变体的探测路径
    server_->on("/generate_204", HTTP_GET, []() {
        String portalUrl = String("http://") + WiFi.softAPIP().toString() + "/";
        server_->sendHeader("Location", portalUrl, true);
        server_->send(302, "text/plain", "");
    });
    server_->on("/gen_204", HTTP_GET, []() {
        String portalUrl = String("http://") + WiFi.softAPIP().toString() + "/";
        server_->sendHeader("Location", portalUrl, true);
        server_->send(302, "text/plain", "");
    });

    // Windows Captive Portal 检测：msftconnecttest.com/connecttest.txt 与 /redirect
    server_->on("/connecttest.txt", HTTP_GET, []() {
        String portalUrl = String("http://") + WiFi.softAPIP().toString() + "/";
        server_->sendHeader("Location", portalUrl, true);
        server_->send(302, "text/plain", "");
    });
    server_->on("/redirect", HTTP_GET, []() {
        String portalUrl = String("http://") + WiFi.softAPIP().toString() + "/";
        server_->sendHeader("Location", portalUrl, true);
        server_->send(302, "text/plain", "");
    });

    server_->on("/api/status", HTTP_GET, []() {
        log_req("st-in");
        // 不在每 3s 轮询的 /api/status 中刷新 boostTxPower()，避免无限延长 boost 期饿死 flushPendingEEPROM()
        String ip = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : WiFi.softAPIP().toString();
        uint8_t sh, sm, eh, em;
        GPIOManager::getCycleTime(sh, sm, eh, em);
        MQTTConfig mq = MQTTManager::getConfig();
        String escSsid = jsonEscape(WiFiManager::getCurrentSSID().c_str());
        String escDetectTarget = jsonEscape(GPIOManager::getWiFiDetectTarget().c_str());
        String escMqServer = jsonEscape(mq.server);
        String escMqUser = jsonEscape(mq.username);
        String escMqPass = jsonEscape(mq.password);
        String escApPass = jsonEscape(WiFiManager::getAPPassword().c_str());
        String escReset = jsonEscape(ESP.getResetReason().c_str());

        time_t nowTs = TimeManager::now();
        struct tm* tinfo = localtime(&nowTs);
        bool timeValid = TimeManager::isValid();
        bool tmOk = (tinfo && tinfo->tm_year >= 100);
        bool clockOk = timeValid && tmOk;
        int curMins = clockOk ? (tinfo->tm_hour * 60 + tinfo->tm_min) : -1;
        char timeStr[12];
        if (clockOk) {
            snprintf(timeStr, sizeof(timeStr), "%02d:%02d:%02d",
                     tinfo->tm_hour, tinfo->tm_min, tinfo->tm_sec);
        } else {
            snprintf(timeStr, sizeof(timeStr), "--:--:--");
        }

        snprintf(status_buf, sizeof(status_buf),
            "{\"conn\":%s,\"ip\":\"%s\",\"ssid\":\"%s\",\"rssi\":%d,"
            "\"ver\":\"%s\",\"up\":%lu,\"m\":%s,\"s\":%s,"
            "\"lk\":%s,\"lt\":%s,\"te\":%s,\"tr\":%s,\"td\":%d,\"tl\":%lu,"
            "\"v\":%.1f,\"i\":%.3f,\"p\":%.2f,\"e\":%.2f,\"me\":%s,\"cal\":%s,\"rl\":%s,"
            "\"ce\":%s,\"sh\":%d,\"sm\":%d,\"eh\":%d,\"em\":%d,\"cpc\":%d,\"ca\":%s,\"tv\":%s,\"cm\":%d,\"wd\":%d,"
            "\"tstr\":\"%s\",\"tsrc\":%d,\"tage\":%lu,"
            "\"pe\":%s,\"pt\":%.2f,"
            "\"be\":%s,\"bt\":%.2f,\"bm\":%.2f,\"btt\":%d,\"bmo\":%d,\"bu\":%.2f,\"bum\":%.2f,\"but\":%u,\"bsr\":%d,\"ep\":%.2f,\"mo\":%.2f,\"lm\":%.2f,"
            "\"de\":%s,\"dt\":\"%s\",\"dl\":%s,\"dr\":%d,\"dm\":\"%s\",\"dp\":%s,\"pc\":%s,\"ds\":%d,\"ts\":%d,\"om\":%s,\"bd\":%s,"
            "\"mqe\":%s,\"mqs\":\"%s\",\"mqp\":%d,\"mqu\":\"%s\",\"mqpw\":\"%s\","
            "\"ap\":\"%s\",\"aps\":\"%s\",\"host\":\"%s\",\"cv\":%d,\"bat\":%s,\"acap\":%s,\"wtpl\":%s,\"syslog\":%s,\"slp\":%d,\"mda\":%s,\"pm\":%d,\"apon\":%s,\"txp\":%.1f,\"rst\":\"%s\"}",
            WiFiManager::isConnected() ? "true" : "false",
            ip.c_str(),
            escSsid.c_str(),
            WiFiManager::getCurrentRSSI(),
            VERSION,
            millis() / 1000,
            GPIOManager::getRelayMaster() ? "true" : "false",
            GPIOManager::getRelaySlave() ? "true" : "false",
            GPIOManager::isLocked() ? "true" : "false",
            GPIOManager::isLatched() ? "true" : "false",
            GPIOManager::isTimerEnabled() ? "true" : "false",
            GPIOManager::isTimerRunning() ? "true" : "false",
            GPIOManager::getTimerDuration(),
            GPIOManager::getTimerRemaining(),
            SY7T609::getVoltage(),
            SY7T609::getCurrent(),
            SY7T609::getPower(),
            EnergyManager::getTotalEnergy(),
            SY7T609::isEnabled() ? "true" : "false",
            SY7T609::isOffsetLearned() ? "true" : "false",
            GPIOManager::isRedLedEnabled() ? "true" : "false",
            GPIOManager::isCycleEnabled() ? "true" : "false",
            sh, sm, eh, em, GPIOManager::getCyclePeriodCount(),
            GPIOManager::isCycleActive() ? "true" : "false",
            timeValid ? "true" : "false",
            curMins,
            (int)GPIOManager::getCycleWeekdays(),
            timeStr,
            (int)TimeManager::source(),
            (unsigned long)TimeManager::syncAgeSec(),
            GPIOManager::isPowerOffEnabled() ? "true" : "false",
            GPIOManager::getPowerOffThreshold(),
            GPIOManager::isBillingEnabled() ? "true" : "false",
            GPIOManager::getBillingThreshold(),
            GPIOManager::getBillingThresholdMoney(),
            GPIOManager::getBillingThresholdTime(),
            (int)GPIOManager::getBillingMode(),
            GPIOManager::getBillingUsedEnergy() / 1000.0f,
            GPIOManager::getBillingUsedMoney(),
            GPIOManager::getBillingUsedMinutes(),
            (int)GPIOManager::getBillingStopReason(),
            GPIOManager::getEnergyPrice(),
            EnergyManager::getMonthlyEnergy() / 1000.0f,
            EnergyManager::getLastMonthEnergy() / 1000.0f,
            GPIOManager::isWiFiDetectEnabled() ? "true" : "false",
            escDetectTarget.c_str(),
            GPIOManager::isWiFiDetectLinkTimer() ? "true" : "false",
            GPIOManager::getWiFiDetectRssiThreshold(),
            GPIOManager::getWiFiDetectMac().c_str(),
            GPIOManager::isWiFiDetectPresent() ? "true" : "false",
            GPIOManager::isWiFiDetectPowerChecking() ? "true" : "false",
            GPIOManager::getWiFiDetectScanSpeed(),
            GPIOManager::getTimerSource(),
            GPIOManager::getWiFiDetectRelayOnlyMaster() ? "true" : "false",
            GPIOManager::isButtonDetectEnabled() ? "true" : "false",
            mq.enabled ? "true" : "false",
            escMqServer.c_str(),
            mq.port,
            escMqUser.c_str(),
            escMqPass.c_str(),
            escApPass.c_str(),
            WiFiManager::getAPSuffix().c_str(),
            WiFiManager::getHostname().c_str(),
            EEPROM.read(EEPROM_CARD_VISIBILITY_ADDR),
            GPIOManager::isButtonAutoTimerEnabled() ? "true" : "false",
            WiFiManager::isAutoCloseAPEnabled() ? "true" : "false",
            WiFiManager::isWiFiTxPowerLimited() ? "true" : "false",
            log_buffer_is_enabled() ? "true" : "false",
            (int)WiFi.getSleepMode(),
            WiFiManager::isMdnsAlways() ? "true" : "false",
            (int)WiFiManager::getPowerMode(),
            WiFiManager::isAPActive() ? "true" : "false",
            WiFiManager::getCurrentTxPower(),
            escReset.c_str()
        );
        int len = (int)strnlen(status_buf, sizeof(status_buf));
        uint8_t cpCount = GPIOManager::getCyclePeriodCount();
        if (len > 0 && len < (int)sizeof(status_buf) && status_buf[len - 1] == '}') {
            status_buf[--len] = '\0';
            auto appendFmt = [&](const char* fmt, ...) {
                if (len < 0 || (size_t)len >= sizeof(status_buf) - 1) return;
                va_list ap;
                va_start(ap, fmt);
                int w = vsnprintf(status_buf + len, sizeof(status_buf) - (size_t)len, fmt, ap);
                va_end(ap);
                if (w > 0) {
                    size_t avail = sizeof(status_buf) - 1 - (size_t)len;
                    len += ((size_t)w > avail) ? (int)avail : w;
                }
            };
            appendFmt(",\"cp\":[");
            for (uint8_t i = 0; i < cpCount && len < (int)sizeof(status_buf) - 48; i++) {
                uint8_t psh, psm, peh, pem;
                if (GPIOManager::getCyclePeriod(i, psh, psm, peh, pem)) {
                    appendFmt("%s{\"sh\":%d,\"sm\":%d,\"eh\":%d,\"em\":%d}", i ? "," : "", psh, psm, peh, pem);
                }
            }
            appendFmt("],\"card_order\":[");
            for (uint8_t i = 0; i < 6; i++) {
                uint8_t v = EEPROM.read(EEPROM_CARD_ORDER_ADDR + i);
                if (v > 5) v = i;
                appendFmt("%s%d", i ? "," : "", v);
            }
            appendFmt("]}");
        }
        server_->send(200, "application/json", status_buf);
        log_req("st-out");
    });


    // Debug API for SY7T609
    server_->on("/api/debug", HTTP_GET, []() {
        String json = "{\"log\":\"";
        json += jsonEscape(SY7T609::getDebugLog().c_str());
        json += "\",\"meterEnabled\":" + String(SY7T609::isEnabled() ? "true" : "false");
        json += ",\"meterReady\":" + String(SY7T609::isReady() ? "true" : "false");
        json += ",\"flashMode\":" + String(SY7T609::isFlashMode() ? "true" : "false");
        json += "}";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/cleardebug", HTTP_POST, []() {
        SY7T609::clearDebugLog();
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/relay", HTTP_GET, []() {
        log_req("rl-in");
        String w = server_->arg("w");
        if (w == "m") {
            bool newState = !GPIOManager::getRelayMaster();
            // 长通模式：主继电器保持常开，拒绝关闭请求（含连带关从的动作）
            if (!newState && GPIOManager::isLatched()) {
                String response = "{\"m\":true,\"s\":" +
                                  String(GPIOManager::getRelaySlave() ? "true" : "false") +
                                  ",\"latch\":true}";
                server_->send(200, "application/json", response);
                log_req("rl-out");
                return;
            }
            GPIOManager::setRelayReason(9);   // 9=网页
            GPIOManager::setRelayMaster(newState);
            // 关闭主继电器时，同时关闭从继电器
            if (!newState) {
                GPIOManager::setRelaySlave(false);
            }
        } else if (w == "s") {
            bool newState = !GPIOManager::getRelaySlave();
            GPIOManager::setRelayReason(9);   // 9=网页
            GPIOManager::setRelaySlave(newState);
            // 开启从继电器时，同时开启主继电器
            if (newState) {
                GPIOManager::setRelayMaster(true);
            }
        }
        String response = "{\"m\":" + String(GPIOManager::getRelayMaster() ? "true" : "false") +
                          ",\"s\":" + String(GPIOManager::getRelaySlave() ? "true" : "false") + "}";
        server_->send(200, "application/json", response);
        log_req("rl-out");
    });

    server_->on("/api/cycle", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            bool on = (server_->arg("enabled") == "true");
            // 长通模式下循环降级为独立控制从继电器（见 handleTimer），仍可启用
            GPIOManager::setCycleEnabled(on);
            server_->send(200, "application/json", "{\"enabled\":" + String(on ? "true" : "false") + "}");
            return;
        }
        if (server_->hasArg("wd")) {
            int wd = server_->arg("wd").toInt();
            if (wd <= 0 || wd > 0x7F) {
                server_->send(200, "application/json", "{\"ok\":false,\"error\":\"invalid weekdays\"}");
                return;
            }
            GPIOManager::setCycleWeekdays((uint8_t)wd);
            server_->send(200, "application/json",
                String("{\"ok\":true,\"wd\":") + String((int)GPIOManager::getCycleWeekdays()) + "}");
            return;
        }
        if (server_->hasArg("add")) {
            uint8_t sh = server_->arg("sh").toInt();
            uint8_t sm = server_->arg("sm").toInt();
            uint8_t eh = server_->arg("eh").toInt();
            uint8_t em = server_->arg("em").toInt();
            if (sh > 23 || sm > 59 || eh > 23 || em > 59 || (sh == eh && sm == em)) {
                server_->send(200, "application/json", "{\"ok\":false,\"error\":\"invalid period\"}");
                return;
            }
            bool ok = GPIOManager::addCyclePeriod(sh, sm, eh, em);
            server_->send(200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"max periods\"}");
            return;
        }
        if (server_->hasArg("remove")) {
            uint8_t idx = server_->arg("remove").toInt();
            bool ok = GPIOManager::removeCyclePeriod(idx);
            server_->send(200, "application/json", ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"invalid index\"}");
            return;
        }
        if (server_->hasArg("sh") && server_->hasArg("eh")) {
            uint8_t sh = server_->arg("sh").toInt();
            uint8_t sm = server_->arg("sm").toInt();
            uint8_t eh = server_->arg("eh").toInt();
            uint8_t em = server_->arg("em").toInt();
            if (sh > 23 || sm > 59 || eh > 23 || em > 59 || (sh == eh && sm == em)) {
                server_->send(200, "application/json", "{\"ok\":false,\"error\":\"invalid period\"}");
                return;
            }
            uint8_t idx = server_->hasArg("idx") ? server_->arg("idx").toInt() : 0;
            GPIOManager::setCyclePeriod(idx, sh, sm, eh, em);
            server_->send(200, "application/json", "{\"ok\":true}");
            return;
        }
        server_->send(400, "application/json", "{\"error\":\"bad request\"}");
    });

    server_->on("/api/mqtt", HTTP_POST, []() {
        MQTTConfig conf = MQTTManager::getConfig();
        if (server_->hasArg("enabled")) {
            conf.enabled = (server_->arg("enabled") == "true");
            MQTTManager::saveConfig(conf);
            server_->send(200, "application/json", "{\"enabled\":" + String(conf.enabled ? "true" : "false") + "}");
            return;
        }
        if (server_->hasArg("server")) {
            strncpy(conf.server, server_->arg("server").c_str(), sizeof(conf.server)-1);
            conf.server[sizeof(conf.server)-1] = '\0';
            conf.port = (uint16_t)server_->arg("port").toInt();
            strncpy(conf.username, server_->arg("user").c_str(), sizeof(conf.username)-1);
            conf.username[sizeof(conf.username)-1] = '\0';
            strncpy(conf.password, server_->arg("pass").c_str(), sizeof(conf.password)-1);
            conf.password[sizeof(conf.password)-1] = '\0';
            MQTTManager::saveConfig(conf);
            server_->send(200, "application/json", "{\"ok\":true}");
            return;
        }
        server_->send(400, "application/json", "{\"error\":\"bad request\"}");
    });


    server_->on("/api/lock", HTTP_GET, []() {
        bool current = GPIOManager::isLocked();
        GPIOManager::setLocked(!current);
        String response = "{\"locked\":" + String(GPIOManager::isLocked() ? "true" : "false") + "}";
        server_->send(200, "application/json", response);
    });

    // 长通模式 API：开启后主继电器强制常开，任何关闭请求（Web/按键/定时/循环/
    // 人来上电/计费）都被忽略；人来上电、计费供电、倒计时、24h 循环不可用。
    // 状态持久化在 EEPROM，断电重启后保持长通。
    server_->on("/api/latch", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            GPIOManager::setLatched(server_->arg("enabled") == "true");
        }
        String response = "{\"lt\":" + String(GPIOManager::isLatched() ? "true" : "false") +
                          ",\"m\":" + String(GPIOManager::getRelayMaster() ? "true" : "false") + "}";
        server_->send(200, "application/json", response);
    });

    // 定时器 API（长通模式下自动降级为 slave-only：只控制从继电器，见 startTimer/stopTimer）
    server_->on("/api/timer", HTTP_GET, []() {
        String enabled = server_->arg("enabled");
        String duration = server_->arg("duration");

        if (duration.length() > 0) {
            uint16_t mins = duration.toInt();
            GPIOManager::setTimerDuration(mins);
        }

        if (enabled.length() > 0) {
            bool en = (enabled == "true");
            GPIOManager::setTimerEnabled(en);
            if (en) {
                GPIOManager::startTimer();
            } else {
                GPIOManager::stopTimer();
            }
            String response = "{\"enabled\":" + String(en ? "true" : "false") + ",\"duration\":" + String(GPIOManager::getTimerDuration()) + "}";
            server_->send(200, "application/json", response);
        } else if (duration.length() > 0) {
            String response = "{\"duration\":" + String(GPIOManager::getTimerDuration()) + "}";
            server_->send(200, "application/json", response);
        } else {
            server_->send(400, "application/json", "{\"error\":\"Invalid parameters\"}");
        }
    });

    server_->on("/api/card_order", HTTP_GET, []() {
        uint8_t order[6] = {0,1,2,3,4,5};
        for(int i=0;i<6;i++) order[i] = EEPROM.read(EEPROM_CARD_ORDER_ADDR+i);
        bool dup = false;
        for(int i=0;i<6 && !dup;i++) for(int j=i+1;j<6;j++) if(order[i]==order[j]) dup=true;
        if(order[0]>5||order[1]>5||order[2]>5||order[3]>5||order[4]>5||order[5]>5||dup){
            for(int i=0;i<6;i++) order[i]=i;
        }
        String json = "{\"order\":[";
        for(int i=0;i<6;i++){if(i>0)json+=',';json+=String(order[i]);}
        json += "]}";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/card_order", HTTP_POST, []() {
        String body = server_->arg("plain");
        int s=body.indexOf('['), e=body.indexOf(']');
        if(s>=0 && e>s){
            String arr = body.substring(s+1, e);
            for(int idx=0; idx<6; idx++){
                int c=arr.indexOf(',');
                String num = (c>=0)?arr.substring(0,c):arr;
                int v = num.toInt();
                if(v<0||v>5) v=idx;
                EEPROM.write(EEPROM_CARD_ORDER_ADDR+idx, (uint8_t)v);
                if(c<0) break;
                arr = arr.substring(c+1);
            }
            EEPROM.commit();
        }
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/card_visibility", HTTP_POST, []() {
        String body = server_->arg("plain");
        int s = body.indexOf(':'), e = body.indexOf('}');
        if (s >= 0 && e > s) {
            String val = body.substring(s + 1, e);
            val.trim();
            uint8_t v = (uint8_t)val.toInt();
            EEPROM.write(EEPROM_CARD_VISIBILITY_ADDR, v);
            EEPROM.commit();
        }
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/button_auto_timer", HTTP_GET, []() {
        String enabled = server_->arg("enabled");
        GPIOManager::setButtonAutoTimerEnabled(enabled == "true");
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/ap_suffix", HTTP_GET, []() {
        uint8_t v = EEPROM.read(EEPROM_AP_SUFFIX_ADDR);
        server_->send(200, "application/json", "{\"suffix\":" + String(v) + "}");
    });

    server_->on("/api/ap_suffix", HTTP_POST, []() {
        String body = server_->arg("plain");
        int s=body.indexOf(':'), e=body.indexOf('}');
        if(s>=0 && e>s){
            String val = body.substring(s+1, e);
            val.trim();
            int v = val.toInt();
            if (v < 0) v = 0;
            if (v > 255) v = 255;
            WiFiManager::setAPSuffix(String(v).c_str());
        }
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/hostname", HTTP_GET, []() {
        String json = "{\"hostname\":\"" + WiFiManager::getHostname() + "\"}";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/hostname", HTTP_POST, []() {
        String body = server_->arg("plain");
        String hostname;
        int idx = body.indexOf("\"hostname\"");
        if (idx >= 0) {
            int colon = body.indexOf(':', idx);
            int q1 = body.indexOf('\"', colon);
            int q2 = body.indexOf('\"', q1 + 1);
            if (q1 >= 0 && q2 > q1) {
                hostname = body.substring(q1 + 1, q2);
            }
        }
        hostname.trim();
        hostname.toLowerCase();
        if (WiFiManager::setHostname(hostname.c_str())) {
            server_->send(200, "application/json", "{\"ok\":true}");
        } else {
            server_->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid hostname\"}");
        }
    });

    static bool connect_pending_ = false;
    static String connect_ssid_;
    static bool connect_was_wifi_detect_ = false;
    static unsigned long connect_start_ = 0;

    server_->on("/api/connect", HTTP_POST, []() {
        String ssid = server_->arg("ssid");
        String password = server_->arg("password");

        if (ssid.length() == 0) {
            server_->send(400, "application/json", "{\"ok\":false,\"error\":\"SSID不能为空\"}");
            return;
        }

        connect_pending_ = true;
        connect_ssid_ = ssid;
        connect_was_wifi_detect_ = GPIOManager::isWiFiDetectEnabled();
        connect_start_ = millis();

        if (connect_was_wifi_detect_) {
            GPIOManager::setWiFiDetectEnabled(false);
        }

        WiFiManager::saveConfig(ssid.c_str(), password.c_str());
        server_->send(200, "application/json", "{\"ok\":true,\"status\":\"connecting\"}");
    });

    server_->on("/api/connect_status", HTTP_GET, []() {
        if (!connect_pending_) {
            server_->send(200, "application/json", "{\"status\":\"idle\"}");
            return;
        }

        if (WiFi.status() == WL_CONNECTED) {
            connect_pending_ = false;
            if (connect_was_wifi_detect_) {
                GPIOManager::setWiFiDetectEnabled(true);
            }
            server_->send(200, "application/json",
                "{\"ok\":true,\"status\":\"connected\",\"ssid\":\"" + jsonEscape(connect_ssid_.c_str()) +
                "\",\"ip\":\"" + WiFi.localIP().toString() + "\"}");
        } else if (millis() - connect_start_ > 15000) {
            connect_pending_ = false;
            if (connect_was_wifi_detect_) {
                GPIOManager::setWiFiDetectEnabled(true);
            }
            WiFi.disconnect();
            server_->send(200, "application/json", "{\"ok\":false,\"status\":\"failed\",\"error\":\"连接失败，请检查密码\"}");
        } else {
            server_->send(200, "application/json", "{\"status\":\"connecting\",\"elapsed\":" + String(millis() - connect_start_) + "}");
        }
    });

    server_->on("/api/settings", HTTP_GET, []() {
        String redLed = server_->arg("redLed");
        if (redLed == "toggle") {
            GPIOManager::setRedLedEnabled(!GPIOManager::isRedLedEnabled());
        }
        String response = "{\"redLed\":" + String(GPIOManager::isRedLedEnabled() ? "true" : "false") + "}";
        server_->send(200, "application/json", response);
    });

    server_->on("/api/ap_pass", HTTP_POST, []() {
        String pass = server_->arg("pass");
        WiFiManager::saveAPPassword(pass.c_str());
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    // STA 连接后自动关闭 AP 开关
    server_->on("/api/auto_close_ap", HTTP_GET, []() {
        server_->send(200, "application/json",
            String("{\"enabled\":") + (WiFiManager::isAutoCloseAPEnabled() ? "true" : "false") + "}");
    });

    server_->on("/api/auto_close_ap", HTTP_POST, []() {
        if (!server_->hasArg("plain")) {
            server_->send(400, "application/json", "{\"ok\":false}");
            return;
        }
        String body = server_->arg("plain");
        bool enabled = (body.indexOf("\"enabled\":true") >= 0) || (body.indexOf("\"enabled\":1") >= 0);
        WiFiManager::setAutoCloseAP(enabled);
        server_->send(200, "application/json",
            String("{\"ok\":true,\"enabled\":") + (enabled ? "true" : "false") + "}");
    });

    // WiFi 发射功率限制开关
    server_->on("/api/wifi_tx_power", HTTP_GET, []() {
        server_->send(200, "application/json",
            String("{\"enabled\":") + (WiFiManager::isWiFiTxPowerLimited() ? "true" : "false") + "}");
    });

    server_->on("/api/wifi_tx_power", HTTP_POST, []() {
        if (!server_->hasArg("plain")) {
            server_->send(400, "application/json", "{\"ok\":false}");
            return;
        }
        String body = server_->arg("plain");
        bool enabled = (body.indexOf("\"enabled\":true") >= 0) || (body.indexOf("\"enabled\":1") >= 0);
        WiFiManager::setWiFiTxPowerLimited(enabled);
        server_->send(200, "application/json",
            String("{\"ok\":true,\"enabled\":") + (enabled ? "true" : "false") + "}");
    });

    // 系统日志开关
    server_->on("/api/sys_log", HTTP_GET, []() {
        server_->send(200, "application/json",
            String("{\"enabled\":") + (log_buffer_is_enabled() ? "true" : "false") + "}");
    });

    server_->on("/api/sys_log", HTTP_POST, []() {
        if (!server_->hasArg("plain")) {
            server_->send(400, "application/json", "{\"ok\":false}");
            return;
        }
        String body = server_->arg("plain");
        bool enabled = (body.indexOf("\"enabled\":true") >= 0) || (body.indexOf("\"enabled\":1") >= 0);
        log_buffer_set_enabled(enabled);
        server_->send(200, "application/json",
            String("{\"ok\":true,\"enabled\":") + (enabled ? "true" : "false") + "}");
    });

    server_->on("/api/restart", HTTP_POST, []() {
        GPIOManager::flushPendingEEPROM(true);
        server_->send(200, "application/json", "{\"ok\":true}");
        delay(100);
        ESP.restart();
    });

    server_->on("/api/reset", HTTP_POST, []() {
        ESP.wdtFeed();
        for (int i = 0; i < 1024; i++) {
            EEPROM.write(i, 0);
        }
        // 保留出厂默认开启的配置项与当前布局版本号（默认省电档位：均衡省电）
        EEPROM.write(EEPROM_SY7T609_ENABLED_ADDR, 1);
        EEPROM.write(EEPROM_POWER_MODE_ADDR, (uint8_t)WiFiManager::PWR_BALANCED);
        EEPROM.write(EEPROM_MDNS_ALWAYS_ADDR, 0);
        EEPROM.write(EEPROM_SYS_LOG_ENABLED_ADDR, 1);
        EEPROM.write(EEPROM_RED_LED_ADDR, 1);
        EEPROM.write(EEPROM_LAYOUT_VERSION_ADDR, EEPROM_LAYOUT_VERSION);
        // 重新初始化默认配置，确保各模块状态一致
        GPIOManager::reset();
        WiFiManager::reset();
        EnergyManager::reset();
        ESP.wdtFeed();
        server_->send(200, "application/json", "{\"ok\":true}");
        delay(100);
        ESP.restart();
    });

    // 前端调试日志上报（无线升级排障）：写入系统日志缓冲，[WEB] 前缀，仅 ASCII
    server_->on("/api/frontlog", HTTP_GET, []() {
        String msg = server_->arg("m");
        if (msg.length() > 96) msg = msg.substring(0, 96);
        for (unsigned int i = 0; i < msg.length(); i++) {
            char c = msg[i];
            if ((unsigned char)c < 32 || (unsigned char)c > 126) msg[i] = '?';
        }
        log_buffer_printf_force("[WEB] %s", msg.c_str());
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    // 功耗排障：当前 WiFi 休眠模式（0=NONE 1=LIGHT 2=MODEM）、档位、热点状态、发射功率与空闲秒数
    // 注：不调用 log_req/noteActivity，方便外部脚本观测真实休眠状态而不打断休眠
    server_->on("/api/pwr", HTTP_GET, []() {
        char b[128];
        snprintf(b, sizeof(b), "{\"mode\":%d,\"slp\":%d,\"apon\":%s,\"txp\":%.1f,\"idle\":%lu}",
                 (int)WiFiManager::getPowerMode(),
                 (int)WiFi.getSleepMode(),
                 WiFiManager::isAPActive() ? "true" : "false",
                 WiFiManager::getCurrentTxPower(),
                 WiFiManager::idleSeconds());
        server_->send(200, "application/json", b);
    });

    // 省电档位 API：0=常醒(NONE_SLEEP) 1=均衡(Modem-sleep) 2=极致(Light-sleep)
    server_->on("/api/power_mode", HTTP_GET, []() {
        if (server_->hasArg("mode")) {
            int m = server_->arg("mode").toInt();
            if (m < 0 || m > 2) {
                server_->send(400, "application/json", "{\"ok\":false,\"error\":\"invalid mode\"}");
                return;
            }
            WiFiManager::setPowerMode((WiFiManager::PowerMode)m);
        }
        char b[96];
        snprintf(b, sizeof(b), "{\"ok\":true,\"mode\":%d,\"slp\":%d,\"apon\":%s}",
                 (int)WiFiManager::getPowerMode(),
                 (int)WiFi.getSleepMode(),
                 WiFiManager::isAPActive() ? "true" : "false");
        server_->send(200, "application/json", b);
    });

    // 保持局域网域名常醒开关（向后兼容接口，映射到省电档位）
    server_->on("/api/mdnsaw", HTTP_GET, []() {
        WiFiManager::setMdnsAlways(server_->arg("enabled") == "true");
        server_->send(200, "application/json",
            String("{\"enabled\":") + (WiFiManager::isMdnsAlways() ? "true" : "false") +
            ",\"mode\":" + String((int)WiFiManager::getPowerMode()) + "}");
    });

    // 继电器动作记录（EEPROM 持久化，掉电保留，环形 24 条）
    server_->on("/api/relaylog", HTTP_GET, []() {
        static char rb[1792];
        RelayLog::dump(rb, sizeof(rb));
        server_->send(200, "text/plain; charset=utf-8", rb);
    });

    server_->on("/api/log", HTTP_GET, []() {
        String json = "[";
        int count = log_buffer_count();
        for (int i = 0; i < count; i++) {
            if (i > 0) json += ",";
            json += "\"";
            const char* line = log_buffer_get_line(i);
            for (int j = 0; line[j]; j++) {
                char c = line[j];
                if (c == '"' || c == '\\') json += '\\';
                if (c == '\n') {
                    json += "\\n";
                } else if (c == '\r') {
                    json += "\\r";
                } else if ((unsigned char)c >= 32 && (unsigned char)c <= 126) {
                    json += c;
                } else {
                    json += '?';
                }
            }
            json += "\"";
        }
        json += "]";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/crash_log", HTTP_GET, []() {
        char crash_logs[CRASH_LOG_MAX_LINES][CRASH_LOG_LINE_LEN];
        int crash_count = 0;
        bool has_crash = log_buffer_load_crash_logs(crash_logs, CRASH_LOG_MAX_LINES, &crash_count);
        String json = "{";
        json += "\"reason\":\"";
        String reason = ESP.getResetReason();
        for (size_t i = 0; i < reason.length(); i++) {
            char c = reason[i];
            if (c == '"' || c == '\\') json += '\\';
            if (c >= 32 && c <= 126) json += c; else json += '?';
        }
        json += "\",\"logs\":[";
        if (has_crash) {
            for (int i = 0; i < crash_count; i++) {
                if (i > 0) json += ",";
                json += "\"";
                for (int j = 0; crash_logs[i][j]; j++) {
                    char c = crash_logs[i][j];
                    if (c == '"' || c == '\\') json += '\\';
                    if (c == '\n') {
                        json += "\\n";
                    } else if (c == '\r') {
                        json += "\\r";
                    } else if ((unsigned char)c >= 32 && (unsigned char)c <= 126) {
                        json += c;
                    } else {
                        json += '?';
                    }
                }
                json += "\"";
            }
        }
        json += "]}";
        server_->send(200, "application/json", json);
    });

    // 崩溃现场读取（诊断用）：读 custom_crash_callback 写入 RTC 的寄存器快照
    server_->on("/api/crashdump", HTTP_GET, []() {
        CrashDumpRTC d;
        memset(&d, 0, sizeof(d));
        ESP.rtcUserMemoryRead(CRASH_DUMP_RTC_OFFSET, (uint32_t*)&d, sizeof(d));
        char json[512];
        int n = snprintf(json, sizeof(json),
            "{\"magic\":\"%08X\",\"reason\":%u,\"exccause\":%u,"
            "\"epc1\":\"%08X\",\"epc2\":\"%08X\",\"epc3\":\"%08X\","
            "\"excvaddr\":\"%08X\",\"depc\":\"%08X\",\"sp\":\"%08X\",\"stack\":[",
            (unsigned)d.magic, (unsigned)d.reason, (unsigned)d.exccause,
            (unsigned)d.epc1, (unsigned)d.epc2, (unsigned)d.epc3,
            (unsigned)d.excvaddr, (unsigned)d.depc, (unsigned)d.sp);
        if (n < 0) n = 0;
        if ((size_t)n >= sizeof(json)) n = (int)sizeof(json) - 1;
        for (int i = 0; i < 20 && n < (int)sizeof(json) - 16; i++) {
            int w = snprintf(json + n, sizeof(json) - (size_t)n, "%s\"%08X\"", i ? "," : "", (unsigned)d.stack[i]);
            if (w <= 0) break;
            size_t avail = sizeof(json) - 1 - (size_t)n;
            n += ((size_t)w > avail) ? (int)avail : w;
        }
        if (n < (int)sizeof(json) - 2) { json[n++] = ']'; json[n++] = '}'; json[n] = 0; }
        server_->send(200, "application/json", json);
    });

    // 请求级诊断日志读取（手机端卡死排查用）：见 log_req 打点
    server_->on("/api/reqlog", HTTP_GET, []() {
        String json = "{\"now\":" + String(millis()) + ",\"up\":" + String(millis() / 1000) +
                      ",\"rst\":\"" + ESP.getResetReason() + "\",\"e\":[";
        bool first = true;
        for (uint8_t i = 0; i < REQ_LOG_N; i++) {
            uint8_t idx = (req_log_idx + i) % REQ_LOG_N;
            if (req_log[idx].tag[0] == 0) continue;
            if (!first) json += ",";
            first = false;
            json += "{\"t\":" + String(req_log[idx].t) + ",\"tag\":\"" + req_log[idx].tag + "\"}";
        }
        json += "]}";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/meter", HTTP_GET, []() {
        String action = server_->arg("a");
        if (action == "on") {
            SY7T609::setEnabled(true);
        } else if (action == "off") {
            SY7T609::setEnabled(false);
        }
        String response = "{\"enabled\":" + String(SY7T609::isEnabled() ? "true" : "false") + "}";
        server_->send(200, "application/json", response);
    });

    // 电表校准 API（P1）
    // a=v&v=220.0   电压自动校准
    // a=i&v=4.545   电流自动校准
    // a=reset       恢复出厂校准
    // a=save        保存当前寄存器到芯片 flash
    // a=clear       清零电能计数器
    server_->on("/api/meter_calib", HTTP_GET, []() {
        String action = server_->arg("a");
        String response;
        if (SY7T609::isFlashMode()) {
            response = "{\"ok\":false,\"error\":\"flash mode\"}";
        } else if (!SY7T609::isReady()) {
            response = "{\"ok\":false,\"error\":\"meter not ready\"}";
        } else if (action == "v") {
            float v = server_->arg("v").toFloat();
            bool ok = SY7T609::calibrateVoltage(v);
            response = "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"voltage\"}";
        } else if (action == "i") {
            float i = server_->arg("v").toFloat();
            bool ok = SY7T609::calibrateCurrent(i);
            response = "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"current\"}";
        } else if (action == "reset") {
            bool ok = SY7T609::resetCalibration();
            response = "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"reset\"}";
        } else if (action == "save") {
            bool ok = SY7T609::saveCalibration();
            response = "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"save\"}";
        } else if (action == "clear") {
            bool ok = SY7T609::clearEnergyCounter();
            response = "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"clear\"}";
        } else {
            response = "{\"ok\":false,\"error\":\"invalid action\"}";
        }
        server_->send(200, "application/json", response);
    });

    // 版本与可用 OTA 空间查询：设备端 TLS 受 RAM 限制不可用，更新检测由前端浏览器直查
    // jsDelivr 多镜像 / GitHub API 后与 cur 比对，并可预校验 freeSpace
    server_->on("/api/checkupdate", HTTP_GET, []() {
        char buf[144];
        uint32_t freeSpace = (ESP.getFreeSketchSpace() - 0x1000u) & 0xFFFFF000u;
        snprintf(buf, sizeof(buf), "{\"ok\":true,\"cur\":\"%s\",\"freeSpace\":%u,\"chip\":\"esp8266\"}",
                 VERSION, (unsigned)freeSpace);
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/history", HTTP_GET, []() {
        String json = "{\"data\":[";
        for (int i = 0; i < 7; i++) {
            if (i > 0) json += ",";
            json += String(EnergyManager::getHistory(i), 2);
        }
        json += "],\"hh\":[";
        float hh[24];
        EnergyManager::getHourlySeries(hh);
        for (int i = 0; i < 24; i++) {
            if (i > 0) json += ",";
            json += String(hh[i] / 1000.0f, 4);  // Wh -> kWh
        }
        json += "]}";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/poweroff", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            bool en = (server_->arg("enabled") == "true");
            // 长通模式下拔除检测仍可用：判定为拔除时只关从继电器（主保持常开）
            GPIOManager::setPowerOffEnabled(en);
        }
        if (server_->hasArg("threshold")) {
            float th = server_->arg("threshold").toFloat();
            GPIOManager::setPowerOffThreshold(th);
        }
        char buf[128];
        snprintf(buf, sizeof(buf), "{\"enabled\":%s,\"threshold\":%.2f}",
            GPIOManager::isPowerOffEnabled() ? "true" : "false",
            GPIOManager::getPowerOffThreshold());
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/billing", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            bool en = (server_->arg("enabled") == "true");
            // 长通模式下计费供电不可用
            if (en && GPIOManager::isLatched()) {
                server_->send(200, "application/json", "{\"ok\":false,\"reason\":\"latch\"}");
                return;
            }
            GPIOManager::setBillingEnabled(en);
        }
        if (server_->hasArg("threshold")) {
            float th = server_->arg("threshold").toFloat();
            GPIOManager::setBillingThreshold(th);
        }
        if (server_->hasArg("money")) {
            float money = server_->arg("money").toFloat();
            GPIOManager::setBillingThresholdMoney(money);
        }
        if (server_->hasArg("time")) {
            long minutes = server_->arg("time").toInt();
            if (minutes < 1) minutes = 1;
            if (minutes > 65535) minutes = 65535;
            GPIOManager::setBillingThresholdTime((uint16_t)minutes);
        }
        if (server_->hasArg("mode")) {
            int mode = server_->arg("mode").toInt();
            if (mode >= 0 && mode <= 2) {
                GPIOManager::setBillingMode((GPIOManager::BillingMode)mode);
            }
        }
        char buf[256];
        snprintf(buf, sizeof(buf),
            "{\"enabled\":%s,\"mode\":%d,\"threshold\":%.2f,\"money\":%.2f,\"time\":%d,\"used\":%.2f,\"usedMoney\":%.2f,\"usedTime\":%u,\"stopReason\":%d,\"startEnergy\":%.2f,\"price\":%.2f}",
            GPIOManager::isBillingEnabled() ? "true" : "false",
            (int)GPIOManager::getBillingMode(),
            GPIOManager::getBillingThreshold(),
            GPIOManager::getBillingThresholdMoney(),
            GPIOManager::getBillingThresholdTime(),
            GPIOManager::getBillingUsedEnergy() / 1000.0f,
            GPIOManager::getBillingUsedMoney(),
            GPIOManager::getBillingUsedMinutes(),
            (int)GPIOManager::getBillingStopReason(),
            GPIOManager::getBillingStartEnergy() / 1000.0f,
            GPIOManager::getEnergyPrice());
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/billing", HTTP_POST, []() {
        if (server_->hasArg("price")) {
            float price = server_->arg("price").toFloat();
            if (price > 0 && price < 10) {
                GPIOManager::setEnergyPrice(price);
            }
        }
        if (server_->hasArg("mode")) {
            int mode = server_->arg("mode").toInt();
            if (mode >= 0 && mode <= 2) {
                GPIOManager::setBillingMode((GPIOManager::BillingMode)mode);
            }
        }
        if (server_->hasArg("money")) {
            float money = server_->arg("money").toFloat();
            GPIOManager::setBillingThresholdMoney(money);
        }
        if (server_->hasArg("time")) {
            long minutes = server_->arg("time").toInt();
            if (minutes < 1) minutes = 1;
            if (minutes > 65535) minutes = 65535;
            GPIOManager::setBillingThresholdTime((uint16_t)minutes);
        }
        if (server_->hasArg("threshold")) {
            float th = server_->arg("threshold").toFloat();
            GPIOManager::setBillingThreshold(th);
        }
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->on("/api/billing/history", HTTP_GET, []() {
        String json = "{\"ok\":true,\"history\":[";
        uint8_t count = GPIOManager::getBillingHistoryCount();
        for (uint8_t i = 0; i < count; i++) {
            GPIOManager::BillingRecord rec = GPIOManager::getBillingHistory(i);
            char item[128];
            snprintf(item, sizeof(item),
                "{\"startTime\":%u,\"usedEnergy\":%.2f,\"cost\":%.2f}%s",
                rec.startTime, rec.usedEnergyWh, rec.costCents / 100.0f,
                (i < count - 1) ? "," : "");
            json += item;
        }
        json += "]}";
        server_->send(200, "application/json", json);
    });

    // 浏览器校时入口：优先级低于 NTP。
    // - 已联网且 NTP 同步完成 → 拒绝（ok:false, reason:"ntp"）
    // - 离线 / NTP 不可达 → 采用（ok:true, reason:"browser"）
    // ?ts=<unix UTC 秒> 为校时；不带参数则查询当前时间源状态。
    server_->on("/api/time", HTTP_GET, []() {
        if (!server_->hasArg("ts")) {
            char buf[96];
            snprintf(buf, sizeof(buf),
                "{\"ok\":true,\"valid\":%s,\"src\":%d,\"age\":%lu,\"ntp\":%s}",
                TimeManager::isValid() ? "true" : "false",
                (int)TimeManager::source(),
                (unsigned long)TimeManager::syncAgeSec(),
                TimeManager::ntpAvailable() ? "true" : "false");
            server_->send(200, "application/json", buf);
            return;
        }
        time_t ts = (time_t)strtoul(server_->arg("ts").c_str(), nullptr, 10);
        const char* reason = "";
        bool ok = TimeManager::applyBrowserTime(ts, &reason);
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"ok\":%s,\"src\":%d,\"reason\":\"%s\"}",
                 ok ? "true" : "false", (int)TimeManager::source(), reason);
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/now", HTTP_GET, []() {
        time_t now = TimeManager::now();
        struct tm* timeinfo = localtime(&now);
        char buf[200];
        if (TimeManager::isValid() && timeinfo && timeinfo->tm_year >= 100) {
            snprintf(buf, sizeof(buf),
                "{\"ok\":true,\"hour\":%d,\"min\":%d,\"sec\":%d,"
                "\"str\":\"%02d:%02d\",\"tstr\":\"%02d:%02d:%02d\","
                "\"unix\":%lu,\"src\":%d,\"valid\":true,\"age\":%lu}",
                timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec,
                timeinfo->tm_hour, timeinfo->tm_min,
                timeinfo->tm_hour, timeinfo->tm_min, timeinfo->tm_sec,
                (unsigned long)now, (int)TimeManager::source(),
                (unsigned long)TimeManager::syncAgeSec());
        } else {
            snprintf(buf, sizeof(buf),
                "{\"ok\":false,\"str\":\"--:--\",\"tstr\":\"--:--:--\","
                "\"unix\":0,\"src\":%d,\"valid\":false,\"age\":0}",
                (int)TimeManager::source());
        }
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/wifidetect", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            bool en = (server_->arg("enabled") == "true");
            // 长通模式下人来上电不可用（配置仍可保存，但主循环跳过扫描）
            if (en && GPIOManager::isLatched()) {
                server_->send(200, "application/json", "{\"ok\":false,\"reason\":\"latch\"}");
                return;
            }
            GPIOManager::setWiFiDetectEnabled(en);
        }
        if (server_->hasArg("target")) {
            GPIOManager::setWiFiDetectTarget(server_->arg("target").c_str());
        }
        if (server_->hasArg("timeout")) {
            GPIOManager::setWiFiDetectTimeout(server_->arg("timeout").toInt());
        }
        if (server_->hasArg("linkTimer")) {
            GPIOManager::setWiFiDetectLinkTimer(server_->arg("linkTimer") == "true");
        }
        if (server_->hasArg("rssi")) {
            GPIOManager::setWiFiDetectRssiThreshold(server_->arg("rssi").toInt());
        }
        if (server_->hasArg("scanSpeed")) {
            GPIOManager::setWiFiDetectScanSpeed((uint8_t)server_->arg("scanSpeed").toInt());
        }
        if (server_->hasArg("onlyMaster")) {
            GPIOManager::setWiFiDetectRelayOnlyMaster(server_->arg("onlyMaster") == "true");
        }
        char buf[300];
        String escTarget = jsonEscape(GPIOManager::getWiFiDetectTarget().c_str());
        snprintf(buf, sizeof(buf), "{\"enabled\":%s,\"target\":\"%s\",\"timeout\":%d,\"linkTimer\":%s,\"rssi\":%d,\"scanSpeed\":%d,\"mac\":\"%s\",\"present\":%s,\"powerCheck\":%s,\"onlyMaster\":%s}",
            GPIOManager::isWiFiDetectEnabled() ? "true" : "false",
            escTarget.c_str(),
            GPIOManager::getWiFiDetectTimeout(),
            GPIOManager::isWiFiDetectLinkTimer() ? "true" : "false",
            GPIOManager::getWiFiDetectRssiThreshold(),
            GPIOManager::getWiFiDetectScanSpeed(),
            GPIOManager::getWiFiDetectMac().c_str(),
            GPIOManager::isWiFiDetectPresent() ? "true" : "false",
            GPIOManager::isWiFiDetectPowerChecking() ? "true" : "false",
            GPIOManager::getWiFiDetectRelayOnlyMaster() ? "true" : "false");
        server_->send(200, "application/json", buf);
    });

    server_->on("/api/button_detect", HTTP_GET, []() {
        if (server_->hasArg("enabled")) {
            GPIOManager::setButtonDetectEnabled(server_->arg("enabled") == "true");
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "{\"enabled\":%s}",
            GPIOManager::isButtonDetectEnabled() ? "true" : "false");
        server_->send(200, "application/json", buf);
    });

    // 扫描 WiFi 网络（异步扫描 + 合理让出 CPU 与喂狗，使用静态定长数组避免 4KB CONT 栈溢出）
    server_->on("/api/scan", HTTP_GET, []() {
        // STA 正在连接路由器时避免调用 scanNetworks 打断连接握手
        if (WiFiManager::isConnecting()) {
            server_->send(200, "application/json", "[]");
            return;
        }
        int8_t scanStatus = WiFi.scanComplete();
        if (scanStatus == WIFI_SCAN_RUNNING) {
            unsigned long scanStart = millis();
            while ((scanStatus = WiFi.scanComplete()) == WIFI_SCAN_RUNNING) {
                delay(20);
                GPIOManager::handleEnablePulse();
                ESP.wdtFeed();
                if (millis() - scanStart > 6000UL) {
                    server_->send(200, "application/json", "[]");
                    return;
                }
            }
        } else if (scanStatus < 0) {
            ESP.wdtFeed();
            int8_t started = WiFi.scanNetworks(true, false);
            if (started != WIFI_SCAN_RUNNING) {
                server_->send(200, "application/json", "[]");
                return;
            }
            unsigned long scanStart = millis();
            while ((scanStatus = WiFi.scanComplete()) == WIFI_SCAN_RUNNING) {
                delay(20);
                GPIOManager::handleEnablePulse();
                ESP.wdtFeed();
                if (millis() - scanStart > 6000UL) {
                    server_->send(200, "application/json", "[]");
                    return;
                }
            }
        }

        if (scanStatus < 0) {
            WiFi.scanDelete();
            server_->send(200, "application/json", "[]");
            return;
        }

        int n = scanStatus;
        struct ScanAP { char ssid[33]; int16_t rssi; bool enc; };
        std::unique_ptr<ScanAP[]> aps(new (std::nothrow) ScanAP[24]);
        if (!aps) {
            WiFi.scanDelete();
            server_->send(503, "application/json", "[]");
            return;
        }
        int apCount = 0;
        for (int i = 0; i < n && apCount < 24; i++) {
            String ssid = WiFi.SSID(i);
            if (ssid.length() == 0) continue;
            int16_t rssi = (int16_t)WiFi.RSSI(i);
            bool enc = (WiFi.encryptionType(i) != ENC_TYPE_NONE);
            bool found = false;
            for (int j = 0; j < apCount; j++) {
                if (strncmp(aps[j].ssid, ssid.c_str(), 32) == 0) {
                    found = true;
                    if (rssi > aps[j].rssi) {
                        aps[j].rssi = rssi;
                        aps[j].enc = enc;
                    }
                    break;
                }
            }
            if (!found) {
                strncpy(aps[apCount].ssid, ssid.c_str(), 32);
                aps[apCount].ssid[32] = '\0';
                aps[apCount].rssi = rssi;
                aps[apCount].enc = enc;
                apCount++;
            }
        }
        WiFi.scanDelete();

        String json;
        json.reserve(apCount * 48 + 8);
        json = "[";
        for (int i = 0; i < apCount; i++) {
            if (i > 0) json += ",";
            json += "{\"ssid\":\"";
            json += jsonEscape(aps[i].ssid);
            json += "\",\"rssi\":";
            json += String(aps[i].rssi);
            json += ",\"enc\":";
            json += (aps[i].enc ? "true" : "false");
            json += "}";
        }
        json += "]";
        server_->send(200, "application/json", json);
    });

    server_->on("/api/reset_energy", HTTP_POST, []() {
        EnergyManager::reset();
        // 计费会话和历史记录同时清零
        GPIOManager::setBillingStartEnergy(0);
        EEPROM.write(EEPROM_BILLING_HISTORY_COUNT_ADDR, 0);
        for (int i = 0; i < EEPROM_BILLING_HISTORY_MAX * EEPROM_BILLING_RECORD_SIZE; i++) {
            EEPROM.write(EEPROM_BILLING_HISTORY_ADDR + i, 0);
        }
        EEPROM.commit();
        server_->send(200, "application/json", "{\"ok\":true}");
    });

    server_->onNotFound([]() {
        // Captive Portal：仅当请求来自 SoftAP 接口时重定向到 AP 配置页；
        // STA 局域网访问未知路径（如 /favicon.ico）直接返回 404，避免误跳 192.168.4.1 卡死浏览器。
        IPAddress apIP = WiFi.softAPIP();
        IPAddress localIP = server_->client().localIP();
        if ((WiFi.getMode() & WIFI_AP) && apIP[0] != 0 && localIP == apIP) {
            String portalUrl = String("http://") + apIP.toString() + "/";
            server_->sendHeader("Location", portalUrl, true);
            server_->send(302, "text/plain", "");
            return;
        }
        server_->send(404, "text/plain", "Not Found");
    });

    server_->begin();
    DBG_PRINTF("[Web] Server started on port %d\n", WEB_SERVER_PORT);
    DBG_PRINTF("[OTA] Update endpoint: /update (user:admin pass:admin)\n");
}

void WebConfigServer::handle() {
    // 每次循环处理多个 DNS/Web 请求，降低高并发或慢客户端场景下的超时概率
    if (dnsServer_) {
        for (int i = 0; i < 4; i++) {
            dnsServer_->processNextRequest();
        }
    }
    WiFiManager::updateMDNS();  // Web 请求前让 mDNS 有机会响应查询
    // P0: 标记 Web 请求处理中，主循环检测到此标志时跳过 SY7T609 读取等阻塞操作
    // 50ms 超时保护（在 isWebRequestActive 中实现）防止死锁
    markWebRequestStart();
    for (int i = 0; i < 2; i++) {
        server_->handleClient();
    }
    markWebRequestEnd();
    WiFiManager::updateMDNS();  // Web 请求后再次响应，避免长请求期间 mDNS 查询超时
}

void WebConfigServer::setSaveCallback(void (*callback)(const char*, const char*)) {
    save_callback_ = callback;
}