# 拓竹屏 R5 相机实验固件

[下载 R5 IMG](../../images/4.3-inch-st7102/rtos_f101s3_bambu_panel_r5_ab1_usbfs.img) · [镜像大小和 SHA-256](../../images/index.csv)

仅适用于 **F101S3 4.3 英寸 V2、ST7102、16 MB NOR、已有 0.4.21 AB1 分区布局**。刷写前备份配置并核对镜像哈希。使用匹配的 USB 工具非格式化升级。不要用于普通单分区版、空板初始化或 OTA，镜像没有官方 OTA 签名。

## 解决的问题

切换打印机后打开相机，1920×1080 JPEG 可能报「相机内存不足」。MB32 对齐后的图像占 3,133,440 字节，解码还需要 1,024 字节。旧版实验固件的预留空间缺少这部分，触发了另一次大块申请。R5 用同一公式计算开机预留和逐帧需求，预留 3,134,464 字节。

- 更换 Bambuddy 打印机时清理旧快照和刷新时间，保留订阅周期及帧序号。快速切到 RTSP 时先解绑显示对象并释放 JPEG 解码器，转到远程预览时取消尚未完成的本地启动请求。
- X2D 和 H3C 的局域网预览使用 322 端口的 RTSPS。补充两张公开的中间 CA，保留证书链和序列号校验。P1/A1 沿用 JPEG。
- JPEG 和 H.264 互斥使用同一块 DMA 内存。CedarX 的两个逻辑帧槽共用一个物理表面，仅适用于同步读取并归还独立 IDR 帧。不能在这个模式下启用 P 帧。H.264 输出 320×180，只提供关键帧预览。

## 从 SDK 构建

本目录独立于仓库的应用快照。使用 2026-12-10 的 KSDIY F101S3 WSL SDK v1.2 原始压缩包和官方 0.4.21 AB1 USBFS 镜像。脚本校验官方包的 SHA-256，在临时 Docker 卷内应用补丁并编译，复用官方分区布局和 USB 引导。需要 Docker（linux/amd64）、Bash、Python 3。主机测试还需要 tar、patch 和支持 AddressSanitizer、UndefinedBehaviorSanitizer 的 C 编译器。

在本目录执行，替换两个输入文件路径。输出目录必须尚不存在。

```sh
SDK=/path/to/KSDIY-F101S3-WSL-SDK-v1.2.tar.gz
OFFICIAL=/path/to/rtos_f101s3_43_bambu_panel_0421_AB1_USBFS_77b0216919.img
docker build --platform linux/amd64 -t ksdiy-f101s3-build:24.04 .
./tests/run.sh "$SDK"
./build.sh "$SDK" "$OFFICIAL" /tmp/f101-r5
```

使用输出目录的 `rtsp-r5.img` 和 `manifest.json`。其中的 `sdk/` 是中间产物。打包脚本检查引导、分区表、下载清单、系统大小和 R5 固件标记。

## 验证范围

主机模拟覆盖 100 次远程选机、100 轮解码交接、400 帧 JPEG、输入内存申请失败后的恢复、两种尺寸的分块采样和 RTSP 协议处理。测试会主动触发一次输入分配失败。

实机通过 USB 非格式化升级后，回读的 bootA 和 res 与镜像一致，用户分区与升级前逐字节一致。通过 Bambuddy 从一台打印机切换到另一台，观察到 480×270 和 420×270 两种预览输出。退出后解码工作区归零，重开后继续出帧。共记录 26 次解码成功，错误计数为零。第二台曾约 40 秒没有新帧，原因待查。尚未验证切回第一台、长时间运行或两台打印机的局域网 RTSPS 硬件出图。
