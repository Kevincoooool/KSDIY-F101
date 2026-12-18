# KSDIY F101S3 Open-Source Touchscreen Development Board

[简体中文](README.md) · **English**

KSDIY F101S3 is a touchscreen development board for embedded interfaces and wireless applications. The 4.3-inch V2 board is the hardware and tutorial reference for this repository and uses a 4.3-inch OSPTEK in-cell MIPI touchscreen. Start with an offline app such as the drawing board, then explore LVGL interfaces, Wi‑Fi networking, hardware H.264 decoding, and live video preview.

**[Buy the F101S3 board on Taobao](https://item.taobao.com/item.htm?abbucket=0&id=850935502337)** · [Watch the project introduction on Bilibili](https://www.bilibili.com/video/BV1AxyfziEbE)

![KSDIY F101S3 development board and example applications](hardware/4.3-inch-v2/preview.png)

## Hardware overview

| Component | 4.3-inch V2 reference board |
| --- | --- |
| Processor | Allwinner F101S3 with 16 MB of integrated PSRAM and hardware H.264 decoding |
| Storage | 16 MB SPI NOR flash. Compatible applications can use a microSD (TF) card. |
| Display | OSPTEK 4.3-inch in-cell panel, two-lane MIPI DSI, ST7102 display controller |
| Touch | ST7123 capacitive touch controller. Applications that support rotation also rotate touch coordinates. |
| Resolution | 480 × 800 native panel resolution. Landscape applications use a logical resolution of 800 × 480. |
| Wireless | Optional AIC8800D40L. Wi‑Fi and Bluetooth features vary by application. |
| Power management | AXP2101. In supported firmware, a short press of the power button turns the display off or back on. |
| Debugging | UART4, PD6 (TX) and PD7 (RX), 115200 baud, 8N1. Firmware images with ADB also support USB debugging. |

## Display selection and purchase

The 4.3-inch V2 uses an **OSPTEK (鱼鹰光电) 4.3-inch in-cell touchscreen**. The manufacturer's reference model is **YDP430BT009-V1**. When ordering, confirm **480 × 800 resolution, ST7102 MIPI DSI, and ST7123 touch**. Use the board schematic to check the FPC pinout and which side the contacts face.

[Buy on Taobao](https://item.taobao.com/item.htm?abbucket=14&id=1017729638023) · [OSPTEK product page](https://yuyinglcd.com/ch/products/1/4/549)

<img src="hardware/4.3-inch-v2/images/osptek-43-incell.png" width="380" alt="Front of the OSPTEK 4.3-inch in-cell touchscreen with its FPC cable">

Product photo from the [OSPTEK product page](https://yuyinglcd.com/ch/products/1/4/549).

## First boot and flashing

1. **Check your hardware.** Confirm that the board uses an F101S3 and that the 4.3-inch display uses the ST7102. The 10.1-inch JD9366 display has its own firmware directory.
2. **Choose an image.** Start with the [4.3-inch drawing board IMG](firmware/images/4.3-inch-st7102/rtos_f101s3_paint_board_audio_feedback_r5.img) to check the display and touch. For other apps, choose a file from the directory for your display and verify its SHA-256 against the [image index](firmware/images/index.csv).
3. **Enter FEL mode and flash.** Connect the board to your computer with a USB data cable and follow the board instructions to enter FEL mode. Select the matching IMG in OpenixSuit, wait for flashing to finish, then power-cycle the board normally. If the board already has Wi‑Fi or account settings, follow the image's upgrade instructions and check which data partitions it writes.
4. **Check startup and touch.** Verify that the display turns on and touch works in all four corners. If the screen stays blank or the USB device does not appear, use the serial console to see whether the RTOS boots. Then follow the [first boot and recovery guide (Chinese)](docs/teaching/课程/02-首次点亮.md) to check the board, panel, image, and USB mode.

## Applications and firmware

| Category | 4.3-inch examples |
| --- | --- |
| Offline apps | Drawing board |
| Local media | MP4 playback from a microSD card |
| Wireless display | Miracast using the built-in casting feature on compatible phones |
| USB display | USB secondary display with a companion desktop sender |
| Connected devices | Bambu Lab printer monitor, Xiaomi Home device panel, and internet radio |

- The [4.3-inch ST7102 images](firmware/images/4.3-inch-st7102) target the hardware described here. The index also records historical builds. Check each board directory for the files currently available.
- The [10.1-inch JD9366 images](firmware/images/10.1-inch-jd9366) target that display. See the [image index](firmware/images/index.csv) for applications and upgrade modes.
- The [Bambu Lab printer panel source guide (Chinese)](firmware/bambu-panel/README.md) covers the LVGL pages, device discovery, MQTT status, camera, storage, cloud monitoring, and board configuration. Building requires a matching F101S3 SDK, shared components, and assets. Other applications are distributed as IMG files.

## PCB and manufacturing files

| What you need | File or directory |
| --- | --- |
| 4.3-inch V2 board details | [Hardware guide (Chinese)](hardware/4.3-inch-v2/README.md) |
| Edit the PCB | [Altium PCB and component libraries](hardware/4.3-inch-v2/altium) |
| Check wiring and interfaces | [Schematic PDF](hardware/4.3-inch-v2/schematic.pdf) |
| Fabricate the board | [Gerber and drill files](hardware/4.3-inch-v2/manufacturing/F101S3_KSDIY_V2_Gerber_Drill_20261117.zip) |
| Source parts and assemble the board | [Purchasing BOM](hardware/4.3-inch-v2/manufacturing/purchase/F101S3_KSDIY_V2_采购BOM.xlsx) · [Assembly BOM and placement files](hardware/4.3-inch-v2/manufacturing/assembly) |
| Enclosure and mechanical design | [Board STEP model, enclosure STL, and button STL](hardware/4.3-inch-v2/mechanical) |

## Tutorials and AI-assisted development

- **Start from scratch.** Open the offline HTML guide or PDF manual in the [tutorial pack (Chinese)](docs/teaching/README.md). The lessons cover flashing, reading boot logs, and editing your first interface.
- **Build an application.** Follow [Build your first application (Chinese)](docs/teaching/课程/03-编译第一个应用.md) for the SDK build workflow, then use the [Bambu Lab printer panel source guide (Chinese)](firmware/bambu-panel/README.md) to see how the application, network code, and board support fit together.
- **Work with an AI assistant.** Share the [project context (Chinese)](docs/teaching/AI协作/F101项目上下文.md), your board and firmware versions, and the logs from a reproducible test. Use the [task template (Chinese)](docs/teaching/AI协作/任务单.md) to describe the change and define how to verify it. Start with one change you can build and test on the board.
