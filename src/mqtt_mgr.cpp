#include "mqtt_mgr.h"
#include <EEPROM.h>
#include "config.h"
#include "gpio_mgr.h"
#include "sy7t609.h"
#include "energy_mgr.h"
#include "wifi_mgr.h"

#define EEPROM_MQTT_MAGIC_ADDR   (EEPROM_MQTT_CONFIG_ADDR + 0)
#define EEPROM_MQTT_ENABLED_ADDR (EEPROM_MQTT_CONFIG_ADDR + 1)
#define EEPROM_MQTT_SERVER_ADDR  (EEPROM_MQTT_CONFIG_ADDR + 2)
#define EEPROM_MQTT_PORT_ADDR    (EEPROM_MQTT_CONFIG_ADDR + 34)
#define EEPROM_MQTT_USER_ADDR    (EEPROM_MQTT_CONFIG_ADDR + 36)
#define EEPROM_MQTT_PASS_ADDR    (EEPROM_MQTT_CONFIG_ADDR + 56)

#define EEPROM_MQTT_MAGIC        0x55

WiFiClient MQTTManager::wifiClient_;
PubSubClient MQTTManager::client_(MQTTManager::wifiClient_);
MQTTConfig MQTTManager::config_;
unsigned long MQTTManager::last_reconnect_time_ = 0;
unsigned long MQTTManager::last_publish_time_ = 0;
static bool mqtt_publish_pending_ = false;

void MQTTManager::requestPublish() {
    mqtt_publish_pending_ = true;
}

void MQTTManager::init() {
    loadConfig();
    // 限制 TCP 与 MQTT 握手超时为 2 秒（默认 15+5=20 秒），避免代理不可达时长时间阻塞主循环/看门狗
    wifiClient_.setTimeout(2000);
    client_.setSocketTimeout(2);
    // 心跳周期 60 秒（默认 15 秒），显著减少空闲射频发射唤醒次数
    client_.setKeepAlive(60);
    client_.setCallback(onMessage);
}

static void migrateMqttConfig() {
    if (EEPROM.read(EEPROM_LAYOUT_VERSION_ADDR) == EEPROM_LAYOUT_VERSION) return;
    uint8_t oldMagic = EEPROM.read(EEPROM_MQTT_MAGIC_ADDR_OLD);
    if (oldMagic != EEPROM_MQTT_MAGIC) return;

    // 旧地址：316 magic, 317 enabled, 318-349 server, 350-351 port, 352-371 user, 372-391 pass
    EEPROM.write(EEPROM_MQTT_MAGIC_ADDR, EEPROM_MQTT_MAGIC);
    EEPROM.write(EEPROM_MQTT_ENABLED_ADDR, EEPROM.read(317));
    for (int i = 0; i < 32; i++) EEPROM.write(EEPROM_MQTT_SERVER_ADDR + i, EEPROM.read(318 + i));
    EEPROM.write(EEPROM_MQTT_PORT_ADDR, EEPROM.read(350));
    EEPROM.write(EEPROM_MQTT_PORT_ADDR + 1, EEPROM.read(351));
    for (int i = 0; i < 20; i++) EEPROM.write(EEPROM_MQTT_USER_ADDR + i, EEPROM.read(352 + i));
    for (int i = 0; i < 20; i++) EEPROM.write(EEPROM_MQTT_PASS_ADDR + i, EEPROM.read(372 + i));
    EEPROM.write(EEPROM_MQTT_MAGIC_ADDR_OLD, 0); // 擦除旧 magic
    EEPROM.commit();
    DBG_SERIAL_PRINTF("[MQTT] Migrated config to new EEPROM layout\n");
}

void MQTTManager::loadConfig() {
    migrateMqttConfig();

    if (EEPROM.read(EEPROM_MQTT_MAGIC_ADDR) != EEPROM_MQTT_MAGIC) {
        memset(&config_, 0, sizeof(config_));
        config_.enabled = false;
        config_.port = 1883;
        return;
    }

    config_.enabled = (EEPROM.read(EEPROM_MQTT_ENABLED_ADDR) == 1);
    
    int len;
    
    len = 0;
    for (int i=0; i<32; i++) {
        char c = EEPROM.read(EEPROM_MQTT_SERVER_ADDR + i);
        if (c >= 32 && c <= 126) config_.server[len++] = c;
        else break;
    }
    config_.server[len] = '\0';
    
    config_.port = (EEPROM.read(EEPROM_MQTT_PORT_ADDR) << 8) | EEPROM.read(EEPROM_MQTT_PORT_ADDR + 1);
    
    len = 0;
    for (int i=0; i<20; i++) {
        char c = EEPROM.read(EEPROM_MQTT_USER_ADDR + i);
        if (c >= 32 && c <= 126) config_.username[len++] = c;
        else break;
    }
    config_.username[len] = '\0';
    
    len = 0;
    for (int i=0; i<20; i++) {
        char c = EEPROM.read(EEPROM_MQTT_PASS_ADDR + i);
        if (c >= 32 && c <= 126) config_.password[len++] = c;
        else break;
    }
    config_.password[len] = '\0';
    

    
    if (config_.enabled && strlen(config_.server) > 0) {
        client_.setServer(config_.server, config_.port);
        DBG_SERIAL_PRINTF("[MQTT] Config loaded. Server: %s:%d\n", config_.server, config_.port);
    }
}

void MQTTManager::saveConfig(const MQTTConfig& config) {
    config_ = config;
    EEPROM.write(EEPROM_MQTT_MAGIC_ADDR, EEPROM_MQTT_MAGIC);
    EEPROM.write(EEPROM_MQTT_ENABLED_ADDR, config.enabled ? 1 : 0);
    
    for (int i=0; i<32; i++) EEPROM.write(EEPROM_MQTT_SERVER_ADDR + i, i < (int)strlen(config.server) ? config.server[i] : 0);
    EEPROM.write(EEPROM_MQTT_PORT_ADDR, (config.port >> 8) & 0xFF);
    EEPROM.write(EEPROM_MQTT_PORT_ADDR + 1, config.port & 0xFF);
    for (int i=0; i<20; i++) EEPROM.write(EEPROM_MQTT_USER_ADDR + i, i < (int)strlen(config.username) ? config.username[i] : 0);
    for (int i=0; i<20; i++) EEPROM.write(EEPROM_MQTT_PASS_ADDR + i, i < (int)strlen(config.password) ? config.password[i] : 0);

    GPIOManager::requestEEPROMCommit();  // 延迟提交，由主循环统一调度
    DBG_SERIAL_PRINTF("[MQTT] Config saved.\n");
    
    client_.disconnect();
    if (config_.enabled && strlen(config_.server) > 0) {
        client_.setServer(config_.server, config_.port);
    }
}

MQTTConfig MQTTManager::getConfig() {
    return config_;
}

bool MQTTManager::isConnected() {
    return client_.connected();
}

void MQTTManager::connect() {
    if (!config_.enabled || strlen(config_.server) == 0) return;

    // 避免连接阻塞前继电器使能脉冲尚未释放
    GPIOManager::handleEnablePulse();
    ESP.wdtFeed();
    DBG_SERIAL_PRINTF("[MQTT] Connecting to %s...\n", config_.server);
    String clientId = "PowerStrip-" + String(ESP.getChipId(), HEX);
    
    bool result = false;
    if (strlen(config_.username) > 0) {
        result = client_.connect(clientId.c_str(), config_.username, config_.password);
    } else {
        result = client_.connect(clientId.c_str());
    }
    ESP.wdtFeed();
    
    if (result) {
        DBG_SERIAL_PRINTF("[MQTT] Connected!\n");
        client_.subscribe("PowerStrip/set/relay");
        publishStatus();
    } else {
        DBG_SERIAL_PRINTF("[MQTT] Connect failed, rc=%d\n", client_.state());
    }
}

void MQTTManager::onMessage(char* topic, byte* payload, unsigned int length) {
    WiFiManager::noteActivity();
    String msg = "";
    for (unsigned int i = 0; i < length; i++) {
        msg += (char)payload[i];
    }
    
    DBG_SERIAL_PRINTF("[MQTT] Received on %s: %s\n", topic, msg.c_str());
    
    if (String(topic) == "PowerStrip/set/relay") {
        if (msg == "on") {
            GPIOManager::setRelayReason(10);   // 10=MQTT
            GPIOManager::setRelays(true, true);
        } else if (msg == "off") {
            GPIOManager::setRelayReason(10);   // 10=MQTT
            GPIOManager::setRelays(false, false);
        }
        publishStatus();
    }
}

void MQTTManager::publishStatus() {
    if (!client_.connected()) return;
    
    String payload = "{";
    payload += "\"relay_master\":" + String(GPIOManager::getRelayMaster() ? "true" : "false");
    payload += ",\"relay_slave\":" + String(GPIOManager::getRelaySlave() ? "true" : "false");
    if (SY7T609::isReady()) {
        payload += ",\"voltage\":" + String(SY7T609::getVoltage(), 1);
        payload += ",\"current\":" + String(SY7T609::getCurrent(), 3);
        payload += ",\"power\":" + String(SY7T609::getPower(), 1);
        payload += ",\"energy\":" + String(EnergyManager::getTotalEnergy(), 2);
    }
    payload += "}";
    
    client_.publish("PowerStrip/status", payload.c_str(), true);
}

void MQTTManager::handle() {
    if (!config_.enabled) return;
    
    if (WiFi.status() == WL_CONNECTED) {
        if (!client_.connected()) {
            if (millis() - last_reconnect_time_ > 30000) {
                last_reconnect_time_ = millis();
                connect();
            }
        } else {
            client_.loop();
            
            if (mqtt_publish_pending_) {
                mqtt_publish_pending_ = false;
                last_publish_time_ = millis();
                publishStatus();
            } else {
                // 极致省电且继电器全关空闲时放宽定期上报至 60s（任何继电器状态变化仍即时上报）
                unsigned long pubInterval = 15000UL;
                if (!GPIOManager::getRelayMaster() && !GPIOManager::getRelaySlave() &&
                    !WiFiManager::isRecentlyActive() &&
                    WiFiManager::getPowerMode() == WiFiManager::PWR_ULTRA) {
                    pubInterval = 60000UL;
                }
                if (millis() - last_publish_time_ > pubInterval) {
                    last_publish_time_ = millis();
                    publishStatus();
                }
            }
        }
    }
}
