# Doudou OS

适用于 **M5Stack Cardputer-Adv** 的随身音乐播放器固件，当前版本为 **0.2.33**。支持机身扬声器、3.5 毫米耳机和兼容的 USB DAC，在 240 × 135 屏幕上提供中英文界面。

**[下载最新固件与刷机说明](https://github.com/gmingtian/Doudou-OS/releases/latest)** · [USB DAC 兼容性](#usb-dac-兼容性)

| 使用场景 | 在 Releases 的 Assets 中选择 | 安装方法 |
| --- | --- | --- |
| 首次安装或从其他系统切换 | `*-factory.bin` | 仅限 Cardputer-Adv 8 MB，先备份，再通过 USB 从 `0x0` 写入 |
| 已安装相同分区布局的 Doudou OS | `*-ota.bin` | 复制到 TF 卡根目录，进入「系统设置 → 固件更新」选择文件 |

**完整刷写会清空机内 Flash，包括 Wi-Fi 设置、收藏和播放进度。** 两个镜像只选一个。请勿把 OTA 文件写到 `0x0`。每个版本的 `SHA256SUMS.txt` 可用于核对下载内容。

![音乐中心、时间设置及独立的播放历史](UI/Doudou-033.png)

## 音乐中心

| 按键 | 功能 |
| --- | --- |
| Tab | 打开音乐中心 |
| 1 / 2 / 3 / 4 / 5 | 正在播放、本地音乐、我的歌单、网络电台、最近播放 |
| F / P / R | 音乐中心内直达本地音乐、歌单、最近播放 |
| 空格或回车 | 在播放页播放或暂停本地音乐 |
| 上下 / 左右 | 本地播放页切歌 / 快退快进 10 秒 |
| - / = | 短按调节 1%，长按连续调节 10% |
| M / L | 切换播放模式 / 展开或收起歌词 |
| A 或 ] | 在播放页添加歌曲到歌单 |
| [ / ] | 在电台列表切换收藏夹 / 收藏或取消收藏 |
| Esc | 返回上一级 |

本地歌曲和电台各保留 20 条最近播放记录，左右键切换列表。电台收藏优先排列。拔出使用中的 USB DAC 会暂停播放，按播放键可继续，电台将重连直播。

## USB DAC 兼容性

当前 USB 音频输出固定为 **16 位 / 48 kHz / 双声道 PCM**。插入后，状态栏出现 `DAC` 表示已启用外置输出。机身与 USB 音量分别记忆，换耳机前建议先调低音量。

| 设备或接口 | 音频播放 | 耳机线控 |
| --- | --- | --- |
| **lifeme Hi-Fi Audio 3**（USB VID:PID `3302:3398`） | 已实机验证 | 已验证播放/暂停、音量加、音量减。长按连续调节尚未实机复测 |
| 其他 UAC1 小尾巴 | 有通用驱动，需支持上述 PCM 规格，未逐款验证 | 未验证 |
| 其他 UAC2 小尾巴 | 仅支持部分设备，时钟需可读取并能工作在 48 kHz，异步输出需独立反馈端点 | 未验证 |

只提供 24 位或 32 位音频接口、无法工作在 48 kHz 的设备不适用。即使 DAC 支持更高规格，本版也不会输出 24 位 / 96 kHz。音频驱动按接口能力匹配，专用线控驱动目前只匹配上述 lifeme 设备的 USB ID。

![DAC 状态栏预览](UI/DAC-small.png)

## TF 卡

使用可由 FAT 文件系统挂载的 TF 卡。将音乐放入卡根目录下的 `Music` 文件夹，同名 LRC 歌词和歌曲放在一起。

| 路径 | 用途 |
| --- | --- |
| `/Music/` | 本地歌曲和歌词，支持子目录 |
| `/Radio/stations.m3u` | 可选的电台列表，可复制仓库里的 [示例列表](TF/Radio/stations.m3u) |
| `/Playlists/` | 歌单 |
| `/Recordings/` | 录音 |
| `/Books/`、`/Notes/` | 电子书和笔记 |
| `/.zomzz/` | 播放历史和应用管理的 TF 卡分页缓存 |

## 网络和系统

- 在「系统设置 → Wi-Fi」保存网络。「系统设置 → 时间」可手动设置时间或切换开机自动校时。没有保存网络时会跳过，连接超时或校时结束后会释放无线资源。
- 「文件管理 → 文件传输」支持 USB、局域网页面和自建热点。请只在可信网络中使用文件传输。
- 工具箱包含计算器、红外遥控、水平仪、番茄钟、秒表和倒计时。

## 编译与安装

项目使用 ESP-IDF 5.5.0，目标芯片为 ESP32-S3，Flash 为 8 MB。先激活对应版本的 ESP-IDF 环境，在仓库根目录运行以下命令。首次构建需要联网下载组件。

```sh
idf.py set-target esp32s3
idf.py build
```

固件应用镜像生成在 `build/cardputer_music.bin`。已安装相同分区布局的 Doudou OS 设备可以把应用镜像复制到 TF 卡，在「系统设置 → 固件更新」中选中升级。

首次安装请先备份设备。完整刷写会更新引导程序和分区表，确认串口后运行以下命令。

```sh
idf.py -p <PORT> flash monitor
```

## 来源

- [dr_libs](https://github.com/mackron/dr_libs) 的 MP3 和 FLAC 解码器保留了原始头文件内的许可说明。
- 电台列表整理自 [HachimoDock city-radio](https://github.com/ai-maker-lab/HachimoDock/blob/main/pc/builtin-clawpkgs/city-radio/pc/catalog.json)。直播可用性取决于上游服务。
- 依赖版本见 [idf_component.yml](src/idf_component.yml) 和 [dependencies.lock](dependencies.lock)。
