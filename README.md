# ESP32-S3 → EPSON L3151 AirPrint 打印服务器

把一块 **ESP32-S3 开发板**插在 **爱普生 L3151（L3150 系列）** 的 USB 口上，让 iPhone / iPad / Mac 在系统「打印」里直接看到它、用 **AirPrint** 打印。

L3151 只认爱普生的 **ESC/P-R** 语言、固件里没有 AirPrint。这个项目做的是：

```
iPhone（AirPrint / IPP + URF 页面）
   │  Wi-Fi 2.4 GHz，mDNS _ipp._tcp,_universal，IPP 631
   ▼
ESP32-S3（ESP-IDF 固件）
   ├─ 上游 ngxson/esp32-usb-to-airprint 的 AirPrint/IPP 服务端 + URF 解码
   ├─ 自研 epson-l3150 驱动：把光栅行编码成 ESC/P-R（RGB888 行 + RLE）
   ├─ 网页维护界面（配网 / 改名 / 状态 / 日志 / 测试页 / 取消 / OTA / PIN）
   └─ USB Host（OTG 口）→ USB 打印机类 Bulk OUT
   ▼
EPSON L3151：打印（分色/加网由打印机自己完成）
```

主要是给 L3151 写的，但驱动走的是通用 ESC/P-R 命令序列，理论上其它只认 ESC/P-R 的爱普生喷墨机也能借鉴（未验证）。

---

## 功能特性

- ✅ **原生 AirPrint**：iPhone 打印面板直接出 `EPSON L3151 (ESP32)`，无需装 App
- ✅ **网页维护界面**（手机优先、中文/English 切换）：`http://l3151-print.local/`
  - **配网**：无配置或 30 秒连不上 → 自动开开放热点 `ESP32 airprint wifi config`（强制门户，`192.168.4.1`）；已联网时可在网页「开启配网热点（10 分钟）」或**空闲长按 BOOT 5 秒**，原网络保持在线；改网失败自动回滚
  - **备用 Wi-Fi**：可再存一组 SSID，主网络连不上或信号持续很弱（< -85 dBm）时自动切换
  - **名称**：AirPrint 服务名 + 主机名即时生效（重新发布 mDNS），可一键恢复默认
  - **状态总览**：打印机（USB/型号/驱动/作业/进度）、网络（SSID/IP/RSSI/MAC/mDNS）、系统（版本/运行时间/内存/复位原因/时间同步）
  - **打印机操作**：网页打印测试页、取消当前作业（AirPrint 作业与测试页均可）、重新检测 USB 端口状态
  - **打印记录**：最近 **50 条**已结束的打印作业（AirPrint / 网页测试页 / 按键测试页），显示时间、来源、状态、页数、耗时、数据大小；存 NVS **重启不丢**，可「加载更多 / 清空记录」
  - **维护**：运行日志（高亮/复制/下载 `.txt`）、**网页上传固件 OTA**、重启、恢复出厂
  - **可选管理 PIN**（4–8 位，默认不启用）：启用后改网/改名/重启/恢复出厂/OTA 等写操作需要 PIN
- ✅ **自动时间同步**（SNTP，用于 IPP 时间属性与界面显示）
- ✅ 已验证机型：**EPSON L3151**（USB `04B8:1143`，`L3150 Series`，固件 `ESCPR1`）。测试页 A4 360 dpi 约 20 秒一页

## 硬件要求

| 件 | 说明 |
|---|---|
| 开发板 | **ESP32-S3 核心开发板（Wi-Fi + 蓝牙）**：**ESP32-S3-DevKitC-1 / WROOM-1 模组，乐鑫 ESP32-S3-WROOM-1，N16R8**（16 MB Flash + 8 MB Octal PSRAM；商品名常见写法「ESP32-S3 核心开发板 WiFi蓝牙 DevKitC-1 WROOM-1 乐鑫 N8R2 N16R8」）。**本项目固件按 N16R8 构建**；N8R2（8 MB Flash + 2 MB Quad PSRAM）需自行改 `platformio.ini` 分区表与 PSRAM 配置，不能直接刷 |
| 板子上的两个 Type-C | **`ESP32-OTG`**（GPIO19/20 原生 USB）→ **接打印机（走数据）**；**`USB转串口`**（CH340C）→ **接电脑烧录/看日志，或接 5V USB 电源给板子供电** |
| 打印机 | EPSON L3151（L3150 系列），打印机**单独接市电** |
| 线材 / 电源 | ① Type-C 公 → USB-B 公（方口）**数据线**：板子 OTG 口 → 打印机 USB 口；② Type-C **供电线** + **5V USB 电源适配器**（手机充电头即可）：插板子「USB转串口」口 |
| 电脑（仅烧录 / 调试时需要） | Windows / macOS / Linux，装 PlatformIO（VS Code 插件或 `pio` CLI）与 Python 3 |

![ESP32-S3-N16R8 开发板两个 Type-C 口说明](docs/images/esp32-s3-n16r8-board.jpg)

*ESP32-S3-N16R8 开发板功能标注图（用户提供）：左侧 `ESP32-OTG` 接打印机；右侧 `USB转串口`（CH340C，旁边 TXD 指示灯）用于烧录、看日志和**给板子供电**；板载 WS2812 RGB 灯（GPIO48）、RESET / BOOT 按键（BOOT = GPIO0）。*

### ⚠️ 供电说明（重要）

- **板子的 `ESP32-OTG` 口不对外供电**：打印机控制板不能靠 OTG 口取电，**打印机必须自己接市电**；OTG 线只走 USB 数据，不负责供电。
- **板子自身需要独立供电**：日常使用时，用 Type-C 线把板子的 **「USB转串口」口（CH340C）接到 5V USB 电源适配器**（普通手机充电头即可）；烧录 / 看日志时这个口接电脑的 USB 口（电脑同时给板子供电）。
- 所以正常工作要接 **两根线**：`OTG 口 ←→ 打印机 USB-B`（数据）＋ `USB转串口口 ←→ 5V USB 电源`（供电）。**只插 OTG 口板子不会工作。**

## 快速开始

```bash
cd firmware
cp .env.example .env        # 首次构建会自动生成；也可以在网页配网，.env 留空即可

# 编译（首次会下载 PlatformIO 的 espressif32 平台 / mdns 组件 / npm 依赖，需要联网）
pio run -e esp32s3

# 烧录：--upload-port 改成你的串口号（CH340 那个口，例如 COM6）
pio run -e esp32s3 -t upload --upload-port COM6

# 看串口日志（可选）
pio device monitor -p COM6 -b 115200
```

也可以先把固件放到板子上、然后全程用手机配网：

> 接线：OTG 口 → 打印机 USB-B；「USB转串口」口 → 5V USB 电源（充电头）；打印机自己接市电。

1. 板子通电，若无 Wi-Fi 配置会自动开热点 **`ESP32 airprint wifi config`**（无密码）。
2. 手机连这个热点，通常会自动弹出配网页（没弹就浏览器开 `http://192.168.4.1/`）。
3. 选你的 2.4 GHz Wi-Fi、输密码、保存 → 成功后热点关闭。
4. 手机连回原 Wi-Fi，在任意 App 点「打印 / 分享 → 打印」，打印机列表里出现 **EPSON L3151 (ESP32)**。
5. 浏览器打开 `http://l3151-print.local/` 进入维护页（或 IP，例如 `http://192.168.1.62/`）。

更多：**构造 / 协议 / API / 踩坑** 见 [`docs/PROJECT_NOTES.md`](docs/PROJECT_NOTES.md)，产品需求见 [`docs/PRD_ESP32_web_ui.md`](docs/PRD_ESP32_web_ui.md)。

## 网页维护界面说明

浏览器打开 `http://l3151-print.local/`（或设备 IP，如 `http://192.168.1.62/`）。手机优先布局；右上角 `EN / 中文` 一键切换语言；左上角圆点表示打印机是否就绪；处于配网模式时顶部会出现黄色提示条。界面分 4 个 Tab：

### ① 状态（Status）

| 卡片 | 显示内容 / 可做什么 |
|---|---|
| 打印机 | 状态（就绪 / 打印中… / 打印机未连接 / 未识别的打印机 / 不可用）、设备型号（`EPSON L3150 Series`）、硬件（`USB 0x04B8:0x1143 · epson-l3150`）、AirPrint 名称、当前作业（名称 + 进度%）、送纸器/缺纸排查提示；**打印中会出现「取消当前作业」按钮**，可中途取消 AirPrint 作业或网页测试页 |
| 网络 | 模式（已连接 / 配网热点（未联网）/ 已联网 + 配网热点）、当前 Wi-Fi SSID、IP 地址、信号（dBm + 档位）、MAC 地址、访问地址、mDNS 广播状态（已发布/未启动） |
| 系统 | 固件版本 + 构建时间、主机名、运行时间、空闲内存（内部 RAM / PSRAM）、复位原因（上电 / 软件重启 / 看门狗…）、当前时间（NTP 同步后显示，否则提示等待同步）、**芯片温度**（ESP32-S3 内置温度传感器，读的是芯片自身温度而非室温，一般比室温高 10–20 °C；≥70 °C 时标红） |

### ② 网络（Network）

| 卡片 | 显示内容 / 可做什么 |
|---|---|
| 当前网络 | 模式、当前 Wi-Fi、IP、备用网络（如果有） |
| 连接 Wi-Fi（只能 2.4GHz） | 「扫描附近 Wi-Fi」→ 列表显示 SSID/信号/是否加密，点选自动填入；输入密码（可勾选显示明文）→「保存并连接」（试连最多约 25 秒，成功保存；失败自动恢复原配置）；「清除网络配置」→ 清主/备网络并重启进入配网热点模式 |
| 备用 Wi-Fi（可选） | 填备用 SSID + 密码 →「保存备用」/「清除备用」；主网络连不上或信号持续很弱（< -85 dBm）时自动切换 |
| 配网热点（不改原网络） | 「开启配网热点（10 分钟）」：设备保持在线，同时另开 `ESP32 airprint wifi config`（无密码）；手机连上后访问 `http://192.168.4.1/` 选新 Wi-Fi；10 分钟自动关闭。空闲时长按 BOOT 键 5 秒等效 |

### ③ 名称（Name）

| 项 | 说明 |
|---|---|
| 服务名称 | 显示在 iPhone / iPad / Mac 打印列表里的名字（默认 `EPSON L3151 (ESP32)`，支持中文，≤40 字节） |
| 主机名 | 仅小写字母/数字/连字符，决定访问地址 `http://<主机名>.local/`（默认 `l3151-print`） |
| 「保存」/「恢复默认名称」 | 保存后写入 NVS 并**立即重新发布 mDNS**，无需重启；iPhone 可能需约 1 分钟或重开 Wi-Fi 才显示新名字 |

### ④ 维护（Maintenance）

| 卡片 | 显示内容 / 可做什么 |
|---|---|
| 打印机检测 | 「打印测试页」（A4 彩色测试页，约 20–60 秒）；「重新检测 USB」：重新读取设备信息 + Printer Class `GET_PORT_STATUS`（显示端口状态、是否缺纸、是否选中、有无错误） |
| 打印记录 | 最近 50 条已结束的打印作业（AirPrint / 网页测试页 / 按键测试页）：每条显示作业名（或来源）、结束时间（NTP 未同步时显示相对时间）、来源、状态（完成/已取消/失败）、页数、耗时、数据大小；每次加载 10 条，「加载更多」翻页，「清空记录」一键清空（设了 PIN 时需 PIN）。记录存 NVS，重启后保留；只统计经过 ESP32 的作业 |
| 运行日志 | 「刷新日志」读取最近约 12 KB 设备日志（错误红、警告黄、启动标题蓝高亮）、「复制」、「下载 .txt」；日志不含 Wi-Fi 密码与管理 PIN |
| 固件升级（OTA） | 选本地 `firmware.bin` →「上传并升级」：显示上传进度百分比 → 写入另一 OTA 分区 → 校验 → 自动重启；新固件健康运行 20 秒自动确认，无效/损坏文件会被拒绝且不会切换固件 |
| 重启 | 二次确认后重启，约 15 秒后页面自动刷新 |
| 恢复出厂设置 | 输入 `RESET` 确认：清除 Wi-Fi（含备用）、服务名、主机名、管理 PIN，重启进入配网热点（固件保留） |
| 管理 PIN（可选） | 默认未设置（所有操作无需 PIN）。可设 4–8 位数字；设置后改网、改名、重启、恢复出厂、OTA、打印/取消测试页等写操作需输入 PIN（页面会弹框输入并记住在当前浏览器）；输入当前 PIN + 新 PIN 留空保存 = 关闭 |

> L3151 无电子墨量检测，页面不显示墨量（见「已知限制」）。

## 验证记录（EPSON L3151 实测）

> 以下全部在真机 **EPSON L3151**（USB `04B8:1143`，`L3150 Series`，固件 `ESCPR1`，只认 ESC/P-R）上完成；测试固件 v0.4.0 ~ v0.5.3，板子为 ESP32-S3-N16R8，打印机接板子 `ESP32-OTG` 口。

| # | 验证项 | 方法 | 结果 |
|---|---|---|---|
| 1 | **ESC/P-R 数据流真机出纸** | PC 用 `tools/epson_escpr_test.py` 生成 A4 360 dpi 测试页（7 根色条、50% 灰块、文字 “L3151 / ESCPR OK”、边框），经 Windows RAW 队列（USB001）直发打印机 | ✅ 出纸：7 色条颜色正确、灰块中性、文字清晰、右/下/左边框正确；**顶部边框缺失是本机送纸器机械老毛病**，与数据流无关（同一文件后来经 ESP32 打印一致） |
| 2 | **C 驱动与 Python 基准逐字节对比** | `tools/test_driver_host.c` 把 `components/printers/epson_escpr.c` 编进主机程序生成作业，用 `tools/compare_jobs.py` 与第 1 步 Python 作业对比 | ✅ 命令帧（`setq/setj/JS/PP`）、几何、3970 行行数与像素完全一致（仅 5×7 字形 K 有意不同） |
| 3 | **ESP32 识别爱普生 USB** | 烧录后看串口日志 | ✅ `04b8:1143 "EPSON" "L3150 Series"`；1284 ID = `MFG:EPSON;CMD:ESCPL2,BDC,D4,D4PX,ESCPR1,END4,GENEP;MDL:L3150 Series;…`；匹配驱动 `epson-l3150`，`printer ready` |
| 4 | **ESP32 端到端 AirPrint 链路（URF→ESC/P-R→USB）** | PC 用 `tools/esp32_ipp_test.py` 向 ESP32 的 631 端口提交 `image/urf` A4 360 dpi 作业，ESP32 解码 URF → epson-l3150 驱动 → USB OTG → L3151 | ✅ HTTP 200、IPP 状态 `0x0000`、`job-completed-successfully`，耗时约 19.8 秒/页，打印机实际出纸 |
| 5 | **iPhone 真机配网 + AirPrint 打印** | iPhone 连 `ESP32 airprint wifi config` 热点完成配网，再从系统「打印」选 `EPSON L3151 (ESP32)` 打印一份 **7 页英语学案** | ✅ 配网成功、打印成功，网页作业记录显示该作业 `completed`（7 页） |
| 6 | **网页打印测试页** | 维护页按钮 / `POST /api/printer/testpage`（C 版 `print_job_test_page` 在 ESP32 上直接驱动打印机） | ✅ `{"ok":true,"bytes":497769,"ms":21508,"dpi":360}`，字节数与 PC 基准一致，实际出纸 |
| 7 | **中途取消打印** | ① AirPrint/IPP 作业进行中调用 `POST /api/printer/cancel` ② 网页测试页打印中取消 | ✅ ① 约 5 秒后中止，IPP 返回 `job-state 7 (canceled) / job-canceled-by-user`；② 测试页返回「已取消」并记入最近作业；打印机均恢复 `idle / Ready` |
| 8 | **USB 端口状态重检** | `POST /api/printer/recheck`（Printer Class `GET_PORT_STATUS`） | ✅ `vid=0x04B8, pid=0x1143, port_status=0x18（selected + no error）` |
| 9 | **网页 OTA 升级后仍可正常打印** | 上传 2.2 MB `firmware.bin` 到 `/api/ota` → 重启 → 确认 `ota_state valid` | ✅ 16.8 秒写完 `ota_1` 分区，20 秒健康确认通过；Wi-Fi、名称保留，打印机仍 `Ready`；损坏/过小固件首块即被拒（`ESP_ERR_OTA_VALIDATE_FAILED`），不重启 |
| 10 | **打印记录持久化（v0.5.0）** | AirPrint 作业（`esp32_ipp_test.py`）、网页测试页正常完成、测试页缺纸卡住后中途取消 | ✅ 均自动入「打印记录」：AirPrint→`source=airprint, state=completed, pages=1, dur_ms=28000, name="PC URF test"`；网页测试页→`source=web, state=completed, pages=1, bytes=497769, dur_ms=29238`；取消→`source=web, state=canceled, pages=0` |
| 11 | **记录分页 / 重启保留 / 清空与 PIN** | `GET /api/history?limit=1&offset=1`；`POST /api/system/reboot` 后再查；设 PIN 后无 PIN / 带 PIN 调 `POST /api/history/clear` | ✅ 分页返回 id=2；重启后 3 条记录（AirPrint+测试页+取消）完整保留；无 PIN 清空返回 HTTP 403 `pin_required`，`?pin=xxxx` 清空成功（`total=0`），随后关闭 PIN |
| 12 | **「名称」页空白修复（v0.5.0）** | 原状态卡 `span#p-name` 与名称页 `section#p-name` 重名，切换 Tab 只隐藏了 span、section 恒为 `hidden` | ✅ 状态 span 改名 `p-airname`；页面无重复 id、无缺失 id 引用，JS `node --check` 通过 |
| 13 | **芯片温度（v0.5.1）** | `/api/status` 的 `system.temp` 与状态页「系统 → 芯片温度」；开机日志 | ✅ 日志 `temperature_sensor: Range [-10°C ~ 80°C], error < 1°C`、`chip temperature sensor ready: 44.8 C`；`/api/status` 返回 `"temp":46.8`，页面行 `s-temp` 存在；连续采样稳定在 46.8 °C（芯片 die 温度，高于室温属正常） |
| 14 | **页首乱码「284.4 / @EJL」修复（v0.5.2）** | 用户实打发现首页左上印出 `284.4` 与 `@EJL`。根因：驱动开头 IEEE-1284.4 退出包序列第二行 `@EJL` 只补了 1 个空格（全包 23 B），而长度字段 `0x1B` = 27 B；打印机错帧后把残余字节当文字打印 | ✅ 对照官方 GPL `epson-escpr-api.c` 的 `ExitPacketMode` 补齐为 `@EJL` + 5 空格 + `\n`（整包 27 B）；host 对比 C/Python 作业 PASS；网页测试页作业 497,773 B（原 497,769，+4 B = 补齐字节）12.6 s 正常出纸 |
| 15 | **页眉/顶部内容被吃掉 → 上边距补偿（v0.5.3）** | 修掉乱码后用户发现首页顶部缺约 15 mm（顶横条不见、色条几乎贴边）。逐像素量旧照片对比同几何：水平正常、纵向整体偏高约 15 mm = **进纸定位送过头约 15 mm**（硬件特性） | ✅ 驱动 `margin_top` 3 mm → **18 mm**（IPP 同步声明，iPhone 排版也多留 15 mm）；测试页 473,704 B / 9.9 s，照片确认 **3 mm 顶横条回来、四周边框完整、`L3151 / ESCPR OK` 与色条位置正确** |

![L3151 打印出的 ESC/P-R 测试页](docs/images/l3151-escpr-testpage.jpg)

*真机出纸实拍：PC 端构造的 ESC/P-R 测试页经 USB 送到 L3151 打印——7 根色条、50% 灰块、“L3151 / ESCPR OK” 全部正确；顶部边框缺失是这台机器送纸器的机械老毛病。*

**这台 L3151 的已知硬件特点（非固件问题）**

- **送纸器机械老毛病**：偶发报送纸器故障；**进纸定位会偏约 15 mm**（顶部几毫米～一厘米多印不出来：以前测试页顶部边框缺失、修掉页首乱码后露出页眉缺失）。**固件已把上边距从 3 mm 调到 18 mm 补偿**（v0.5.3，IPP 同步声明让 iPhone 排版也留出这段），补偿后测试页顶横条、四周边框完整。进纸失败时仍可能整张卡住，重试或换纸即可。维护页已加排查提示。
- **没有电子墨量检测**：L3151 属于无屏基础款，墨仓里没有传感器，爱普生官方口径是「实际余量请目视墨仓刻度线」；软件里的墨量即使有也是按耗墨估算，无屏机型通常不提供百分比。所以网页不显示墨量、不造假数据。
- 只支持 **2.4 GHz Wi-Fi**；USB Full Speed 下 A4 360 dpi 彩页约 20 秒/页。

**未验证 / 未做的**

- 除 A4 360 dpi 外的纸型/分辨率（驱动只声明 A4/Letter、360 dpi；Letter 未实打，600 dpi 不声明）。
- 照片类大图、超长多页文档的速度与内存压力（已验证 7 页文档经 iPhone 打印）。
- 其他爱普生型号（协议为通用 ESC/P-R，但只在这台 L3150 系列上调过参数）。
- 备用 Wi-Fi 的真实断网自动切换（逻辑已实现，无第二台 AP 可测）。

## 固件版本与 bin 文件

编译好的固件放在 [`firmware/bin/`](firmware/bin/)（每个发布版本一份 `.bin` + `SHA256SUMS`，说明见 [`firmware/bin/README.md`](firmware/bin/README.md)）：

| 版本 | 文件 | 说明 |
|---|---|---|
| v0.4.0 | [`firmware/bin/esp32-epson-airprint-v0.4.0.bin`](firmware/bin/esp32-epson-airprint-v0.4.0.bin) | 首个发布版本（整理后的精简固件：Flash 占用约 26%，仅含 L3151 所需驱动与维护界面） |
| v0.5.0 | [`firmware/bin/esp32-epson-airprint-v0.5.0.bin`](firmware/bin/esp32-epson-airprint-v0.5.0.bin) | 新增**打印记录**（NVS 持久 50 条 + 网页「打印记录」卡片 + `/api/history`）并修复「名称」页空白；Flash 26.0%、RAM 20.5% |
| v0.5.1 | [`firmware/bin/esp32-epson-airprint-v0.5.1.bin`](firmware/bin/esp32-epson-airprint-v0.5.1.bin) | 新增**芯片温度**（状态页「系统 → 芯片温度」+ `/api/status` 的 `system.temp`，ESP32-S3 内置温度传感器）；Flash 26.1%、RAM 20.5% |
| v0.5.2 | [`firmware/bin/esp32-epson-airprint-v0.5.2.bin`](firmware/bin/esp32-epson-airprint-v0.5.2.bin) | 修复打印页首多出 `284.4` / `@EJL` 乱码（IEEE-1284.4 退出包补齐 27 字节）；功能同 0.5.1；Flash 26.1%、RAM 20.5% |
| v0.5.3 | [`firmware/bin/esp32-epson-airprint-v0.5.3.bin`](firmware/bin/esp32-epson-airprint-v0.5.3.bin) | **上边距 3 mm → 18 mm**，补偿 L3151 进纸定位偏 ~15 mm，修复页眉/顶部被吃掉；其余同 v0.5.2；Flash 26.1%、RAM 20.5% |

- 从源码烧录：`pio run -e esp32s3 -t upload --upload-port COMx`
- 用网页升级：维护页「固件升级（OTA）」直接上传该 `.bin`（双 OTA 分区 + 自动回滚）
- 用 esptool 烧应用镜像：`esptool.py --chip esp32s3 write_flash 0x20000 firmware/bin/esp32-epson-airprint-v0.5.3.bin`（保留 NVS 设置；首次建议从源码整片烧录）
- v0.1 ~ v0.3 为开发过程版本，未单独留档；自 v0.4.0 起逐版归档。

## 仓库结构

```
esp32-epson-airprint/
├─ firmware/                 # 固件工程（只含 L3151 所需代码；基于 ngxson/esp32-usb-to-airprint，MIT）
│  ├─ bin/                   # ★ 编译好的固件（按版本归档：esp32-epson-airprint-v0.4.0.bin / v0.5.0.bin + SHA256SUMS）
│  ├─ src/
│  │  ├─ main.c              # 入口；BOOT：双击测试页 / 打印中长按 2s 取消 / 空闲长按 5s 开配网热点
│  │  ├─ settings.c/h        # NVS 设置（Wi-Fi 主/备、名称、管理 PIN；写操作走内部 RAM 任务）
│  │  ├─ history.c/h         # 打印记录：最近 50 条存 NVS（读/写都走内部 RAM 任务），/api/history 数据源
│  │  ├─ wifi.c/h            # 配网 AP / 强制门户 DNS / 试连回滚 / 主备切换 / pairing 热点 / SNTP
│  │  ├─ maint.c/h           # 网页维护界面的 HTTP API（80 端口）
│  │  ├─ airprint_esp.c/h    # AirPrint/IPP 与 USB 打印机接线、mDNS 发布
│  │  ├─ print_job.c/h       # 测试页与驱动握手
│  │  ├─ usb_printer.c/h     # USB Host 打印机类（OTG 口）
│  │  ├─ debug.c/h           # RAM 日志环（网页日志用）与 debug 服务（MODE=debug）
│  │  ├─ status_led.c/h、symtab.c/h、crc32.h
│  │  └─ Kconfig.projbuild、CMakeLists.txt、idf_component.yml
│  ├─ components/
│  │  ├─ airprint/           # AirPrint/IPP 服务端 + URF 解码（上游核心，MIT；+ 作业取消/列表扩展）
│  │  └─ printers/           # epson_escpr.c（★ 自研 ESC/P-R 驱动）+ printers.c 驱动注册表
│  ├─ web_maint/index.html   # ★ 维护网页（中/英文），构建时打包成 src/maint_page.h
│  ├─ tools/                 # 构建前脚本：gen_local_config.py、gen_maint_page.py
│  ├─ platformio.ini         # PlatformIO 工程（esp32s3 / N16R8）
│  ├─ CMakeLists.txt         # 固件版本 0.5.3
│  ├─ partitions.csv         # nvs / otadata / 2×4MB OTA / coredump
│  ├─ sdkconfig.defaults     # 16MB flash / 8MB Octal PSRAM / 看门狗 / OTA 回滚 / coredump
│  ├─ .env.example           # 出厂默认配置模板（不要提交 .env）
│  └─ README.md              # 固件说明：目录、构建与烧录、bin、与上游关系
├─ tools/                    # 开发/验证用脚本
│  ├─ epson_escpr_test.py    # PC 端构造 ESC/P-R 测试页（Windows RAW 队列直发验证）
│  ├─ esp32_ipp_test.py      # 直接向 ESP32 提交 image/urf IPP Print-Job
│  ├─ compare_jobs.py        # C 驱动 host 输出与 Python 作业逐字节/逐行对比
│  ├─ test_driver_host.c     # C 驱动 host 测试桩
│  ├─ mdns_query.py          # 最小 mDNS 查询（看 _ipp._tcp / _universal 子类型）
│  └─ serial_rename_probe.py # 串口 + 改名请求调试小工具
├─ docs/
│  ├─ PROJECT_NOTES.md       # 工程笔记：协议、架构、API、实测记录、踩坑
│  ├─ PRD_ESP32_web_ui.md    # 网页维护界面 PRD
│  └─ images/                # 开发板标注图、实机打印测试页照片
├─ LICENSE                   # MIT（含上游版权声明）
└─ README.md
```

## 常用 API（维护页背后）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/status` | 全部状态（打印机/网络/系统/当前作业）；`system` 含 `version/built/uptime/heap/psram/hostname/service/reset/epoch/time_synced/pin_set/mdns/temp`（`temp` 为芯片温度 °C，不可用为 `null`） |
| GET | `/api/wifi/scan` | 扫描 2.4G 热点 |
| POST | `/api/wifi` | 改主网络（表单 `ssid`、`pass`），失败自动回滚 |
| POST | `/api/wifi/clear` | 清除网络（含备用）并重启进配网模式 |
| POST | `/api/wifi/pairing` | 在线开启配网热点 10 分钟（保持原网络） |
| POST | `/api/wifi/backup` | 保存/清除备用 Wi-Fi（`ssid`、`pass`，空即清除） |
| POST | `/api/settings` | 改服务名/主机名（`service`、`host`） |
| POST | `/api/settings/defaults` | 恢复默认名称 |
| GET | `/api/jobs` | 最近作业（RAM，兼容保留；网页改用 `/api/history`） |
| GET | `/api/history?limit=10&offset=0` | 打印记录（NVS 持久，最新在前）：`{ok,total,items:[{id,ts,up,dur_ms,bytes,pages,source,state,name}]}`；`limit` 最大 20 |
| POST | `/api/printer/testpage` | 打印测试页 |
| POST | `/api/printer/cancel` | 取消当前作业（AirPrint 或测试页） |
| POST | `/api/printer/recheck` | 重新读取 USB 设备信息与端口状态 |
| GET | `/api/log` | 最近约 12 KB 日志（JSON 文本） |
| POST | `/api/ota` | 上传原始 `firmware.bin`（`application/octet-stream`）升级并重启 |
| POST | `/api/system/reboot` | 重启 |
| POST | `/api/system/factory-reset` | 恢复出厂（表单 `confirm=RESET`；同时清空打印记录） |
| POST | `/api/history/clear` | 清空打印记录（设 PIN 时需 `?pin=`） |
| POST | `/api/pin` | 设置/关闭管理 PIN（`old`、`new`；`new` 空 = 关闭）；PIN 启用后所有 POST 需带 `?pin=xxxx` |

请求/响应字段与实现细节见 [`docs/PROJECT_NOTES.md`](docs/PROJECT_NOTES.md)。

## 安全提示

- 维护界面面向**可信局域网**，不要做端口映射暴露到公网。读状态/日志不鉴权；写操作可启用可选管理 PIN。
- `.env` 与 `src/local_config.h` 可能含你的 Wi-Fi 密码，已在 `.gitignore` 中；**不要提交**。
- 固件里的日志会显示 SSID、IP，但不会输出 Wi-Fi 密码或管理 PIN。

## 已知限制

- L3151 的**送纸器机械老毛病**（进纸偶尔失败、进纸定位偏约 15 mm）是硬件问题，不是打印数据问题；固件已用上边距 18 mm 补偿（v0.5.3），仍可能出现进纸失败需重试。
- **墨量**：L3151 属无屏基础款，无墨量传感器、无软件百分比（官方：只能目视墨仓刻度），网页不显示墨量；不支持扫描（本项目只做打印）。
- 只支持 **2.4 GHz Wi-Fi**。
- ESP32-S3 USB 为 Full Speed（12 Mbps），A4 360 dpi 彩页一页约 20–30 秒；只向 iOS 声明 360 dpi。
- 备用 Wi-Fi 的真实断网切换、空闲长按 BOOT 5 秒、英文界面目视效果尚未在真机逐项实测（代码已完成）。

## 致谢与许可

- 固件基线：[`ngxson/esp32-usb-to-airprint`](https://github.com/ngxson/esp32-usb-to-airprint)（MIT，© 2026 Xuan-Son Nguyen）—— 本项目在其上新增了 Epson ESC/P-R 驱动、维护网页与配网/命名/OTA 等功能。
- ESC/P-R 命令序列与字节布局参考：`ly0564119/hmDsh` 的 `EscPrEncoder.ets`（L805 实测）、爱普生官方 GPL 源码 `epson-inkjet-printer-escpr` 的 `lib/epson-escpr-api.c` 及社区抓包文档。
- 本仓库整体以 **MIT** 许可发布，详见 [`LICENSE`](LICENSE)。
