# firmware/bin — 编译好的固件归档

每个发布版本放一份 `esp32-epson-airprint-v<版本>.bin`（应用镜像，由 PlatformIO 构建自本仓库 `firmware/` 当前代码，`PROJECT_VER` 见 `firmware/CMakeLists.txt`）。校验值见 [`SHA256SUMS`](SHA256SUMS)。

| 版本 | 文件 | 大小 | 说明 |
|---|---|---|---|
| v0.4.0 | `esp32-epson-airprint-v0.4.0.bin` | 1,085,760 字节（1.04 MB） | 首个发布版本；固件目录清理后的构建（仅 Epson L3150 驱动 + 维护界面；Flash 占用约 26%，RAM 约 20%） |
| v0.5.0 | `esp32-epson-airprint-v0.5.0.bin` | 1,091,680 字节（1.04 MB） | 新增**打印记录**（NVS 持久 50 条 + 网页「打印记录」卡片 + `/api/history`），修复「名称」页空白；Flash 26.0%、RAM 20.5% |
| v0.5.1 | `esp32-epson-airprint-v0.5.1.bin` | 1,095,616 字节（1.04 MB） | 新增**芯片温度**：状态页「系统 → 芯片温度」+ `/api/status` 的 `system.temp`（ESP32-S3 内置温度传感器，芯片 die 温度）；Flash 26.1%、RAM 20.5% |
| v0.5.2 | `esp32-epson-airprint-v0.5.2.bin` | 1,095,616 字节（1.04 MB） | 修复页首 `284.4` / `@EJL` 乱码（IEEE-1284.4 退出包第二行补 4 个空格到 27 字节）；其余同 v0.5.1 |
| v0.5.3 | `esp32-epson-airprint-v0.5.3.bin` | 1,095,632 字节（1.04 MB） | **上边距 3 mm → 18 mm** 补偿 L3151 进纸定位偏 ~15 mm，修复页眉/顶部内容被吃掉；其余同 v0.5.2 |

> 说明：v0.1 ~ v0.3 是开发过程中在本机迭代的版本，未单独归档；自 v0.4.0 起逐版本保留。

## 两种刷写方式

1. **网页 OTA（推荐，不用接电脑）**：浏览器打开 `http://l3151-print.local/`（或设备 IP）→「维护」Tab →「固件升级（OTA）」→ 选择本目录的 `.bin` →「上传并升级」。设备会自动写入备用 OTA 分区、重启；不支持的/损坏的文件会被拒绝，不会变砖。
2. **USB 串口烧录**（板子「USB转串口」口接电脑时）：
   ```bash
   cd firmware
   pio run -e esp32s3 -t upload --upload-port COMx
   ```
   或直接用 esptool 写应用分区：
   ```bash
   esptool.py --chip esp32s3 --port COMx write_flash 0x20000 bin/esp32-epson-airprint-v0.5.3.bin
   ```
   （分区表：`nvs@0x9000`、`otadata@0xf000`、`ota_0@0x20000`（4 MB）、`ota_1`（4 MB）、`coredump`。仅写应用镜像不会清 NVS，已有 Wi-Fi/名称设置保留。）

## 校验

```bash
cd firmware/bin
sha256sum -c SHA256SUMS        # Linux / Git Bash
# certutil -hashfile esp32-epson-airprint-v0.5.3.bin SHA256   (Windows cmd)
```
