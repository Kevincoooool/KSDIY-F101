# F101S3 拓竹屏源码

适用于 4.3 英寸 V2 板型。本目录提供应用模块和分区参考，需配合 KSDIY F101S3 SDK 使用。版本号见 [App.h](src/bambu_panel/App.h)。

| 构建方式 | 应用版本 | 分区参考 |
| --- | --- | --- |
| 屏上切换应用（AB1） | 0.4.25 | [bootA 和 bootB 各 7 MiB](config/sys_partition_bambu_ab1_nor.fex) |
| 普通版 | 0.4.18 | [单应用 NOR](config/sys_partition_bambu_nor.fex) |

## AB1 0.4.25

[正式固件与校验值](https://ksdiy.top/f101/releases/#bambu_panel) · [使用指南](https://ksdiy.top/f101/apps/bambu/)

本次同步包含 [PR #1](https://github.com/Kevincoooool/KSDIY-F101/pull/1) 和 [PR #2](https://github.com/Kevincoooool/KSDIY-F101/pull/2) 的相机改动及后续适配。使用当前源码时无需再叠加历史实验补丁。

- 相机未就绪时等待恢复。切换镜头需要打印机上报多个镜头，并允许局域网 MQTT 控制。Bambuddy 画面由服务器选定。
- 耗材页显示喷嘴、喷嘴架位置和耗材颜色。支持从 F101 Studio 1.5.16 及以上版本加密导入 Bambuddy 配置。
- F101 实机通过了 0.4.24 到 0.4.25 的联网升级测试。镜头切换和喷嘴显示使用模拟 P3C 验证。仍有 322 端口连接失败（104）和 X2D 视频解码失败的反馈，实体打印机兼容性待复核。

## 模块入口

- [设备与协议](src/bambu_panel/bambu/src)包含机型识别、局域网发现、MQTT 状态、换料、相机、文件和 Bambuddy 接入。
- [页面](src/bambu_panel/Pages)包含多台总览、远程监控、Wi-Fi 扫描和更新设置。
- [平台适配](src/bambu_panel/port)包含 RTSP、H.264、JPEG 和 OTA 校验。ota_pub.inc 是验签公钥。

## 集成说明

1. 将 [应用目录](src/bambu_panel) 对应到 SDK 的 `lichee/rtos/projects/f101s3/ksdiy_f101s3/src/bambu_panel`。合并时保留下列 SDK 资源。
2. 参考 [defconfig](config/defconfig) 启用 `CONFIG_APP_BAMBU_PANEL=y`，按实际板型核对 [sys_config.fex](config/sys_config.fex)。使用 SDK 的板级驱动、HAL、LVGL、音频、网络和应用切换共享层。
3. AB1 构建由 SDK 设置 `F101_AB1=1` 并定义 `KSDIY_APP_SWITCH`。需配套使用 AB1 的引导和分区打包流程。首次从其他布局切到 AB1 前请备份数据并全盘擦除。

机型图片 `Pages/Home/bambu_photo_{png,x2d,n_series}.h`、位图字体 `Pages/Settings/bambu_settings_font_20.c` 和共享字体、提示音需从配套 SDK 获取。此源码快照不含这些资源，不能单独编译。历史 IMG 保留各自的版本。

## 主机回归测试

在本目录下用 Linux 或 WSL 运行，需要 Python 3、GCC 和 AddressSanitizer、UndefinedBehaviorSanitizer 运行库。

```sh
python3 tools/test_bambu_filament.py
python3 tools/test_bambu_p2s.py
```

两项测试分别覆盖耗材状态解析和相机控制命令。验证真实视频还需连接打印机及 F101。

## R8 云控相机实验固件

[下载 R8 镜像并查看适用条件和补丁顺序](r8/README.md)。仅适用于已有 0.4.21 AB1 布局的 4.3 英寸 V2。云控预览可使用已配置的 Bambuddy 视频源，保留局域网直连。

## R5 相机实验固件

[4.3 英寸 V2 AB1 的 R5 镜像、SDK 补丁与实测范围](r5/README.md)单独维护。补丁基于 2026-12-10 的 SDK，不能直接应用到当前的 0.4.25 源码快照。
