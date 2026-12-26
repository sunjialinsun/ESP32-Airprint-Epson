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
  - **维护**：最近 10 条作业记录、运行日志（高亮/复制/下载 `.txt`）、**网页上传固件 OTA**、重启、恢复出厂
  - **可选管理 PIN**（4–8 位，默认不启用）：启用后改网/改名/重启/恢复出厂/OTA 等写操作需要 PIN
- ✅ **自动时间同步**（SNTP，用于 IPP 时间属性与界面显示）
- ✅ 已验证机型：**EPSON L3151**（USB `04B8:1143`，`L3150 Series`，固件 `ESCPR1`）。测试页 A4 360 dpi 约 20 秒一页

## 硬件要求

| 件 | 说明 |
|---|---|
| 开发板 | **ESP32-S3-N16R8 双 Type-C 开发板**（16 MB Flash + 8 MB Octal PSRAM，常见丝印 `ESP32-S3-N16R8`，也可用官方 ESP32-S3-DevKitC-1 N16R8） |
| 板子上的两个 Type-C | **`ESP32-OTG` / `USB`**（GPIO19/20 原生 USB）→ 接打印机；**`USB转串口` / `UART`**（CH340C）→ 接电脑烧录/看日志 |
| 打印机 | EPSON L3151（L3150 系列），打印机**单独接市电** |
| 线材 | Type-C 公 → USB-B 公（方口）**数据线**，插到板子的 OTG 口 |
| 电脑 | Windows / macOS / Linux，装 PlatformIO（VS Code 插件或 `pio` CLI）、Python 3、Node.js（首次构建上游 web UI 用） |

> 注意别插反：烧录/串口走 CH340 口，打印走 OTG 口。打印时板子最好单独 5V 供电（部分板子 OTG 的 5V 焊盘需要短接才给外设供电，打印机的控制板仍建议自供电）。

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

1. 板子通电，若无 Wi-Fi 配置会自动开热点 **`ESP32 airprint wifi config`**（无密码）。
2. 手机连这个热点，通常会自动弹出配网页（没弹就浏览器开 `http://192.168.4.1/`）。
3. 选你的 2.4 GHz Wi-Fi、输密码、保存 → 成功后热点关闭。
4. 手机连回原 Wi-Fi，在任意 App 点「打印 / 分享 → 打印」，打印机列表里出现 **EPSON L3151 (ESP32)**。
5. 浏览器打开 `http://l3151-print.local/` 进入维护页（或 IP，例如 `http://192.168.1.62/`）。

更多：**构造 / 协议 / API / 实测记录 / 踩坑** 见 [`docs/PROJECT_NOTES.md`](docs/PROJECT_NOTES.md)，产品需求见 [`docs/PRD_ESP32_web_ui.md`](docs/PRD_ESP32_web_ui.md)。

## 仓库结构

```
esp32-epson-airprint/
├─ firmware/                 # 固件工程（基于 ngxson/esp32-usb-to-airprint，MIT）
│  ├─ src/
│  │  ├─ main.c              # 入口；BOOT 长按：忙时取消作业 / 空闲 5s 开配网热点
│  │  ├─ settings.c/h        # NVS 设置（Wi-Fi 主/备、名称、管理 PIN；写操作走内部 RAM 任务）
│  │  ├─ wifi.c/h            # 配网 AP / 强制门户 DNS / 试连回滚 / 主备切换 / pairing 热点 / SNTP
│  │  ├─ maint.c/h           # 网页维护界面的 HTTP API（挂在 80 端口）
│  │  ├─ airprint_esp.c/h    # IPP/AirPrint 与 USB 打印机接线、mDNS 发布
│  │  ├─ debug.c/h           # RAM 日志环（网页日志用）与 debug 服务（MODE=debug）
│  │  └─ ...
│  ├─ components/printers/epson_escpr.c   # ★ 自研 Epson L3150 ESC/P-R 驱动
│  ├─ components/airprint/                # 上游 IPP/AirPrint 服务端（+ 作业取消/列表接口）
│  ├─ web_maint/index.html                # ★ 维护网页（中文/English），构建时打包成 maint_page.h
│  ├─ tools/gen_maint_page.py             # web_maint/index.html → src/maint_page.h
│  ├─ platformio.ini / CMakeLists.txt     # 构建配置（版本 0.4.0）
│  └─ .env.example                        # Wi-Fi 等出厂默认配置模板（不要提交 .env）
├─ tools/                    # 开发/验证用脚本
│  ├─ epson_escpr_test.py    # PC 端构造 ESC/P-R 测试页（Windows RAW 队列直发验证）
│  ├─ esp32_ipp_test.py      # 直接向 ESP32 提交 image/urf IPP Print-Job
│  ├─ compare_jobs.py        # C 驱动 host 输出与 Python 作业逐字节/逐行对比
│  ├─ test_driver_host.c     # C 驱动 host 测试桩
│  ├─ mdns_query.py          # 最小 mDNS 查询（看 _ipp._tcp / _universal 子类型）
│  └─ serial_rename_probe.py # 串口 + 改名请求调试小工具
├─ docs/
│  ├─ PROJECT_NOTES.md       # 工程笔记：协议、架构、API、实测记录、踩坑
│  └─ PRD_ESP32_web_ui.md    # 网页维护界面 PRD
├─ LICENSE                   # MIT（含上游版权声明）
└─ README.md
```

## 常用 API（维护页背后）

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/status` | 全部状态（打印机/网络/系统/当前作业） |
| GET | `/api/wifi/scan` | 扫描 2.4G 热点 |
| POST | `/api/wifi` | 改主网络（表单 `ssid`、`pass`），失败自动回滚 |
| POST | `/api/wifi/clear` | 清除网络（含备用）并重启进配网模式 |
| POST | `/api/wifi/pairing` | 在线开启配网热点 10 分钟（保持原网络） |
| POST | `/api/wifi/backup` | 保存/清除备用 Wi-Fi（`ssid`、`pass`，空即清除） |
| POST | `/api/settings` | 改服务名/主机名（`service`、`host`） |
| POST | `/api/settings/defaults` | 恢复默认名称 |
| GET | `/api/jobs` | 最近作业（IPP + 网页测试页） |
| POST | `/api/printer/testpage` | 打印测试页 |
| POST | `/api/printer/cancel` | 取消当前作业（AirPrint 或测试页） |
| POST | `/api/printer/recheck` | 重新读取 USB 设备信息与端口状态 |
| GET | `/api/log` | 最近约 12 KB 日志（JSON 文本） |
| POST | `/api/ota` | 上传原始 `firmware.bin`（`application/octet-stream`）升级并重启 |
| POST | `/api/system/reboot` | 重启 |
| POST | `/api/system/factory-reset` | 恢复出厂（表单 `confirm=RESET`） |
| POST | `/api/pin` | 设置/关闭管理 PIN（`old`、`new`；`new` 空 = 关闭）；PIN 启用后所有 POST 需带 `?pin=xxxx` |

请求/响应字段与实现细节见 [`docs/PROJECT_NOTES.md`](docs/PROJECT_NOTES.md)。

## 安全提示

- 维护界面面向**可信局域网**，不要做端口映射暴露到公网。读状态/日志不鉴权；写操作可启用可选管理 PIN。
- `.env` 与 `src/local_config.h` 可能含你的 Wi-Fi 密码，已在 `.gitignore` 中；**不要提交**。
- 固件里的日志会显示 SSID、IP，但不会输出 Wi-Fi 密码或管理 PIN。

## 已知限制

- L3151 的**送纸器机械老毛病**（进纸偶尔失败、首页顶部边框缺失）是硬件问题，不是打印数据问题。
- 读不到墨量；不支持扫描（本项目只做打印）。
- 只支持 **2.4 GHz Wi-Fi**。
- ESP32-S3 USB 为 Full Speed（12 Mbps），A4 360 dpi 彩页一页约 20–30 秒；只向 iOS 声明 360 dpi。
- 备用 Wi-Fi 的真实断网切换、空闲长按 BOOT 5 秒、英文界面目视效果尚未在真机逐项实测（代码已完成）。

## 致谢与许可

- 固件基线：[`ngxson/esp32-usb-to-airprint`](https://github.com/ngxson/esp32-usb-to-airprint)（MIT，© 2026 Xuan-Son Nguyen）—— 本项目在其上新增了 Epson ESC/P-R 驱动、维护网页与配网/命名/OTA 等功能。
- ESC/P-R 命令序列与字节布局参考：`ly0564119/hmDsh` 的 `EscPrEncoder.ets`（L805 实测）、爱普生官方 GPL 源码 `epson-inkjet-printer-escpr` 的 `lib/epson-escpr-api.c` 及社区抓包文档。
- 本仓库整体以 **MIT** 许可发布，详见 [`LICENSE`](LICENSE)。
