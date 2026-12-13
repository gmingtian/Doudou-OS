# Doudou OS

适用于 **M5Stack Cardputer-Adv** 的便携音乐系统，当前版本为 **0.2.33**。支持机身扬声器、3.5 毫米耳机和兼容的 USB DAC，在 240 × 135 屏幕上提供中英文界面。

**[下载最新固件与刷机说明](https://github.com/gmingtian/Doudou-OS/releases/latest)** · [核心功能](#核心功能) · [USB DAC 兼容性](#usb-dac-兼容性)

| 本地音乐播放页 | 开机画面 |
| :---: | :---: |
| ![本地音乐播放页，显示同步歌词、比特率、进度与 DAC 状态](UI/player.png) | ![兜兜探出纸箱的 Doudou OS 开机画面](UI/boot.png) |

以上为 v0.2.33 界面代码渲染的模拟截图，曲目和电量为示例。[查看完整开机动画](UI/Doudou-OS-开机动画.gif)

## 核心功能

### 随身听与网络电台

- **本地音乐与拼音搜索**　在音乐中心按 `F` 进入本地音乐，输入拼音首字母就能筛选。例如输入 `yh` 找到《夜航》。支持 MP3、FLAC、WAV，也可播放部分 AAC、M4A、Ogg 和 Opus 文件，具体取决于编码和可用内存。
- **封面与同步歌词**　播放页同时显示封面、格式、比特率、已播放时间和总时长。长行 LRC 歌词随实际播放进度滚动，按 `L` 查看上下句。支持部分内嵌封面、同名 JPG/PNG 和同目录的 `cover.jpg`、`cover.png`。
- **中文歌单与断点续播**　支持新建、改名、删除歌单，可批量添加歌曲，也可逐首移除。按 `M` 切换顺序、随机和单曲循环。记住上次的歌曲和播放位置。
- **电台收藏置顶**　[示例电台列表](https://github.com/gmingtian/Doudou-OS/blob/v0.2.33/TF/Radio/stations.m3u)收录 394 条，可在 TF 卡上自行替换。支持首字母搜索、左右翻页、上下选台和掉线重试。直播可用性取决于上游服务。
- **后台与息屏播放**　听歌或听电台时可退回主页查看曲名或台名。息屏后停止界面刷新，音频继续播放。本地音乐与电台各保留 20 条最近播放记录，互不挤占。
- **三种音频输出**　机身扬声器、3.5 毫米耳机、外接 USB DAC。机身和 USB 分别记忆音量，拔出正在使用的小尾巴会自动暂停。短按 `-` 或 `=` 调 1%，长按每次调 10%。已适配魅蓝 lifeme Hi-Fi Audio 3 三键线控。

### 文件传输与随身工具

- **手机和电脑都能传歌**　支持 U 盘模式、Wi-Fi 局域网和设备自建热点。浏览器按目录访问，可搜索、上传、建目录、重命名、多选或全选后复制、移动、删除。上传时显示进度和速度。
- **录音、阅读与记事**　WAV 录音独立保存和回放，避免混入曲库。TXT 电子书记忆阅读位置，记事本支持中文拼音、英文输入和文件改名。
- **时钟与工具箱**　太空人、翻页钟、数码管三款表盘。时钟和番茄钟可分别按 `Tab` 切换常亮。另有计算器、电子水平仪、秒表、倒计时和红外遥控，内置小米电视与格力空调遥控码，可从 TF 卡加载兼容的 `.ir` 文件。
- **小屏操作**　双图标翻页桌面、中英文界面、四种强调色，可调背光时间和按键音量。按 `Fn` + `-` 降低亮度，按 `Fn` + `=` 提高亮度。
- **按需联网**　播放网络电台时保持 Wi-Fi 连接，重试耗尽后释放解码器并关闭无线。开机自动校时默认开启，无已保存网络时跳过，校时完成或超时后关闭临时启用的 Wi-Fi。
- **TF 卡缓存与升级**　应用级 SWAP 将曲库、歌词、歌单和电台索引等数据分页存到 TF 卡，减少常驻内存占用，物理 SRAM 容量不变。可在系统设置中查看存储卡用量、选择 TF 卡上的 OTA 固件升级。

![音乐中心、时间设置及独立的播放历史](UI/Doudou-033.png)

## 下载与安装

| 使用场景 | 在 Releases 的 Assets 中选择 | 安装方法 |
| --- | --- | --- |
| 首次安装或从其他系统切换 | `*-factory.bin` | 仅限 Cardputer-Adv 8 MB，先备份，再通过 USB 从 `0x0` 写入 |
| 已安装相同分区布局的 Doudou OS | `*-ota.bin` | 复制到 TF 卡根目录，进入「系统设置 → 固件更新」选择文件 |

**完整刷写会清空机内 Flash，包括 Wi-Fi 设置、收藏和播放进度。** 两个镜像只选一个。请勿把 OTA 文件写到 `0x0`。每个版本的 `SHA256SUMS.txt` 可用于核对下载内容。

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

拔出 USB DAC 后按播放键可继续，电台会重新连接直播。

## USB DAC 兼容性

**已实测播放和三键线控**　魅蓝 lifeme Hi-Fi Audio 3（USB ID `3302:3398`）可播放音频，耳机中键控制播放/暂停，音量加减有效。长按连续调节尚未实机复测。[魅蓝 HiFi 3 的公开资料](https://dcdv.zol.com.cn/918/9187225.html)标注 **CX31993**，实测样机未拆机核对芯片。

**机身音频**　[Cardputer-Adv 的硬件规格](https://docs.m5stack.com/en/core/Cardputer-Adv)列出 **ES8311** 音频编解码器和 **NS4150B** 扬声器功放。机身 3.5 毫米和外放为单声道，外接兼容的 USB DAC 可输出立体声。

### 常见小尾巴与芯片参考

以下型号**均未在本机实测**。固件按成品的 USB 音频接口匹配。同一款 DAC 芯片配上不同的 USB 控制器或固件，支持的模式也会不同。

| 常见设备或方案 | DAC 芯片或丝印 | 使用建议 |
| --- | --- | --- |
| [飞傲 KA11 USB-C](https://cn.fiio.com/product_details/126.html) | CS43131 | 可用安卓版 [FiiO Control](https://www.fiio.com/newsinfo/895475.html) 切到 UAC1 再试 |
| [飞傲 KA13](https://www.fiio.com/ka13_parameters) | 双 CS43131 | [不支持 UAC1](https://fiio.com/newsinfo/869686.html)，需核对 UAC2 接口 |
| [飞傲 KA15](https://www.fiio.com/ka15) | 双 CS43198 | 可先试 UAC1 模式 |
| [飞傲 KA17](https://fiio.com/KA17) | 双 ES9069Q | 可先试 UAC1 模式，注意供电需求 |
| [Apple USB-C 转 3.5 毫米 A2049](https://www.cnbeta.com.tw/articles/tech/783967.htm) | Cirrus Logic 46L06-CWZR（拆解丝印） | 需确认实际提供的 PCM 格式 |
| 其他 USB-C 小尾巴 | CX31993、[Realtek ALC5686](https://igorslab.de/wp-content/uploads/2025/01/ALC5686.pdf#page=8)、[昆腾微 KT02H20](https://www.ktmicro.com/?usb_104%2F394.html=) | 以成品的 USB 接口和供电需求为准 |

### 怎样判断能否使用

- 本版 USB 输出固定为 **16 位 / 48 kHz / 双声道 PCM**。优先试 UAC1。仅提供 24 位或 32 位接口的设备不适用，本版不输出 24 位 / 96 kHz。
- 部分 UAC2 设备可用，时钟需可读取并能工作在 48 kHz，异步输出还需独立反馈端点。
- 接入后确认状态栏出现 `DAC`，从低音量开始试听。耳机线控单独适配，目前只匹配上述 lifeme 的 USB ID。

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
| `/Remotes/` | 自定义红外遥控码（`.ir`） |
| `/.zomzz/` | 播放历史和应用管理的 TF 卡分页缓存 |

## 连接与传输

- 在「系统设置 → Wi-Fi」保存网络。「系统设置 → 时间」可手动设置时间或切换开机自动校时。没有保存网络时会跳过，连接超时或校时结束后会释放无线资源。
- 「文件管理 → 文件传输」支持 USB、局域网页面和自建热点。请只在可信网络中使用文件传输。
- 在设备的文件列表中按 `D` 可发起删除，确认前请核对文件名。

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
