# F101S3 拓竹屏源码

适用于 4.3 英寸 V2 板型。本目录提供应用模块和分区参考，需配合 KSDIY F101S3 SDK 使用。版本号见 [App.h](src/bambu_panel/App.h)。

| 构建方式 | 应用版本 | 分区参考 |
| --- | --- | --- |
| 屏上切换应用（AB1） | 0.4.21 | [bootA 和 bootB 各 7 MiB](config/sys_partition_bambu_ab1_nor.fex) |
| 普通版 | 0.4.18 | [单应用 NOR](config/sys_partition_bambu_nor.fex) |

## 模块入口

- [设备与协议](src/bambu_panel/bambu/src)包含机型识别、局域网发现、MQTT 状态、换料、相机、文件和 Bambuddy 接入。
- [页面](src/bambu_panel/Pages)包含多台总览、远程监控、Wi-Fi 扫描和更新设置。
- [平台适配](src/bambu_panel/port)包含 RTSP、H.264、JPEG 和 OTA 校验。ota_pub.inc 是验签公钥。

## 集成说明

1. 将 [应用目录](src/bambu_panel) 对应到 SDK 的 `lichee/rtos/projects/f101s3/ksdiy_f101s3/src/bambu_panel`。合并时保留下列 SDK 资源。
2. 参考 [defconfig](config/defconfig) 启用 `CONFIG_APP_BAMBU_PANEL=y`，按实际板型核对 [sys_config.fex](config/sys_config.fex)。使用 SDK 的板级驱动、HAL、LVGL、音频、网络和应用切换共享层。
3. AB1 构建由 SDK 设置 `F101_AB1=1` 并定义 `KSDIY_APP_SWITCH`。需配套使用 AB1 的引导和分区打包流程。首次从其他布局切到 AB1 前请备份数据并全盘擦除。

机型图片 `Pages/Home/bambu_photo_{png,x2d,n_series}.h`、位图字体 `Pages/Settings/bambu_settings_font_20.c` 和共享字体、提示音需从配套 SDK 获取。此源码快照不含这些资源，不能单独编译。历史 IMG 保留各自的版本。

## R9 设备与相机预览实验固件

[下载 R9 镜像并查看适用条件和构建步骤](r9/README.md)。基于 0.4.21，修复设备图和任务封面，预留直连相机内存，按原比例显示预览和全屏画面。仅供已有 AB1 布局的 4.3 英寸 V2 使用。

## R8 云控相机实验固件

[下载 R8 镜像并查看适用条件和补丁顺序](r8/README.md)。仅适用于已有 0.4.21 AB1 布局的 4.3 英寸 V2。云控预览可使用已配置的 Bambuddy 视频源，保留局域网直连。

## R5 相机实验固件

[4.3 英寸 V2 AB1 的 R5 镜像、SDK 补丁与实测范围](r5/README.md)单独维护。补丁基于 2026-12-10 的 SDK，不能直接应用到上面的 0.4.21 源码快照。
