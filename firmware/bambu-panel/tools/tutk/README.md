# TUTK 视频分片离线实验

这里的代码只在测试中运行。它没有拓竹云开流、应用证书、IOTC 登录、打洞或中继功能，也不会连接真实账号和打印机。

参考 [open-bamboo-networking 的分片格式](https://github.com/ClusterM/open-bamboo-networking/blob/master/src/camera/tutk/TutkSession.cpp)，`framed.c` 接受已认证的帧数据包。单个接收器只保存一个候选关键帧，最多 512 片，含尾部信息合计不超过 256 KiB。允许乱序和相同分片重复到达。遇到更新的关键帧时放弃未收齐的旧帧，跳过校验片，不做丢包恢复。切镜或更换会话时清空接收状态，调用方需隔离旧会话的数据。

在 Linux x86_64 上安装 GCC、Python 3、OpenSSL 开发库和 ASan/UBSan。使用带有玄铁交叉工具链的 F101S3 SDK v1.2，从 `firmware/bambu-panel` 执行以下命令。

```sh
F101_SDK=/path/to/sdk bash tools/tutk/check.sh
```

- 交叉编译分片接收器和三个 mbedTLS 源文件，检查目标架构下的代码大小、栈用量和 PSK 接口。不会修改 SDK 或固件配置。
- 在主机测试中关闭 SDK 依赖 FreeRTOS 的大数缓存，单独启用 ECDHE-PSK。OpenSSL 服务端和 SDK mbedTLS 客户端使用临时随机密钥，在 127.0.0.1 上进行标准 DTLS 1.2 握手。
- 把 SDK 样片的第一个关键帧按测试格式分片后倒序发送，检查重组数据逐字节一致，并经过固件 Annex B 分类和 SDK SPS 解析。该测试没有运行 Cedar 硬件解码器，也未验证 H3C 的实际传输协议。
