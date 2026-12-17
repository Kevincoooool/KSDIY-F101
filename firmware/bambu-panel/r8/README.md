# R8 云控相机

[下载 R8 IMG](../../images/4.3-inch-st7102/rtos_f101s3_bambu_panel_r8_ab1_usbfs.img) · [镜像索引](../../images/index.csv)

仅适用于 **F101S3 4.3 英寸 V2、ST7102、16 MB NOR、已有 0.4.21 AB1 分区布局**。请先备份配置并核对 SHA-256，使用匹配的 USB 工具非格式化升级。不能用于单分区版、空板初始化或 OTA。

`d66cba5306b434fa32aad5c4bf7cfa9d75991ec367f7ef2ec1dd874bc5c6dab5`

## 构建

在独立 SDK 中按顺序应用 R5、R6、R7 和 R7 的 cloud.patch。把 sdk 设为 SDK 的 sdk 目录，在本目录执行以下命令。

```sh
src="$sdk/lichee/rtos/projects/f101s3/ksdiy_f101s3/src"
patch -d "$src" -p1 --fuzz=0 < r8.patch
bash tests/run.sh "$src"
bash ../r7/tests/run.sh "$src/bambu_panel"
```

请在 [R5 构建脚本](../r5/build.sh)完成 R5 文件复制后、写入 layout.fex 前应用 R6 至 R8 的改动，构建容器需挂载对应目录。直接执行原脚本只会生成 R5。沿用 R5 的编译和打包方法，核对 AB1、官方引导、系统分区上限和下载清单。刷入前备份分区及配置，刷后回读核对。不要提交包含登录信息的备份。

## 预览选择

- 云控首页只在当前选中设备的序列号能唯一匹配在线 Bambuddy 的打印机时订阅对应视频。预览使用独立的目标 ID，保留原打印控制目标。切换时取消旧订阅，清理旧图像并重新计时。
- MJPEG 请求 10 FPS。预览期间暂停 Bambuddy 后台轮询并释放空闲连接，云控继续更新状态。触摸时沿用 R7 的让帧策略。
- 视频连接首次读取预算为 4.5 秒，后续为 2.2 秒。成功出过帧的断流不计入连续启动失败。若有局域网直连条件，首次等不到有效图像超过 10 秒或出图后超过 6.5 秒未更新，本次页面转为直连。重进页面重新匹配。这个超时用于触发切换，直连建立还要额外时间。直连只解独立关键帧，速度受打印机限制。

## 真机验证

记录 cloud_status 的原选择。通过 cloud_index 切换，等 live=1 且 busy=0 后调用 home_camera。确认 matched=1、rx 和 drawn 都增长，再核对实际源分辨率。关闭页面后等待 running、hardware、dma 归零。检查空闲堆、历史最低堆、最大连续块以及解码错误。测试后恢复原选择并核对配置。长测中的 camera_activity 仅防止自动待机，不能用于评价手指触摸延迟。
