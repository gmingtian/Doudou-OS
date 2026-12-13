# Doudou OS

适用于 **M5Stack Cardputer-Adv** 的随身音乐播放器固件，当前版本为 **0.2.33**。支持机身扬声器、3.5 毫米耳机和兼容的 USB DAC，在 240 × 135 屏幕上提供中英文界面。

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
