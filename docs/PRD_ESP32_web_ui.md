# ESP32-S3 AirPrint 打印服务器 · 网页维护界面 PRD

| 项目 | 内容 |
|---|---|
| 版本 | v1.0（2026-12-26，待评审） |
| 实现状态 | ✅ 已实现（固件 0.4.0）：M1、M2 与 M3 除「管理 PIN 默认关闭」外均落地；实现细节与实测见 `docs/PROJECT_NOTES.md` |
| 产品 | 爱普生 L3151 专用 ESP32-S3 AirPrint 打印服务器（网页维护界面） |
| 硬件 | ESP32-S3-N16R8 双 Type-C 开发板（用户实拍确认） |
| 固件基线 | `ngxson/esp32-usb-to-airprint` + 自研 `epson-l3150`（ESC/P-R）驱动 |
| 目标用户 | 家庭用户（唯一维护者） |

## 1. 背景与目标

### 1.1 已确定的链路

```
iPhone（AirPrint / IPP + URF）
        │  Wi-Fi 2.4G，mDNS _ipp._tcp,_universal
        ▼
ESP32-S3（IPP 服务端 + URF 解码 + ESC/P-R 编码器 + USB Host）
        │  USB OTG（Type-C → USB-B）
        ▼
EPSON L3151（只认 ESC/P-R 360dpi，RGB888 直传，打印机自己分色）
```

已验证：
- PC 端（Python）构造的 ESC/P-R 作业经 USB 让 L3151 实际出纸（色条/灰块/文字/边框正确，仅顶部边框因送纸器机械老毛病缺失）。
- C 驱动 `components/printers/epson_escpr.c` 已移植进 ngxson 固件并通过：XTensa 语法检查、host 编译、与 Python 作业逐字节/逐行对比（除手绘 K 字形外完全一致）。

### 1.2 为什么现在要这个 PRD

ngxson 基线固件**没有运行时运维能力**：
- Wi-Fi 凭据、Hostname、打印机名、WebDAV 全部写死在 `.env`，改一次要重新编译烧录；
- 没有配网门户——换路由器 / 改 Wi-Fi 密码后设备直接失联，只能接串口重刷；
- 网页只有 Printer / Scanner / Files / Process / Settings（Settings 仅 WebDAV），没有「配网、改名、系统状态、重启/重置、OTA、日志」；
- 状态信息分散，看不到“USB 是否认到打印机、驱动匹配没、当前是否在打印”。

**本 PRD 的目标**：在 ESP32 上增加一个**手机浏览器可直接用的维护界面**，让维护者**不连串口、不改代码**就能完成：配网、改服务器名、看打印机/网络状态、打测试页、升级固件、重启/恢复出厂。

## 2. 硬件确认（来自实拍图）

| 部件 | 说明 | 与固件的关系 |
|---|---|---|
| 模组 | ESP32-S3-N16R8：16 MB Flash + 8 MB Octal PSRAM | 与 `sdkconfig.defaults` 的 `N16R8 / OCT PSRAM` 完全对应 |
| 左 Type-C「ESP32-OTG」 | GPIO19/20 原生 USB，作 USB Host | **接打印机**（USB Printer Class Bulk OUT） |
| 右 Type-C「USB转串口」 | CH340C | **接电脑**烧录 / 看串口日志（不是 OTG） |
| WS2812 RGB | 板载状态灯，通常 GPIO48 | 固件默认 `CONFIG_STATUS_LED_GPIO=48`，对上 |
| 按键 | RESET；BOOT（GPIO0）；板载还有 GPIO0 的 PRINT 键定义 | `CONFIG_PRINT_BUTTON_GPIO=0` 对上；`USER_BUTTON_GPIO=5` 视情况悬空 |
| 供电 | 5 V（USB 或 5V 引脚） | 打印机自供电；若 OTG 认不到打印机，检查 OTG 的 5 V 焊盘跳线 / 独立 5 V 供电 |

> 冒烟测试注意：USB-C 接打印机要用 **带数据的转接线（Type-C → USB-B）**；首次烧录用 CH340C 口（COM 口），烧完切到 OTG 口。

## 3. 用户与使用场景

唯一用户：家庭管理员。典型场景：

1. **首次上电**：板子没有任何 Wi-Fi 配置 → 手机看到配网热点 → 选 Wi-Fi 输密码 → 完成 → iPhone 打印列表出现打印机。
2. **换路由/改密码**：网页「网络」里换 SSID/密码 → 保存 → 失败自动回滚，不失联。
3. **改名**：把 AirPrint 服务名从默认改成「爱普生 L3151」之类。
4. **排查故障**：iPhone 找不到打印机时，打开网页看：打印机 USB 在不在、驱动匹配没、mDNS 状态、Wi-Fi 信号。
5. **日常维护**：打印测试页、看最近作业/日志、重启、恢复出厂、上传固件升级。

## 4. 范围

**做（v1.0）**
- 配网（AP 门户 + 已联网改网 + 失败回滚 + 清除网络）
- AirPrint 服务名称 / 主机名（NVS 持久化，即时生效）
- 状态总览（打印机 / 网络 / 系统）
- 打印机测试页、重新检测、最近作业、取消当前作业
- 重启、恢复出厂、日志查看、OTA 固件上传

**不做（v1.0 非目标）**
- 扫描（L3151 的扫描不在本版；不移植 ngxson 的 Scanner）
- WebDAV / Files / Process 等扫描配套页面（不展示）
- 多打印机队列、多 SSID 漫游
- 账号体系、公网远程访问
- 精确墨量（L3151 不经 USB 上报，不显示假数据）
- 英文界面（v1 中文；P2 可加 i18n）

## 5. 功能需求

优先级：P0 = v1 必须；P1 = v1 应有（可与 P0 同批）；P2 = 以后。

### 5.1 配网 / 网络管理

| 编号 | 需求 | 优先级 |
|---|---|---|
| NET-1 | **首次配网（空 NVS）**：上电自动进入 AP 配网模式，热点名 `L3151-XXXX`（XXXX 取 MAC 后 4 位），带 WPA2 密码（显示在屏幕/串口日志与 AP 页提示；默认 `l3151-XXXX`） | P0 |
| NET-2 | **Captive Portal**：手机连热点后自动弹出配网页（DNS 劫持 + 302），也可手动访问 `http://192.168.4.1/` | P0 |
| NET-3 | **扫描附近 Wi-Fi**：列出 SSID、RSSI、加密标记；可点选；也支持手动输入隐藏 SSID | P0 |
| NET-4 | 输入密码时提供「显示明文」开关；错误提示分类（找不到 SSID / 密码错误 / 超时 / 非 2.4G 不可用） | P0 |
| NET-5 | 保存后**试连 10 s**：成功→提示新 IP 并自动关闭 AP；失败→留在 AP 页提示原因，不丢原配置 | P0 |
| NET-6 | **已联网时改网**：在网页「网络」提交新 SSID/密码 → 断开重连 → 成功则切到新网络；**30 s 内连不上自动回滚旧配置**（保证不失联） | P0 |
| NET-7 | 「清除网络」：删 NVS Wi-Fi 配置并重启进 AP 配网 | P0 |
| NET-8 | **重进配网模式**：已联网也可从网页/长按 BOOT ≥5 s 强制开启 AP 配网 | P1 |
| NET-9 | 保存 2 组 SSID（主/备）按信号自动切换 | P2 |
| NET-10 | 只支持 2.4 GHz（ESP32-S3 与 L3151 都只 2.4G），扫描结果对 5G SSID 标注不可用 | P0 |

### 5.2 AirPrint 服务名称与主机名

| 编号 | 需求 | 优先级 |
|---|---|---|
| NAME-1 | **AirPrint 服务名**：Bonjour `_ipp._tcp` 实例名 + IPP `printer-name`，可网页修改，1–40 字节，允许中文；默认 `EPSON L3151 (ESP32)` | P0 |
| NAME-2 | **主机名**：DNS label，1–32 字符 `[a-z0-9-]`，决定 `http://<hostname>.local/`；默认 `l3151-print`；非法字符拒绝保存并提示 | P0 |
| NAME-3 | 保存后**立即重新发布 mDNS / IPP**，不需重启；页面提示“iPhone 可能需等约 1 分钟或关开 Wi-Fi 才会显示新名字” | P0 |
| NAME-4 | 「恢复默认名称」按钮 | P1 |
| NAME-5 | 改名同时更新 OLED 显示（若接了屏）与页面标题 | P2 |

### 5.3 状态总览（首页）

每 2 s 轮询 `GET /api/status`（页面隐藏时暂停；支持 SSE 可选）。

| 编号 | 卡片 | 内容 | 优先级 |
|---|---|---|---|
| ST-1 | 打印机 | USB 是否已连接；VID:PID；IEEE-1284 型号（如 `L3150 Series`）；匹配到的驱动 `epson-l3150`；当前状态（就绪/打印中/缺纸/错误/未识别的打印机）；当前作业名+页进度；最近一次错误 | P0 |
| ST-2 | 网络 | SSID、IP、RSSI（dBm + 信号档）、MAC、是否 AP 模式、mDNS 广播状态（已广播/重试中） | P0 |
| ST-3 | 系统 | 固件版本+构建时间、运行时间、空闲 heap / PSRAM、复位原因、MQTT/SNMP 等无关项不显示 | P0 |
| ST-4 | 提示 | 异常给了下一步建议：如“未检测到打印机 → 确认插在 ESP32-OTG 口 / 换数据线 / 检查 5V 跳线”、“未识别打印机 → 该型号可能不兼容本固件” | P0 |
| ST-5 | 最近作业 | 最近 10 条：时间、文档名、页数、状态（成功/失败/取消）、原因；点击可展开 | P1 |

**L3151 限制声明**：USB 只能读到端口状态（在线/缺纸/错误），读不到精确墨量；墨量显示「—」并在 UI 说明，不伪造数据。

### 5.4 打印机操作

| 编号 | 需求 | 优先级 |
|---|---|---|
| PR-1 | 「打印测试页」按钮：调用 `epson_l3150_driver.test_page`（边框+色条+灰块+“L3151 / ESCPR OK”），无需电脑；按钮在打印中禁用 | P1 |
| PR-2 | 「重新检测 USB」：重枚举/重置 USB 打印接口，并把结果写到页面 | P1 |
| PR-3 | 「取消当前作业」：对应 IPP CancelJob；成功/失败有 toast | P1 |
| PR-4 | 页面上解释送纸器故障排查（本机已知老毛病）：报“送纸器故障/缺纸”时的处理提示 | P2 |

### 5.5 系统维护

| 编号 | 需求 | 优先级 |
|---|---|---|
| SYS-1 | **重启**：二次确认 → 1 s 后重启 → 页面显示倒计时并在 30 s 内自动重连（或提示手动刷新） | P0 |
| SYS-2 | **恢复出厂**：二次确认（需输入 `RESET` 或勾选）→ 清空 NVS（WiFi/名称/设置，保留固件与 OTA 分区）→ 重启进 AP 配网 | P0 |
| SYS-3 | **OTA 固件升级**：网页选择本地 `.bin` 上传（POST `/api/ota`），显示上传% → 写入 → 校验 → 重启；失败保留旧固件（ngxson 已有 rollback）；升级中禁止断电提示 | P1 |
| SYS-4 | **日志查看**：最近 200 行（内存 ring），错误高亮；支持复制/下载 `.txt`；**不得包含 Wi-Fi/管理密码** | P1 |
| SYS-5 | 固件版本显示（版本号 + 构建时间 + git hash） | P0 |
| SYS-6 | 时间同步状态（SNTP 是否已同步） | P2 |

### 5.6 访问控制

| 编号 | 需求 | 优先级 |
|---|---|---|
| SEC-1 | v1 不做账号登录；维护页仅局域网可用（不端口映射公网），页面明示这一前提 | P0 |
| SEC-2 | 可选「管理 PIN」：设置 4–8 位数字后，所有写操作（改网/改名/重启/重置/OTA）需输入；读状态仍开放 | P2 |
| SEC-3 | 密码类字段只写不读：状态接口不返回 Wi-Fi/管理密码；日志脱敏（`***`） | P0 |

## 6. 交互与界面要求

- **Mobile first**：iPhone Safari 390 px 宽为主，单手可操作；不通外网 CDN（所有资源在固件里）。
- 4 个 Tab：**状态**（默认）/ **网络** / **打印机** / **维护**；顶栏：设备当前服务名 + 在线圆点。
- 表单保存：即时校验 → 保存中 → 成功 toast / 失败原因（字段级 + 顶部）。
- 危险操作（重启/重置/OTA）需二次确认。
- 视觉沿用 ngxson 既有 Svelte/Tailwind 风格（简洁浅色卡片）。
- 语言：简体中文（v1）。

## 7. 技术方案（实现约束）

- 新增组件：
  - `settings`：NVS 读写 + 默认值（NVS 优先，空则取编译期 `.env`）。
  - `wifi_mgr`：STA 优先；无配置/连续失败/手动 → 开 SoftAP（192.168.4.1）+ 轻量 DNS 劫持；试连与回滚状态机。
  - `web_maint`：HTTP 静态文件（gzip）+ JSON API；挂在现有 HTTP 服务器（端口 80）上，与 ngxson `webui`/`http_handler` 共存。
- 名称生效：
  - `airprint_esp` 增加 `airprint_esp_set_names(service_name, hostname)`：重建 mDNS（`_ipp._tcp` 及 `_universal` 子类型、SRV target 与 hostname）；
  - 若 hostname 改变，需重启 mDNS（以及 DHCP 主机名，P1）。
- 配置存储（NVS，`namespace=maint`）：
  `wifi_ssid`(≤32B)、`wifi_pass`(≤64B)、`svc_name`(≤64B)、`hostname`(≤32B)、`admin_pin`（P2）、`wifi_fail_count`。
- API 草案：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/status` | 汇总状态（打印机/网络/系统），JSON ≤2 KB |
| GET | `/api/wifi/scan` | 扫描 2.4G 结果 `[{ssid,rssi,auth,usable}]` |
| POST | `/api/wifi` | `{ssid, pass}`：试连，失败即回滚并返回错误码 |
| DELETE | `/api/wifi` | 清除 Wi-Fi 配置 |
| GET | `/api/settings` | `{service_name, hostname, defaults}` |
| POST | `/api/settings` | 校验 → 写 NVS → 立即重发 mDNS |
| POST | `/api/printer/testpage` / `/api/printer/recheck` | 测试页 / 重检 USB |
| POST | `/api/jobs/cancel` | 取消当前作业 |
| GET | `/api/jobs` | 最近 10 条作业 |
| POST | `/api/system/reboot` / `/api/system/factory-reset` | 替换确认字段后执行 |
| POST | `/api/ota` | 上传固件 |
| GET | `/api/log?lines=200` | 日志 ring |

- 复位/回滚策略：改网/改名失败必须可恢复；任何配置写入失败不破坏旧配置。
- 不引入外部依赖（不连云）；静态页塞进 flash（体积 < 300 KB gzip 后 < 80 KB）。

## 8. 验收标准（P0）

1. **首次配网**：空 NVS 上电 60 s 内出现 `L3151-XXXX` 热点；手机连上自动弹配网页（或 `192.168.4.1` 可开）；选 Wi-Fi 输密码 → ≤15 s 给出结果；成功后 15 s 内 `http://<hostname>.local/` 可达，iPhone 打印列表出现服务名。
2. **改网回滚**：已联网时故意填错密码 → 30 s 内自动回到原 Wi-Fi，网页仍可访问，提示“已回滚”。
3. **改名**：改服务名保存后 ≤5 s，mDNS 新名生效（`dns-sd -B` 或 iPhone 刷新可见）；hostname 非法输入被拒。
4. **状态**：拔掉打印机 USB ≤3 s 内页面显示“打印机未连接”，插回 ≤3 s 恢复“就绪”；打印中状态显示作业名与进度。
5. **重启 / 恢复出厂**：重启后 30 s 内页面恢复访问且配置保留；恢复出厂后 NVS 清空、名称回默认、回到 AP 配网模式。
6. **安全**：日志与状态 JSON 中搜不到 Wi-Fi 密码明文；状态页不返回密码。
7. **稳定**：页面常开连续轮询 24 h，空闲 heap 不持续下降；打印中访问状态页不影响出纸。

## 9. 里程碑

| 阶段 | 范围 | 完成标志 |
|---|---|---|
| M1（P0） | 配网门户 + 改网回滚 + 服务名/主机名 + 状态页 + 重启/恢复出厂 | 验收 1–5 通过，手机上无需串口完成全部操作 |
| M2（P1） | 测试页、重检、取消作业、最近作业、日志、OTA | iPhone 找不到打印机时，网页可自诊断并升级 |
| M3（P2） | 管理 PIN、英文、备用 SSID、OLED 联动 | 按需 |

## 10. 风险与待确认

- mDNS 名称缓存：iOS 对 Bonjour 名称缓存较久，改名后可能需等 1–2 分钟/关开 Wi-Fi。→ 页面提示，改名接口同时更新 IPP `printer-name`。
- L3151 送纸器是机械老毛病：状态页只能显示打印机上报状态，解决不了硬件；只能提示重试/送修。
- 首版把 Wi-Fi 配置存 NVS 明文（ESP32 默认，未开 NVS 加密）：可接受（本地设备），日志/状态不泄露；如需可后续加 NVS encryption（P2）。
- **待确认**：
  1. 服务名默认用 `EPSON L3151 (ESP32)` 可以吗？还是用中文默认（如「爱普生 L3151」）？
  2. AP 热点默认密码 `l3151-XXXX`（WPA2）还是无密码开放方便？
  3. OTA 仅网页本地上传够不够（还是也要在线检查更新）？
  4. 管理 PIN 是否要 v1 就做？
