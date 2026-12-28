<div align="center">

# 🔌 智能插排固件

### ESP8266 Smart Power Strip Firmware · v5.10.26

<img src="docs/screenshots/banner.svg" alt="Smart Power Strip Banner" width="640"/>

[![Latest Release](https://img.shields.io/github/v/release/S0DX/esp8266-powerstrip?label=release)](https://github.com/S0DX/esp8266-powerstrip/releases)
[![Downloads](https://img.shields.io/github/downloads/S0DX/esp8266-powerstrip/total?label=downloads)](https://github.com/S0DX/esp8266-powerstrip/releases)
[![Stars](https://img.shields.io/github/stars/S0DX/esp8266-powerstrip)](https://github.com/S0DX/esp8266-powerstrip/stargazers)

**基于 ESP8266 (ESP-12E/F) 的智能插排固件** · 远程控制 / 电能计量 / 人来上电 / 计费供电 / Captive Portal

[![Version](https://img.shields.io/badge/version-5.10.25-007aff?style=flat-square)](#)
[![Platform](https://img.shields.io/badge/platform-ESP8266-34c759?style=flat-square)](#)
[![Language](https://img.shields.io/badge/language-C%2B%2B-orange?style=flat-square)](#)
[![License](https://img.shields.io/badge/license-MIT-blue?style=flat-square)](#)
[![PRs Welcome](https://img.shields.io/badge/PRs-welcome-ff69b4?style=flat-square)](#)

</div>

---

## 🌟 项目亮点

| 亮点 | 说明 |
|------|------|
| ⚡ **零阻塞状态机** | SY7T609 电能芯片读取采用状态机驱动，主循环永不阻塞（v5.0 重构） |
| 📱 **跨平台门户** | Captive Portal 支持 iOS / Android / Windows / macOS 自动弹窗 |
| 👋 **人来上电** | 检测指定 WiFi 设备信号自动通电，离开自动断电 |
| 💰 **计费供电** | 按电量/金额/时长三种模式，内置电价设置 |
| 📊 **电能可视化** | 实时 V/A/W/PF + 24h 逐小时 + 7 日柱状图 + 月度对比 |
| 🔋 **三档功耗优化** | 常醒 / 均衡 (Modem-sleep) / 极致 (Light-sleep) 可选，按键与 mDNS 中断秒醒，芯片空闲低至 ~3–8 mA |
| 🔄 **OTA 升级** | 支持 Arduino OTA / Web OTA 双通道，无需 USB |
| 🏠 **mDNS / LLMNR** | 自研 RFC 6762/4795 应答器，STA 与 AP 双模支持 `power.local` / `power` 直达 |

---

## 🖼️ 界面预览

| 主页控制 | 24 小时循环（v5.1 时间轴） |
| :---: | :---: |
| ![主页](docs/screenshots/main-page.svg) | ![24小时循环](docs/screenshots/cycle-timeline.svg) |
| 继电器控制 / 实时电量 / 用电历史 | 拖动创建 / 跨天反向 / 运行状态 |

| 更多设置 | 人来上电配置 |
| :---: | :---: |
| ![更多设置](docs/screenshots/more-settings.svg) | ![人来上电](docs/screenshots/wifi-detect.svg) |
| 功能卡片在前 / 维护卡片靠后 | 目标选择 / 高级参数 / 工作机制 |

| Captive Portal 跨平台门户 |
| :---: |
| ![Captive Portal](docs/screenshots/captive-portal.svg) |
| iOS / Android / Windows / macOS 自动弹窗 |

## 功能特性

### 继电器控制
- **主继电器（总控）**：控制插座主体电源
- **从继电器（分控）**：独立控制的输出端
- **批量控制**：支持同时开关双继电器
- **锁定模式**：禁用物理按键，仅 Web 端可控
- **长通模式**（v5.7/v5.8）：主继电器强制常开，不受任何控制——Web、按键、倒计时、24h 循环、人来上电、计费、MQTT 的关闭请求在继电器原语层统一拦截；该状态下从继电器仍受控：倒计时与 24h 循环自动降级为独立控制从继电器，物理按键单按切换从继电器，MQTT 只能控制从继电器，拔除检测改用功率差值判断从继电器上的设备拔除（仅关从）；人来上电与计费供电不可用；状态持久化，断电重启后仍保持常开

### 电能监测 (SY7T609)
- 实时电压、电流、功率、功率因数显示
- 累计用电量统计（kWh）
- 月度/上月用电对比
- 7天用电历史记录
- **状态机驱动非阻塞读取**（v5.0）：主循环零阻塞，单项故障不阻塞整体轮询
- 电压/电流自动校准、恢复出厂校准、清零电能

### 智能功能
- **倒计时关闭**：选择时长后自动关闭继电器
- **24小时循环**：可视化 24 小时时间轴，最多 6 个时段，支持拖拽创建/调整、跨午夜时段及一键反向选择（v5.1）
- **生效星期**（v5.10）：周一至周日独立勾选，共用一个位图配置（默认全周）；取消勾选的日子整段不触发——例如只保留周二至周五，周末自动跳过。星期只影响"开启"动作，跨午夜时段一旦开启会完整走完
- **循环上电宽限期**（v5.10）：循环触发上电后 10 秒内不做拔除检测，避免设备刚上电、负载尚未启动时被误判空载关闭
- **功耗优化（含拔除断电保护）**：功率低于阈值时自动关闭（v5.0 合并卡片）
- **计费供电**：支持按电量/金额/时长阈值关闭，内置电价设置（v5.0 迁入）
- **人来上电**：检测指定WiFi信号自动开启，支持：
  - 信号消失联锁倒计时
  - 仅开主继电器模式
  - 按键检测（锁定模式下物理按键触发单次扫描）
- **MQTT 集成**：支持接入 Home Assistant 等智能家居平台

### 功耗优化（三档省电架构）
- **三档可选省电模式**（更多设置 →「功耗优化」卡片实时切换，持久化至 EEPROM 地址 `146`）：

  | 档位 | WiFi 休眠策略 | SoftAP 管理 | 主循环空闲节拍 | 继电器全关空闲计量 | ESP8266 预估空闲电流 |
  |------|---------------|-------------|----------------|--------------------|----------------------|
  | **常醒 (`0`)** | `WIFI_NONE_SLEEP`（永不休眠） | 由「自动关闭 AP」开关手动控制 | `1 ms` | `1 s` | ~70–80 mA |
  | **均衡 (`1` · 默认)** | 纯 STA 空闲 60s 后进入 `WIFI_MODEM_SLEEP`（`MIN_SLEEP_T`） | STA 稳定联网 120s 且无 AP 客户端时自动关闭热点，**断网立即恢复** | `esp_delay(20)` | `3 s`（继电器一开即回 `1 s`） | ~18–25 mA |
  | **极致 (`2`)** | 纯 STA 空闲 30s 后进入 `WIFI_LIGHT_SLEEP`（`MIN_SLEEP_T`） | STA 稳定联网 60s 且无 AP 客户端时自动关闭热点，**断网立即恢复** | `esp_delay(100)` | `5 s`（继电器一开即回 `1 s`） | ~3–8 mA（单芯片逼近 1/10） |

- **中断亚毫秒唤醒与 mDNS 预热**：
  - 物理按键（GPIO4）挂接 `IRAM_ATTR` 边沿中断并调用 `esp_schedule()`，即使在 `Light-sleep` 休眠下短按、200ms 双按与 20s 长按也零延迟响应；
  - UDP 5353/5355 收包钩子仅触发轻量 `esp_schedule()` 唤醒主循环（绝不在 lwIP SYS 上下文阻塞），命中 `power.local` 查询后立即提前切回 `WIFI_NONE_SLEEP`，确保浏览器紧随其后的 HTTP 连接流畅无卡顿；
  - Web 交互、WiFi 扫描、SY7T609 串口等待、继电器 10ms 使能脉冲与 OTA 升级期间自动抑制休眠。
- **发射功率与外设自适应**：按 RSSI 滞回动态调节发射功率（4 / 8 / 12–14 dBm），`boostTxPower()` 超时后立即回落至 RSSI 适配档位；MQTT 心跳放宽至 60s，极致档位继电器全关空闲时定期上报降频至 60s（任何继电器状态变化仍即时上报）。
- **页面轮询自适应**：页面切走/锁屏即停止轮询，挂屏无操作降频到 10 秒，回到页面立即刷新。
- **无感状态诊断**：页面实时显示当前休眠态（常醒 / Modem-sleep / Light-sleep）、热点状态与实时发射功率；`/api/pwr` 不重置空闲计时，可直接用于外部脚本观测真实休眠状态。

### 网络功能
- **名字解析（RFC 6762 mDNS + RFC 4795 LLMNR 重写）**：自研轻量 `MDNSResponder` 完全替代 Core `ESP8266mDNS`（`ArduinoOTA.begin(false)` 禁止 Core `LEAmDNS` 启动，根除 UDP 5353 抢占与 SYS 上下文 `sendTimeout()` 导致的 Hardware Watchdog 重启）：
  - **单 Socket 多接口监听**：mDNS（`0.0.0.0:5353`）与 LLMNR（`0.0.0.0:5355`）各仅使用一个 `UdpContext`（开启 `SOF_REUSEADDR`），遍历所有 UP 状态 `netif` 补齐 `NETIF_FLAG_IGMP` 并加入组播组，彻底解决双 `WiFiUDP` 端口冲突与 SoftAP 收不到组播的问题；
  - **精确接口路由**：通过 `UdpContext::getInputNetif()` 直接判断查询来源接口并返回对应 IPv4（STA 回 STA IP，SoftAP 回 AP IP），即使路由器网段与 AP 同为 `192.168.4.x` 也不错乱；
  - **协议完整合规**：支持 RFC 1035 DNS 压缩指针与多问题报文解码；标准 mDNS 响应遵循 RFC 6762（`ID=0`、`QDCOUNT=0`、`IP TTL=255`、`A + NSEC` 否定记录避免 IPv6 AAAA 等待超时、启动/重绑 3 次非阻塞主动通告），Legacy 单播回显单条问题与 `CLASS=0x0001`/`TTL=10s`；LLMNR 遵循 RFC 4795（`Flags=0x8000` 清除 Conflict 位、`CLASS=0x0001`、`TTL=30s`）；
  - **省电兼容**：`MIN_SLEEP_T` 下每个 DTIM 醒来接收路由器转发的组播，结合 `esp_schedule()` 实现休眠态稳定解析 `http://power.local/` 与 `http://power/`；
  - **注**：Android 浏览器普遍不发起 mDNS 查询，`power.local` 在安卓上通常仍不可用，请用设备 IP（页面上点按 IP 可一键复制）或路由器本地 DNS。
- **mDNS / DHCP 主机名**：默认 `power`（即 `power.local`），支持自定义（同步更新 `WiFi.hostname()` 与 `MDNSResponder`）
- **Captive Portal**：跨平台门户弹出（v5.0 新增 Android `/generate_204`、Windows `/connecttest.txt` 探测端点；`onNotFound` 仅对 SoftAP 接口来源做重定向，避免局域网访问 `/favicon.ico` 误跳 `192.168.4.1`）
- **页面 gzip 交付**（v5.2）：Web 页面预压缩为 gzip，Flash 占用降低约 8%，AP 直连首屏加载提速 3-4 倍
- **AP + STA 双模式**：配网时不断开连接，STA 掉线自动恢复 AP 并周期重试重连路由器
- **Web OTA 升级**：支持网页上传固件升级
- **远程崩溃取证**（v5.3）：崩溃寄存器现场自动存 RTC（带 4 字节对齐与 DRAM 边界防护，避免二次异常），`/api/crashdump` 读取——设备装在墙上不用拆机也能定位崩溃，见「踩坑实录」
- **加载动画超时保护**（v5.0）：fetch 5 秒超时 + 3 秒保底重试，避免页面卡在加载状态

### 其他
- WiFi 断线红灯告警（可关闭）
- 卡片排序和显示控制
- 物理按键单击/双击/长按支持

## 硬件要求

### 推荐硬件
- ESP-12E 或 ESP-12F 模块
- SY7T609 电能监测芯片
- 双路锁存继电器模块（总控+分控）
- 蓝色、红色、白色 LED 各一个
- 物理按键一个

### GPIO 分配

| GPIO | 功能 | 说明 |
|------|------|------|
| 0 | RELAY_MASTER_PIN | 总控继电器（兼 Flash Boot 检测）|
| 1 | UART_TX | SY7T609 通信（GPIO1）|
| 3 | UART_RX | SY7T609 通信（GPIO3）|
| 4 | BUTTON_PIN | 物理按键 |
| 5 | LED_WHITE_PIN | 从继电器指示灯 |
| 12 | RELAY_SLAVE_PIN | 分控继电器 |
| 14 | LED_RED_PIN | 红色 LED（WiFi 状态）|
| 15 | RELAY_ENABLE_PIN | 继电器锁存使能 |
| 16 | LED_BLUE_PIN | 蓝色 LED（通用指示）|

## 编译与刷入

### 环境要求
- [PlatformIO Core](https://docs.platformio.org/en/latest/core/) 或 VS Code + PlatformIO 插件
- Python 3.8+

### 编译固件
```bash
# 克隆项目
git clone https://github.com/S0DX/esp8266-powerstrip.git
cd esp8266-powerstrip

# 安装依赖
pio pkg install

# 编译
pio run -e esp12e
```

### 刷入固件

#### 首次刷入（USB）
```bash
# 修改 platformio.ini 中的 upload_port 为你的串口
pio run -e esp12e -t upload
```

#### OTA 升级（WiFi）
局域网内任意位置均可升级，无需 USB 连接：
```bash
# 确保设备已联网，upload_port 改为设备 IP
pio run -e esp12e-ota -t upload --upload-port 192.168.1.100
```

#### 在线一键升级与 Web OTA（推荐）

固件内置**全链路在线更新**（因 ESP8266 空闲 RAM 无法直接建立外部 TLS，由浏览器从多镜像下载并校验后推送至设备 `/update`）：

1. **自动检测与一键在线升级**：
   - 打开 `http://power.local/` 或设备 IP，页面每 30 分钟静默检测新版本；
   - 进入「更多设置 → **固件更新**」卡片，点击「检查更新」并发起「一键升级」；
   - 浏览器自动完成：**四源并行探测**（jsDelivr 列表 / `@main/dist/latest.json` / fastly `@latest` / GitHub Releases API）→ **四镜像自动容错下载**（`cdn.jsdelivr` / `fastly.jsdelivr` / `gcore.jsdelivr` / `raw.githubusercontent`）→ **ESP8266 魔数 (`0xE9`) + SHA-256 + 设备可用空间校验** → **推送至加固 `/update` 刷写并自动重启验证**。
2. **手动上传 `.bin`**：点击卡片内「手动固件更新」，选取本地 `.pio/build/esp12e/firmware.bin`，输入密码 `admin` 上传刷写（刷写期间服务端自动暂停休眠/扫描/计量并先刷盘 EEPROM，不会改动用户的电表开关配置）。

#### 发布新版本（供在线更新拉取）

支持**云端一键发版**与**本地脚本发版**两种方式，均会强制校验固件魔数 (`0xE9`) 与编入版本号，并自动生成 `dist/firmware-x.y.z.bin`、`.sha256`、`dist/latest.json` 及刷新 jsDelivr 缓存：

- **方式一：GitHub Actions 云端发版（推荐，无需本地环境）**
  - 在 GitHub 仓库进入 **Actions → Release Firmware → Run workflow**，输入版本号（如 `5.10.25`）和可选更新说明即可自动编译、提交 `dist/`、打 tag 并发布 Release。
- **方式二：本地一键发版脚本**
  ```bash
  python scripts/release.py 5.10.25 --notes "三档省电与在线更新加固"
  # 仅本地干净编译、校验并生成 dist/（不提交推送）：
  python scripts/release.py 5.10.25 --dry-run
  ```

#### OTA 密码

| 方式 | 密码 | 用途 |
|------|------|------|
| Arduino OTA（命令行 / PlatformIO） | `ota_password` | 局域网命令行固件推送 |
| Web OTA（网页上传） | `admin` | Web 界面固件上传 |
| mDNS 名称 | `power.local` | OTA 主机名（可在设置中修改） |

#### OTA 安全提示

- **务必保证电源稳定**：OTA 升级期间（~90 秒）不可断电，否则可能变砖需 USB 救砖
- **保留原固件备份**：升级前保留 `.pio/build/esp12e/firmware.bin` 旧版本
- **升级失败处理**：如设备卡在重启循环，连接 USB 重新刷入固件

#### 修改 OTA 密码

编辑 `src/ota_mgr.cpp` 中的 `OTAManager::init()`：

```cpp
ArduinoOTA.setPassword("ota_password");  // Arduino OTA 密码
// Web OTA 密码见 WebConfigServer::setup()
```

### Captive Portal 跨平台门户

首次上电未联网时，设备创建 AP，连接后自动弹出配置门户——无需手动输入 IP。v5.0 已支持全平台：

| 平台 | 探测端点 | 行为 |
|------|---------|------|
| iOS | `/hotspot-detect.html` | 弹出"登录网络"对话框 |
| Android | `/generate_204`、`/gen_204` | 通知栏提示"此网络需要登录" |
| Windows | `/connecttest.txt`、`/redirect` | 浏览器自动打开配置页 |
| macOS | `/hotspot-detect.html` | 弹窗（同 iOS） |

**触发条件**：
- 设备未连接任何 WiFi（首次配置或 STA 失败）
- AP 模式开启（默认 `PowerStrip` 或 `PowerStrip-N`）

**未弹出门户的手动访问**：浏览器地址栏输入 `http://192.168.4.1/` 或 `http://power.local/`。

## 使用说明

### 初始配置

1. 首次上电，设备创建 AP `PowerStrip`（或 `PowerStrip-N`，无密码）
2. 连接后自动弹出配置门户（支持 iOS/Android/Windows）；或访问 `http://192.168.4.1`
3. 在"WiFi 状态"卡片中点击"连接 WiFi"配置网络
4. 连接成功后，设备 IP 会显示在界面上，也可通过 `power.local` 访问

### Web 界面功能

#### 继电器控制卡片
| 开关 | 作用 |
|------|------|
| 主继电器 | 控制总控电源 |
| 从继电器 | 控制分控电源 |
| 锁定模式 | 禁用物理按键 |

#### 实时电量卡片
- 电压、电流、功率、用电量实时显示
- 开关：启用/禁用电量检测

#### 用电历史卡片
- 7 天柱状图
- 底部三项数据（v5.0）：当前电量 / 本月用电 / 上月用电

#### 人来上电卡片
| 设置 | 作用 |
|------|------|
| 启用检测 | 开启 WiFi 信号检测 |
| 检测目标 | 选择要检测的 WiFi 名称 |
| 更多配置 | 按键检测、联锁倒计时、仅开主继电器、检测设置 |

##### 人来上电功能详解

**核心用途**：检测到指定手机/设备的 WiFi 信号（手机连接过家庭 WiFi 后会主动探测），自动开启继电器；人离开（信号消失）后自动关闭，实现"人到电通、人走电断"。

**典型场景**：
- 家中手机/平板检测：回家自动开灯开电器
- 办公室工位检测：坐下自动给电脑供电
- 智能家居联动：作为"人在家"信号触发其他设备

**启用步骤**：
1. 主页面"人来上电"卡片点击「选择WiFi」按钮
2. 从扫描结果中选择目标设备（手机、平板、IoT 设备）
3. 卡片显示目标名称和 MAC 地址
4. 点击「更多配置」调整参数后保存

**高级配置**（更多配置页）：

| 参数 | 默认值 | 说明 |
|------|--------|------|
| RSSI 阈值 | -75 dBm | 信号强度低于此值视为无人。建议 -80 ~ -70 |
| 扫描间隔（无目标） | 30 秒 | 未发现目标时的扫描周期，省电 |
| 扫描间隔（已发现） | 5 秒 | 已发现目标时高频确认，防止误判 |
| 联锁倒计时 | 关闭 | 信号消失后等待 N 秒再断电（避免瞬时信号波动） |
| 仅开主继电器 | 关闭 | 开启后只触发主继电器，从继电器保持关闭 |
| 按键检测 | 关闭 | 锁定模式下单击物理按钮触发单次扫描（适合 IoT 设备） |
| 拔除阈值功率 | 1W | 检测到目标但功率持续低于此值（拔除），自动关闭 |

**工作机制**：
```
周期扫描 → 发现目标 RSSI > 阈值 → 开启继电器（仅一次）
                                    ↓
                         周期性确认（每 5 秒）
                                    ↓
信号消失（连续 N 次）→ 触发联锁倒计时 → 倒计时结束 → 关闭继电器
```

**注意事项**：
- 目标设备必须**主动连接过家庭 WiFi**（即使不在线也会探测）
- 跨路由器的 WiFi 探测信号强度可能不足（建议同楼层）
- v3.6+ 修复了"等待记录"初始状态显示问题

#### 24小时循环（v5.1 重构）

采用可视化 24 小时时间轴交互（参考 Nest 调度设计），取代传统表单：

| 交互 | 操作 |
|------|------|
| 创建时段 | 在时间轴空白处按住拖动框选；原地轻点则创建默认 1 小时段 |
| 调整时段 | 拖动色块两端手柄（5 分钟吸附） |
| 编辑时段 | 轻点色块或列表"编辑"，弹出时间选择器（仅旧浏览器回退） |
| 跨午夜 | 结束时间早于开始时间即跨天，列表显示"↕ 跨天"徽章 |
| **反向选择** | 点击"↕ 跨天"徽章，时段立即反转（22:00-06:00 ⇄ 06:00-22:00） |
| 运行状态 | 实时显示：运行中(绿)/关闭时段(蓝)/等待NTP(橙)/未配置(橙)/未启用(灰) |

- 最多 6 个时段，时段间不允许重叠（前后端双重校验）
- 红色时刻线改为灰色 hairline，随轮询实时移动（Apple 风格）
- 启用按钮：未启用为蓝色"启用循环"，已启用为绿色"关闭循环"
- 不支持 Pointer Events 的浏览器自动回退为点击弹窗设置

#### 更多设置（二级页面）
v5.1 起按"功能性在前、维护性靠后"排序：
- **24小时循环**：可视化时间轴（见上文）
- **倒计时关闭**：物理按钮自动倒计时开关
- **计费供电**：电量/金额/时长阈值关闭，内置电价设置（v5.0 迁入）
- **功耗优化**：拔除断电功率阈值、三档省电档位（常醒 / 均衡 / 极致）与实时休眠状态、自动关闭 AP 开关、WiFi 发射功率限制
- **MQTT 代理**：服务器配置
- **电量检测卡片**（v5.0 迁入）：自动零点校准（默认自学习，空载约 4 秒完成，消除负功率）；电压/电流手动校准、恢复出厂校准、保存、清零电能（v5.5 起功率始终采用芯片有功功率）
- **主页卡片排序**：拖拽调整卡片顺序和显示
- **局域网域名**：mDNS 域名自定义
- **系统设置**：清零历史电量/电费记录、恢复出厂（v5.0 迁入清零功能）

### 物理按键操作

| 操作 | 功能 |
|------|------|
| 短按 | 继电器全关时开主继电器；主开从关时准备关主继电器；主从都开时关闭所有继电器 |
| 快速双按 | 第一次按下后的 200ms 内再按一次，同时开启从继电器 |
| 长按 20秒 | 恢复出厂设置 |

**长通模式下**（v5.8）：

| 操作 | 功能 |
|------|------|
| 单按 | 切换从继电器（开→关 / 关→开），主继电器保持常开不受控 |
| 长按 20秒 | 恢复出厂设置（长通一并清除） |

**锁定模式下**：
- 单击：触发按键检测（如果开启）
- 长按：关闭所有继电器

### LED 指示

| 状态 | 蓝色 LED | 白色 LED | 红色 LED |
|------|----------|----------|----------|
| 从继电器开启 | - | 常亮 | - |
| 倒计时运行中 | - | 闪烁 | - |
| WiFi 已连接 | - | - | 熄灭 |
| WiFi 断开 | - | - | 闪烁（可关闭）|
| 24小时循环开启 | 常亮 | - | - |

## API 接口

### 状态查询
```http
GET /api/status
```
返回完整设备状态（JSON）

### 继电器控制
```http
GET /api/relay?w=m    # 翻转主继电器（关闭主继电器时自动连带关闭从继电器）
GET /api/relay?w=s    # 翻转从继电器（开启从继电器时自动连带开启主继电器）
```

### 定时器
```http
GET /api/timer?enabled=true&duration=60  # 开启 60 分钟倒计时
GET /api/timer?enabled=false             # 关闭倒计时
```

### 省电档位与功耗状态
```http
GET /api/power_mode                      # 查询当前省电档位与休眠状态
GET /api/power_mode?mode=0               # 0=常醒, 1=均衡(Modem-sleep), 2=极致(Light-sleep)
GET /api/pwr                             # 无感查询 mode/slp/apon/txp/idle（不打断休眠）
GET /api/mdnsaw?enabled=true             # 向下兼容：true→常醒(0), false→均衡(1)
```

### 人来上电
```http
GET /api/wifidetect?enabled=true         # 开启检测
GET /api/wifidetect?enabled=false        # 关闭检测
GET /api/wifidetect?linkTimer=true       # 开启联锁倒计时
GET /api/wifidetect?onlyMaster=true      # 仅开主继电器
```

### 按键检测
```http
GET /api/button_detect?enabled=true      # 开启按键检测
```

### 局域网域名（mDNS / DHCP）
```http
GET  /api/hostname                       # 查询当前域名
POST /api/hostname                       # JSON {"hostname":"mypower"} 设置为 mypower.local
```

### 其他接口
| 接口 | 方法 | 说明 |
|------|------|------|
| `/api/lock` | GET | 翻转锁定模式 |
| `/api/latch` | GET | 长通模式：`?enabled=true/false` 开关；开启后主继电器常开，受限功能返回 `{"ok":false,"reason":"latch"}` |
| `/api/cycle` | GET | 24小时循环（启用/时段增删改/生效星期 `wd`）|
| `/api/meter` | GET | 电能监测开关（`?a=on` / `?a=off`）|
| `/api/meter_calib` | GET | SY7T609 校准（`a=v/i/reset/save/clear`）|
| `/api/mqtt` | POST | MQTT 配置与开关 |
| `/api/poweroff` | GET | 拔除断电开关与功率阈值 |
| `/api/billing` | GET/POST | 计费供电配置与状态；`/api/billing/history` 查账单历史 |
| `/api/auto_close_ap` | GET/POST | 常醒模式下 STA 联网后自动关 AP 开关 |
| `/api/wifi_tx_power` | GET/POST | WiFi 最大发射功率限制开关 |
| `/api/sys_log` | GET/POST | 系统日志开关 |
| `/api/scan` | GET | 扫描附近 WiFi 网络 |
| `/api/connect` | POST | 保存并连接 WiFi（`/api/connect_status` 查进度）|
| `/api/history` | GET | 24h 逐小时 + 7 日用电历史 |
| `/api/relaylog` | GET | 继电器动作持久化日志（EEPROM 环形 24 条）|
| `/api/restart` | POST | 刷盘未提交 EEPROM 并重启设备 |
| `/api/reset` | POST | 恢复出厂设置 |
| `/api/reset_energy` | POST | 清零电量与计费历史 |
| `/api/crashdump` | GET | 读取最近一次崩溃的寄存器现场（RTC 保存，见「技术细节 · 踩坑实录」）|
| `/api/reqlog` | GET | 读取关键请求的设备端进出日志（环形缓冲 64 条，诊断用）|

## 🌐 访问地址与安卓兼容性

| 访问方式 | iOS/Safari | 安卓浏览器 | Windows/macOS |
|---------|-----------|-----------|---------------|
| `http://power.local`（mDNS） | ✅ 支持 | ❌ **不支持** | ✅ 支持 |
| `http://<设备IP>`（如 192.168.0.196） | ✅ | ✅ | ✅ |
| `http://power` / `power.lan`（路由器 DNS） | ✅ | ✅（取决于路由器） | ✅ |

**安卓为什么访问不了 `power.local`**：
`.local` 域名依赖 mDNS（组播 DNS）解析。iOS 通过 Bonjour 原生支持；而 **Android 系统级的 mDNS 解析直到 Android 12 才加入，且 Chrome for Android 至今不解析 `.local` 域名**——所以安卓浏览器拿到的是「DNS 解析失败」，与设备无关。

**安卓用户的解决方案**（任选其一）：
1. **直接用 IP 访问**：`http://<设备IP>`（页面「WiFi 状态」卡里有 IP）
2. **路由器本地 DNS**：固件已设置 DHCP 主机名 `power`，多数路由器（OpenWrt / 华硕 / 部分小米、TP-Link）会把它注册到本地 DNS，可访问 `http://power` 或 `http://power.lan`
3. 在路由器里给设备绑定静态 IP，收藏该地址

## 📊 使用量统计（方案）

想要知道"有多少设备在用这个固件"，推荐分两层看：

### 方案 A：下载量统计（零成本、立即可用）

GitHub 会为每个 Release 附件记录 `download_count`，可用 shields.io 徽章展示：

```markdown
![Downloads](https://img.shields.io/github/downloads/S0DX/esp8266-powerstrip/total)
![Latest](https://img.shields.io/github/v/release/S0DX/esp8266-powerstrip)
```

查看明细：`GET https://api.github.com/repos/S0DX/esp8266-powerstrip/releases` → 每个 `assets[].download_count`。

- 优点：无需任何后端、零隐私问题、立即生效
- 局限：下载 ≠ 活跃设备（一次下载可能刷多台，或下载未使用）；OTA 自动升级不会重新下载（走 jsDelivr）

### 方案 B：设备匿名心跳（可统计真实活跃设备数）

固件在联网后上报一条匿名心跳，后端按天去重统计：

```
GET/POST https://<你的统计端点>/hb?v=5.9.13&id=<MAC哈希前16位>&t=<时间戳>
```

后端可选：Cloudflare Workers（免费额度足够，KV 存设备 ID + 最后上报日期）、Supabase、自建 VPS。

统计口径：**独立设备数** = 不同 `id` 数量；**日活** = 当天有上报的 `id` 数。

隐私与开关（必须遵守）：
- 只上报 MAC 哈希（不可逆）、版本号、时间——**不上报 IP 以外的任何信息**（IP 由服务端看到，仅用于粗粒度地区统计，不落库）
- 在「更多设置」提供**统计上报开关**（默认开启或默认关闭由你决定，README 需写明）
- 纯局域网部署（无外网）时自动跳过

> 方案 A 建议立即启用（README 徽章），方案 B 需要先有一个统计端点；如需，我可以生成 Cloudflare Worker 的实现骨架 + 固件侧上报代码（约 40 行，含开关与失败静默）。

## 技术细节

### 时间同步与时钟（v5.6）

设备时间只有一个出口 `TimeManager`，时间源按固定优先级仲裁：

| 优先级 | 时间源 | 生效条件 | 界面表现 |
| :---: | --- | --- | --- |
| 1 | **NTP 联网自动校时** | STA 已连接且 SNTP 收到任一台服务器响应 | 右上角时钟灰色，标题「已联网自动校时」 |
| 2 | **浏览器手动校正** | 离线、或联网但 NTP 不可达（设备时间仍无效） | 右上角时钟橙色，标题「已用手机浏览器时间校正」 |
| 0 | 未校时 | 断电重启后尚未完成上述任一校时 | 显示 `--:--`，橙色提示，24 小时循环暂不动作 |

**优先级切换逻辑**

- NTP 一旦可用，浏览器校时请求会被直接拒绝（`/api/time` 返回 `reason:"ntp"`），避免手机时钟误差污染准确时间；
- 网络断开时 `ntpAvailable()` 立即转 false，浏览器校时重新可用（用于长期离线后的漂移修正）；
- 网络恢复后自动重新请求 NTP，同步成功后时间源自动切回 NTP，无需人工干预；
- 首次同步失败（DNS 未就绪、服务器不可达）每 60 秒重试，服务器顺序：`ntp.aliyun.com` → `cn.pool.ntp.org` → `time.nist.gov`。

**离线本地计时**

- 校时成功后，系统 RTC 基于 `micros64() + timeshift` 持续走时，**断网不影响计时**，定时器、倒计时、24 小时循环照常工作，无需全程联网；
- 离线期间时间源仍标记为最后一次校时的来源，界面可据此提示"时间来自上次 NTP"；
- 长期离线会有正常晶振漂移，可点击右上角时钟用手机时间手动修正。

**断电重启后的时间恢复**

```
上电 → TimeManager::init()：时间源置为 NONE，不读取任何持久化时间
     → 曾配置过 WiFi：自动连接 → 连接成功触发 NTP 请求（1~3 秒完成）
     → 连上但 NTP 失败：保持未校时，页面检测到 tv=false 自动用浏览器时间填充
     → 纯离线（仅 AP 配网）：时钟显示 --:--，等待浏览器校时
```

设备**不持久化时间戳**：每次断电重启都必须重新获取时间，从机制上杜绝"带着停摆的旧时钟上电"导致的定时任务误触发。唯一例外是断电前的配置（如时段、阈值）仍保存在 EEPROM，时间本身不保存。

**相关接口**

| 接口 | 说明 |
| --- | --- |
| `GET /api/now` | 当前设备时间：`tstr`(HH:MM:SS)、`src`、`valid`、`age`(距校时秒数) |
| `GET /api/time?ts=<unix>` | 浏览器校时；返回 `ok` 与 `reason`（`browser` / `ntp` / `invalid`） |
| `GET /api/time` | 查询时间源状态（不带 `ts` 参数） |
| `GET /api/status` | 新增 `tstr` / `tsrc` / `tage` 字段，供首页时钟与 24h 循环判断 |

### EEPROM 存储布局（布局版本 `0x02`）

| 地址 | 字节 | 功能 |
|------|------|------|
| 0-31 | 32 | WiFi SSID |
| 64-127 | 64 | WiFi 密码 |
| 128-139 | 12 | 自定义局域网域名 |
| 140-143 | 4 | 自动关 AP (140) / 系统日志 (141) / WiFi 功率限制 (142) / 布局版本 (143) |
| 144-146 | 3 | 域名常醒兼容位 (144) / SY7T609 校准标志 (145) / **省电档位 (146)** |
| 195-197 | 3 | 倒计时定时器（分钟格式）|
| 199-209 | 11 | 配置魔数 / 锁定 / 倒计时旧址 / 红灯 / 循环定时器配置 |
| 210-211 | 2 | SY7T609 启用 / Flash 模式 |
| 212-217 | 6 | 拔除断电 (212-213) + 计费供电基础配置 (214-217) |
| 218-291 | 74 | 人来上电配置（目标/超时/按键检测/RSSI/单价/AP后缀/WiFi魔数等）|
| 292-305 | 14 | 计费供电（起始电量/模式/阈值/时间/停止原因）|
| 396-491 | 96 | 人来上电每小时统计 |
| 504-509 | 6 | 主页卡片排序 |
| 510-511 | 2 | 卡片可见性 / 按钮自动定时 |
| 512-551 | 40 | 电量总计 + 7日历史 |
| 552-567 | 16 | 月度电量（本月/上月/前月）|
| 568-647 | 80 | 计费历史记录（8 × 10B）|
| 648-724 | 77 | MQTT 配置 |
| 725 | 1 | 计费历史计数 |
| 726-749 | 24 | 循环时段 V3（6 时段 × 4 字节）|
| 750 | 1 | 长通模式（`0x4C='L'` 表示开启，主继电器强制常开）|
| 751-858 | 108 | 24h 逐小时滚动用电统计（v5.9）|
| 859-860, 862-1005 | 146 | 继电器动作持久化环形日志（24 条 × 6B + 2B 元信息，v5.10）|
| 1006 | 1 | 24h 循环生效星期位图（bit0=周一…bit6=周日，`0x7F`=全周，v5.10）|

### 控制逻辑优先级

```
1. 拔除断电（最高）→ 关闭继电器，不清除定时/循环
2. 手动控制 → 直接操作继电器
3. 24小时循环 ↔ 倒计时关闭（互斥）
```

### 调试输出
- 串口波特率：115200
- SY7T609 启用时：输出到 GPIO2 (Serial1)
- SY7T609 禁用时：输出到 Serial (GPIO1)

### 踩坑实录：lwIP 奇地址 PROGMEM 崩溃（v5.2 → v5.3）

> 一次完整的"设备在用户手里、无串口、只有 HTTP"远程破案，经验适用于所有 ESP8266 大响应 Web 项目。

**现象**（两个版本表现不同，实为同一根因）：
- v5.2（gzip 上线后）：首页**概率性**卡在加载动画，遮罩层下只有静态卡片、数据为 `--`
- 实验版（分块发送）：首页访问**必现**设备崩溃重启，页面停在 23160/23413 字节

**取证过程**（无串口可用，全程远程）：
1. Web OTA 部署带 `custom_crash_callback` 钩子的诊断固件——崩溃瞬间把 `rst_info` 寄存器现场（EPC1/EXCCAUSE/EXCVADDR + 栈顶 20 字）写入 RTC 用户内存（断电丢失、崩溃复位保留）
2. 重启后 `GET /api/crashdump` 读出现场
3. 用 `xtensa-lx106-elf-nm` / `addr2line` 对着 `firmware.elf` 解码：

```
exccause = 3 (LoadStoreError 非对齐访问)
excvaddr = 0x4025A4A5  ← 正在读的地址（奇数！）
nm: _ZL13INDEX_HTML_GZ = 0x4025A165  ← 数组基址就是奇数，excvaddr = 基址+832
addr2line 栈回溯: ClientContext::_write_from_source → precache (lwIP 校验和预计算)
```

**根因**：链接器把 gzip 字节数组 `INDEX_HTML_GZ` 放在**奇数地址**，lwIP 发送路径的软件校验和（`precache`）对源数据做 **word 级对齐访问**，奇地址加载触发 `EXCCAUSE=3` 直接崩机。原版 `sendContent_P` 内部切分边界**概率踩中**（看似网络问题），分块版每块必踩（看似改坏了）——其实都是崩溃，不是网络。

**修复**（[web_config.cpp](src/web_config.cpp)）：
- 发送循环先 `memcpy_P` 到 **4 字节对齐的 RAM 缓冲**再交给 `WiFiClient::write`，对任何基址免疫
- 生成脚本 [gen_page_gz.py](scripts/gen_page_gz.py) 给数组声明加 `aligned(4)` 纵深防御

**经验总结**：
1. **ESP8266 上 PROGMEM 字节数组永远不要直接交给 lwIP/TCP 发送**——先 `memcpy_P` 到对齐 RAM。`sendContent_P` 对字符串安全（逐字节读），但对任意二进制数据存在奇地址陷阱
2. **"概率性网络故障"要怀疑崩溃**：页面截断 + 复位原因为 `Exception` 时，先查崩溃，再查网络
3. **无串口的远程取证完全可行**：`custom_crash_callback` + RTC + `/api/crashdump` + Web OTA 组合拳，本次全程未碰串口
4. **断点信息别扔**：崩溃现场的 `excvaddr` 指向的地址减去数据基址，能直接算出"崩在第几字节"——比看现象猜网络快得多

**验证**：OTA 部署修复版后，5 次连续页面访问均 23413 字节完整送达，uptime 连续递增零重启。

### 踩坑实录二：手机端按钮"卡死无响应"（v5.4）

> 表象是"设备坏了"，实为前端锁死。典型症状：电脑端操作一切正常，手机（iOS）访问页面点继电器开关偶发无响应；重启设备后立刻恢复。

**排查过程**（复用上次搭好的远程取证体系）：
1. 先查 `/api/crashdump`：`magic=0`，手机操作**没有**触发崩溃——排除设备崩溃
2. 部署请求级日志固件（关键 handler 进出打点存环形缓冲，`/api/reqlog` 读取）：手机复现时轮询全部正常（`st-in → st-out` 间隔仅 6-8ms），设备侧无任何挂起
3. 锁定前端：继电器函数 `tr()` 的 `_relayBusy` 防抖锁**没有超时兜底**——fetch 永不回调，锁永不释放，此后所有按钮点击被 `if(_relayBusy) return` 静默吞掉

**根因**：iOS 锁屏/切后台时 Safari 会挂起页面 JS，挂起期间在途的 fetch 可能**永不回调**。电脑浏览器从不挂起标签页，所以"手机卡、电脑不卡"。重启设备后所有 TCP 连接被杀 → 挂死的 fetch 立刻失败 → 锁释放 → 按钮复活——这正是"重启就好"的原因。

**修复**（[index.html](src/index.html)）：给 `_relayBusy` 加 5 秒超时强制解锁（与轮询超时同款模式），fetch 挂死最多锁 5 秒自动恢复。

**经验总结**：
1. **任何"防抖锁"必须配超时兜底**：`busy` 标志 + 永不回调的回调 = 永久假死。超时是廉价保险
2. **"重启就好"指向状态而非硬件**：重启清掉了什么（连接？状态？缓存？），那个东西就是嫌疑人
3. **"手机卡、电脑不卡"= 移动浏览器生命周期差异**：iOS 挂起页面是常态，所有在途请求都可能没有下文，前端代码必须假设 fetch 随时会死
4. **远程取证体系可以复用**：上次为崩溃搭的 OTA + 诊断端点，这次加个请求日志就定位了前端问题——设备端日志 + 浏览器 console 双向对照，几分钟收敛

## 目录结构

```
esp8266-powerstrip/
├── src/                      # 源代码
│   ├── main.cpp             # 主程序
│   ├── config.h             # 配置定义（EEPROM 地址集中管理）
│   ├── gpio_mgr.cpp/h       # GPIO/继电器管理（Ticker 脉冲兜底与延迟提交）
│   ├── button_mgr.cpp/h     # 物理按键处理（GPIO4 中断唤醒 + 去抖）
│   ├── wifi_mgr.cpp/h       # WiFi 管理与三档省电休眠调度
│   ├── mdns_responder.cpp/h # 自研 RFC 6762 mDNS + RFC 4795 LLMNR 应答器
│   ├── time_mgr.cpp/h       # 时间同步仲裁（NTP 优先 / 浏览器校正）
│   ├── relay_log.cpp/h      # 继电器动作持久化环形日志
│   ├── index.html           # Web 页面源文件（可直接编辑）
│   ├── index_html_gz.h      # 页面 gzip 数组（构建时自动生成，勿手改）
│   ├── web_config.cpp/h     # Web 服务器（含 Captive Portal）
│   ├── sy7t609.cpp/h        # 电能芯片驱动（状态机非阻塞读取与空闲降频）
│   ├── sy7t609_def.h        # SY7T609 寄存器/校准常量定义
│   ├── energy_mgr.cpp/h     # 用电统计（延迟提交）
│   ├── mqtt_mgr.cpp/h       # MQTT 客户端
│   ├── ota_mgr.cpp/h        # OTA 升级（禁用 Core LEAmDNS）
│   └── log_buffer.cpp/h     # 日志缓冲与 RTC 崩溃日志
├── .github/workflows/        # CI 自动发版流水线
│   └── release.yml          # 云端编译、产物校验、写 dist/、发布 Release 与刷 CDN
├── scripts/                  # 构建与发版脚本
│   ├── gen_page_gz.py       # 预构建：index.html → index_html_gz.h
│   └── release.py           # 本地一键干净编译、版本/魔数校验、发布 Release 与刷 CDN
├── cmpower-firmware/        # ESPHome 集成与固件分析
├── cmpower原理图.svg        # 硬件原理图
├── platformio.ini           # PlatformIO 配置
└── README.md                # 本文档
```

> 修改 Web 页面：直接编辑 `src/index.html`，`pio run` 时预构建脚本自动重新生成 gzip 头文件，无需其他操作。

## 依赖库

- [PubSubClient](https://github.com/knolleary/pubsubclient) - MQTT 客户端
- [EspSoftwareSerial](https://github.com/plerup/espsoftwareserial) - 软件串口
- ESP8266 Arduino Core 内置库：`ESP8266WiFi`、`ESP8266WebServer`、`DNSServer`、`ArduinoOTA`、`Ticker`、`EEPROM`（mDNS/LLMNR 由自研 `src/mdns_responder.cpp` 实现，运行时不启用 Core `ESP8266mDNS`）

## 许可证

MIT License

## 版本历史

- **v5.10.26** - 修复手机版横滑翻页：手指落在「24 小时时间段循环」卡片与「设备信息」卡片上时无法左右滑动（这两张卡此前整体被标了 `no-swipe`）；现在只有循环卡内的时间轴（`#cycleTrack`，需横向拖拽创建时段）保持禁滑，卡片其余区域与设备信息卡均可横滑翻页
- **v5.10.25** - **在线固件更新闭环加固**：替换默认 `ESP8266HTTPUpdateServer` 为自研加固 `/update`（刷写期间禁止 WiFi 休眠/扫描/计量并持续喂狗、刷写前自动落盘 EEPROM、校验 `0xE9` 魔数与最小体积、失败严格返回 HTTP 500 JSON，消除失败误报成功）；`/api/checkupdate` 新增 `freeSpace` 预校验；前端补齐 30 分钟静默自动查新、修复轮询误清 `updBadge` 与失败后 `_upgrading` 锁死 Bug、升级为四源并行检测 + 四 CDN 镜像顺序容错下载（`cdn/fastly/gcore.jsdelivr` + `raw.githubusercontent`）+ 浏览器端魔数/SHA-256 校验，移除手动 OTA 误关 EEPROM 电表开关逻辑；新增 `.github/workflows/release.yml`（支持 `workflow_dispatch` 云端一键发版与 tag 发布）并加固 `scripts/release.py`（强制干净编译、魔数与编入版本号断言、`--notes`/`--dry-run`、自动刷新 jsDelivr 缓存）；**三档省电架构与深度功耗优化**：新增「常醒 / 均衡 (Modem-sleep) / 极致 (Light-sleep)」三档省电选择器（EEPROM `146`，`/api/power_mode`，Web「功耗优化」卡片实时显示休眠态、热点态与发射功率）；均衡/极致模式联网后自动关闭冗余 SoftAP 切入纯 STA 休眠并在断网时自动恢复；**GPIO4 按键 `IRAM_ATTR` 中断 + mDNS/LLMNR `onRx` 轻量 `esp_schedule()` 亚毫秒唤醒**（命中 `power.local` 提前唤醒至 `NONE_SLEEP`，兼顾单芯片 ~3–8 mA 空闲电流与即时响应）；空闲主循环动态 `esp_delay(20/100)`；继电器全关空闲时 SY7T609 降频至 3s/5s、MQTT 心跳与空闲上报放宽至 60s；`boostTxPower()` 超时立即回落至 RSSI 适配功率；**硬件看门狗与稳定性加固**（`ArduinoOTA.begin(false)` 禁用 Core `LEAmDNS`、继电器使能脉冲 `Ticker` 10ms 自动拉高兜底、消除扫描重入与 `/api/scan` 栈溢出、异步 `RelayLog` 提交防 `flushPendingEEPROM` 饿死、MQTT 2s 超时、修复 `ButtonDetect`/计费历史/月度电量滚存/红灯闪烁计时冲突与 `custom_crash_callback` 边界防护）
- **v5.10.24** - 重新构建发布（修复 v5.10.23 首次发布时构建未重编、版本字符串仍为 5.10.22 的问题）；内容同 v5.10.23：EEPROM 地址冲突修复与迁移、UART0 串口冲突修复（`DBG_SERIAL_PRINTF`）、mDNS/LLMNR responder 重写（UdpContext/netif）、拔除检测空载死区修复（`p >= 0.0f` + 电压 >50V 校验）、Web JSON 转义、SY7T609 分段喂狗（`delayWithWdt`）、WiFi `isConnecting()`
- **v5.10.23** - 底层稳定性修复合集：**EEPROM 地址冲突修复**（`MDNS_ALWAYS` 219→144、`SY7T609_CALIB_FLAG` 212→145；拔除断电阈值与红灯开关地址集中到 config.h 统一管理，防止覆盖）；**UART0 串口冲突修复**（SY7T609 占用 UART0 时调试日志不再写 Serial，新增 `DBG_SERIAL_PRINTF`）；**mDNS/LLMNR responder 重写**（改用 UdpContext/netif 接口，遵循 RFC 6762/4795）；**拔除检测空载死区修复**（空载时芯片把功率钳到 0.0W 导致检测失效——改为 `p >= 0.0f` 参与判定，并用电压 >50V 排除未上电无效读数）；**Web JSON 字符串转义**（`jsonEscape`）；SY7T609 `delay` 分段喂狗（`delayWithWdt`）；WiFi 增加 `isConnecting()` 接口
- **v5.10.21** - 24h 循环新增**生效星期**（周一至周日勾选，EEPROM 1006 位图，默认全周；只影响开启，跨午夜可完整走完）；新增**继电器动作持久化日志**（EEPROM 环形 24 条，掉电保留，每条含时间+动作+主副状态+原因标签：循环/倒计时/长通/拔除/计费/人来上电/按键/网页/启动，页面系统信息卡可查，`/api/relaylog`）；**功耗优化**：自适应 WiFi 休眠（空闲 5 分钟 MODEM_SLEEP，省约 50mA）、页面轮询自适应（隐藏即停/挂屏降频）、"保持局域网域名常醒"开关；**拔除检测**：循环上电后 10 秒宽限期，长通分支纳入「拔除断电」开关控制（此前无视开关）；**检测更新改三源并行**（jsDelivr 列表 / latest.json / GitHub API 实时源，2.5s 超时容错），一键升级按钮按检测结果门控；页面设备 IP 点按复制；时钟渲染 1s→30s；移除 302 缓存穿透与 `no-store` 响应头（恢复 bfcache，修复切回前台整页重载）；mDNS 补 AAAA/ANY/多问题应答（安卓方向兼容）
- **v5.8.2** - 长通下拔除断电开关恢复可用：前端去掉主页开关的置灰与点击拦截（v5.7 遗留），显示真实状态；卡片副文案注明"长通下仅关副路"
- **v5.8.1** - 名字解析修正：mDNS 标准查询（源端口 5353、ID=0）按 RFC 6762 应组播应答，此前只发单播会被 Windows/iOS 解析器忽略——改为组播+单播双发；新增 **LLMNR responder**（224.0.0.252:5355，应答单标签名 `power`）——Windows 无 Bonjour 时用 `http://power/` 访问（.local 的多标签解析 Windows 原生支持有限）；长通拔除检测废弃 EMA 均值差值方案（SY7T609 测总进线功率，主负载波动会污染均值导致漏报/误动作），改为复用拔除阈值配置：总功率低于阈值持续 5 秒 → 仅关从继电器，宁漏不误
- **v5.8** - 长通模式完善：从继电器成为受控对象——倒计时与 24h 循环在长通下自动降级为 slave-only（到期/时段结束只关从），物理按键单按切换从继电器，MQTT 下发只能控制从继电器，拔除检测改用功率差值判断；`/api/timer`、`/api/cycle` 在长通下恢复可用；新增自研轻量 mDNS responder（双接口监听 5353 组播，按来源接口回 A 记录，替换 core MDNS）——修复 AP 模式下 `power.local` 无法解析与局域网 mDNS 不生效（modem sleep 丢组播包，responder 运行期间强制 NONE_SLEEP）；修复继电器卡片长通行与锁定行之间的双分隔线
- **v5.7** - 新增**长通模式**：主继电器强制常开，Web/按键/倒计时/24h 循环/人来上电/计费的关闭请求全部在 `setRelayMaster`/`setRelays`/`stopTimer` 入口拦截；开启时自动停止倒计时与 24h 循环、结束计费会话，人来上电暂停但配置保留（关闭长通后恢复）；状态存 EEPROM（地址 750），断电重启后自动恢复常开；`/api/latch` 开关，`/api/status` 新增 `lt` 字段；首页继电器卡片新增长通开关，受影响功能置灰禁用
- **v5.6** - 时间同步重构：统一 `TimeManager` 时间出口，NTP 联网校时优先、浏览器手动校正回退（NTP 可用时拒绝浏览器覆盖）；新增首页右上角设备时钟（本地每秒推进，按时间源区分颜色）；离线时系统 RTC 持续计时不影响定时/24h 循环；断电不持久化时间，重启必须重新校时；24h 循环增加时间有效性门控，未校时时不动作
- **v5.5** - 功率计算重构：始终采用芯片有功功率（含功率因数语义），新增**空载自动零点校正**自动消除空载/采样零漂导致的负功率与虚高；不再退回 V×I 视在功率。默认自动、免手动校准，空载约 4 秒后完成，UI 显示"自动校准完成"绿色状态；隐藏全局滚动条
- **v5.4** - 修复手机端按钮"卡死无响应"：iOS 挂起页面时在途 fetch 可能永不回调，`_relayBusy` 防抖锁无超时兜底导致永久假死；加 5 秒强制解锁。新增请求级诊断日志（`/api/reqlog`），详见「踩坑实录二」
- **v5.3** - 修复 Web 页面发送导致设备崩溃：gzip 字节数组被链接到奇数地址，lwIP 校验和做 word 级访问触发 `EXCCAUSE=3` 直接崩机（v5.2 起的概率性卡加载同根因）；发送改为 `memcpy_P` 到 4 对齐 RAM 缓冲 + 分块续传（兼修弱信号短写截断）；新增远程崩溃取证能力（`custom_crash_callback` + RTC + `/api/crashdump`，详见「踩坑实录」）
- **v5.2** - 页面 gzip 交付：Web 页面预压缩（104KB→23KB，Flash -8%），AP 直连首屏加载提速；文档与代码同步（移除未实现的 UDP 广播章节、新增 24h 时间轴截图、版本号修正）
- **v5.1** - 24小时循环重构：可视化 24 小时时间轴（拖拽创建/调整、轻点编辑、跨午夜、一键反向选择）；时段上限 3→6（EEPROM V3 自动迁移）；运行状态实时反馈行；时段重叠前后端双重校验；循环启用改为蓝/绿状态按钮；二级页面卡片按功能性/维护性重排；循环轮询不再覆盖输入框（修复时段设置失效）
- **v5.0** - UI 重构：电费计算卡片移除（电价迁入计费供电、清零迁入系统设置、电量校准迁入更多设置电量检测卡片）；拔除断电合并到功耗优化；用电历史底部添加当前/本月/上月三数据项；加载动画超时修复（fetch 5s 超时 + 3s 保底重试）；mDNS 可靠性提升（begin 重试 3 次 + update 提频）；Captive Portal 跨平台兼容（Android/Windows 探测端点）；SY7T609 readRegister 状态机化（主循环零阻塞）；EEPROM 地址冲突修复与清理
- v4.9 - WiFi 发射功率优化、RSSI 动态功率调整、EnergyManager 延迟提交
- v3.6 - 计费供电支持能量/金额/时长阈值及历史账单，人来上电"等待记录"初始状态修复，物理按钮单击/双击功能调整，AP 模式 Captive Portal 重定向到 power.local
- v3.5 - 新增 mDNS 局域网域名自定义（默认 power.local）
- v3.4 - 新增 UDP 设备发现广播
- v3.3 - 人来上电倒计时防重检、按键检测、更多配置二级页面
- v3.2 - 物理按钮自动倒计时、WiFi 睡眠模式优化
- v3.1 - 按钮双击响应优化
- v3.0 - 卡片排序、AP 后缀、WiFi 检测、继电器同步修复
