# QQ 音乐 for Nintendo Switch

在**大气层虚拟系统（emuMMC）**上运行的原生 homebrew 版 QQ 音乐。C++17 + libnx + SDL2，不依赖 Android/Linux 子系统。

- 掌机 720p、底座 1080p，插拔自动切换
- 扫码登录（手机 QQ 扫屏幕二维码）
- 猜你喜欢（For You）个性化电台，支持换一批和连续推荐
- 多语言搜索 / 推荐歌单 / 我的歌单 / 队列播放
- 应用内连续播放，支持 FLAC、320K/128K MP3、AAC / M4A
- 播放页滚动歌词（含翻译）、红心收藏、音源信息和前台播放亮屏
- 编辑队列、最近播放、断点续播、睡眠定时、均衡器和可选交叉淡化
- 音频缓存到 SD 卡，二次播放不耗流量

不做 K 歌、评论、MV、社交。

[查看 v0.6.0 功能清单](ROADMAP.md)

---

## 一、编译（不需要本机装 devkitPro）

仓库自带 GitHub Actions 工作流，推上去就会构建。

1. 新建 GitHub 仓库，把本目录全部内容推上去
2. Actions 会自动跑 `Build NRO`
3. 跑完在 artifact 里下载 `qqmusic-nro`
4. 解压得到 `switch/qqmusic/switch-qqmusic.nro`

如果 Actions 挂了，日志里会有完整 `build.log`。

### 本地编译（可选）

```bash
# 需要 devkitPro + devkitA64
dkp-pacman -S switch-dev switch-sdl2 switch-sdl2_ttf switch-curl switch-mbedtls switch-ffmpeg switch-libpng switch-zlib
make -j$(nproc)
```

产物：`switch-qqmusic.nro`（romfs 已内嵌 CA 证书）。

---

## 二、安装到 Switch

1. 关机拔卡，或用 FTP/DBI 传文件
2. 把 `switch/qqmusic/` 整个目录拷到 SD 卡根目录下的 `switch/` 里
   ```
   SD:/switch/qqmusic/switch-qqmusic.nro
   ```
3. 在大气层中选择下列一种方式打开 hbmenu，选中 **QQ音乐** 后按 A 启动。
   - **应用模式**。按住 **R 肩键**，从 HOME 菜单启动一款自己已安装且能正常运行的游戏。如果出现用户选择画面，继续按住 R，直到看到 hbmenu 再松开。确认右上角没有红色的 `Applet Mode` 提示。
   - **小程序模式**。按默认配置打开相册即可进入 hbmenu。

以上按键基于 [Atmosphère 默认配置](https://github.com/Atmosphere-NX/Atmosphere/blob/master/config_templates/override_config.ini)。若配置过快捷键，请以 SD 卡上 `atmosphere/config/override_config.ini` 的 `override_any_app_key` 为准。客户端 ZIP 不会在 HOME 菜单生成独立图标。另有[转发器开发组件](FORWARDER.md)，尚无可安装的独立入口。

程序首次运行会自己创建：

```
SD:/switch/qqmusic/logs/app.log
SD:/switch/qqmusic/cache/
```

### 底座与掌机模式

底座启动时客户端请求 1920 × 1080，掌机使用 1280 × 720。插拔底座时会自动更新画面，保留播放进度、队列和当前页面。若无法使用 1080p，会尝试回退到 720p。

- 左侧导航栏底部的版本号旁显示客户端渲染分辨率。电视实际收到的 HDMI 信号还取决于 Switch 系统设置和电视支持的模式。
- 在底座模式下，播放页显示 480 × 480 的专辑封面。客户端会请求 500 × 500 的图片，高清图片不可用时沿用普通封面。
- 如需排查，查看 `app.log` 中的 `[display]` 记录。`request` 是目标尺寸，`renderer` 和 `window` 分别是 SDL 渲染器与系统窗口报告的尺寸。详细日志开启后再插拔底座，也可记录切换结果。

### 关于 emuMMC

这个 .nro 是纯用户态 homebrew，跑在 hbmenu 里，不碰系统分区、不装 NSP、不需要签名补丁。虚拟系统和真实系统都能用，不会因为写在 SD 卡上影响真实系统。

---

## 三、登录

### 手机 QQ 扫码

主界面 → A 进"正在播放"或选"QQ 扫码登录" → 手机 QQ 扫屏幕二维码 → 手机确认。

二维码 2 分钟过期，按 Y 刷新。

登录成功后，程序会在 SD 卡的 `switch/qqmusic/cookies.txt` 保存登录信息。请勿分享该文件。单独填写 `qm_keyst` 缺少账号信息，无法确认登录状态。

---

## 四、按键

| 键 | 作用 |
|---|---|
| 方向键 | 移动光标。播放页左右切歌，首页按右进入推荐歌单 |
| A | 确认 / 播放或暂停 / 打开软键盘 |
| B | 返回 |
| + | 暂停 / 继续，启动后继续上次播放 |
| − | 打开或关闭播放选项 |
| 按下右摇杆（R3） | 喜欢或取消喜欢选中的歌曲 |
| L / R | 快退 / 快进 10 秒 |
| ZL / ZR | 音量 −/+ |
| X | 切换播放页。没有队列时进入设置，缓存页为删除 |
| Y | 播放页切换模式，猜你喜欢页换一批，推荐及歌单页刷新，搜索结果页改关键词，登录页刷新二维码，缓存页清空缓存 |

搜索时可用系统键盘切换输入语言。按 A 选择一首歌后，本次显示的搜索结果（最多 40 首）会成为播放队列，从选中项开始连播。打开歌单或缓存后选歌也会建立对应队列。按 B 返回原列表后，连播继续。重新搜索不会改变正在播放的队列，选歌时才会替换。

搜索结果、歌单和缓存默认使用列表循环。在播放页按 Y 依次切换到列表随机、单曲循环、列表循环。随机模式每轮打乱顺序，单曲循环时也可以手动切歌。遇到无法播放的曲目，列表模式会自动跳过。连续失败五首或整个队列都失败时停止，单曲循环遇错即停。

### 猜你喜欢（For You）

在左侧导航选择 **猜你喜欢**。未登录时，按 A 扫码登录，成功后自动返回此页。这里每次向 QQ 音乐的个性化电台请求 5 首歌，按返回顺序显示。遇到重复或缺少必要信息的歌曲，列表可能少于 5 首。

- **上下选歌，A 播放**。首次从这里选歌时默认开启连续推荐。播放到最后一首后，自动获取下一批。播放页按右键可以跳过当前歌曲。
- **B 返回列表，Y 换一批**。换一批不会打断正在播放的歌曲。连续推荐会在当前批次结束时使用刷新后的列表，也可以按 A 立即播放新列表中的歌曲。
- **在播放页按 Y**，依次切换连续推荐、列表循环、列表随机和单曲循环。后三种模式只播放当前批次。普通歌单和搜索结果保留原来的三种模式。
- 请求失败或没有新歌时会保留原列表。按 Y 重新获取，也可以在播放页按右键重试下一批。退出登录会清空个性化列表，并停止该电台的播放。

首页优先显示推荐歌单。若专用接口不可用，会从首页推荐流中查找歌单。只收到单曲时显示“推荐单曲”。

---

## 五、播放选项

按 **−** 打开菜单。上下选择，左右调整，A 执行，B 返回。首次使用建议在应用模式下测试。

- **播放队列**会定位当前歌曲。按 A 从光标位置播放，左右移动歌曲，X 移除，连续按两次 Y 清空。要插入新歌，先在搜索结果、歌单或猜你喜欢里选中歌曲，再按 − 选择“下一首播放”或“添加到队尾”。单曲循环仍会重复当前歌曲。
- **音频详情**显示实际解码格式、采样率、声道、文件大小和输出规格。平均码率按文件大小和时长估算，未收齐时可能未知。先使用已有缓存，改变目标音质不会重新下载已有缓存。
- **收藏**会读取当前账号的“我喜欢”。按 R3 时只在服务器确认写入后更新。旧缓存如果缺少数字歌曲编号，请从搜索结果操作。
- **最近播放**保留最近 100 首，按账号保存队列、播放位置和偏好。每 30 秒播放时间及正常退出时保存。重启后按 + 继续或按 X 查看队列。SD 卡上的 `listening-*.jsonl` 包含私人听歌记录，请勿分享。音频缓存由本机账号共用。
- **睡眠定时**支持 15、30、45、60、90 分钟或播完本曲停止。左右切到“关闭”即可取消。自定义定时可选 1 到 720 分钟，按 A 开始。定时可选择最后 10 秒淡出，暂停期间倒计时继续。
- **播放亮屏**只在前台播放时请求系统禁止自动变暗和自动休眠。暂停、停止或切到后台时释放请求。仍可手动休眠。
- **无缝播放**默认开启。预计剩余 20 秒时准备下一首，单曲预载上限 12 MiB。交叉淡化默认关闭，启用后混合约 2 秒。预载过大、未完成、曲长未知、随机换轮或电台换批等情况可能有间隔。曲长估计和音源自带静音也会影响衔接。
- **ReplayGain**仅使用可识别的曲目增益标签，未检测到时保留原音量。
- **音效增强（v0.7.0-dev）**默认关闭。按 **− → 音效增强**，左右切换总开关，按 **A** 进入调节。清晰度、环境混响、立体声扩展、动态增强和低音增强各有 0–10 档，初始均为 0。用上下选项、左右调节。播放中调整即可听到变化。
- **10 段均衡器**在音效增强页底部，按 **A** 进入。31 Hz 至 16 kHz 各段可调 ±12 dB。按 **B** 逐级返回。旧版 EQ 预设不会迁移，新版初始为平直响应。
- **防削波**随音效增强开启。左右声道共用峰值限幅器，混音和音效处理后再转为 16 位。关闭总开关会保留各项数值并旁路整个音效模块，ReplayGain、睡眠淡出与音量仍然独立生效。
- **音频缓存上限**默认不限，可选择 256、512、1024、2048 MiB。按 A 应用会自动删除较旧的缓存，跳过当前及待播曲目、写入中的临时文件。受保护的文件可能造成暂时超限。

### 常规设置

- **QQ 扫码登录** — 重新登录
- **切换音质** — 无损 / 320K / 128K，自动降档
- **退出登录** — 清掉 cookie
- **重新加载 cookies.txt** — 读取之前保存的登录信息
- **详细日志** — 按 A 开始或停止记录，使用方法见下方排查说明。
- **查看日志路径** — `SD:/switch/qqmusic/logs/app.log`
- **退出程序**

---

## 六、已知限制

1. **支持 AAC 的 ADTS 裸流和 M4A 封装**。MP3 没有可用地址时，尝试请求 AAC。M4A 的索引如果位于文件尾部，起播可能需要等待下载完成。不支持加密媒体。
2. **播放权限**取决于账号和曲目。缺少播放地址或状态码时，客户端无法确定具体原因。
3. **歌词为接口返回的 LRC**，逐字歌词（QRC）未解析，所以只有整行高亮。
4. **不支持后台待机继续播放**。程序在前台运行时才有声音；退出 hbmenu 回主界面会停。
5. **不支持下载到本地音乐库**，只有播放时的缓存（`cache/` 目录长期有效，可手动清理）。

---

## 七、排查

| 现象 | 看什么 |
|---|---|
| 启动闪退 | `SD:/switch/qqmusic/logs/app.log` 最后几行 |
| 二维码不显示 | 日志里搜 `ptqrshow`，网络不通会写 `failed status=` |
| 登录成功但搜不到歌 | 查看详细日志中的 `search` 状态码与解析数量 |
| 猜你喜欢没有新歌 | 开启详细日志，在猜你喜欢页按 Y。查看 `for_you` 的请求状态、接收数、解析数及去重后数量 |
| 歌单没有歌曲或推荐加载失败 | 在详细日志中查看 `playlist_songs` 的分页、返回及解析数量，或 `recommend_playlists` 的状态码和卡片数量 |
| 播放转圈不出声 | 查看详细日志中的 `vkey`、`stream` 和 `player`，检查播放地址、网络和音频输出 |
| 中文变方块 | 系统共享字体缺失，日志有 `共享字体不可用` |

### 记录详细日志

进入 **设置 → 详细日志**，按 **A** 开启。尝试播放一首歌，或按 **Y** 刷新推荐和歌单。返回设置再按 **A** 停止记录。每次开启都会覆盖上次记录。退出后默认关闭，记录上限为 512 KiB。

排查时只需提供 `SD:/switch/qqmusic/logs/verbose.log`。其中包含请求耗时、HTTP 状态、接口和单曲返回码、列表数量及播放阶段。它不会记录搜索内容、账号、登录凭据或播放地址。普通日志 `app.log` 会追加历史内容，可能含有个人信息。

`top` 表示整体响应码，`req_1` 或 `req_2` 表示接口返回码，`item` 表示单曲返回码。`missing` 表示没有读到对应字段。

---

## 八、目录结构

```
src/
  main.cpp       入口：服务初始化、主循环
  display.cpp    底座与掌机切换、输出尺寸检查、字体与图标
  ui.cpp/.hpp    界面、手柄操作、后台任务调度
  api.cpp/.hpp   QQ 音乐接口（搜索/歌单/推荐/歌词/直链/扫码）
  http.cpp/.hpp  libcurl 封装、cookie 罐、下载
  player.cpp/.hpp 播放线程：下载 → 解码 → 重采样 → audout
  decoder.cpp/.hpp  dr_mp3 / dr_flac 封装、格式嗅探、线性重采样
  aac.cpp        FFmpeg AAC 解码与 M4A 解封装
  effects.hpp    增益、五项音效、均衡器与峰值限幅
  listening.hpp  播放记录、偏好与定时器
  audio_out.cpp/.hpp libnx audout 输出，48kHz/2ch/s16
  image.cpp/.hpp  stb_image 解码二维码 PNG
  util.cpp/.hpp   JSON 取值器、日志、URL 编码、时间格式
third_party/
  dr_mp3.h dr_flac.h  MP3 / FLAC 解码（public domain）
  stb_image.h         PNG 解码（public domain）
  qrcodegen.*         QR 生成（MIT，备用路径）
romfs/
  cacert.pem          TLS 根证书（Mozilla 打包）
```

---

## 九、许可

本项目代码 MIT。第三方组件各自遵循其原始许可：

- dr_mp3 / dr_flac / stb_image — public domain（Unlicense / MIT）
- qrcodegen — MIT
- libnx — ISC
- SDL2 / SDL2_ttf — zlib
- libcurl — curl license
- mbedTLS — Apache-2.0

- [FFmpeg 7.1](https://ffmpeg.org/releases/ffmpeg-7.1.tar.xz) — 本次 devkitPro 静态库启用了 `--enable-gpl`，组合构建产物适用 [GPL v2 或更新版本](third_party/COPYING.GPLv2)。项目自有源文件保留原许可。公开分发前请按实际依赖提供完整对应源码及许可。
- [dav1d](https://code.videolan.org/videolan/dav1d) — BSD 2-Clause

## 十、离线测试

在 Linux 主机上安装 C++17 编译器、libcurl、FFmpeg 7 的开发包及命令行工具、Python 3 和 OpenSSL。在项目根目录运行以下命令。测试只使用本地模拟 HTTPS 服务和合成音。ARM64 测试另需 Unicorn、pyelftools 和同次构建的 ELF、NRO。

```sh
python3 tests/login.py
tmp=$(mktemp -d)
g++ -std=c++17 -Isrc tests/queue.cpp -o "$tmp/queue"
g++ -std=c++17 -Itests/mock -Isrc tests/audio.cpp src/audio_out.cpp src/util.cpp -o "$tmp/audio"
g++ -std=c++17 -Isrc tests/listening.cpp src/cache.cpp src/util.cpp -o "$tmp/listening"
(cd "$tmp" && ./queue && ./audio && ./listening)
python3 tests/nro_smoke.py
python3 tests/display.py
```
