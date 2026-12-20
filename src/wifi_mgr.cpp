#include "wifi_mgr.h"
#include "log_buffer.h"
#include "config.h"
#include "gpio_mgr.h"
#include "time_mgr.h"
#include "mdns_responder.h"
#include "ota_mgr.h"
#include "web_config.h"
#include <EEPROM.h>

WiFiManager::WiFiState WiFiManager::state_ = WiFiManager::STATE_IDLE;
unsigned long WiFiManager::connection_start_time_ = 0;
unsigned long WiFiManager::last_reconnect_attempt_ = 0;
int WiFiManager::connection_failures_ = 0;
bool WiFiManager::is_connecting_ = false;
bool WiFiManager::sta_connect_pending_ = false;
bool WiFiManager::mdns_started_ = false;
bool WiFiManager::auto_close_ap_ = false;
bool WiFiManager::ap_closed_by_auto_ = false;
bool WiFiManager::tx_power_limited_ = false;
unsigned long WiFiManager::sta_connected_time_ = 0;
unsigned long WiFiManager::last_sleep_update_ = 0;
unsigned long WiFiManager::last_rssi_check_ = 0;
unsigned long WiFiManager::last_idle_retry_ = 0;
WiFiSleepType WiFiManager::current_sleep_mode_ = WIFI_NONE_SLEEP;
unsigned long WiFiManager::last_activity_ms_ = 0;
bool WiFiManager::mdns_always_ = false;
WiFiManager::PowerMode WiFiManager::power_mode_ = WiFiManager::PWR_BALANCED;
// P1: 动态功率提升状态
float WiFiManager::current_tx_power_ = 14.0f;          // 默认 14dBm
unsigned long WiFiManager::power_boost_until_ = 0;      // 0=未提升

static char saved_ssid_[33] = {0};
static char saved_password_[65] = {0};
static String ap_ssid_ = "PowerStrip";

#define EEPROM_SSID_ADDR     0
#define EEPROM_PASS_ADDR     64
#define EEPROM_MAGIC         0xAB
#define EEPROM_MAGIC_ADDR    258
#define EEPROM_AP_PASS_ADDR  259
#define EEPROM_AP_MAGIC      0xCA
#define EEPROM_SIZE          1024
#define WIFI_CONNECT_TIMEOUT 8000
#define RECONNECT_INTERVAL   5000
#define IDLE_RETRY_INTERVAL  60000
#define MAX_RECONNECT_ATTEMPTS 3

void WiFiManager::init() {
    buildAPSSID();

    // 读取 STA 连接后自动关闭 AP 开关（性能常醒模式下由该开关控制；均衡/极致省电模式会自动管理 AP）
    auto_close_ap_ = (EEPROM.read(EEPROM_AUTO_CLOSE_AP_ADDR) == 0x01);
    // 读取省电档位（0=常醒, 1=均衡[默认], 2=极致）
    uint8_t pmRaw = EEPROM.read(EEPROM_POWER_MODE_ADDR);
    if (pmRaw <= (uint8_t)PWR_ULTRA) {
        power_mode_ = (PowerMode)pmRaw;
    } else {
        power_mode_ = PWR_BALANCED;
    }
    mdns_always_ = (power_mode_ == PWR_PERFORMANCE);
    ap_closed_by_auto_ = false;
    sta_connected_time_ = 0;
    last_activity_ms_ = millis();
    last_rssi_check_ = 0;
    last_idle_retry_ = 0;

    // 读取 WiFi 发射功率限制开关（默认不限制）
    tx_power_limited_ = (EEPROM.read(EEPROM_WIFI_TX_POWER_LIMIT_ADDR) == 0x01);

    // 设置 DHCP 主机名：与 mDNS 自定义域名保持一致（默认 power）
    String host = getHostname();
    WiFi.hostname(host);
    WiFi.mode(WIFI_AP_STA);
    // 启动阶段保持 NONE_SLEEP，后续统一由 updateSleepMode 协调
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    current_sleep_mode_ = WIFI_NONE_SLEEP;
    // 关闭 SDK 自动连接与持久化，避免后台自动写 flash/重连与手动逻辑冲突导致看门狗卡死
    WiFi.setAutoConnect(false);
    WiFi.persistent(false);
    // 启动功率 14dBm：确保能连上路由器
    WiFi.setOutputPower(14.0);
    current_tx_power_ = 14.0f;

    // 读取 AP 密码
    String apPass = getAPPassword();
    if (apPass.length() >= 8) {
        WiFi.softAP(ap_ssid_.c_str(), apPass.c_str());
    } else {
        WiFi.softAP(ap_ssid_.c_str(), "");  // 开放热点
    }

    // 等待 AP 就绪，缩短单次 delay 并在期间让出 CPU，避免 setup 阶段看门狗超时
    for (int i = 0; i < 6; i++) {
        yield();
        delay(100);
        ESP.wdtFeed();
    }

    // 初始化 LED 状态
    GPIOManager::setRedMode(GPIOManager::LED_BLINK);

    DBG_SERIAL_PRINTF("[WiFi] AP started: %s (SSID: %s, host: %s)%s\n",
        WiFi.softAPIP().toString().c_str(),
        ap_ssid_.c_str(),
        host.c_str(),
        apPass.length() >= 8 ? " (password protected)" : " (open)");

    // mDNS responder 立即启动：AP-only 配网场景下 power.local 也能解析；
    // STA 连接成功后的 rebind 由 handle() 触发
    startMDNS();

    // 仅标记待连接，实际连接在 handle() 中进行，避免阻塞 AP 响应
    if (loadConfig()) {
        DBG_SERIAL_PRINTF("[WiFi] Loaded config for SSID: %s\n", saved_ssid_);
        state_ = STATE_CONNECTING;
        connection_start_time_ = millis();
        is_connecting_ = true;
        sta_connect_pending_ = true;  // 标记待连接，在 handle() 中处理
    } else {
        DBG_SERIAL_PRINTF("[WiFi] No saved config, AP only mode\n");
        state_ = STATE_IDLE;
        GPIOManager::setRedMode(GPIOManager::LED_OFF);
    }
}

// 根据 RSSI 计算目标发射功率，加入滞回（hysteresis）避免在阈值边界抖动
static float computeTargetTxPower(int rssi, float current_power, bool limited) {
    const int HYSTERESIS_DB = 3;
    float max_weak = limited ? 12.0f : 14.0f;

    if (current_power <= 4.0f) {
        // 当前 4dBm：RSSI 变差到 -43 以下才升功率，变差到 -63 以下直接升到最高档
        if (rssi <= -60 - HYSTERESIS_DB) {
            return max_weak;
        }
        if (rssi <= -40 - HYSTERESIS_DB) {
            return 8.0f;
        }
        return 4.0f;
    } else if (current_power <= 8.0f) {
        // 当前 8dBm：RSSI 变好到 -37 以上才降级，变差到 -63 以下才继续升级
        if (rssi > -40 + HYSTERESIS_DB) {
            return 4.0f;
        } else if (rssi <= -60 - HYSTERESIS_DB) {
            return max_weak;
        }
        return 8.0f;
    } else {
        // 当前 12/14dBm：RSSI 变好到 -57 以上才降级，变好到 -37 以上降到 4dBm
        if (rssi > -40 + HYSTERESIS_DB) {
            return 4.0f;
        }
        if (rssi > -60 + HYSTERESIS_DB) {
            return 8.0f;
        }
        return max_weak;
    }
}

void WiFiManager::handle() {
    yield();  // 每次调用都让出 CPU，处理后台任务

    // 处理待连接的 STA 连接（非阻塞）
    if (sta_connect_pending_) {
        sta_connect_pending_ = false;
        WiFi.hostname(getHostname());
        WiFi.begin(saved_ssid_, saved_password_);
        DBG_SERIAL_PRINTF("[WiFi] Starting STA connection to: %s\n", saved_ssid_);
        yield();  // 让出 CPU，确保 WiFi.begin() 能正常执行
    }

    // 动态调整 WiFi sleep 模式，平衡响应速度与功耗
    updateSleepMode();

    // mDNS 查询响应需及时处理，独立于 STA 状态调用（Web 请求间隙也由外部 updateMDNS 兜底）
    MDNSResponder::handle();

    if (state_ == STATE_CONNECTED) {
        unsigned long now = millis();
        // 每 5 秒检查一次 RSSI，避免每毫秒高频调用 SDK wifi_station_get_rssi()
        if (power_boost_until_ == 0 && (now - last_rssi_check_ >= 5000)) {
            last_rssi_check_ = now;
            int rssi = WiFi.RSSI();
            // 过滤 SDK 异常返回值（如扫描/断开瞬间返回 31 或 0）
            if (rssi < 0 && rssi >= -100) {
                float target_power = computeTargetTxPower(rssi, current_tx_power_, tx_power_limited_);
                if (target_power != current_tx_power_) {
                    WiFi.setOutputPower(target_power);
                    current_tx_power_ = target_power;
                    DBG_SERIAL_PRINTF("[WiFi] TX power adjusted to %.1fdBm (RSSI %d)\n", target_power, rssi);
                }
            }
        }

        // 均衡/极致省电模式要求关闭 SoftAP 切为纯 STA 才能进入 Modem/Light-sleep；
        // STA 断开时 restartAP() 会立即恢复热点，不丢失配网能力。
        bool shouldAutoCloseAp = auto_close_ap_ || (power_mode_ != PWR_PERFORMANCE);
        if (shouldAutoCloseAp && !ap_closed_by_auto_ && (WiFi.getMode() & WIFI_AP)) {
            if (WiFi.softAPgetStationNum() > 0) {
                // 有客户端连着 AP 时推迟关闭，避免打断配网或访问
                sta_connected_time_ = millis();
            } else {
                unsigned long apGraceMs = (power_mode_ == PWR_ULTRA) ? 60000UL
                                        : (power_mode_ == PWR_BALANCED ? 120000UL : 300000UL);
                if (sta_connected_time_ == 0) {
                    sta_connected_time_ = millis();
                    DBG_SERIAL_PRINTF("[WiFi] Auto-close AP timer started (%lus window)\n", apGraceMs / 1000UL);
                } else if (millis() - sta_connected_time_ >= apGraceMs) {
                    stopAP();
                    last_sleep_update_ = 0;  // AP 关闭后立即评估进入休眠
                }
            }
        }
    }

    switch (state_) {
        case STATE_CONNECTING:
            if (WiFi.status() == WL_CONNECTED) {
                state_ = STATE_CONNECTED;
                is_connecting_ = false;
                connection_failures_ = 0;
                sta_connected_time_ = millis();
                noteActivity();
                DBG_SERIAL_PRINTF("[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
                GPIOManager::setRedMode(GPIOManager::LED_OFF);
                TimeManager::onNetworkUp();  // 联网成功：触发 NTP 自动校时
                startMDNS();
            } else if (millis() - connection_start_time_ > WIFI_CONNECT_TIMEOUT) {
                DBG_SERIAL_PRINTF("[WiFi] Connection timeout\n");
                is_connecting_ = false;
                connection_failures_++;
                if (connection_failures_ >= MAX_RECONNECT_ATTEMPTS) {
                    DBG_SERIAL_PRINTF("[WiFi] Max reconnect attempts reached, will retry periodically\n");
                    state_ = STATE_IDLE;
                    last_idle_retry_ = millis();
                    GPIOManager::setRedMode(GPIOManager::LED_BLINK);
                } else {
                    DBG_SERIAL_PRINTF("[WiFi] Will retry... attempt %d/%d\n", connection_failures_ + 1, MAX_RECONNECT_ATTEMPTS);
                    state_ = STATE_DISCONNECTED;
                    last_reconnect_attempt_ = millis();
                }
                yield();
            }
            break;

        case STATE_CONNECTED:
            if (WiFi.status() != WL_CONNECTED) {
                state_ = STATE_DISCONNECTED;
                last_reconnect_attempt_ = millis();
                DBG_SERIAL_PRINTF("[WiFi] Disconnected!\n");
                GPIOManager::setRedMode(GPIOManager::LED_BLINK);
                TimeManager::onNetworkDown();  // 离线：本地时钟继续走，允许浏览器校时
                // 仅重绑而非 stop，确保 AP 模式下的 power.local 持续可用
                if (mdns_started_) {
                    MDNSResponder::rebind();
                }
            }
            break;

        case STATE_DISCONNECTED:
            if (WiFi.status() == WL_CONNECTED) {
                state_ = STATE_CONNECTED;
                connection_failures_ = 0;
                sta_connected_time_ = millis();
                noteActivity();
                GPIOManager::setRedMode(GPIOManager::LED_OFF);
                DBG_SERIAL_PRINTF("[WiFi] Reconnected! IP: %s\n", WiFi.localIP().toString().c_str());
                TimeManager::onNetworkUp();
                startMDNS();
            } else if (ap_closed_by_auto_) {
                // AP 之前被自动关闭，现在 STA 断开，恢复 AP 以便重新配网
                restartAP();
            } else if (millis() - last_reconnect_attempt_ > RECONNECT_INTERVAL) {
                if (connection_failures_ < MAX_RECONNECT_ATTEMPTS) {
                    DBG_SERIAL_PRINTF("[WiFi] Attempting reconnect %d/%d...\n", connection_failures_ + 1, MAX_RECONNECT_ATTEMPTS);
                    state_ = STATE_CONNECTING;
                    connection_start_time_ = millis();
                    is_connecting_ = true;
                    WiFi.hostname(getHostname());
                    WiFi.begin(saved_ssid_, saved_password_);
                    yield();
                } else {
                    state_ = STATE_IDLE;
                    last_idle_retry_ = millis();
                    DBG_SERIAL_PRINTF("[WiFi] Max attempts reached, entering slow retry mode\n");
                }
            }
            break;

        case STATE_IDLE:
            if (WiFi.status() == WL_CONNECTED) {
                state_ = STATE_CONNECTED;
                connection_failures_ = 0;
                sta_connected_time_ = millis();
                noteActivity();
                GPIOManager::setRedMode(GPIOManager::LED_OFF);
                TimeManager::onNetworkUp();
                startMDNS();
            } else if (saved_ssid_[0] != '\0' &&
                       WiFi.softAPgetStationNum() == 0 &&
                       millis() - last_idle_retry_ >= IDLE_RETRY_INTERVAL) {
                // 路由器重启后自动恢复重连（仅无 AP 配网客户端时，避免干扰配网）
                last_idle_retry_ = millis();
                connection_failures_ = 0;
                state_ = STATE_CONNECTING;
                connection_start_time_ = millis();
                is_connecting_ = true;
                DBG_SERIAL_PRINTF("[WiFi] Periodic reconnect attempt to: %s\n", saved_ssid_);
                WiFi.hostname(getHostname());
                WiFi.begin(saved_ssid_, saved_password_);
                yield();
            }
            break;

        default:
            break;
    }
}

bool WiFiManager::isConnected() {
    return state_ == STATE_CONNECTED;
}

bool WiFiManager::isConnecting() {
    return is_connecting_ || sta_connect_pending_ || (state_ == STATE_CONNECTING);
}

void WiFiManager::saveConfig(const char* ssid, const char* password) {
    size_t ssidLen = strlen(ssid);
    size_t passLen = strlen(password);
    if (ssidLen > 31) ssidLen = 31;
    if (passLen > 63) passLen = 63;

    memcpy(saved_ssid_, ssid, ssidLen);
    saved_ssid_[ssidLen] = 0;
    memcpy(saved_password_, password, passLen);
    saved_password_[passLen] = 0;

    for (size_t i = 0; i < 32; i++) {
        EEPROM.write(EEPROM_SSID_ADDR + i, (i < ssidLen) ? ssid[i] : 0);
    }
    for (size_t i = 0; i < 64; i++) {
        EEPROM.write(EEPROM_PASS_ADDR + i, (i < passLen) ? password[i] : 0);
    }
    EEPROM.write(EEPROM_MAGIC_ADDR, EEPROM_MAGIC);
    EEPROM.commit();

    DBG_SERIAL_PRINTF("[WiFi] Config saved: %s\n", ssid);

    // 尝试立即连接
    noteActivity();
    state_ = STATE_CONNECTING;
    connection_start_time_ = millis();
    is_connecting_ = true;
    connection_failures_ = 0;
    WiFi.hostname(getHostname());
    WiFi.begin(saved_ssid_, saved_password_);
}

bool WiFiManager::loadConfig() {
    if (EEPROM.read(EEPROM_MAGIC_ADDR) != EEPROM_MAGIC) {
        return false;
    }

    for (int i = 0; i < 32; i++) {
        saved_ssid_[i] = EEPROM.read(EEPROM_SSID_ADDR + i);
    }
    saved_ssid_[32] = 0;

    for (int i = 0; i < 64; i++) {
        saved_password_[i] = EEPROM.read(EEPROM_PASS_ADDR + i);
    }
    saved_password_[64] = 0;

    if (strlen(saved_ssid_) == 0) {
        return false;
    }

    return true;
}

void WiFiManager::reset() {
    EEPROM.write(EEPROM_MAGIC_ADDR, 0);
    GPIOManager::requestEEPROMCommit();
    memset(saved_ssid_, 0, sizeof(saved_ssid_));
    memset(saved_password_, 0, sizeof(saved_password_));
    WiFi.disconnect();
    DBG_SERIAL_PRINTF("[WiFi] Config reset\n");
}

void WiFiManager::saveAPPassword(const char* password) {
    if (password == nullptr || strlen(password) == 0) {
        EEPROM.write(EEPROM_AP_PASS_ADDR, 0);
        WiFi.softAPdisconnect();
        WiFi.softAP(ap_ssid_.c_str(), "");
    } else {
        EEPROM.write(EEPROM_AP_PASS_ADDR, EEPROM_AP_MAGIC);
        size_t len = strlen(password);
        if (len > 22) len = 22;
        for (size_t i = 0; i < 22; i++) {
            EEPROM.write(EEPROM_AP_PASS_ADDR + 1 + i, i < len ? password[i] : 0);
        }
        String newPass(password);
        WiFi.softAPdisconnect();
        WiFi.softAP(ap_ssid_.c_str(), newPass.c_str());
    }
    EEPROM.commit();
    if (mdns_started_) MDNSResponder::rebind();
    DBG_SERIAL_PRINTF("[WiFi] AP password updated\n");
}

String WiFiManager::getAPPassword() {
    if (EEPROM.read(EEPROM_AP_PASS_ADDR) != EEPROM_AP_MAGIC) {
        return "";  // 无密码
    }

    char buf[23] = {0};
    int len = 0;
    for (int i = 0; i < 22; i++) {
        char c = EEPROM.read(EEPROM_AP_PASS_ADDR + 1 + i);
        if (c >= 32 && c <= 126) {
            buf[len++] = c;
        } else {
            break;
        }
    }
    buf[len] = '\0';
    return String(buf);
}

String WiFiManager::getCurrentSSID() {
    if (WiFi.status() == WL_CONNECTED) {
        return WiFi.SSID();
    }
    return "";
}

int WiFiManager::getCurrentRSSI() {
    if (WiFi.status() == WL_CONNECTED) {
        return WiFi.RSSI();
    }
    return -999;
}

void WiFiManager::buildAPSSID() {
    uint8_t suffix = EEPROM.read(EEPROM_AP_SUFFIX_ADDR);
    if (suffix > 0 && suffix <= 254) {
        ap_ssid_ = "PowerStrip-" + String(suffix);
    } else {
        ap_ssid_ = "PowerStrip";
    }
}

String WiFiManager::getAPSuffix() {
    return String(EEPROM.read(EEPROM_AP_SUFFIX_ADDR));
}

void WiFiManager::setAPSuffix(const char* suffix) {
    int val = atoi(suffix);
    if (val < 0) val = 0;
    if (val > 255) val = 255;
    EEPROM.write(EEPROM_AP_SUFFIX_ADDR, (uint8_t)val);
    EEPROM.commit();
    buildAPSSID();
    String apPass = getAPPassword();
    WiFi.softAPdisconnect();
    if (apPass.length() >= 8) {
        WiFi.softAP(ap_ssid_.c_str(), apPass.c_str());
    } else {
        WiFi.softAP(ap_ssid_.c_str(), "");
    }
    if (mdns_started_) MDNSResponder::rebind();
    DBG_SERIAL_PRINTF("[WiFi] AP suffix set to %d, SSID: %s\n", val, ap_ssid_.c_str());
}

String WiFiManager::getMDNSHostname() {
    return getHostname();
}

String WiFiManager::getHostname() {
    if (EEPROM.read(EEPROM_HOSTNAME_MAGIC_ADDR) != EEPROM_HOSTNAME_MAGIC) {
        return "power";
    }
    uint8_t len = EEPROM.read(EEPROM_HOSTNAME_LEN_ADDR);
    if (len == 0 || len > EEPROM_HOSTNAME_MAX_LEN) {
        return "power";
    }
    char buf[EEPROM_HOSTNAME_MAX_LEN + 1] = {0};
    for (uint8_t i = 0; i < len; i++) {
        char c = (char)EEPROM.read(EEPROM_HOSTNAME_ADDR + i);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
            buf[i] = c;
        } else {
            return "power";
        }
    }
    buf[len] = '\0';
    return String(buf);
}

bool WiFiManager::setHostname(const char* hostname) {
    if (hostname == nullptr) {
        return false;
    }
    size_t len = strlen(hostname);
    if (len < 1 || len > EEPROM_HOSTNAME_MAX_LEN) {
        return false;
    }
    char first = hostname[0];
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) {
        return false;
    }
    char last = hostname[len - 1];
    if (last == '-') {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = hostname[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }

    EEPROM.write(EEPROM_HOSTNAME_MAGIC_ADDR, EEPROM_HOSTNAME_MAGIC);
    EEPROM.write(EEPROM_HOSTNAME_LEN_ADDR, (uint8_t)len);
    for (size_t i = 0; i < len; i++) {
        EEPROM.write(EEPROM_HOSTNAME_ADDR + i, hostname[i]);
    }
    EEPROM.commit();

    WiFi.hostname(hostname);
    if (mdns_started_) {
        startMDNS();
    }
    return true;
}

void WiFiManager::resetHostname() {
    EEPROM.write(EEPROM_HOSTNAME_MAGIC_ADDR, 0);
    EEPROM.commit();
    WiFi.hostname("power");
    if (mdns_started_) {
        startMDNS();
    }
}

void WiFiManager::startMDNS() {
    MDNSResponder::start();
    mdns_started_ = MDNSResponder::running();
}

void WiFiManager::updateMDNS() {
    MDNSResponder::handle();
}

void WiFiManager::noteActivity() {
    last_activity_ms_ = millis();
    // 处于 Modem/Light-sleep 时立即同步唤醒回 NONE_SLEEP，确保后续 TCP/HTTP/按键零额外延迟
    if (current_sleep_mode_ != WIFI_NONE_SLEEP) {
        WiFi.setSleepMode(WIFI_NONE_SLEEP);
        current_sleep_mode_ = WIFI_NONE_SLEEP;
        last_sleep_update_ = last_activity_ms_;
    }
}

bool WiFiManager::isRecentlyActive() {
    if (last_activity_ms_ == 0) return false;
    unsigned long windowMs = (power_mode_ == PWR_ULTRA) ? 30000UL : 60000UL;
    return (unsigned long)(millis() - last_activity_ms_) < windowMs;
}

bool WiFiManager::isAPActive() {
    return (WiFi.getMode() & WIFI_AP) != 0;
}

WiFiManager::PowerMode WiFiManager::getPowerMode() {
    return power_mode_;
}

void WiFiManager::setPowerMode(PowerMode mode) {
    if ((uint8_t)mode > (uint8_t)PWR_ULTRA) {
        mode = PWR_BALANCED;
    }
    power_mode_ = mode;
    mdns_always_ = (mode == PWR_PERFORMANCE);
    EEPROM.write(EEPROM_POWER_MODE_ADDR, (uint8_t)mode);
    EEPROM.write(EEPROM_MDNS_ALWAYS_ADDR, mdns_always_ ? 0x01 : 0x00);
    EEPROM.commit();
    DBG_SERIAL_PRINTF("[WiFi] Power mode set to %d (%s)\n", (int)mode,
        mode == PWR_PERFORMANCE ? "performance" : (mode == PWR_BALANCED ? "balanced" : "ultra"));

    if (mode == PWR_PERFORMANCE && ap_closed_by_auto_ && !auto_close_ap_) {
        restartAP();
    }
    last_sleep_update_ = 0;
    updateSleepMode();
}

unsigned long WiFiManager::recommendedLoopDelayMs() {
    if (current_sleep_mode_ == WIFI_LIGHT_SLEEP) return 100;
    if (current_sleep_mode_ == WIFI_MODEM_SLEEP) return 20;
    return 1;
}

bool WiFiManager::isMdnsAlways() {
    return power_mode_ == PWR_PERFORMANCE;
}

void WiFiManager::setMdnsAlways(bool enabled) {
    if (enabled) {
        setPowerMode(PWR_PERFORMANCE);
    } else if (power_mode_ == PWR_PERFORMANCE) {
        setPowerMode(PWR_BALANCED);
    }
}

unsigned long WiFiManager::idleSeconds() {
    if (last_activity_ms_ == 0) return 0;
    return (unsigned long)((millis() - last_activity_ms_) / 1000UL);
}

// 自适应休眠（由 updateSleepMode 作为唯一真源控制 WiFi sleep）
void WiFiManager::updateSleepMode() {
    if (millis() - last_sleep_update_ < 1000) {
        return;
    }
    last_sleep_update_ = millis();

    WiFiSleepType target = WIFI_NONE_SLEEP;
    // ESP8266 硬件要求纯 STA（SoftAP 关闭）下 Modem-sleep / Light-sleep 才能生效
    bool canSleep = (power_mode_ != PWR_PERFORMANCE) &&
                    (state_ == STATE_CONNECTED) &&
                    (WiFi.status() == WL_CONNECTED) &&
                    ((WiFi.getMode() & WIFI_AP) == 0) &&
                    !isRecentlyActive() &&
                    (WiFi.scanComplete() != WIFI_SCAN_RUNNING) &&
                    !OTAManager::isUpdating() &&
                    !WebConfigServer::isOtaUpdating() &&
                    !GPIOManager::isEnablePulseActive();

    if (canSleep) {
        target = (power_mode_ == PWR_ULTRA) ? WIFI_LIGHT_SLEEP : WIFI_MODEM_SLEEP;
    }

    if (target != current_sleep_mode_) {
        if (target == WIFI_NONE_SLEEP) {
            WiFi.setSleepMode(WIFI_NONE_SLEEP);
        } else {
            // MIN_SLEEP_T（listenInterval=0）：每个 DTIM 醒来接收广播/组播，
            // 兼顾超低功耗与 power.local (mDNS/LLMNR) 及 MQTT 稳定可达
            WiFi.setSleepMode(target, 0);
        }
        current_sleep_mode_ = target;
        const char* name = (target == WIFI_NONE_SLEEP) ? "NONE"
                         : (target == WIFI_LIGHT_SLEEP ? "LIGHT" : "MODEM");
        DBG_SERIAL_PRINTF("[WiFi] Sleep mode switched to %s\n", name);
        log_buffer_printf_force("[PWR] wifi sleep=%s idle=%lus",
            name, last_activity_ms_ ? (unsigned long)((millis() - last_activity_ms_) / 1000UL) : 0UL);
    }
}

void WiFiManager::stopAP() {
    if ((WiFi.getMode() & WIFI_AP) == 0) return;
    WiFi.softAPdisconnect(false);
    WiFi.mode(WIFI_STA);
    ap_closed_by_auto_ = true;
    if (mdns_started_) MDNSResponder::rebind();
    DBG_SERIAL_PRINTF("[WiFi] AP auto-closed, STA mode only\n");
}

void WiFiManager::restartAP() {
    if ((WiFi.getMode() & WIFI_AP) != 0) return;
    noteActivity();
    WiFi.mode(WIFI_AP_STA);
    String apPass = getAPPassword();
    if (apPass.length() >= 8) {
        WiFi.softAP(ap_ssid_.c_str(), apPass.c_str());
    } else {
        WiFi.softAP(ap_ssid_.c_str(), "");
    }
    ap_closed_by_auto_ = false;
    if (mdns_started_) MDNSResponder::rebind();
    DBG_SERIAL_PRINTF("[WiFi] AP reopened (SSID: %s)\n", ap_ssid_.c_str());
}

bool WiFiManager::isAutoCloseAPEnabled() {
    return auto_close_ap_;
}

void WiFiManager::setAutoCloseAP(bool enabled) {
    auto_close_ap_ = enabled;
    EEPROM.write(EEPROM_AUTO_CLOSE_AP_ADDR, enabled ? 0x01 : 0x00);
    EEPROM.commit();
    DBG_SERIAL_PRINTF("[WiFi] Auto-close AP: %s\n", enabled ? "enabled" : "disabled");
    if (!enabled && ap_closed_by_auto_ && power_mode_ == PWR_PERFORMANCE) {
        restartAP();
    }
}

bool WiFiManager::isWiFiTxPowerLimited() {
    return tx_power_limited_;
}

void WiFiManager::setWiFiTxPowerLimited(bool enabled) {
    tx_power_limited_ = enabled;
    EEPROM.write(EEPROM_WIFI_TX_POWER_LIMIT_ADDR, enabled ? 0x01 : 0x00);
    EEPROM.commit();
    if (state_ == STATE_CONNECTED && power_boost_until_ == 0) {
        int rssi = WiFi.RSSI();
        if (rssi < 0 && rssi >= -100) {
            float target_power = computeTargetTxPower(rssi, current_tx_power_, enabled);
            if (target_power != current_tx_power_) {
                WiFi.setOutputPower(target_power);
                current_tx_power_ = target_power;
                DBG_SERIAL_PRINTF("[WiFi] TX power adjusted to %.1fdBm (RSSI %d)\n", target_power, rssi);
            }
        }
    }
    DBG_SERIAL_PRINTF("[WiFi] TX power limit: %s\n", enabled ? "enabled" : "disabled");
}

// ============================================================================
// P1: 页面加载时临时提升发射功率（仅在弱信号或未限制时短时提升 10 秒）
// ============================================================================

void WiFiManager::boostTxPower() {
    if (tx_power_limited_) return;
    constexpr float WEB_REQUEST_BOOST_POWER = 16.5f;
    constexpr unsigned long WEB_REQUEST_BOOST_MS = 10000;

    unsigned long now = millis();
    if (power_boost_until_ == 0 || (long)(now - power_boost_until_) >= 0) {
        WiFi.setOutputPower(WEB_REQUEST_BOOST_POWER);
        current_tx_power_ = WEB_REQUEST_BOOST_POWER;
        DBG_SERIAL_PRINTF("[WiFi] TX power BOOSTED to %.1f dBm for %lu ms\n",
                          WEB_REQUEST_BOOST_POWER, WEB_REQUEST_BOOST_MS);
    }
    power_boost_until_ = now + WEB_REQUEST_BOOST_MS;
    if (power_boost_until_ == 0) power_boost_until_ = 1;  // 防止回绕恰好为 0
}

void WiFiManager::handleTxPowerTimeout() {
    if (power_boost_until_ && (long)(millis() - power_boost_until_) >= 0) {
        power_boost_until_ = 0;
        last_rssi_check_ = 0;
        float restorePower = tx_power_limited_ ? 12.0f : 14.0f;
        if (state_ == STATE_CONNECTED && WiFi.status() == WL_CONNECTED) {
            int rssi = WiFi.RSSI();
            if (rssi < 0 && rssi >= -100) {
                restorePower = computeTargetTxPower(rssi, current_tx_power_, tx_power_limited_);
            }
        }
        WiFi.setOutputPower(restorePower);
        current_tx_power_ = restorePower;
        DBG_SERIAL_PRINTF("[WiFi] TX power restored to %.1f dBm\n", restorePower);
    }
}

float WiFiManager::getCurrentTxPower() {
    return current_tx_power_;
}

bool WiFiManager::isTxPowerBoosted() {
    return power_boost_until_ != 0;
}
