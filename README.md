# VisibleWeather

Windows 桌面天气卡片：原生 Win32 + Direct2D 自绘界面、系统托盘、随天气切换的桌面雨雪。**单个 `VisibleWeather.exe` 即可运行**。

## 特点

- **实时天气卡片**：当前温度 / 体感 / 天气现象 / 湿度 / 风速 / 气压 / AQI / 更新时间，未来 5 小时逐时，4 天逐日高低温与温度条；晴 / 多云·阴 / 雨 / 雪四套主题，逐时与逐日的小图标按各自天气类型着色，当前天气的主题色不变。
- **城市搜索**：点击左上角城市名，按汉字城市名、省份或 `city_num` 搜索内置 2566 条城市（热门城市 + 过滤）；支持鼠标、`↑↓`、`Enter`、`Esc`、`Backspace` 与系统输入法；记住上次选择的城市。
- **刷新**：点天气图标或 `F5` 手动刷新（保留旧数据并显示「刷新中…」）；自动刷新默认 30 分钟，可在 5–180 分钟间用 `−`/`+` 调整或点击数值直接输入。
- **系统托盘**：左键打开卡片；右键菜单：打开天气卡片 / 刷新天气 / 切换城市… / 设置 / 桌面雨雪 ▸ / 退出；托盘图标可选 当前温度（数字+℃）/ 天气状况（晴·云·雨·雪图标）/ 应用图标。
- **桌面雨雪**：设置「桌面雨雪」或托盘菜单四选一——不显示 / 雨 / 雪 / 跟随天气；叠加层挂在壁纸层（图标之后、窗口之下），点击穿透。
- **设置**：卡片出现位置（右下 / 中央）、开机自启动、启动方式（静默启动 / 弹窗卡片，对开机自启动和直接双击运行都生效）。
- **单文件、低占用**：应用图标、SVG 几何与城市表全部内嵌进 exe；没有常驻动画，仅在当前显示雨/雪时叠加层线程以约 30fps 运行。

![主界面](docs/screenshots/real_beijing.png)

![多云主题](docs/screenshots/real_chengdu.png)

## 技术实现

- **界面**：纯 Win32，无第三方运行时。`WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU` + `WS_EX_LAYERED` 分层窗口；整张卡片（圆角、半透明、阴影）用 Direct2D 软件光栅画进 32 位 DIB，`UpdateLayeredWindow` 上屏；文字用 DirectWrite（Segoe UI Light + Microsoft YaHei UI）；只在状态变化时重绘。
- **图标**：`icon/*.svg` 在运行时解析 `path` 为 `ID2D1PathGeometry` 并按天气类型用渐变填充；应用图标 `clouds-and-sun.ico` 为浅色圆角方形底 + 多尺寸（16–256）。
- **数据**：WinHTTP 工作线程同步 GET 小米天气接口（约 11KB/次，固定 `sign`），完成后 `PostMessage` 回 UI 线程；自带极简 JSON 解析器；天气码表 `kWeatherCodes` 映射中文名与图标归类。
- **托盘**：`Shell_NotifyIconW`；温度文字与天气图标由 Direct2D 画到 `SM_CXSMICON` 尺寸的 32 位 DIB，`CreateIconIndirect` 生成 HICON（温度：白字 + 深色描边；天气：自身配色 + 深色轮廓）。
- **桌面雨雪**：叠加层跑在独立线程（自己的消息循环、窗口、33ms 定时器与全屏 DIB）；UI 线程只通过原子变量 + `PostMessage` 告知当前模式，因此点击/拖动卡片不影响动画；挂在隐藏 `WorkerW` 下，带看门狗（Win+D、Explorer 重启、分辨率变化自愈）；非雨雪模式即停定时器并释放 DIB。
- **单文件**：`src/VisibleWeather.rc` 用 `windres` 嵌入资源——`101 ICON` 应用图标、`201–205 RCDATA` 五个 SVG、`301 RCDATA` 城市表；代码优先读内嵌资源，缺失时才回退到 exe 旁的 `icon/`、`data/` 文件。
- **配置**：`%APPDATA%\VisibleWeather\city.txt`（城市）与 `settings.txt`（`refresh`、`tray`、`launch`、`pos`、`effect`）；开机自启动读写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` 的 `VisibleWeather` 值。

## 目录结构

```
VisibleWeather.exe        单文件可执行（运行时不需要其他文件）
src/main.cpp              全部源码
src/VisibleWeather.rc     资源脚本（图标 101、SVG 201–205、城市表 301）
icon/                     构建期图标源：5 个 SVG + clouds-and-sun.ico（应用图标，多尺寸）
data/cities.tsv           构建期城市表（嵌入 exe）
data/xiaomi_weather.db    城市数据库源文件（重新生成 cities.tsv 用）
tools/build_cities.py     xiaomi_weather.db → data/cities.tsv
tools/build_icon.py       生成/重建 clouds-and-sun.ico（有 clouds-and-sun.png 时从原图做圆角；否则用现有 ico 重建多尺寸。需 Pillow）
docs/XiaomiWeather.md     小米天气接口字段说明
docs/screenshots/         README 的两张截图
README.md
```

## 构建

w64devkit（MinGW-w64 g++ + windres），在项目根目录执行：

```
python tools\build_cities.py      # 可选：由 data/xiaomi_weather.db 重新生成 data/cities.tsv
python tools\build_icon.py        # 可选：重建 icon/clouds-and-sun.ico（需 Pillow）
windres -O coff -i src/VisibleWeather.rc -o VisibleWeather.res
g++ -std=c++17 -O2 -municode -mwindows -finput-charset=UTF-8 -fexec-charset=UTF-8 ^
    src/main.cpp VisibleWeather.res -o VisibleWeather.exe ^
    -ld2d1 -ldwrite -lwindowscodecs -lole32 -luuid -lgdi32 -luser32 -lshell32 -lwinhttp -limm32 -ladvapi32 ^
    -static-libgcc -static-libstdc++
del VisibleWeather.res
```

`windres` 在编译时读取 `icon/` 与 `data/cities.tsv` 并嵌入 exe；改图标或城市库后需重新执行以上两步。

## 运行

```
VisibleWeather.exe                         # 启动（默认北京；选过城市则沿用上次）
VisibleWeather.exe --city 101020100        # 本次启动指定城市（不写入保存的设置）
VisibleWeather.exe --export out.png [--city 101020100] [--dpi 192]   # 拉取一次并导出静帧 PNG，不显示窗口
```

- 点击左上角城市名切换城市；城市名右侧齿轮（或托盘右键「设置」）打开设置。
- 点击天气图标或 `F5` 手动刷新。
- 托盘左键打开卡片；卡片 `×`、`Esc` 或关闭窗口都是隐藏到托盘，**退出用托盘菜单「退出」**。
- 分发时只需拷贝 `VisibleWeather.exe`。

## 已知限制

- 小米天气为非官方接口且 `sign` 固定，随时可能失效或改字段；失败时卡片显示原因并可重试。
- 城市搜索只匹配库内汉字名、省份和 `city_num`，没有拼音索引；中文输入依赖系统输入法。
- 桌面雨雪只区分 雨 / 雪 / 不显示，未按降水强度分级；未做被全屏窗口遮挡时暂停；全屏软件渲染约 30fps 有一定 CPU 占用。
- 开机自启动记录的是当前 exe 完整路径，移动或改名 exe 后需重新开关一次「开机自启动」。
- 卡片位置按主屏工作区计算；无磁盘天气缓存、多城市列表。
