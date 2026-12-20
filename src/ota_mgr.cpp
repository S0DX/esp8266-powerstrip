#include "ota_mgr.h"
#include "config.h"
#include "wifi_mgr.h"

static bool ota_started = false;
static bool ota_updating = false;

bool OTAManager::isUpdating() {
    return ota_updating;
}

void OTAManager::init(const char* hostname, const char* password) {
    String h = WiFiManager::getHostname();
    const char* useHost = (h.length() > 0) ? h.c_str() : hostname;

    ArduinoOTA.setPort(OTA_PORT);
    ArduinoOTA.setHostname(useHost);
    ArduinoOTA.setPassword(password);

    ArduinoOTA.onStart([]() {
        ota_updating = true;
        WiFiManager::noteActivity();
        String type = (ArduinoOTA.getCommand() == U_FLASH) ? "sketch" : "filesystem";
        DBG_SERIAL_PRINTF("[OTA] Start updating %s\n", type.c_str());
        if (WiFi.getMode() & WIFI_AP) {
            DBG_SERIAL_PRINTF("[OTA] Stopping AP mode during OTA...\n");
            WiFi.softAPdisconnect(true);
            delay(50);
        }
    });

    ArduinoOTA.onEnd([]() {
        ota_updating = false;
        DBG_SERIAL_PRINTF("\n[OTA] Complete, rebooting...\n");
    });

    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        ESP.wdtFeed();
        WiFiManager::noteActivity();
        static uint8_t last = 0;
        uint8_t pct = (total > 0) ? (progress * 100 / total) : 0;
        if (pct != last) {
            DBG_SERIAL_PRINTF("[OTA] Progress: %u%%\r", pct);
            last = pct;
        }
    });

    ArduinoOTA.onError([](ota_error_t error) {
        ota_updating = false;
        DBG_SERIAL_PRINTF("\n[OTA] Error[%u]\n", (unsigned)error);
    });

    DBG_SERIAL_PRINTF("[OTA] Configured (hostname: %s, port: %d)\n", useHost, OTA_PORT);
}

void OTAManager::handle() {
    if (!ota_started) {
        if (WiFi.status() == WL_CONNECTED || (WiFi.getMode() & WIFI_AP)) {
            // 关键修复：传入 false 禁止 ArduinoOTA 内部启动 core ESP8266mDNS (LEAmDNS)！
            // 否则 LEAmDNS 会：
            //   1. 抢占 UDP 5353 并广播错误域名，导致自研 MDNSResponder 的 power.local 绑定失败；
            //   2. 在 lwIP SYS 上下文回调中调用 sendTimeout() 忙等，触发 Hardware Watchdog 重启！
            ArduinoOTA.begin(false);
            IPAddress ip = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP() : WiFi.softAPIP();
            DBG_SERIAL_PRINTF("[OTA] Started on %s:%d (mDNS managed by MDNSResponder)\n",
                ip.toString().c_str(), OTA_PORT);
            ota_started = true;
        } else {
            return;
        }
    }
    ArduinoOTA.handle();
}
