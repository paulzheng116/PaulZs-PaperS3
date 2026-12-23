# Paper S3 应用合集

M5Stack Paper S3（ESP32-S3，4.7" 墨水屏 540×960 竖屏）上的一套固件：一个首页，加上一个个小应用。

<p align="center">
  <img src="screenshots/reader.png" width="32%" alt="微信读书统计">
  <img src="screenshots/calendar.png" width="32%" alt="日历日视图">
  <img src="screenshots/weather.png" width="32%" alt="天气预报">
  <br>
  <sub>阅读统计、日历与天气（示例数据）</sub>
</p>

功能**逐个往里加**：每加一个功能，就重新编译、烧录一次。SD 卡里的东西和存档（功德、番茄数等）不受影响。

## 现在有什么（v0.12）

| 功能 | 状态 |
|---|---|
| 读书 | SD 卡 `/books` 里的 TXT / EPUB：书架（进度、上次读的排最前）→ 阅读器（点右边 / 左划下一页，点左边上一页，点中间出菜单：目录、跳进度、3 档字号）。正文用思源宋体 Medium（28 / 32 / 38 号，16 级灰度），通用规范汉字表 8105 字全有。TXT 的 UTF-8 / GBK / UTF-16 自动识别，章节按「第…章 / 回 / 节」识别；EPUB 用书里的目录和书名，有 DRM 的读不了。「微信读书」标签页是微信读书伴侣：本周阅读时长（周一到周日小柱子）、在读的 3 本书和进度、每天换一条划线（思源宋体排），拿不到正文。书库标题右边的「无线传书」：设备在局域网开一个网页，电脑浏览器打开屏幕上的地址，把 EPUB / TXT 拖进去就存进 `/books`，网页上也能看书单、删书 |
| 首页 | 日期时间（每分钟局刷）、电量、右上角的锁、3×3 个 1-bit 像素图标格子；能用的格子下面带一行状态（如「本地书库」「14:00 评审」「3 项待办」）；左下角进硬件自检查看版本，右下角为 Wi-Fi 和壁纸图标。存过 Wi-Fi 时，停在首页每半小时后台同步一次 Token / 日历 / 提醒 / 天气，只局刷那几格 |
| 锁屏 | 首页右上角的锁点一下就锁；停在首页 3 分钟没碰也自动锁。顶上 240 高留白放时间日期（每分钟局刷），下面 540×720 是壁纸，底下滑轨压在壁纸上。只有按住滑轨左端的圆钮一路拖到右端才解锁，乱点、划、中途松手、出轨、两指都没反应。锁着时番茄钟到点照样响，但不跳出来，解锁后直接到番茄钟 |
| 壁纸 | 首页右下角的壁纸图标：设备开网页，电脑浏览器打开屏幕上的地址，拖一张图进去，在浏览器里转成墨水屏风格（6 种预设 + 细调，拖动挪位置、滚轮缩放，能叠上锁屏的时间和滑轨看构图），满意再传到设备。壁纸只占锁屏下面 540×720（正好 3:4，竖拍照片不用裁）。没有壁纸时锁屏是一把大像素锁 |
| Wi-Fi | 扫描附近网络 → 点一个 → 屏幕键盘输密码（字母 / 符号两页、大写、显示 / 隐藏）→ 连上才保存。只存一个网络；联网页面用到时自动连，没人用 60 秒后自动关，锁屏时等同步完成即关。连上后用 ntp.aliyun.com 对时并写回 RTC（失败时用 Mac 小服务给的时间） |
| 日历 | Mac「日历」里的日程（含 iCloud 等账户）。竖着拿：一天的时间轴（重叠的并排、全天日程在顶上、黑线是现在），左右划换一天；横过来或点「周」：本周七天，左右划看下周。一次同步本周一起 14 天 |
| 提醒 | Mac「提醒事项」里 7 天内到期的（含逾期），按已逾期 / 今天 / 明天 / 之后几天分组，今天完成的列前 3 项；点一下打勾 / 取消，写回 Mac，失败自动退回。没有到期日的不显示 |
| 天气 | 现在的温度 / 天气 / 最高最低、体感 / 湿度 / 风（风级）、未来 12 小时（图标、温度曲线、降水概率，日落后画月亮）、7 天预报（温度条，今天标出现在的温度）。数据按时间跳过已经过去的小时和天；右上角点一下立刻同步，开着页面每半小时自动同步 |
| Token | 本机 Claude Code / Codex 的 token 用量：今天 / 本周 / 本月三档切换，Claude Code 与 Codex 占比，5 小时额度窗口（剩余时间、几点重置，每分钟局刷倒计时），近 7 天柱状图；小服务有价格文件时显示估算费用。开着页面每 5 分钟自动同步 |
| 日签 | 大号日期 + 一句古文 + 宜忌；每天自动换，摇一摇或点底部换一签 |
| 番茄钟 | 5–60 分钟；扣在桌上开始、翻起暂停，也能点按钮；离开这页照常计时，到点自动跳回 |
| 数独 | 本机生成、保证唯一解，三档难度；冲突格标灰；进度掉电保存 |
| 手冲台 | 3 个配方 → 调粉量 → 分段计时（倒数提示音）→ 五维打分 → 风味卡 |
| 硬件自检 | 触摸坐标、陀螺仪、SD 卡、电池、时钟、蜂鸣器 |

日签、番茄钟按 `sim/papers3.html` 原型移植；手冲台按 `sim/index.html` 移植。

## 联网：Mac 小服务

Token、日历、提醒、天气、微信读书的数据来自本仓库的 Mac 小服务，只用 Python 标准库：

```bash
python3 tools/passport_bridge.py --city 深圳
```

它每 3 秒往局域网广播 UDP 47821，设备听到广播就知道 Mac 的地址，不用填 IP；收不到广播时加 `--notify 设备MAC@设备IP`。用到的接口：

- `GET /v1/cal?from=<本周一 0 点 epoch>&days=14`：多天日程，含全天日程
- `GET /v1/remind?days=7`：7 天内到期的提醒（含逾期），带到期时间 `ts` 和是否有具体时刻 `tm`
- `POST /v1/remind/done`：打勾 / 取消，写回「提醒事项」
- `GET /v1/token`：今天 / 本周 / 本月用量、近 7 天、5 小时窗口（没有参数）
- `GET /v1/weread`：微信读书本周阅读时长（按天）、在读的书和进度、每天一条划线
- `GET /v1/weather?hours=12&days=7`：12 小时、7 天（含今天），带风、降水概率、今天日出日落（城市由小服务的 `--city` 决定）

小服务是旧版（不认参数、回 404）时，设备自动退回只要今天的 `/v1/cal`、`/v1/remind` 和 6 小时 / 3 天的 `/v1/weather`。小服务要在系统「终端」里运行，日历 / 提醒事项的授权才会算在终端头上（在 Claude 里启动拿不到日历授权）。

微信读书用官方的 Agent Skill 接口：在 Mac 上打开 https://weread.qq.com/r/weread-skills 扫码登录拿到 API Key，复制后在终端运行 `mkdir -p ~/.config/passport-bridge && pbpaste > ~/.config/passport-bridge/weread_key && chmod 600 ~/.config/passport-bridge/weread_key`（Key 不会显示在屏幕上），小服务每次拉数据时现读这个文件。

同步结果另存一份在 SD 卡 `/sdcard/.papers3/cal.json`、`remind.json`、`weather.json`、`token.json`、`weread.json`，开机没联网也能先显示上次的。Wi-Fi 网络名和密码存在 NVS（键 `wifi`），找到的 Mac 小服务地址也存着（键 `bridge`），下次直接用，连不上再听广播。日历横屏要知道陀螺仪哪根轴是「竖屏朝上」：第一次在日历页竖着拿稳时记进 NVS（键 `imu_up`），记错了用 `kvdel:imu_up` 清掉重来。

可选：装了 [Hardware Hub](https://github.com/paulzheng116/PaulZs-Hardware-Hub) 的话，把 `tools/hardware-hub/papers3.json` 复制到 `~/.config/hardware-hub/`，填上板子的 MAC，就能在菜单栏看状态。

## 无线传书

读书 → 书库 → 右上「无线传书」。设备连上已存的 Wi-Fi，在 80 端口开网页服务，屏幕上显示 IP 和二维码；电脑（或手机）在同一个 Wi-Fi 里打开 `http://<IP>/`，拖进 EPUB / TXT 就传。不用 Mac 小服务，也不连外网。

- 接口：`GET /api/books`（书单、阅读进度、SD 卡剩余空间）、`POST /api/upload?name=<文件名>`（请求体就是文件）、`POST /api/delete?name=<文件名>`
- 先写到 `/books/.upload.part`，收完才改名，传到一半断了不会留下半本书；同名的直接替换（阅读进度保留，旧的转换和分页缓存删掉）；删书连进度一起删
- 只在这页开着时有服务，离开就关；没有密码，同一个 Wi-Fi 里的设备都能打开
- 速度约 400 KB/s（10 MB 的 TXT 约 26 秒），瓶颈是 SD 卡写入（SPI 20MHz 实测约 530 KB/s）
- 网页内嵌在 `main/apps/transfer_page.h`；中文书名编码进网址很长，`CONFIG_HTTPD_MAX_URI_LEN` 调到了 1024；收书时 TCP 接收窗口调到 32 KB（默认 4 个包时只有 170 KB/s）

## 锁屏与壁纸

锁屏空闲时进入浅睡眠，GT911 触摸中断（GPIO48 低电平）或 最长 1 秒的定时器唤醒，临近整分时检查时钟，番茄钟到点会提前唤醒。连接 USB 主机、同步、刷新屏幕、触摸或播放提示音时暂停浅睡眠。

锁屏在 `main/apps/lock.cpp`，壁纸页和它的网页服务在 `main/apps/wallpaper.cpp`，网页内嵌在 `main/apps/wallpaper_page.h`。

- **转换在浏览器里做**，支持以下壁纸处理步骤：cover 裁切（可缩放、平移）→ 亮度 → 黑白场 / Gamma → USM 锐化 → 暗部下限 / 高光保点 → 抖动。抖动有聚集网点、Bayer、Floyd–Steinberg、Atkinson、纯阈值，灰阶 2 / 4 / 8 / 16。预设：四阶网点（默认）、黑白网点、柔和网点、老 Mac 颗粒（Atkinson）、黑白颗粒（FS）、十六阶细腻（16 阶 FS）
- **壁纸文件**：`/sdcard/.papers3/wall.g4`，540×720（锁屏顶上 240 留白不放壁纸）、每像素 4 位（0 黑 … 15 白，高 4 位是左边的像素），正好 194400 字节，浏览器算好原样传过来，设备不再处理。先写 `wall.part`，收完才改名。大小对不上的（如最早 540×960 的版本）当作没有壁纸
- **接口**：`GET /api/wall`（现在的壁纸，没有时 404）、`POST /api/wall`（请求体就是那 194400 字节，大小不对回 400）、`POST /api/wall/delete`。和无线传书一样只在「壁纸」这页开着时有服务，没有密码
- **上屏不走样**：Panel_EPD 在 quality 模式写灰度时自己还会叠一层 4×4 Bayer（`(v + b - 8) >> 4`），只有写 `v = 16L + 8` 时每一级 L 都原样落地，所以 `wallpaperDraw` 按这个值写 `grayscale_t`。锁屏整页用 quality 刷；顶上留白里只有黑白，时间每分钟用 epd_fast 局刷；滑块拖动时用 epd_fastest 局刷圆钮，作废退回时提示字是灰的，用 epd_text
- **解锁判定**：新按下、单指、按在圆钮附近（圆心 56px 内）才开始；之后离滑轨中线超过 90px、两指、两次采样之间跳超过 140px（触摸误报）、松手，都作废；圆钮拖到离终点 12px 内、且用时超过 150ms 才解锁
- **锁着时不许跳页**：`main.cpp` 切页前问 `lockSwallow()`，锁着就把要去的页面记下、解锁后再去（番茄钟到点就走这条）
- 留白高度 `TOP` 和滑轨 `TRACK` 的位置在 `lock.cpp` 和 `wallpaper_page.h` 各写了一份，改一处要同步另一处
- 锁图标在 `tools/home_icons.json` 的「锁」（还没进 Figma），首页放大 2 倍，没有壁纸的锁屏放大 5 倍

## 编译与烧录

先激活 ESP-IDF 5.5.3。以下补丁仅需在全新克隆后应用一次。Mac 小服务（`tools/passport_bridge.py`）的接口允许读取日历和修改提醒，请只在可信局域网里用。

```bash
git clone --recurse-submodules https://github.com/paulzheng116/PaulZs-PaperS3.git
cd PaulZs-PaperS3
git -C components/M5GFX apply ../../tools/m5gfx-epd.patch
idf.py build
idf.py -p /dev/cu.usbmodemXXXX flash
```

第一次烧、或者改过 `partitions.csv`，要用 `flash`（会一起写分区表），再单独烧一次字库（约 1 分钟，只有换字体 / 改字号时才需要再烧）：

```bash
tools/flash_font.sh /dev/cu.usbmodemXXXX
```

平时改代码只要 `idf.py -p … app-flash`，字库分区不动。没烧字库也能跑，阅读器自动退回 efont。

分区：`0x10000` 起 5MB 程序（现在约 3.3MB），`0x510000` 起约 10.9MB 是字库分区 `font`（现在用 7.5MB）。

串口名先用 `ls /dev/cu.usbmodem*` 查，多块板同时插着时按 USB 序列号认。本固件在跑时可以直接自动烧录；如果板子里是别的固件、连不上，就长按侧键到红灯闪进下载模式，烧完双击侧键关机再单击开机。

## 不看真机也能检查界面

固件带串口调试命令，`tools/devshot.py` 可以模拟点击、把屏幕内容导出成 PNG：

```bash
python tools/devshot.py /dev/cu.usbmodemXXXX out/ shot:home tap:440,638 wait:2 shot:pomo
```

导出的是帧缓冲（程序要画的内容），用来看排版和文字；墨水屏实际的残影、灰阶效果仍要看真机。测试时写进去的存档用 `kvdel:KEY` 清掉。

还能 `swipe:L` 模拟左划，`drag:70,890,500,890,30` 模拟按住拖动（分 30 步，测锁屏滑块），`put:本地文件,/sdcard/books/书名.txt` 把书写进 SD 卡（约 11KB/s，小文件够用），`rm:` / `ls:` 删文件、看目录。`DEVSHOT_LOG=1` 时连普通日志一起打印。

## 结构

| 位置 | 内容 |
|---|---|
| `main/main.cpp` | 启动、主循环、页面切换 |
| `main/hal.*` | SD 卡、RTC、蜂鸣器（含提示音序列）、电池、NVS 存档、动作识别（摇 / 敲 / 扣下） |
| `main/net.*` | Wi-Fi（扫描、连接、闲置自动关）、对时、听广播找 Mac 小服务、后台 HTTP 请求队列 |
| `main/ui.*` | 墨水屏绘制：整页全刷 / 局部刷新、文字（含缺字借用）、按钮 |
| `main/debug.*` | 串口调试命令 |
| `main/bookfont.*` | 阅读器字库：映射 font 分区、二分查字、解压、贴图 |
| `main/apps/` | 每个应用一个文件；`app.h` 是应用基类 |
| `components/` | M5GFX 0.2.15、M5Unified 0.2.10（和官方 UserDemo 同版本），M5GFX 打了一个补丁，见下 |

加一个新功能：在 `main/apps/` 新建一个 `App` 子类，然后在 `home.cpp` 的 `TILES` 表里把对应格子接上。新加的 `.cpp` 要先跑一次 `idf.py reconfigure` 才会被编译进去（CMake 只在配置时扫目录）。

阅读器字库 `fonts/bookfont.bin` 由 `tools/gen_font.swift` 在 Mac 上用 CoreText 预渲染（16 级灰度，每字单独压缩），源文件在 `fonts/src/`：

```bash
swiftc -O tools/gen_font.swift -o build/gen_font
build/gen_font fonts/src/SourceHanSerifCN-Medium.otf fonts/src/通用规范汉字表-8105.txt fonts/bookfont.bin 28 32 38
```

收字范围：8105 字 + ASCII、拉丁、希腊、常用标点、罗马数字、①–⑳、箭头、假名、全角符号，每档约 8770 字。板上直接把分区映射进地址空间读，不占 PSRAM；解压过的字形缓存在 PSRAM（1MB）。画一页 150–190 字：第一次约 160ms（约一半花在解压），翻回看过的页省掉解压、快一半左右；比墨水屏刷新本身快得多。思源宋体按 SIL OFL 1.1 授权，许可证在 `fonts/src/SourceHanSerif-OFL.txt`；`bookfont.bin` 是它的点阵派生物，目前只自用，要分发先看 OFL 对保留名「Source」的要求。

读书的分页结果缓存在 SD 卡 `/books/.cache`（按书名 + 字号），书改了大小或修改时间会自动重排；改了排版规则就把 `reader.cpp` 里的 `LAYOUT_VER` 加 1。GBK 对照表 `main/gbk_table.inc` 由 `tools/gen_gbk_table.py` 生成。

EPUB（`main/apps/epub.cpp`）第一次打开时转成纯文本存进 `.cache/哈希.txt`（一段一行，章节标题行以 `\x01` 开头），书名、作者存 `.meta`，之后和 TXT 走同一套分页。解压用芯片 ROM 里自带的 tinfl，不占固件空间。目录优先读 NCX，没有再读 EPUB3 的 nav；目录标题和正文开头的标题重复时只留一个。改了转换规则就把 `epub.h` 里的 `CONV_VER` 加 1。

## 踩过的坑

- **屏幕条纹和拖影**：ESP-IDF 5.4 起，墨水屏数据脚 GPIO11/12 开机是开漏，M5GFX 0.2.15 没处理。已把 M5GFX 0.3.x 的修复移植到 `components/M5GFX/src/lgfx/v1/platforms/esp32/Bus_EPD.cpp`（搜「papers3 补丁」）。以后换 M5GFX 版本要留意。
- **局刷后灰色变成黑白噪点**：M5GFX 在 `epd_fast` / `epd_fastest` 模式下，画的时候就把灰色抖动成纯黑白。`ui::partBegin` 先用 quality 模式画，`partEnd` 再切到快刷波形。但快刷波形（`lut_fast` / `lut_fastest`）本身只驱动纯黑、纯白，1–14 级灰「不操作」：局刷里要显示灰色（灰字、灰底），得用 `epd_text` 或 `epd_quality`。数独填数就栽在这（帧缓冲里有数字，屏上看不到）。
- **缺字**：M5GFX 自带的 efontCN 只有 GB2312 范围的字，没有「粿」「—」。「粿」借 efontTW 的字形画，「—」用画线代替。阅读器里思源宋体没有的字先借 efontCN、再借 efontTW（按字号放大，有锯齿），都没有画方框。
- **破折号断开**：思源宋体的「—」比一个汉字窄、两边还留空，「——」中间会断。`gen_font.swift` 把 U+2014 / U+2015 改成正好一个字宽、左右不留空的横线。
- **SD 卡读得极慢**：`setvbuf(f, NULL, _IONBF, 0)` 关掉 FILE 缓冲后，这版 libc 只有 26KB/s（默认缓冲约 530KB/s）。阅读器改用 POSIX `open` / `read` 读进内部 RAM 的 32KB 缓冲。
- **开着 Wi-Fi 打不开书**：Wi-Fi 开着时内部 RAM 凑不出连续 16KB / 32KB（实测最大块 15KB / 31KB），EPUB 转换报「SD 卡写不进去」，读书缓冲没分到就「打不开这本书」。开机后台同步会让 Wi-Fi 开 60 秒，传书页也开着 Wi-Fi，很容易撞上。现在这几个缓冲分不到内部 RAM 就退回 PSRAM（慢一些），读书缓冲每次开书再试一次换回内部 RAM。
- **串口传文件丢数据**：USB-Serial-JTAG 驱动的接收缓冲满了会直接丢字节，没有流控。现在接收缓冲 8KB，电脑端每发一行等板子回执，最多 8 行在路上。偶尔还会丢一两行（提示「回执超时」），重传一次就好。
- **调试串口整个断掉**：插在 Mac 的某个口上时，偶尔开串口或烧录后 USB 双向全断（板子照常运行，复位也没反应），拔插线才恢复。换一个 USB 口后 10 轮压测没再出现，看来和固件无关。

## 已知限制

- 界面（首页、按钮等）仍用 efont；只有阅读器正文用思源宋体
- 大文件第一次打开要排版，约 4 秒 / MB（SD 卡 SPI 20MHz 是瓶颈）；EPUB 之前还要先转换，约 3 秒 / MB 文字（主要花在 SD 卡读写）。之后读缓存是瞬间
- EPUB 只取文字：图片不显示，表格拆成一格一段，加粗、斜体、注释链接没有样式；emoji 和字库外的生僻字画方框
- 「敲桌子」和「扣下」的阈值、方向还没在真机上调；陀螺仪 z 轴方向是按平放时的读数推断的
- 时钟：RTC 时间不对时只会用编译时间校一次，之后再接 Wi-Fi 对时

## 许可

原创代码采用 MIT。M5GFX、M5Unified 各自沿用上游许可。思源宋体及生成的字库遵循 [SIL OFL 1.1](fonts/src/SourceHanSerif-OFL.txt)。
