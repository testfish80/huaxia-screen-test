# huaxia-screen-test

华夏 2.16 寸 480×480 CO5300 AMOLED 屏的独立测试程序。先把屏点亮、验证显示和触摸，再移植 Pocket Tank。

## 硬件

- 面板：华夏 2.16" 480×480 LTPS-AMOLED，驱动 CO5300，QSPI，RGB565
- 触摸：CST9220，I2C 地址 0x5A
- 主控：ESP32-S3 N16R8（16MB Flash + 8MB octal PSRAM），DevKitC 风格开发板
- 排线定义：H0216F002AMT003A V1 第 6 页（FUNCTION 栏为准）

### 接线（FPC → ESP32-S3 GPIO）

| FPC | 信号 | GPIO | 说明 |
|-----|------|------|------|
| 15 | CSX（片选） | 12 | |
| 18 | WRX SCL（时钟） | 38 | QSPI 时钟，80MHz |
| 16 | SDI（D0） | 4 | QSPI 数据 0 |
| 17 | DCX（D1） | 5 | QSPI 数据 1（QSPI 下是数据线，不是 DC 脚） |
| 20 | D(0)（D2） | 6 | QSPI 数据 2 |
| 19 | D(1)（D3） | 7 | QSPI 数据 3 |
| 14 | RESET | 39 | 低有效 |
| 21 | TE | — | 不用 |
| 2 | TP_INT | 10 | 触摸中断 |
| 3 | TP_RST | 11 | 触摸复位 |
| 4 | TP_SDA | 1 | 触摸 I2C 数据 |
| 5 | TP_SCL | 2 | 触摸 I2C 时钟 |
| 6 | TP_3.3V | 3.3V | 触摸供电 |
| 8 | IOVCC | 3.3V | 逻辑供电（1.8~3.3V） |
| 9 | VCI | 3.3V | DCDC 供电 |
| 10 | VBAT | **3.7~4.5V** | 见下面警告 |
| 11 | VCI_EN | 3.3V | 常开 |
| 13 | MTP PWR | 悬空 | 8V 编程脚，正常工作时必须悬空或接 VSSD，**勿接电源** |
| 1/7/12/22/25/28/31 | GND | GND | |
| 23/24/26/27/29/30 | MIPI | — | QSPI 模式不用 |

### ⚠️ VBAT 供电警告

VBAT（FPC 10）是 SIBO 电源输入，**只接受 3.7~4.5V**：

- **不要直接接开发板的 5V**（太高，会烧屏）
- **不要直接接 3.3V**（太低，屏点不亮或工作不稳）
- 用一节锂电池（3.7V）供电，或 5V 串一只二极管降压到约 4.3V 再接 VBAT

## 测试画面（每 2 秒切换，循环）

0. **COLOR BARS** — 红 / 绿 / 蓝 / 白四色竖条
1. **RGB CYCLE** — 红、绿、蓝满屏轮换（每次进这张换一个色）
2. **GRAYSCALE** — 黑到白横向灰阶渐变
3. **RAINBOW + HELLO** — 彩虹横向渐变 + 中央白字 `HELLO 480` + 中文 `你好华夏屏测试`

每切一张，串口打印一行当前画面名。

## 触摸

手指点屏时串口打印 `touch: x=... y=...`，屏上画一个白圆黑圈跟随手指；抬起打印 `touch: released` 并擦掉圆圈。触摸芯片读不到（I2C 0x5A 无应答）时串口报一行警告，显示继续跑，不卡死。

## 编译与烧录（Windows，VS Code + ESP-IDF 扩展，ESP-IDF v5.5.1）

```powershell
cd huaxia-screen-test
idf.py set-target esp32s3
idf.py -B build -p COM3 flash monitor
```

- `COM3` 换成开发板实际的串口号（设备管理器里看）。
- 串口监视器波特率 115200。日志走 USB-Serial-JTAG（USB-C 口）。
- 启动后先打印固件名、QSPI 引脚、触摸是否找到，再循环切画面。

## 结构

- `main/main.c` — 全部逻辑：QSPI 初始化、测试画面、触摸、主循环
- `main/font_ascii.h` — 5×7 ASCII 字库（HELLO 480 等英文）
- `main/font_zh16.h` — 16×16 中文字库（“你好华夏屏测试”，`tools/gen_zh16.py` 生成）
- `components/esp_lcd_sh8601/` — Espressif 的 SH8601 驱动（v2.0.1，Apache-2.0），CO5300 用同一套初始化序列；已内嵌，离线可编
- `tools/gen_zh16.py` — 中文字库生成器（Noto Sans CJK SC）

## 驱动说明

ESP-IDF 自带的 esp_lcd 里没有 CO5300 驱动。CO5300 与 SH8601 用同一套 QSPI 初始化序列（Waveshare `esp32_s3_touch_amoled_2_16` BSP），所以直接用 `esp_lcd_sh8601` 驱动 + 方屏（480×480）的初始化命令表（`square_init_cmds`，见 `main.c`）。
