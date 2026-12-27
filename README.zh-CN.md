# Ninecraft

[English](README.md) | **简体中文**

把 Minecraft 便携版（Pocket Edition）原生的 `libminecraftpe.so` 跑在桌面系统上的
启动器。本分支在此基础上更进一步：**同一个 `ninecraft.exe` 可以运行 0.1 到 0.16.2
的全部版本**。引擎不会被重新编译——exe 只负责映射你指定的那一版、解析它的符号，
并在运行时把"假设自己在手机上"的部分改掉。

0.15.10 的主菜单。右下角的版本号是读引擎自报的，不是编译期写死的常量——同一个
exe 指向别的版本目录，那里就会显示 `v0.16.2`、`v0.13.2` 或对应的版本号：

![0.15.10 主菜单](screenshots/0.15.10-menu.png)

同版本进入世界后：

| | |
|---|---|
| ![创造模式](screenshots/0.15.10-creative.png)<br>*0.15.10 新建世界，创造模式* | ![生存模式](screenshots/0.15.10-survival.png)<br>*0.15.10 生存模式——血条、饥饿条与快捷栏* |
| ![地形](screenshots/0.15.10-terrain.png)<br>*0.15.10 生成的地形：河流与峭壁* | ![选项页](screenshots/0.13.2-options.png)<br>*0.13.2 图形选项页* |

## 这个分支做了什么

- 单文件覆盖全版本：启动时读引擎自报的版本号选择行为，不再需要每个版本一个 exe。
- 0.12 – 0.16 走符号级兼容层（这些 Android x86 包保留了导出符号），不再只依赖硬编码偏移。
- 给纯触屏引擎补上桌面输入：鼠标视角、滚轮换物品栏、WASD/空格/Shift、可输入中文的
  聊天框、滚轮滚菜单。
- 全版本读写 `options.txt`，包括控制方式开关（`ctrl_usetouchscreen`），触屏 UI 与
  键盘鼠标 UI 可自由切换。
- 界面文字用 APK 自带的 `.lang` 表；资源包里没有语言文件的版本，由内置回退层补上。
- 音频走这些版本实际使用的 FSB5 音库，替代缺失的 FMOD 运行时。

## 运行前提

需要**未加密的便携版 APK 内容**（与原版 Ninecraft 支持的版本一致）。每个版本准备一个
目录，结构如下：

```
<版本>/
  lib/x86/libminecraftpe.so      # 引擎，32 位 x86
  assets/                        # 取自 APK
  res/                           # 取自 APK
```

`tools/extract.sh <文件.apk>` 会把 `assets/`、`res/`、`lib/` 解到当前目录，正好是这个
结构。

## 运行

```
ninecraft.exe --game <版本目录> --home <存档目录>
```

| 参数 | 含义 |
|---|---|
| `--game <目录>` | 存放 `lib/x86/libminecraftpe.so`、`assets/`、`res/` 的目录 |
| `--home <目录>` | `options.txt` 与 `games/` 存档所在目录（默认用版本目录） |

不带参数时在 exe 自身目录查找。首次启动会生成 `options.txt`，控制方式、界面缩放、
语言、视距都存在这里，因此每个版本会记住你给它的设置。

## 版本支持情况

| 版本 | 状态 |
|---|---|
| 0.1 – 0.11.1 | 可玩。输入、界面与音频遵循早期桌面版行为，也是后续版本对齐的参照。 |
| 0.12.1 – 0.13.2 | 可玩。语言屏、创建世界、触屏/桌面切换、滚动均由符号层接管。 |
| 0.14.x | 可玩；0.14.3 是验收基线（桌面 UI、进服务器、选项读写全通过）。 |
| 0.15.x、0.16.x | 能进世界并正常渲染。剩余工作是这两个分支的界面细节（个别界面、滚动手感、音频边界情况）。 |

比 0.1 更老、或 `libminecraftpe.so` 被剥掉导出符号的包不在范围内——补丁层需要符号
作为落点。

## 编译

### Windows —— MinGW32（发布用的成品就是这条链）

需要 MinGW32（或 LLVM-MinGW）、CMake、Python、Git；装完 Python 后执行
`pip install jinja2`。

```
.\compile.bat
```

产物：`build-win32\ninecraft\ninecraft.exe`。

### Windows —— Visual Studio 2022 生成工具

```
.\compile-msvc.bat
```

产物：`build-win32\ninecraft\Debug\ninecraft.exe`。

### Linux

```
make build-i686     # x86_64 主机，编 32 位目标
make build-arm      # armhf 目标
```

产物：`build-i686/ninecraft/ninecraft` 或 `build-arm/ninecraft/ninecraft`。
Debian/Ubuntu、Arch、Alpine、Fedora 的依赖就是常见的 32 位 X11/OpenAL/GL 开发包，
外加 `python3-jinja2`。

### Nix

```
nix --extra-experimental-features "nix-command flakes" shell --impure
```

## 目录结构

```
CMakeLists.txt          顶层构建：glad、zlib、ancmp、SDL2、ninecraft
compile.bat             MinGW32 构建脚本
compile-msvc.bat        Visual Studio 2022 构建脚本
Makefile                Linux i686 / arm 交叉构建
cmake/                  交叉编译工具链
ninecraft/
  include/              公共头文件（adapter、版本号、gfx、audio、input）
  src/
    main.c              入口、参数处理、帧循环、宿主输入
    compat_extra.c      逐版本兼容层（输入、界面、本地化、选项）
    probe_patch.c       符号探测与被加载引擎的代码补丁
    adapter.c           版本表：每个构建的偏移与能力
    platform_modern.c   新版本的 AppPlatform 实现
    gfx/                EGL/GLES 到桌面 GL 的桥
    audio/              FSB5 解码与 FMOD 垫片
    input/              键盘、鼠标、多点触控
    android/            引擎需要的 bionic 组件（字符串、向量）
    patch/              detour 辅助
    mods/               可选的进程内 mod
  tests/                adapter 自检
tools/                  APK 解包、LAA 标记
stb/ zlib/ glad/ ancmp/ SDL/    内置的第三方源码
```

## 调试开关

成品里带了一批默认关闭的诊断开关，只在追某个版本的问题时才有用，常用几个：

| 变量 | 作用 |
|---|---|
| `NINE_FPS` | 打印帧计数 |
| `NINE_PROF` | 每帧耗时拆分（update / render / tail） |
| `NINE_NOI18N` | 保留引擎自己的翻译路径 |
| `NINE_LOCDBG` | 追踪本地化查表 |
| `NINE_WHEELDBG` | 追踪菜单里的滚轮换算 |
| `NINE_UI_SCALE` | 强制界面缩放 |
| `NINE_NOHOOKS` | 跳过全部 detour（排查崩溃时用来二分） |

## 第三方代码

SDL2（zlib 许可）、zlib、stb、glad、ancmp 已内置在本仓库，克隆后无需 submodule 即可
编译。**引擎二进制不包含在内**，请自备 APK 文件。

## 许可与致谢

MIT，见 [LICENSE](LICENSE)。原版 Ninecraft 由 MFDGaming 与 MCPI-Revival 贡献者完成；
本分支的多版本补丁层、桌面输入与音频垫片是在其之上的追加工作。Minecraft 是 Mojang 的
商标，本仓库不分发任何游戏资源。
