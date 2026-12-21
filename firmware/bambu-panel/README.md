# F101S3 拓竹屏源码

适用于 4.3 英寸 V2 板型。本目录提供应用模块和分区参考，需配合 KSDIY F101S3 SDK 使用。版本号见 [App.h](src/bambu_panel/App.h)。

| 构建方式 | 应用版本 | 分区参考 |
| --- | --- | --- |
| 屏上切换应用（AB1） | 0.4.28 | [bootA 和 bootB 各 7 MiB](config/sys_partition_bambu_ab1_nor.fex) |
| 普通版 | 0.4.18 | [单应用 NOR](config/sys_partition_bambu_nor.fex) |

## H3C / P3C 中国区账号切镜与预览内存

在中国区账号下选中 H3C 或 P3C 后，打开相机页。单摄设备隐藏切镜按钮，只有打印机上报主摄 4 和鸟瞰摄像头 5 且当前镜头有效时，才能通过账号切镜。切镜通过账号 MQTT 发送，画面仍依赖局域网 RTSPS 或已配置的 Bambuddy。仅登录账号且离开局域网时，切镜成功也可能没有画面。

屏幕校验选机、机型、订阅和双摄状态，只允许在镜头 4 和 5 之间切换。收到目标镜头状态后才结束等待，8 秒内未收到确认会提示用户。普通云端消息发布仍被禁用。X2D、H3C 和 P3C 预览期间会暂停新封面下载，等待在途下载释放内存后再启动视频，避免 Cedar 初始化时与封面争用内存。

P3C 支持识别 `P3C`、`N11` 和以 `331` 开头的 15 位或 18 位编号。P3C 目前只有离线回归，未验证实机上报的镜头编号、画面尺寸和切换耗时。解码器按实际码流参数重建，常规画面上限为 1920×1088，另支持 1632×1224 的鸟瞰画面。未放开更高分辨率的内存限制。

### MD20 直连高清预览

相机页和全屏使用同一套高清预览，右下角可切镜头。H3C 主摄从 1680×1080 缩放到 746×480，鸟瞰从 1632×1224 缩放到 640×480。窗口模式再按可用区域等比缩放。上述两种输入在双摄机型上且只有一张参考帧时启用连续解码。其他码流继续按尺寸和参考帧数决定解码方式。

相机线程按视频积压调整 RGB565 转换间隔，最短 64 毫秒。每张图在继续解码前归还，包括未显示的帧。切镜头时先解除旧尺寸的图像绑定。两个解码槽均无空位且没有可取的图时，保留 RTSP 会话，关闭解码器，等下一个完整关键帧重建。新解码器尚未出图就再次耗尽缓冲时以 E9 退出。

**SDK 集成**。仅用于 4.3 英寸 V2 拓竹屏专用的 SDK v1.2 副本。先应用下文的 [Cedar 基础补丁](config/h3c_cedar.patch)，再应用 [MD20 补丁](config/md20_hd.patch)。将 `PANEL` 设为本目录的绝对路径，在含 `lichee` 的 SDK 根目录执行以下命令。若已应用 Cedar 基础补丁，跳过第一行。

```sh
git apply --check "$PANEL/config/h3c_cedar.patch" && git apply "$PANEL/config/h3c_cedar.patch"
sed -i 's/\r$//' lichee/rtos/projects/f101s3/ksdiy_f101s3/freertos.lds.S
git apply --check "$PANEL/config/md20_hd.patch" && git apply "$PANEL/config/md20_hd.patch"
```

同步本目录的应用源码并重新构建 libcedarc、LVGL 和固件。链接脚本调整了开机动画、机型图和字体布局，精简了部分 SDK 测试命令。实测版使用未压缩、按 4 KiB 对齐的 1,717,684 字节字体，字体前的资源区至少需要 360,448 字节。启动时校验活动 NOR 分区的资源副本后才将该区域借给相机使用。不能只替换应用文件或沿用旧链接脚本。

**实测范围**。在 H3C 和 4.3 英寸 V2 测试屏上完成主摄、鸟瞰、切回主摄、退出和重开。另一次固定鸟瞰测试因视频源自行切回主摄而中断。随后全屏连续播放 600 秒，期间短暂切到鸟瞰又恢复主摄，共刷新 3,935 次，最长间隔 1.218 秒。退出时本次开机累计取图和成功归还各 26,194 次。没有复现整机卡死，间歇性卡死的根因仍未确认。未实测 P3C。板上 MD20 测试镜像带本地诊断命令，缺少官方八应用入口，本提交不含测试镜像。

在本目录用 Linux 主机执行回归测试，`F101_SDK` 指向包含 `lichee` 的 SDK v1.2 根目录。

```sh
export F101_SDK=/path/to/sdk
python3 tools/test_rtp_sync.py
python3 tools/test_bambu_cover.py
python3 tools/test_bambu_cloud_lens.py
python3 tools/test_bambu_mqtt.py
python3 tools/test_bambu_p2s.py
python3 tools/test_bambu_keyframe.py
python3 tools/test_bambu_r9.py
```

[TUTK 离线实验](tools/tutk/README.md)只验证本地传输和关键帧重组，未接入固件。

## AB1 0.4.28 · X2D 预览和 MQTT 重连（测试版）

X2D 和 H3C 的关键帧解码共用预留内存分配逻辑，检查画面缓冲边界，并在关闭解码器后释放。初始化失败时，E4A、E4B、E4C 分别表示内存接口、创建和初始化阶段。原版预览上限为 256×144。当前分支的输出尺寸见上文 MD20 说明。

MQTT 在持续发送但长时间未收到数据时也会探测连接。断线后保留收包超时、对端关闭、报文过大等具体原因。

沿用下节的 Cedar 补丁和构建步骤。可在本目录运行以下主机测试，第二条命令需指定包含 lichee 的 SDK 根目录。

```sh
python3 tools/test_bambu_r9.py
F101_SDK=/path/to/sdk python3 tools/test_bambu_mqtt.py
```

[下载 0.4.28 测试版](https://ksdiy.top/f101/releases/)。主机回归、镜像和 OTA 校验已通过，尚未上板或连接实体打印机验证。更换分区布局前请备份并全盘擦除，屏上升级会覆盖备用槽。

## AB1 0.4.27 · H3C 局域网预览（测试版）

主副摄切换时沿用 RTSP 会话，在新镜头的首个有效 IDR 到达后按 SPS 重建解码器。流停顿时先在原会话尝试一次 PLAY，失败后走重连。副摄使用 1632×1224 画面，解码缓冲按 1248 行预留，并在末尾检查 64 字节保护区。

构建时请使用拓竹屏专用的 F101S3 SDK v1.2 副本。先将 `PATCH` 设为本目录下 [h3c_cedar.patch](config/h3c_cedar.patch) 的绝对路径，在包含 `lichee/` 的 SDK 根目录执行以下命令。

```sh
git apply --check "$PATCH" && git apply "$PATCH"
```

补丁包含本版所需的 Cedar 缓冲区修改，请从未改动的 libcedarc 开始，避免与历史 R5、R7 补丁叠加。配套使用本目录的应用源码并重新编译 libcedarc。下方已发布镜像不含此改动。

在本目录运行 `python3 tools/test_bambu_r9.py` 检查镜头切换、读取超时和缓冲区边界。真机复测时请分别连续播放主副摄至少 10 分钟，检查画面持续更新、右侧界面和触摸响应，再来回切换镜头。

## AB1 0.4.26

整合 [R9 PR #3](https://github.com/Kevincoooool/KSDIY-F101/pull/3) 的预览和封面改进，保留八应用切换、OTA、多镜头与多喷嘴。原始 R9 镜像供复现实验，当前版本请使用下方正式固件库。

- X2D、H3C 直连预览首次出画后，如果 3 秒仍未发布新画面，即使控制包持续到达也会触发重连。复用现有内存池，优先为大尺寸视频保留连续的 512 KiB 运动向量缓冲空间。
- 华邦 Flash 适配见 [SPI NOR 补丁](config/winbond_spi_nor.patch)。在 SDK 的 `lichee/rtos-hal` 下运行 `git apply --check <补丁绝对路径>`，检查通过后去掉 `--check` 应用并重编。基线为 `0d533666b60d`。保留 EF4018，新增 EF6018 和 EF7018，连续两次读到相同 ID 后才匹配型号。EF6018 实板已验证方向设置保存及重启读回，EF7018 仅模拟验证。刷机前备份数据，首次挂载失败时系统可能自动格式化数据区。
- 优化全屏比例、机型图、云端封面和压缩 3MF 盘图。同步配套 SDK 时，在项目目录核对并应用 [共享 HTTPS 接口补丁](config/mi_http_cover.patch)，需要 SDK 的 miniz 和 miniz_tinfl。
- 本次集成版通过主机回归及镜像检查，未上板。PR 作者的实测对应历史实验版。322 连接重置（104）和 X2D 解码失败仍需实体打印机验证。
- 已有 AB1 的屏上更新会写入备用槽。若备用槽预装了米家屏，更新会替换该槽，后续可从切换应用菜单重新下载米家屏。

### 0.4.25 已有功能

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
python3 tools/test_bambu_r9.py
```

测试覆盖耗材状态解析、相机控制、断流计时、内存边界和帧交接。验证真实视频还需连接打印机及 F101。

## R9 设备与相机预览实验固件

[原始 R9 实验记录](r9/README.md)基于 0.4.21，限 4.3 英寸 V2 ST7102 既有 AB1 布局。复现实验时使用原始 PR 提交 `47b2e1f` 的源码和步骤。该实验镜像隐藏应用切换入口，不能用于当前版本的 OTA。

## R8 云控相机实验固件

[下载 R8 镜像并查看适用条件和补丁顺序](r8/README.md)。仅适用于已有 0.4.21 AB1 布局的 4.3 英寸 V2。云控预览可使用已配置的 Bambuddy 视频源，保留局域网直连。

## R5 相机实验固件

[4.3 英寸 V2 AB1 的 R5 镜像、SDK 补丁与实测范围](r5/README.md)单独维护。补丁基于 2026-12-10 的 SDK，不能直接应用到当前的 0.4.26 源码快照。
