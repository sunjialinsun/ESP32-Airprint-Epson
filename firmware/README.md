# firmware · ESP32-S3 AirPrint 打印服务器固件（EPSON L3151）

这是本项目的完整固件工程（ESP-IDF 5.5 / PlatformIO，目标板 **ESP32-S3-N16R8 双 Type-C 开发板**）。
基于 [`ngxson/esp32-usb-to-airprint`](https://github.com/ngxson/esp32-usb-to-airprint)（MIT）裁剪并改造：

- **保留**：AirPrint/IPP 服务端与 URF 光栅解码（`components/airprint/`）、USB Host 打印机类驱动（`src/usb_printer.c`）、状态灯 / USB 枚举 / 调试日志等平台代码。
- **新增**：爱普生 L3150 系列 **ESC/P-R 驱动**（`components/printers/epson_escpr.c`）、**网页维护界面**（`web_maint/index.html` + `src/maint.c`）、NVS 设置（`src/settings.c`：Wi-Fi 主/备、服务名、主机名、可选管理 PIN）、**打印记录**（`src/history.c`：最近 50 条作业存 NVS）、配网热点 / 强制门户 / 试连回滚 / 主备切换 / 在线配网热点（`src/wifi.c`）、网页日志环（`src/debug.c`）等。
- **已删除**（上游与本机无关的内容）：其它品牌打印机驱动（Canon / HP / Brother / Kyocera / 标签机）、扫描仪（eSCL）、WebDAV 上传、上游 Svelte 网页（`web/`）、OLED 屏驱动、`MODE=dev` 模拟后端、host 测试桩、上游 `docs/` 与 `AGENTS.md`、上游开发/解码工具脚本。

## 目录

```
firmware/
├─ bin/                      编译好的固件（按版本归档，见 bin/README.md）
├─ src/
│  ├─ main.c                 入口；BOOT：双击=测试页 / 打印中长按2s=取消 / 空闲长按5s=开配网热点
│  ├─ settings.c/.h          NVS 设置（Wi-Fi 主/备、服务名、主机名、管理 PIN；写操作在内部 RAM 任务）
│  ├─ history.c/.h           打印记录（最近 50 条存 NVS；读/写都走内部 RAM 任务）
│  ├─ wifi.c/.h              配网 AP + 强制门户 DNS、试连回滚、主备切换、pairing 热点、SNTP 时间
│  ├─ maint.c/.h             网页维护界面 HTTP API（挂在 80 端口；配合 web_maint/）；maint_init() 装内置温度传感器
│  ├─ airprint_esp.c/.h      IPP/AirPrint 与 USB 打印机接线、mDNS (_ipp._tcp / _universal)
│  ├─ print_job.c/.h         测试页与驱动握手
│  ├─ usb_printer.c/.h       USB Host 打印机类（USB OTG 口）
│  ├─ debug.c/.h             RAM 日志环（网页 /api/log）与 MODE=debug 调试服务(8080)
│  ├─ status_led.c/.h        WS2812 状态灯（GPIO48）
│  ├─ symtab.c/.h, crc32.h
│  ├─ Kconfig.projbuild / CMakeLists.txt / idf_component.yml
├─ components/
│  ├─ airprint/              AirPrint/IPP + URF 解码 + 打印管道（上游核心；我们扩展了取消/作业列表接口）
│  └─ printers/              printers.c（驱动注册表） + epson_escpr.c（★ ESC/P-R 驱动）
├─ web_maint/index.html      ★ 维护网页源文件（中/英文；构建时生成 src/maint_page.h）
├─ tools/
│  ├─ gen_local_config.py    .env.example + .env → src/local_config.h
│  └─ gen_maint_page.py      web_maint/index.html → src/maint_page.h
├─ platformio.ini            PlatformIO 工程（esp32s3）
├─ CMakeLists.txt            固件版本号（当前 0.5.1）
├─ partitions.csv            nvs / otadata / 2×4MB OTA / coredump
├─ sdkconfig.defaults        16MB flash、8MB Octal PSRAM、看门狗、OTA 回滚、coredump
├─ .env.example              出厂默认配置模板（Wi-Fi、服务名、主机名、MODE）；不要提交 .env
└─ LICENSE                   MIT（保留上游版权声明）
```

## 构建与烧录

```bash
cd firmware
cp .env.example .env      # 可留空 Wi-Fi（首次用手机配网）；默认名 EPSON L3151 (ESP32) / l3151-print

pio run -e esp32s3                               # 编译（首次需联网下载 espressif32@6.12.0 与 mdns 组件）
pio run -e esp32s3 -t upload --upload-port COM6  # 烧录（COM6=板子「USB转串口」CH340 口）
pio device monitor -p COM6 -b 115200             # 串口日志
```

- 只需 PlatformIO + Python 3；不再需要 Node.js（上游 Svelte 网页已移除）。
- 产物：`.pio/build/esp32s3/firmware.bin`（应用镜像，OTA 分区从 `0x20000` 开始）。
- `.env` 只决定**出厂默认值**；首次启动后 Wi-Fi/名称/设置都存在 NVS，由网页维护界面管理。
- 构建前脚本会自动生成 `src/local_config.h` 与 `src/maint_page.h`（均已 gitignore）。

## 固件文件（bin/）

见 [`bin/README.md`](bin/README.md)。从 v0.4.0 起，每个发布版本在 `bin/` 下留一份 `esp32-epson-airprint-vX.Y.Z.bin` 与 `SHA256SUMS`。

## 与网页 / 手机端的关系

- 设备开机后：连 Wi-Fi（或开热点 `ESP32 airprint wifi config`），在 iPhone「打印」看到 `EPSON L3151 (ESP32)`；浏览器打开 `http://l3151-print.local/` 进入维护界面（说明见根目录 README「网页维护界面说明」）。
- 硬件接线：板子 `ESP32-OTG` → 打印机 USB-B（数据）；板子 `USB转串口` → 5V USB 电源（供电，OTG 口不对外供电）。

## 许可

MIT，保留上游版权声明（© 2026 Xuan-Son Nguyen）与本项目修改版权，详见 `LICENSE`。ESC/P-R 协议字段参考了爱普生 GPL 驱动 `epson-inkjet-printer-escpr` 与社区文档，但未链接或拷贝其代码。
