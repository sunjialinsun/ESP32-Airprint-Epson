# 工程笔记 · ESP32-S3 → EPSON L3151 AirPrint 打印服务器

本文记录这个项目的硬件事实、ESC/P-R 协议要点、对上游固件的改动、维护网页 API、踩过的坑和实测结果。代码层面的说明在各源文件注释里也有。

---

## 1. 硬件与链路

| 项 | 事实 |
|---|---|
| 开发板 | **ESP32-S3-N16R8 双 Type-C 开发板**（16 MB Flash、8 MB Octal PSRAM、WS2812=GPIO48、BOOT=GPIO0） |
| 两个 Type-C | `ESP32-OTG`：GPIO19/20 原生 USB（Host 接打印机，**不对外供电**）；`USB转串口`：CH340C（烧录 / 日志，COMx），**日常还要接 5V USB 电源给板子供电**（打印机自己接市电） |
| 打印机 | **EPSON L3151**（USB 报告 `EPSON L3150 Series`），`VID 0x04B8 / PID 0x1143`，复合设备：MI_00 扫描仪、MI_01 USB Printing (07/01/02)、MI_02 Utility |
| 1284 Device ID | `MFG:EPSON;CMD:ESCPL2,BDC,D4,D4PX,ESCPR1,END4,GENEP;MDL:L3150 Series;CLS:PRINTER;DES:EPSON L3150 Series;...` |
| 打印机接口 | Bulk OUT `0x04` / Bulk IN `0x85`（Full Speed） |
| 打印机语言 | **ESC/P-R（`ESCPR1`）**、ESC/P Raster。**没有** URF / PWG / PCL / PS / PDF → 固件本身没有 AirPrint |
| 打印机网络 | 自带 2.4 GHz Wi-Fi + Wi-Fi Direct，但只支持 LPD / 9100 / WSD / 爱普生自家 App，无 IPP/AirPrint |

为什么用 ESP32：iPhone 的 AirPrint 要求打印机固件自己实现 IPP + URF；L3151 不具备。ESP32 在中间当「翻译官」：对手机说 IPP/AirPrint，把 URF 光栅行翻译成 ESC/P-R 字节流，经 OTG 口发到打印机。

---

## 2. ESC/P-R 协议要点（从参考实现整理并经真机验证）

来源：
- `ly0564119/hmDsh` 的 `EscPrEncoder.ets`（ArkTS，L805 实机出纸）
- 爱普生官方 GPL 驱动 `epson-inkjet-printer-escpr` 的 `lib/epson-escpr-api.c`（命令布局参考）
- 社区抓包笔记 `mikel-btw/epson-l3110-driver`、`dfoxelf/epson-p900-escpr-cups/docs/protocol.md`

**作业结构（主机 → 打印机）：**

```
ESC @                     初始化
ESC ( R ... REMOTE1       远程模式：TI / JS / JH / PP 参数帧
ESC/P-R 头 / setq / setj  介质、质量、分辨率、几何
sttp / setn               纸张/份数
逐行: dsnd <行号> <数据>  一行 RGB888（可选 RLE），行号大端
endp / endj / JE          结束页/作业
```

**关键事实：**
- 主机只发 **RGB888 逐行位图**（可选 RLE），**分色、加网、墨滴由打印机固件完成**。
- 行数据 RLE 规则：控制字节 `0x00..0x7F` → 后接 `n+1` 个原样像素；`0x80..0xFF` → 单个像素重复 `257-n` 次。
- 几何参数（`setj` / `dsnd` 用 **大端**）：A4 @ 360 dpi 可打印区域 **2893 × 3970 px**（宽高按 3 mm / 3 mm / 3 mm / 14 mm 边距取整），全页 2977 × 4210 px。
- 测试页：497 KB RLE 作业（原始 RGB 34 MB）在 L3151 上出纸正确（色条、50% 灰块、文字、边框均对；顶部边框缺失是送纸器机械问题）。

固件里的驱动 `components/printers/epson_escpr.c` 实现了 `printer_driver_t` 接口（`job_begin/page_begin/page_line/page_end/job_end/test_page`），ID `epson-l3150`，对外声明 360 dpi、A4/Letter。host 编译测试与 Python 版作业逐字节/逐行一致（仅 5×7 字形 K 故意不同）。

---

## 3. 固件改动一览（基于 `ngxson/esp32-usb-to-airprint`）

上游 commit：`e81fdb9`（MIT）。改动文件（`git diff --stat` 约 16 个文件 + 新增文件）：

### 3.1 打印机驱动
| 文件 | 改动 |
|---|---|
| `components/printers/epson_escpr.c` | **新增**：Epson L3150 系列 ESC/P-R 驱动（头文件、页参数、逐行编码、RLE、测试页） |
| `components/printers/printers.c`、`CMakeLists.txt` | 注册驱动 |
| `src/Kconfig.projbuild` | `PRINTER_DRIVER` 默认改 `epson-l3150` |
| `CMakeLists.txt` | `PROJECT_VER` → `0.4.0` |

### 3.2 AirPrint 服务端扩展
- `components/airprint/airprint.c/h` 新增：
  - `int airprint_cancel_active(int printer)` —— 走 IPP Cancel-Job 同一路径（置 `cancel`、调用 `job_cancel` 钩子；8 秒强制中止兜底）
  - `typedef airprint_job_info_t` + `int airprint_get_jobs(int printer, out, max)` —— 暴露内部作业环（最多 10 条，新→旧，含 state/pages/ended_ago）

### 3.3 设置（NVS）
- **新增 `src/settings.c/h`**，命名空间 `maint`，键：`have, ssid, pass, bssid, bpass, svc, host, pin`
- 默认值来自 `.env` → `src/local_config.h`（`PRINTER_NAME`、`HOSTNAME`、`WIFI_SSID` 等）
- 提供 `settings_set_wifi/backup/names/pin/reset_names/clear_all`、校验函数；`hostname` 只允许 `[a-z0-9-]` 1–32 位；服务名 1–40 字节 UTF-8；PIN 4–8 位数字
- **所有 NVS 写操作都在一个 4096 字节内部 RAM 栈的短命任务里执行**（原因见 §6.1）

### 3.4 Wi-Fi 管理（`src/wifi.c/h` 重写）
- 启动：主网络可用用主，否则用备用；都没有 → 直接开配网 AP
- 连接不上：30 秒仍无连接 → 开开放热点 `ESP32 airprint wifi config`（192.168.4.1，强制门户 DNS 把所有 A 记录指向 192.168.4.1，DHCP 下发的 DNS 也指向本机）
- 配网提交 `wifi_set_credentials()`：同步试连最多 25 秒；成功保存并 3 秒后关 AP；失败恢复原配置（没有原配置则留在 AP）
- 已联网改网：先回响应、后台任务试连；失败 30 秒内自动回滚（实测第 5 秒断、第 30 秒恢复，未重启）
- **备用网络**：离线下线 9 秒仍连不上 → 切另一候选；已连接但 RSSI < -85 dBm 持续约 20 秒 → 尝试切到另一候选（失败则 5 分钟内不再试，成功回切冷却 10 分钟）；`wifi_set_credentials` 回滚目标是当前活动候选
- **按需配网热点** `wifi_start_pairing()`：APSTA（保持 STA 在线）开 10 分钟；10 分钟超时只在 STA 已连接时关闭，否则延长；配网成功后 3 秒关 AP；空闲长按 BOOT 5 秒等效
- SNTP：`esp_netif_sntp_init(pool.ntp.org)`（上游已有）
- 新增 `wifi_current_ssid()`（实际关联的 SSID）、`wifi_mac()`、`wifi_pairing()`
- TAG 从 `wifi` 改为 `wifi_mgr`（因为 `esp_log_level_set("wifi", WARN)` 会压掉同名 TAG 自己的日志）

### 3.5 网页维护界面
| 文件 | 说明 |
|---|---|
| `web_maint/index.html` | 单页应用（无外部依赖），4 个 Tab：状态 / 网络 / 名称 / 维护；中文 ↔ English；深色日志框；iOS Safari ES5 风格 JS |
| `tools/gen_maint_page.py` | 把 HTML 转成 `src/maint_page.h` 的 C 字符串（构建前自动运行，仅内容变化时改写） |
| `src/maint.c/h` | HTTP 路由与全部 `/api/*` 处理、静态内存 JSON 构建器、PIN 门禁、OTA 任务、本地测试页作业记录 |
| `src/airprint_esp.c/h` | 在 `web_http()` 里先调 `maint_http()`；名称一律取自 `settings_*`；新增 `airprint_esp_names_changed()`（改名即刻重新发布 mDNS）与 `airprint_esp_mdns_ok()` |
| `src/debug.c/h` | 新增 `debug_log_tail(out,max)`：拷贝 RAM 日志环尾部；`main.c` 改为**始终**开启日志环（`debug_log_start(64KB)`），debug 服务仍仅 `MODE=debug` |
| `src/main.c` | 初始化改为 `settings_init()`；`wifi_start()` 无参；BOOT 长按：打印中 2 s 取消作业，空闲 5 s 开配网热点 |
| `platformio.ini` | `extra_scripts` 增加 `pre:tools/gen_maint_page.py` |

**首启流程**：`settings_init()` 读 NVS（无则 `.env` 默认）→ `wifi_start()` → 有配置连主/备，否则 AP 配网；`airprint_esp_start()` 起 IPP(631)+网页(80) 与 mDNS。AP 模式下 `maint_http` 对所有非本机 Host 返回 302 跳 `http://192.168.4.1/`（强制门户）；`host_is_ours()` 认可 `192.168.4.1`、当前 STA IP、主机名，避免已有网络下的页面被误跳。

### 3.6 网页 API 一览

**读接口（不鉴权）**

| 方法 | 路径 | 返回要点 |
|---|---|---|
| GET | `/` | 维护页 HTML |
| GET | `/api/status` | `wifi{connected,ap,pairing,ssid,cfg_ssid,backup_ssid,ip,rssi,mac,ap_ssid}`、`printer{present,supported,connected,state,busy,message,model,driver,vid,pid,name,device,job{name,state,percent}|null}`、`system{version,built,uptime,heap,psram,hostname,service,reset,epoch,time_synced,pin_set,mdns,temp}`（`temp` = 芯片温度 °C，不可用为 `null`） |
| GET | `/api/wifi/scan` | 最多 20 个 2.4G 热点 `[{ssid,rssi,enc}]` |
| GET | `/api/jobs` | `{ok,jobs:[{id,local,name,state,pages,ended_ago}]}`（RAM 最近的 IPP 作业 + 本地测试页；网页已改用 `/api/history`，此接口兼容保留） |
| GET | `/api/history?limit=10&offset=0` | 打印记录（NVS 持久，最新在前）：`{ok,total,items:[{id,ts,up,dur_ms,bytes,pages,source,state,name}]}`；`source`: `airprint`/`web`/`btn`，`state`: `completed`/`canceled`/`failed`；`limit` 最大 20，`offset` 翻页 |
| GET | `/api/log` | `{ok,bytes,text}` 最近约 12 KB 日志（JSON 转义） |

**写接口（`POST`；启用管理 PIN 后全部需 `?pin=xxxx`，`/api/pin` 除外，否则 403 `{"ok":false,"error":"需要管理 PIN","pin_required":true}`）**

| 路径 | 表单 / 内容 | 说明 |
|---|---|---|
| `/api/wifi` | `ssid`,`pass` | AP 模式下同步试连；已联网则返回 `{"ok":true,"pending":true}` 后台切换 |
| `/api/wifi/clear` | — | 清主+备网络并重启进入配网 AP |
| `/api/wifi/pairing` | — | 在线开配网热点 10 分钟，返回 `{ok,ssid,ip,seconds:600}` |
| `/api/wifi/backup` | `ssid`,`pass`（ssid 空=清除） | 保存备用网络（不试连） |
| `/api/settings` | `service`,`host` | 改服务名/主机名，NVS 持久化并立即重播 mDNS + 更新 DHCP 主机名 |
| `/api/settings/defaults` | — | 恢复 `.env` 默认名称 |
| `/api/printer/testpage` | — | 同步打印测试页（约 20 s），返回 `{ok,bytes,ms,dpi}`；记入打印记录（`source=web`） |
| `/api/printer/cancel` | — | 先尝试取消 IPP 作业；没有则取消本地测试页（`usb_printer_cancel`） |
| `/api/printer/recheck` | — | 重新读取 USB 设备信息 + `GET_PORT_STATUS`：`{ok,connected,vid,pid,supported,product,port_status,paper_empty,selected,no_error}`；忙时拒绝 |
| `/api/history/clear` | — | 清空打印记录（同步等内部 RAM worker 擦完 NVS 再返回）；恢复出厂也会清空 |
| `/api/system/reboot` | — | 回响应后 350 ms 重启 |
| `/api/system/factory-reset` | `confirm=RESET` | 清空 NVS 全部设置（含 PIN/备用）→ 进配网 AP 重启 |
| `/api/pin` | `old`,`new`（new 空=关闭） | 校验旧 PIN，新 PIN 4–8 位数字；响应 `{ok,pin_set}` |
| `/api/ota` | 原始 `firmware.bin` 二进制体（`application/octet-stream`） | 见 §6.4；成功返回 `{ok:true,bytes,ms}` 后 1.2 s 重启；失败 `{ok:false,error,detail}` |

### 3.7 管理 PIN（可选，默认关闭）

- 设置后：所有 `POST`（除 `/api/pin`）校验 URL 查询参数 `?pin=`；读接口保持开放（与 PRD SEC-2 一致）。
- 网页端：`localStorage.wb_pin` 保存 PIN；`api()` 遇到 403 `pin_required` 自动弹框输入并重试一次；OTA（XHR）同样处理。
- PIN 明文存 NVS（本地设备，防误触/防家人误改级别，不防物理接触）；恢复出厂/清 NVS 即清除。

---

## 4. 日志与时间

- **日志环**：`debug_log_start(64KB)` 自启动即运行（PSRAM），`ESP_LOGx` 同时进环并保留跨崩溃尾部（RTC memory）。网页「运行日志」取尾部 12 KB，前端按 `E (` / `W (` 高亮、支持复制与下载 `.txt`。
- **时间**：SNTP 同步后 `/api/status` 返回 `epoch/time_synced`，页面显示本地时间；作业列表仍用相对时间（`ended_ago`），不依赖时钟。

---

## 5. 内存/线程模型 & 踩坑记录

1. **PSRAM 栈线程写 flash 会 panic（本项目的最大坑）**
   - `components/airprint` 的连接线程是 `pthread`，栈在 PSRAM（`esp_pthread_set_cfg stack_alloc_caps=PSRAM`）。
   - NVS / OTA 写 flash 会关 cache，`spi_flash_disable_interrupts_caches_and_other_cpu` 断言当前任务栈在内部 RAM：`assert(esp_ptr_in_dram(sp))` → panic 重启。
   - 解决：**所有 NVS 写**（`settings.c` 的 `nvs_worker`）与 **OTA 的 `esp_ota_begin/write/end`**（`maint.c` 的 `ota_worker`）都放到内部 RAM 栈的小任务里跑；HTTP 线程只通过二值信号量逐块交接（4 KB/块），HTTP 线程自己只 touch PSRAM/网络。
2. **HTTP 线程栈只有 12 KB**（PSRAM），`maint.c` 里大缓冲都用 `heap_caps_malloc(MALLOC_CAP_SPIRAM)`，局部变量保持很小；`/api/log` 动态分配 12 KB 尾部缓冲 + 2 倍转义缓冲。
3. **Wi-Fi 日志消失**：项目把 `"wifi"` TAG 的日志级别设为 WARN（上游为了压掉驱动含 SSID 的刷屏日志），结果自己 `TAG="wifi"` 的启动/连接/回滚日志全被压掉。改 TAG 为 `wifi_mgr`。
4. **强制门户 + 已联网页面并存**：`host_is_ours()` 认可 192.168.4.1 / 当前 STA IP / 主机名；否则配对 AP 打开时，用原 IP 访问网页会被 302 到 192.168.4.1。
5. **配对 AP 与 STA**：`esp_wifi_set_mode(WIFI_MODE_APSTA)` 在已连接时切模式 STA 保持在线（实测 IP/RSSI 未变）；AP 的 HTTP 服务与 STA 共用同一 `maint_http`（监听 0.0.0.0）。
6. **IP 事件与自动关 AP**：`IP_EVENT_STA_GOT_IP` 时若 `ap_active && !pairing` 才设置 2 秒后关 AP；配对模式由提交成功后的 `wifi_ap_stop_after(3000)` 关，或 10 分钟超时关。
7. **作业历史**：上游 IPP 作业环 `s_jobs[MAX_JOBS=10]` 不含本地测试页；`maint.c` 另维护 4 格本地作业环（`portMUX` 临界区），`/api/jobs` 合并排序；测试页取消用 `s_local_cancel` 标志区分「已取消」与「失败」。
8. **mDNS 改名**：`airprint_esp_names_changed()` 需拿 `s_identity_lock`，先改 hostname/instance 再 `update_identity` 全槽 + `mdns_service_remove_all()` + `announce()`。实测 `_universal._sub._ipp._tcp` 与 SRV 立即变更。
9. **Series 名称**：mDNS 实例名与 IPP printer-name 都取 `settings_service_name()`（默认 `EPSON L3151 (ESP32)`）；主机名默认 `l3151-print`。
10. **上游无关部分组成已移除**（整理时）：上游 Svelte 网页 `web/`、扫描仪（eSCL）、WebDAV、OLED、`MODE=dev`、其它品牌驱动（Canon/HP/Brother/Kyocera）、host 测试桩、上游文档/工具脚本全部删除；固件只保留本项目需要的 AirPrint 核心 + USB Host + Epson 驱动 + 维护界面。维护页是 `web_maint/` 单文件，构建不再需要 Node.js。
11. **打印记录（v0.5.0）**：`src/history.c` 在 NVS 命名空间 `hist` 存最近 50 条已结束作业（`nid` 计数 + `r00..r49` 环形，每条 blob 64 B）。**NVS 的读和写都会经 `esp_flash_read/esp_flash_write` 关 cache**，因此**读也必须**在内部 RAM 栈的 `hist_wr` 任务里做：HTTP 线程栈在 PSRAM，第一版直接从 HTTP 线程 `nvs_open/nvs_get_u32` 读触发 `assert(esp_ptr_in_dram(sp))` panic（回溯 `spi_flash_disable_interrupts_caches_and_other_cpu ← esp_flash_read ← nvs_get_u32 ← history_list`）。`history_list()` 用互斥锁 + 信号量把读请求交给 worker；写入用队列（满则丢并告警）。`airprint.c` 新增 `airprint_set_job_done_cb()`（在 `job_finish()` 内持 `s_lock` 回调，回调只入队）；网页/按键测试页分别在 `maint.c` / `main.c` 调 `history_add()`；恢复出厂调 `history_clear()`（同步等擦除）。网页「打印记录」卡片每页 10 条拉 `/api/history`。

---

- **01-01 15:34–15:47 v0.5.3（上边距 3 mm → 18 mm，补偿进纸定位偏 15 mm）**：修掉页首乱码后用户报「前几行/页眉没打印出来」。对比 12-26 旧照片与 01-01 新照片逐像素量：水平方向准确（3 mm 左边距）、纵向整体偏高约 15 mm、顶横条完全在纸外 → **L3151 进纸定位送过头约 15 mm（硬件特性，非固件坐标错误）**。改 `components/printers/epson_escpr.c` `.margin_top = 300` → **`1800`（18 mm）**（IPP 同步声明，iPhone 排版也留足顶部）；驱动行高仍 360 dpi。编译 Flash 1,095,560 B（26.1%）；OTA 后测试页 `473,704 B / 9.9 s`（较 0.5.2 少约 24 KB = 少 15 mm 行数）。用户拍照确认：**顶横条、左右底边框、7 色条/灰块/`L3151`/`ESCPR OK` 全部完整正确**。归档 `firmware/bin/esp32-epson-airprint-v0.5.3.bin`（1,095,632 B，SHA-256 `78f3b7ec…`）。

- **12-27 12:41–12:46 v0.5.2（修复页首「284.4 / @EJL」乱码）**：用户打印图片文档发现首页左上多出 `284.4` 与 `@EJL`。根因：移植的 `ExitPacketMode` 第二行 `@EJL` 只补 1 个空格（整包 23 B），而首 4 字节长度字段 `00 00 00 1B`（=27 B，计数含 5 B 头）要求整包 27 B；打印机错帧后把残余字节当文本打印。对照官方 GPL `epson-escpr-api.c`：应为 `0x00 0x00 0x00 0x1B 0x01 + "@EJL 1284.4\n" + "@EJL" + 5 空格 + "\n"`（5+12+10=27）。修正 `components/printers/epson_escpr.c` 与 `tools/epson_escpr_test.py`（同步 `compare_jobs.py` 断言）；host 对比 C/Python 作业 **PASS**；编译 Flash 1,095,215 B（26.1%）、RAM 20.5%；OTA 9.6 s；网页测试页 497,773 B（比旧 +4 B 正好=补齐的 4 空格）/ 12.6 s 正常出纸。**旧版所有作业其实页首都有这段乱码，之前测试页顶部被送纸器切掉几毫米才没露出来**。归档 `firmware/bin/esp32-epson-airprint-v0.5.2.bin`（1,095,616 B，SHA-256 `1259f436…`）。

- **19:24–19:30 v0.5.1（芯片温度）**：`maint_init()` 安装并使能 ESP32-S3 内置温度传感器（`esp_driver_tsens`，`TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80)`；`src/CMakeLists.txt` 加 `REQUIRES esp_driver_tsens`；`main.c` 在 `history_init()` 后调用）；`/api/status` 的 `system` 新增 `temp`（°C，每次请求现测一次；失败 `null`；读取用互斥锁串行化）；状态页「系统」卡新增「芯片温度」行（≥70 °C 标红，中英）。读数是 **芯片 die 温度不是环境温度**。编译：Flash 1,095,207 B（26.1%）、RAM 20.5%（67,104 B）；OTA 9.5 s。实测：日志 `temperature_sensor: Range [-10°C ~ 80°C], error < 1°C`、`chip temperature sensor ready: 44.8 C`；`/api/status` `temp:46.8`，连续采样 46.8 °C。顺手修的：`/api/status` 原 `"mdns":%s}}` 含两个 `}`（system + 外层），拆分加 temp 时少写一个导致 JSON 解析失败，已补成 `}}`。已归档 `firmware/bin/esp32-epson-airprint-v0.5.1.bin`（1,095,616 B，SHA-256 `d4bb0836…`）。

- **19:00–19:10 v0.5.0（打印记录 + 修复名称页）**：新增 `src/history.c/.h`（NVS 50 条）、`airprint_set_job_done_cb()`、`/api/history` 与 `/api/history/clear`、网页「打印记录」卡片（加载更多 / 清空 / 中英），修复「名称」页空白（状态卡 span `p-name` → `p-airname`）。编译：Flash 1,091,283 B（26.0%）、RAM 20.5%（67,080 B）；网页 OTA 刷入（9.6 s）成功。实测：AirPrint 作业 → 记录 `airprint/completed/1p/28s/PC URF test`；网页测试页 → `web/completed/1p/497769B/29.2s`（中途再遇缺纸老毛病卡 80 s，取消 → `web/canceled/0p`）；分页 `limit=1&offset=1` → id=2；重启后 3 条完整保留；PIN=2468 时无 PIN 清空 → 403 `pin_required`，带 PIN 清空成功 → total=0 → 关 PIN。资源：内部 RAM 空闲 128.6 KB（较 v0.4.0 少约 4 KB）、PSRAM 7.91 MB。已归档 `firmware/bin/esp32-epson-airprint-v0.5.0.bin`（1,091,680 B，SHA-256 `8b5d4617…`）。

- **18:06–18:16 固件工程精简（仍为 v0.4.0）与 bin 归档**：`firmware/` 从基于上游整树（13 MB，含 11 MB 上游 docs、Svelte 网页、扫描/WebDAV/OLED/dev 模式、其它品牌驱动、host/工具脚本）精简为仅 L3151 所需（源码 ~580 KB）。重编译通过：Flash 1,085,355 B（25.9%，原 48.5%）、RAM 20.5%；通过网页 OTA 刷入并实测：启动正常、`psram` 空闲从 ~0.5 MB 升到 ~8 MB、`/api/status` 正常、`esp32_ipp_test.py` 提交 URF 作业 21.5 s 完成并实际打印（IPP 0x0000，`job-completed-successfully`）。复验修复点：`gen_maint_page.py` 作为 PlatformIO pre-script 执行时 `__main__` 守卫不成立 → 改为无条件 `main()`。已归档 `firmware/bin/esp32-epson-airprint-v0.4.0.bin`（1,085,760 B，SHA-256 `7d096325...`）+ `SHA256SUMS` + `bin/README.md`；历史 v0.1~v0.3 未留档。根 README、firmware/README.md、PROJECT_NOTES 已同步更新（去掉 Node.js 依赖、新目录树、固件版本与 bin 章节）。

## 6. 实测记录

固件版本 0.1→0.4.0 通过 PlatformIO（`pio run -e esp32s3 -t upload --upload-port COM6`，CH340 口）烧录，0.4.0 起精简版与 0.5.0 通过网页 OTA 刷入；精简后 Flash 占用约 26%、内部 RAM 约 20.5%。

| 测试 | 结果 |
|---|---|
| PC → L3151 RAW ESC/P-R 测试页（`tools/epson_escpr_test.py`，Windows RAW 队列） | ✅ 出纸，7 色条/灰块/L3151/ESCPR OK/边框正确（顶部边框因送纸器老毛病缺失） |
| C 驱动 host 测试 vs Python 作业（`tools/test_driver_host.c` + `compare_jobs.py`） | ✅ 命令/几何/3970 行像素一致（除故意不同的 K 字形） |
| 上板自检（串口日志） | ✅ 8 MB Octal PSRAM、USB `04b8:1143`、1284 ID、`driver epson-l3150`、mDNS `EPSON L3151 (ESP32)`、IP 192.168.1.62 |
| PC `IPP Print-Job`（`image/urf`）→ ESP32 → L3151 | ✅ HTTP 200、IPP 0x0000、`job-completed-successfully`、A4 360dpi 约 19.8 s |
| **iPhone 真机**：配网（热点 `ESP32 airprint wifi config`）+ AirPrint 打印 | ✅ 用户实测：配网成功，7 页作业打印完成（作业名「三上本周英语学案…」） |
| 网页测试页（`/api/printer/testpage`） | ✅ `bytes:497769, ms:21508, dpi:360` |
| 改名（含中文）/非法主机名/恢复默认名称 | ✅ mDNS 立即生效；非法输入被拒；默认名恢复 `EPSON L3151 (ESP32)` / `l3151-print` |
| 已联网改网失败回滚（故意错密码） | ✅ 约 5 s 断线、约 30 s 恢复原 SSID/IP、uptime 连续（未重启） |
| 清网 → 配网 AP | ✅ 串口见 `no Wi-Fi configured, starting setup AP`、`DHCP server started ... 192.168.4.1` |
| 取消 AirPrint 作业 | ✅ 提交 URF 作业后 5 s 取消：约 5.1 s 后作业 `canceled`（0 页 1712 B）、IPP 返回 `job-state 7 / job-canceled-by-user`、打印机回 idle |
| 取消网页测试页 | ✅ 进行中显示「网页测试页 processing / busy」→ 取消 → `canceled`、测试页返回 `ESP_FAIL（已取消）`、打印机 idle |
| 网页 OTA 上传当前固件 | ✅ 2,198,229 B / 16.8 s → 写入 `ota_1`（pending）→ 重启 → 健康 20 s → `confirmed`、`ota_state valid`；配置/IP/名称保留 |
| OTA 无效文件（5 B / 100 KB 随机） | ✅ `esp_ota_write` 首块即拒 `ESP_ERR_OTA_VALIDATE_FAILED`，不重启，uptime 连续 |
| 管理 PIN 全流程 | ✅ 设置 `2468` → status `pin_set=true` → 无 PIN POST 返回 403 `pin_required`（含 OTA）→ `?pin=2468` 成功 → 旧 PIN 错被拒 → `new=""` 关闭 → 免 PIN 恢复 |
| 在线配网热点（pairing） | ✅ `ap=true, pairing=true` 同时 STA 保持 192.168.1.62；页面 200；伪造 Host 仍 302；重启退出 |
| USB 重检 | ✅ `vid 1208,pid 4419,port_status 24 (0x18 selected+no_error)` |
| 备用 Wi-Fi 保存/重启持久/清除 | ✅ 状态 `backup_ssid` 正确，日志 `wifi configured + backup` |
| SNTP / mDNS / 系统信息 | ✅ `time_synced=true`、`mdns=true`、reset=上电、MAC 显示 |
| **固件目录精简后复测**（v0.4.0 slim） | 网页 OTA 刷入精简版 → IPP URF 测试页 | ✅ 21.5 s 完成并实际打印；PSRAM 空闲 ~8 MB、mDNS=true、驱动 epson-l3150 |
| **v0.5.0 打印记录：AirPrint** | `esp32_ipp_test.py` 作业完成 → `GET /api/history`；重启再查 | ✅ `id1 source=airprint state=completed pages=1 dur_ms=28000 bytes=4339 name="PC URF test"`；重启保留 |
| **v0.5.0 打印记录：网页测试页 + 取消** | `POST /api/printer/testpage` 一次完成；一次缺纸卡住 80 s 后 `POST /api/printer/cancel` | ✅ 完成：`id3 web completed 1p 29238ms 497769B`；取消：`id2 web canceled 0p 131212B`，打印机恢复 idle |
| **v0.5.0 分页 / 重启保留 / 清空 / PIN** | `limit=1&offset=1`；重启；设 PIN 后无 PIN / 带 PIN 调 `/api/history/clear` | ✅ 分页 id=2；重启 3 条完整；无 PIN 403 `pin_required`；带 PIN 清空 total=0；随后关 PIN |
| **v0.5.0 名称页修复 / 页面校验** | 抓 `GET /` 检查 id 与 JS | ✅ 无重复 id、无缺失 id 引用、`node --check` 通过；状态页显示 `p-airname`，名称 section 可切换显示（表单由用户目视确认） |
| **v0.5.2 页首乱码修复** | C 驱动 / Python 测试页 host 对比；OTA 后打网页测试页 | ✅ `compare_jobs.py` PASS（首包 27 B、`@EJL` 5 空格）；测试页返回 `bytes:497773, ms:12629, dpi:360`（+4 B 与补齐一致）正常出纸 |
| **v0.5.3 上边距补偿（进纸定位偏 15 mm）** | 驱动 `margin_top=1800`，OTA 后打测试页 + 用户拍照 | ✅ 测试页 473,704 B / 9.9 s；照片确认顶横条回来、边框完整、色条与文字位置正确 |
| **v0.5.1 芯片温度** | `/api/status` + 页面 + 启动日志 | ✅ `"temp":46.8`、日志 `chip temperature sensor ready: 44.8 C`、页面含 `s-temp` 行；连续采样稳定 46.8 °C（8-bit 原始值，约 1 °C 分辨率） |

**尚未真机逐项验证：**
- 备用 Wi-Fi 的**真实断网自动切换**（手头没有第二台可用 AP，也没有经 API 写无效主网络的入口；逻辑见 §3.4）
- 空闲长按 BOOT 5 秒开配对热点（代码已编入，未手动按过）
- 英文界面目视效果（JS 通过语法与 id 引用校验）
- 更深的光栅内容（照片、多页文档、双面）仅 iPhone 的 7 页文档作业间接验证
- v0.5.0：BOOT 双击测试页写入打印记录（代码已接 `HIST_SRC_BTN_TEST`，未实按 BOOT）；50 条满环回绕（只测了 3 条）；「名称」页与「打印记录」卡片在手机上的目视效果

---

## 7. 构建 / 烧录 / 调试速查

```bash
# 依赖：PlatformIO CLI 或 VS Code PlatformIO；Python3；USB 数据线接 CH340 口
cd firmware
pio run -e esp32s3                     # 编译（首次需联网下 espressif32@6.12.0 / mdns 组件 / npm）
pio run -e esp32s3 -t upload --upload-port COM6
pio device monitor -p COM6 -b 115200   # 串口日志（CH340）
```

- 测试页 / IPP 联调（先确认串口日志出现 `driver epson-l3150` 与 IP）：
  ```bash
  python tools/esp32_ipp_test.py --host 192.168.1.62   # 发一张 URF 测试页，打印约 20 秒
  python tools/epson_escpr_test.py --printer "EPSON L3150 Series" --send   # PC 直发验证驱动格式
  python tools/mdns_query.py                           # 查 _ipp._tcp 与 _universal 子类型
  ```
- 固件结构：`platformio.ini` → `src/CMakeLists.txt`（显式列出 maint.c/settings.c）→ ESP-IDF 5.5；注意新增 .c 文件必须登记进 `src/CMakeLists.txt` 否则链接报缺失。
- 关闭 `MODE=debug` 时没有 8080 debug 服务与 2323 日志流，但维护页、日志读取（RAM 环）、OTA 全部可用。

---

## 8. 已知限制

- **送纸器**：本机 L3151 有机械老毛病（偶发 feeder 故障、进纸定位偏约 15 mm），非固件问题；**v0.5.3 起用上边距 18 mm 补偿**（`epson_escpr.c` `.margin_top=1800`，IPP 同步），顶部内容不再被吃掉；网页有提示。
- **墨量**：L3151 为无屏基础款、没有墨量传感器，爱普生官方说明这类机型没有可显示的墨量百分比（要确认余量只能目视墨仓刻度）；软件里即使有也只是按耗墨估算的值。界面不显示、不做假数据。
- **扫描**：不做；MI_00 扫描仪接口未驱动，扫描组件与 eSCL 广播已从固件移除。
- **单打印机为主**：上游支持两个 USB 槽，维护页与作业列表只面向打印机 0。
- **性能**：A4 360 dpi RGB 一页原始 34 MB，RLE 后约 0.5 MB；USB Full Speed 下测试页约 20 s/页，iPhone 多页文档类似量级。只声明 360 dpi。
- **打印记录范围（v0.5.0）**：只记录经 ESP32 的作业（AirPrint/IPP、网页测试页、按键测试页）；直连 L3151 自身 Wi-Fi（Epson iPrint 等）或 PC USB 直连的打印无法记录。9100 原始端口接收本版未实现。
- **芯片温度（v0.5.1）**：`system.temp` 是 ESP32-S3 芯片裸片温度（内置传感器，精度约 ±1 °C、分辨率约 1 °C），不是环境温度；WiFi/USB 工作时通常比室温高 10–20 °C，随负载缓慢变化；量程 -10 ~ 80 °C。
- **2.4 GHz only**（ESP32-S3 与 L3151 都是）。
- **安全**：面向可信局域网；读接口不鉴权；管理 PIN 可选且明文存 NVS；勿映射公网。
- **协议健壮性**：ESC/P-R 参数表是 L3150 系列实测调出来的（A4 360 dpi 普通纸边距 3/3/3/14 mm），其它纸张尺寸/写真模式未逐项调；其它型号爱普生喷墨机需要重新验证。

---

## 9. 目录与文件说明（整理后）

仓库分两层：根目录（说明文档、验证工具、图片）+ `firmware/`（可独立编译的固件工程，基于上游 `ngxson/esp32-usb-to-airprint@e81fdb9`，MIT）。

**`firmware/` 相对上游的主要改动：**

*新增（本项目代码）：*
- `src/settings.c/.h` — NVS 设置（Wi-Fi 主/备、服务名、主机名、管理 PIN）
- `src/history.c/.h` — 打印记录（NVS 持久 50 条；NVS 读/写统一由内部 RAM worker 执行）
- `src/maint.c/.h` + `web_maint/index.html` + `tools/gen_maint_page.py` — 网页维护界面与 API
- `src/crc32.h` — 小型 CRC-32（UUID 标签、dry-run 校验）
- `components/printers/epson_escpr.c` — ★ Epson L3150 系列 ESC/P-R 驱动（v0.5.2 开头 IEEE-1284.4 退出包补成 27 字节；v0.5.3 上边距 3 mm→18 mm 补偿本机进纸偏移）
- `firmware/bin/` — 各版本编译好的 `.bin` 与 `SHA256SUMS`

*修改：*
- `CMakeLists.txt`（版本 0.5.0）、`platformio.ini`（仅保留 esp32s3 env，pre 脚本 gen_local_config.py + gen_maint_page.py）
- `components/airprint/airprint.c`、`include/airprint.h`（新增 `airprint_cancel_active()`、`airprint_get_jobs()`、`airprint_set_job_done_cb()`）
- `components/printers/printers.c`、`components/printers/CMakeLists.txt`（只注册 `epson_l3150_driver`）
- `src/main.c`（去扫描/OLED/WebDAV；BOOT：双击测试页 / 打印中长按 2s 取消 / 空闲长按 5s 开配网热点）
- `src/airprint_esp.c/.h`（以维护页接管 HTTP；去掉扫描、WebDAV、上游网页、dev 模式；新增 `airprint_esp_names_changed()`、`airprint_esp_mdns_ok()`）
- `src/wifi.c/.h`（重写：配网 AP/门户 DNS/试连回滚/主备切换/pairing 热点/SNTP；TAG 改 `wifi_mgr`）
- `src/debug.c/.h`（新增 `debug_log_tail()`；日志环常开）
- `src/print_job.c/.h`（`TEST_PAGE_DPI=360`；CRC-32 用本地 `crc32.h`；去掉 canon_bjl 依赖）
- `src/Kconfig.projbuild`（去 Canon 分辨率/OLED 选项，驱动默认 `epson-l3150`）
- `src/CMakeLists.txt`（源文件与依赖精简）
- `.env.example`（L3151 默认：`PRINTER_NAME=EPSON L3151 (ESP32)`、`HOSTNAME=l3151-print`、`MODE=normal`，去掉 WebDAV/dev）
- `sdkconfig.defaults`（去掉 QEMU 专用项）

*删除（上游与本项目无关）：*
- 其它品牌驱动：`canon_pixma.c`、`canon_ufr2.c`、`tp_label.c`、`brother_hbp.c`、`brother_laser.c`、`hp_pcl3gui.c`、`hp_deskjet.c`、`kyocera_kpsl.c`、`printers/jbig/`、`include/brother_hbp.h`、`include/hp_pcl3gui.h`、`LICENSE.rastertokpsl-re`
- 组件：`components/canon_bjl/`、`components/scanner/`、`components/webdav/`、`components/webui/`、`components/oled/`
- 应用文件：`src/oled.c/.h`、`src/qemu_selftest.c`
- 上游网页源码 `web/`；上游文档 `docs/`（9 张图 11 MB）；`AGENTS.md`；`.github/`；`host/` 测试桩
- 上游工具/参考脚本（仅留构建用的 2 个）；`partitions_4mb.csv`、`sdkconfig.defaults.qemu`、`sdkconfig.defaults.supermini`；`host` 目标 `post:tools/ota_target.py`

*许可证：* 上游 MIT（© 2026 Xuan-Son Nguyen），本仓库连同修改继续 MIT；ESC/P-R 仅参考了 GPL 驱动与社区文档的协议字段，未链接或拷贝其代码。
