# KSDIY F101S3 开源触摸屏开发板

**简体中文** · [English](README.en.md)

KSDIY F101S3 是一块面向嵌入式界面与无线应用开发的触摸屏板。4.3 英寸 V2 是本仓库的硬件与教学基线，搭配鱼鹰光电 4.3 英寸 in-cell MIPI 触摸屏。从画板等离线应用开始，可以逐步练习 LVGL 界面、Wi‑Fi 联网、H.264 硬件解码和实时预览。

**[淘宝购买 F101S3 开发板](https://item.taobao.com/item.htm?abbucket=0&id=850935502337)** · [资料中心](https://ksdiy.top/f101/) · [F101 Studio 下载](https://ksdiy.top/f101/studio/) · [USB 驱动图解](https://ksdiy.top/f101/studio/drivers/) · [固件库](https://ksdiy.top/f101/releases/) · [故障排查](https://ksdiy.top/f101/guides/)

第一次使用可先看[烧录教程](https://ksdiy.top/f101/docs/f101s3-quick-start.html)。在[应用图鉴](https://ksdiy.top/f101/apps/)中可按用途选择[拓竹无线屏](https://ksdiy.top/f101/apps/bambu/)、[米家中控屏](https://ksdiy.top/f101/apps/mijia/)或 [Action 6 无线监看](https://ksdiy.top/f101/apps/dji/)。下载前请核对硬件版本、分区布局和实测状态，先备份板载数据。

[在 B 站观看项目介绍](https://www.bilibili.com/video/BV1AxyfziEbE)

![KSDIY F101S3 开发板与应用展示](hardware/4.3-inch-v2/preview.png)

## 硬件概览

| 项目 | 4.3 英寸 V2 教学基线 |
| --- | --- |
| 主控 | 全志 F101S3，内置 16 MB PSRAM，支持 H.264 硬件解码 |
| 存储 | 16 MB SPI NOR，TF 卡可供支持该功能的应用使用 |
| 屏幕 | 鱼鹰光电 4.3 英寸 in-cell，双通道 MIPI DSI，ST7102 |
| 触摸 | ST7123 电容触摸，坐标随支持旋转的应用方向调整 |
| 分辨率 | 屏幕原生 480×800，横屏应用逻辑分辨率 800×480 |
| 无线 | 选配 AIC8800D40L，Wi‑Fi 和蓝牙的使用方式取决于应用 |
| 电源管理 | AXP2101，支持该功能的固件可通过电源键短按息屏、再次短按亮屏 |
| 调试 | UART4，PD6 为 TX、PD7 为 RX，115200 8N1。支持 ADB 的镜像也可通过 USB 调试 |

## 屏幕选型与采购

4.3 英寸 V2 使用**鱼鹰光电（OSPTEK）4.3 英寸 in-cell 触摸屏**。原厂产品参考型号为 **YDP430BT009-V1**。订购时核对 **480×800、ST7102 MIPI DSI、ST7123 触摸**，并按板卡原理图核对 FPC 针脚和接触面方向。

[淘宝购买链接](https://item.taobao.com/item.htm?abbucket=14&id=1017729638023) · [鱼鹰光电产品页](https://yuyinglcd.com/ch/products/1/4/549)

<img src="hardware/4.3-inch-v2/images/osptek-43-incell.png" width="380" alt="鱼鹰光电 4.3 英寸 in-cell 触摸屏正面及 FPC 排线">

模组产品图来自[鱼鹰光电产品页](https://yuyinglcd.com/ch/products/1/4/549)。

## 第一次上电和烧录

1. **核对版本。** 确认板上主控是 F101S3，4.3 英寸屏使用 ST7102。10.1 英寸 JD9366 对应单独的镜像目录。
2. **选择镜像。** 新手可先用 [4.3 英寸画板 IMG](firmware/images/4.3-inch-st7102/rtos_f101s3_paint_board_audio_feedback_r5.img) 验证亮屏和触摸。其他应用从对应板型的镜像目录选择，下载后可用[镜像索引](firmware/images/index.csv)核对 SHA-256。
3. **进入 FEL 并烧录。** 用 USB 数据线连接电脑，按板卡说明进入 FEL，在 OpenixSuit 中选择匹配的 IMG，等待写入完成后正常重新上电。已有 Wi‑Fi 或账号设置时，按镜像说明选择升级方式，并核对镜像是否会覆盖数据分区。
4. **核对启动和触摸。** 确认屏幕有显示、触摸四角正常。遇到黑屏或 USB 未枚举时，先用串口判断板子是否已进入 RTOS，再按[首次点亮与恢复](docs/teaching/课程/02-首次点亮.md)检查板型、屏幕、镜像或 USB 模式。

## 可用应用与固件

| 应用方向 | 4.3 英寸示例 |
| --- | --- |
| 离线桌面 | 画板 |
| 本地媒体 | TF 卡 MP4 播放 |
| 无线显示 | Miracast 系统投屏，使用兼容手机的系统投屏功能 |
| USB 显示 | USB 副屏，使用配套电脑发送端 |
| 联网设备 | 拓竹打印机监控、米家设备面板、网络收音机 |

- [4.3 英寸 ST7102 镜像](firmware/images/4.3-inch-st7102)对应本文的硬件基线。镜像索引也记录了历史版本，实际可下载的文件以各板型目录为准。
- [10.1 英寸 JD9366 镜像](firmware/images/10.1-inch-jd9366)供对应屏幕使用，应用和升级方式见[镜像索引](firmware/images/index.csv)。
- [拓竹屏源码](firmware/bambu-panel/README.md)提供 LVGL 页面、设备发现、MQTT 状态、相机、存储、云监控和板级配置参考。编译需要匹配的 F101S3 SDK、共享组件与资源。其他应用当前通过 IMG 提供。

## PCB 和制造资料

| 资料 | 入口 |
| --- | --- |
| 4.3 英寸 V2 板型说明 | [硬件目录](hardware/4.3-inch-v2/README.md) |
| 编辑 PCB | [Altium PCB 和元件库](hardware/4.3-inch-v2/altium) |
| 查看接线和接口 | [原理图 PDF](hardware/4.3-inch-v2/schematic.pdf) |
| 打板 | [Gerber 和钻孔文件](hardware/4.3-inch-v2/manufacturing/F101S3_KSDIY_V2_Gerber_Drill_20261117.zip) |
| 备料与贴装 | [采购 BOM](hardware/4.3-inch-v2/manufacturing/purchase/F101S3_KSDIY_V2_采购BOM.xlsx) · [贴装 BOM 与坐标](hardware/4.3-inch-v2/manufacturing/assembly) |
| 外壳与结构 | [整板 STEP、外壳和按键 STL](hardware/4.3-inch-v2/mechanical) |

## 教学资料与 AI 协作

- **零基础入门。** 打开[教学包](docs/teaching/README.md)中的「开始学习.html」或 PDF 手册，按课序完成烧录、读启动日志和修改第一个界面。
- **动手写应用。** 从[编译第一个应用](docs/teaching/课程/03-编译第一个应用.md)了解原工程的构建流程，再阅读[拓竹屏源码说明](firmware/bambu-panel/README.md)，熟悉应用、网络和板级适配的分工。
- **让 AI 帮助开发。** 给 AI 提供[项目上下文](docs/teaching/AI协作/F101项目上下文.md)、实际板型、固件版本和复现日志，再按[任务单](docs/teaching/AI协作/任务单.md)说明想改什么、怎样算通过。先修改一个可单独验证的功能，再编译和上板测试。
