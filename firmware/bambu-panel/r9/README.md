# 0.4.21 AB1 设备预览修复

[下载 R9 IMG](../../images/4.3-inch-st7102/rtos_f101s3_bambu_panel_r9_ab1_usbfs.img) · [镜像索引](../../images/index.csv)

请先备份配置并核对 SHA-256，再使用配套 USB 工具非格式化升级。不能用于单分区版、空板初始化或 OTA。

`aee9ebd06dc9efbe91360d9995373e9e3d7f8aacda4787dd96af1eb5753395cd`

基于上游 02c4c04 的拓竹应用。仅用于已有 0.4.21 AB1 分区的 F101S3 4.3 英寸 V2 ST7102。SDK v1.2 缺少应用切换页面，适配构建隐藏切换入口，沿用 R8 相机模块。

局域网 H.264 解码器独占 512 KiB 的静态页对齐缓冲区，避免打开相机时堆碎片导致分配失败。内存字体保留界面用字、GB2312 一级汉字和符号，外部文件名中的生僻字可能缺字。相机不借用字体区域。

局域网直连首帧发布后，读取超时按最近一次发布的关键帧计算。只有控制包而没有新画面时，3 秒后触发重连。已出画的会话断流后重置退避时间，首次连接失败仍按原节奏退避。网络或相机源中断时，恢复期间可能短暂停顿。

Bambuddy 预览最多输出 320×180，接收端与界面交换两张压缩帧。若界面 250 毫秒未取帧，接收端回收待显示的帧，保留正在显示的帧。开机时若已配置的 Bambuddy 还在连接或暂时不可达，相机页最多等待 25 秒再尝试局域网直连。若直连失败且服务器尚未恢复，释放直连任务，让后台重新连接服务器。

## 构建

使用已完成 [R8 适配](../r8/README.md) 的独立 SDK，在本目录执行以下步骤。sdk 指向 SDK 的 sdk 目录，stage 指向尚不存在的临时目录。构建输出需使用干净的对象目录。

```sh
project="$sdk/lichee/rtos/projects/f101s3/ksdiy_f101s3"
python3 prepare.py "$project/src" "$stage"
bash tests/run.sh "$stage"
bash ../r8/tests/run.sh "$stage"
home_dir="$stage/bambu_panel/Pages/Home"
python3 photos.py /Applications/BambuStudio.app/Contents/Resources/profiles/BBL "$home_dir/bambu_photo_n_series.h"
echo '#include "bambu_photo_n_series.h"' > "$home_dir/bambu_photo_x2d.h"
patch -d "$sdk/lichee/rtos-components/thirdparty/network/mbedtls-2.16.0/include/mbedtls/configs" -p1 --fuzz=0 < tls.patch
mv "$project/src/bambu_panel" "$project/panel-original"
cp -R "$stage/." "$project/src/"
# 在安装了 fonttools 的 Python 环境执行。仅修改独立构建目录。
python3 compact_font.py "$project/src/app/font/voice_call.ttf" "$stage/bambu_panel" "$project/src/camera.ttf"
sed -e 's#src/app/font/voice_call.ttf#src/camera.ttf#' \
    -e 's/^\.word 1717684/.word ksdiy_ui_ttf_end - ksdiy_ui_ttf_start/' \
    "$project/src/ksdiy_font_data.S" > "$project/src/ksdiy_font_data.S.new"
mv "$project/src/ksdiy_font_data.S.new" "$project/src/ksdiy_font_data.S"
export F101_AB1=1
```

在项目 Makefile 的 BAMBU_DIR 定义后加入 `subdir-ccflags-y += -DKSDIY_APP_SWITCH=1`，沿用 R8 的 AB1 布局和打包校验。确认系统分区含 `KSDIY Bambu Panel v0.4.21` 和 `TLS-ECDHE-RSA-WITH-AES-256-GCM-SHA384`。

## 真机验证

在设备总览使用 `bambu_ctl home_detail` 打开所选云设备。系统日志的 `photo displayed` 和 `thumbnail displayed` 分别表示机型图和任务封面已交给界面显示。云端任务优先读取当前设备对应的云封面，局域网文件通过 FTPS 提取 3MF 盘图。

在相机页运行 `bambu_ctl camera_direct` 可单独验证局域网直连。用 `bambu_ctl status` 检查 matched=0、dma 非零、published 和 drawn 持续递增。离开再进相机页即恢复自动选路。用 nm -S 检查 idr_storage 为 0x80000 字节且地址按 4096 对齐。

### 相机比例验证

H.264 帧携带有效宽高，像素按实际宽度连续存放。H3C 使用 280×180，X2D 使用 320×180。变更帧头后需一起重编译 panel_video、bambu_camera 和 bambu_preview。界面只做一次等比缩放，普通页相机列占横向空间的 60%。全屏只显示预览和退出按钮。

出画后运行 `bambu_ctl camera_fullscreen`，再运行一次返回。检查日志中的 `[R9] viewport`、`frame` 和 `scale`。缩放系数为两个方向可用比例的较小值，单位为 1/256。全屏视口应为 800×480，退出后应恢复原尺寸。
