# R7 相机预览

在已经应用 R5 和 R6 的独立 SDK 副本上操作。将 src 设为 SDK 的 lichee/rtos/projects/f101s3/ksdiy_f101s3/src 绝对路径，在本目录运行以下命令。

```sh
patch -d "$src" -p1 --fuzz=0 < r7.patch
./tests/run.sh "$src/bambu_panel"
```

沿用 R5 的 AB1 编译、官方 USB 引导打包和分区校验步骤。重新解压 SDK 后需要重新应用各版补丁。

相机页向 Bambuddy 请求 10 FPS。网络任务与预览交换可复用的 JPEG 缓冲区，只保留最新待显示帧。1080p 使用 MB32 四倍降采样快速路径。手指按下或滚动期间跳过预览更新，放开后取最新帧。实际速度取决于视频源、网络与 UI 负载。

## 实机检查

- 在相机页间隔采样 `bambu_ctl status`，用同一段播放中 rx、ready、drawn 的差值除以经过秒数，分别观察接收、解码和 LVGL 绘制速度。drawn 按图像绘制结束事件对新帧去重，不代表 LCD 扫描次数。
- decode_ms 为最近一次解码路径耗时。presses 记录预览定时器观察到的按下次数，短触可能漏计。poll_max_ms 为本次进入相机页后定时器最大间隔，含加载阶段，不能当作触摸延迟。
- 用 `bambu_ctl camera_model X2D` 或 `bambu_ctl camera_model H3C` 切换已配置打印机。此命令会改变所选设备，测试结束后恢复原选择。退出相机页后检查 running、workspace、hardware 归零和可用堆回升。

## 内存压力

接收缓冲区按当前帧大小加 8 KiB 后向上取整到 32 KiB，上限仍为 384 KiB。预留失败时按实际大小重试。仍然失败时复用请求缓冲区读完该帧，保持流边界和原有超时限制。连续三帧无法分配时交给重连逻辑处理。日志中的 `[mjpeg] skipped` 表示内存压力下主动丢帧，`stopped` 且 `cancelled=0` 表示非主动退出，两项都应单独检查。

主机测试使用 ASan 和 UBSan，覆盖缓冲区交接、过期帧、降采样像素对比、模拟指针与滚动、分配失败后的按需重试和跳帧。触摸延迟仍需在实机测量。

解码输入优先放在已预留的 DMA 工作区末端。根据实际图像的 MB32 亮度、色度与保护区大小计算边界，再向上对齐到 4 KiB。只有完整的输入和填充都放得下时才借用该区域。指针只在本次解码持锁时有效，不能单独释放。全宽 1920 或剩余空间不足时使用独立的对齐缓冲区。诊断中的 workspace 统计当前 YUV、独立输入与输出用量，退出归零后启动时预留的共享区仍存在。

## 云控首页的局域网摄像头

在上面的 R7 补丁之后应用 `cloud.patch`。这里的 sdk 是含有 lichee 的 SDK 根目录，补丁还涉及 CedarX，不能只替换应用源码。在本目录执行

```sh
patch -d "$sdk" -p1 --fuzz=0 < cloud.patch
bash tests/cloud.sh "$sdk"
```

按 R5 的 AB1 流程重新编译和打包，确认镜像含有 `[R7] RTSP reserved DMA=` 和 `[R7] IDR mv=`。实机成功时还要看到 `tiled`、两个槽位和 `displayed`，并确认 status 中的 drawn 持续增加。

- 本机的 F101 DMA 地址采用恒等映射。仅对持有预留区的 H.264 缩略图解码器保留专用内存接口。普通解码和安全解码保持 SDK 原逻辑。
- 仅处理独立 IDR。先把压缩帧提交到 CedarX 的码流缓冲，再借用同一块 512 KiB 工作区作为两个逻辑槽的运动矢量空间，最后用它转换 RGB565。只适用于本 SDK 实测的 1680×1080 和 1920×1080、单参考帧的对应分配大小。不得在此路径启用依赖前帧的解码或异步保留图像。
- UI 在锁内复制画面，180 ms 内未领取即撤回。操作期间可能跳帧。直连预览时 Bambuddy 工作线程关闭闲置 HTTPS 连接、暂停后台轮询，退出后继续。显式命令仍由原队列处理。云控和 Bambuddy 的打印机选择相互独立。
- `bambu_ctl home_camera` 调用首页媒体入口。`bambu_ctl cloud_index N` 通过云控设备列表的索引和版本号提交切换，测试前记录原选择，确认 cloud_status 已生效再打开页面，结束恢复。`bambu_ctl remote_camera` 走非云控入口，需确认 rx 递增后才能算作 Bambuddy 覆盖。长测可定期调用 `bambu_ctl camera_activity` 复位待机倒计时，不改变用户设置，也不模拟触摸。
- `bambu_ctl status` 中 h264 统计取到的解码图像，published 统计交给预览的帧，drawn 统计 LVGL 实际绘制的新帧。failures 是解码回调失败次数。检查空闲堆、最低堆和最大连续空闲块，不能仅靠解码成功判断内存稳定。局域网 FPS 受打印机关键帧间隔限制。
