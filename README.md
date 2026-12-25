# GirdeniaAcorn

面向 RG DDS 的《新超级马力欧兄弟 U 豪华版》Android 双屏适配。基于 [gminustwo/Reluxe v0.0.3](https://github.com/gminustwo/reluxe/releases/tag/v0.0.3)，保留上游提交历史和 [MIT 许可](LICENSE)。感谢 Reluxe 及其上游贡献者。

- 上屏适配掌机画幅和动态视角，下屏承载标题、选档、角色选择、大地图、关卡进度与储备道具。
- 适配任天堂键位、触控、振动、音频和 Adreno 渲染。双摇杆同时按下不再打开 Reluxe 设置，仍可通过 Back + Start 或 F1 进入。
- 本仓库只发布移植源码与构建工具。游戏文件、重编译生成的游戏库、提取的贴图、中文字体、额外驱动及存档均需自行准备。请勿上传含游戏资源的本地构建产物。

## Girdenia Home 卡片

U 豪华版的代号为 `AcornU`，目标包名为 `io.github.reluxe`。Gradle 在 preBuild 前运行 `tools/android/home_card.py`，可通过 `PYTHON` 指定 Python 3。

近期更新调整了冒险提示、岔路口关卡信息、进关转场和储备道具显示，并调整 Android 音频缓冲和帧调度。更新本体时请同步构建对应的运行库。

将环境变量 `GIRDENIA_CARDS` 设为本机素材根目录的绝对路径，也可以在用户目录的 `.girdenia/cards-root.txt` 中写入这条路径（UTF-8）。环境变量优先。每款游戏的目录结构为 `<根目录>/<代号>/girdenia/`，只读取 `card.json`、`icon.png`、`upper.png`、`scene.json` 和 `sound.wav`。请将素材留在源码树外。

构建会在签名前把这五个文件写入 APK 的 `assets/girdenia/`。未配置素材根目录时沿用普通构建。配置后若文件缺失、包名不匹配或超出桌面读取上限，打包会报错。固定三维标题采用 format 2 单帧场景，轨道设置 `billboard: true`，不设旋转支点。可用 `jar tf game.apk` 检查路径。

## RG DDS 构建说明

先按下方上游 Android 文档准备 SDK、NDK、JDK 和依赖，使用 GNU Make 4.3 或更新版本。为构建用的 Python 安装 Pillow 和 texture2ddecoder。执行 `tools/android/apk.sh` 前可设置以下环境变量。

| 变量 | 用途 |
| --- | --- |
| `RGDDS_DUMP` | 本地中文版 dump 根目录，包含 romfs。用于生成下屏素材和橡栗图标 |
| `RGDDS_FONT` | 本地中文字体文件路径 |
| `RG_A22_LIBS` | 可选的本地 Adreno 驱动及加载库目录，文件名见 apk.sh |

APK 和游戏代码库需要配套。请按上游流程从自己的游戏文件生成 `reluxegame.so` 并部署。下方发行版链接和下载徽章均指向上游 Reluxe。

---

# Reluxe

[![release](https://img.shields.io/github/v/release/gminustwo/reluxe?filter=v%2A&sort=semver&display_name=tag&label=release&color=orange)](https://github.com/gminustwo/reluxe/releases/latest)
[![downloads](https://img.shields.io/github/downloads/gminustwo/reluxe/total?label=downloads&color=brightgreen)](https://github.com/gminustwo/reluxe/releases)
[![Discord](https://img.shields.io/discord/1576040809227227343?label=Discord&logo=discord&logoColor=white&color=5865F2)](https://discord.gg/AxmxK2dmRR)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-support-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/rengar)

**Reluxe** runs *New Super Mario Bros. U Deluxe* (Nintendo Switch, 2019) natively on Windows, Linux and the Steam Deck. The game's code - 32-bit
ARM - is statically recompiled to run on the computer's processor, and its NVN graphics run on Vulkan.

Chat and news: the project's Discord server, https://discord.gg/AxmxK2dmRR (also **Discord** on the start screen). Bug
reports go on [Issues](https://github.com/gminustwo/reluxe/issues), feature requests on
[Discussions](https://github.com/gminustwo/reluxe/discussions/categories/feature-requests).

> [!NOTE]
> **No game files are included.** You need your own copy of New Super Mario Bros. U Deluxe for Nintendo Switch,
> version **1.0.0** (the game never had an update), dumped from your own console. Nothing from the game is in this
> repository or in the release downloads; the game is recompiled on your PC from your files the first time you set
> it up.

> [!IMPORTANT]
> **Bug reports:**
>
> Use the **Bug report** form on [Issues](https://github.com/gminustwo/reluxe/issues/new/choose) and attach the log of
> the run where the problem happened: each start writes a new one in the `user\logs` folder next to `reluxe.exe` (on
> Linux and the Steam Deck, `user/logs` next to the AppImage), named by its date and time
> (`reluxe_2026-12-14_19-30-05.log`). [Reporting a problem](#reporting-a-problem) says more.

## Features

- New Super Mario Bros. U Deluxe and New Super Luigi U, Challenges, Boost Rush and Coin Battle: the whole game, as it
  is on the Switch
- 60, 90, 120, 144, 165 or 240 frames per second (F1 menu, Video tab: Frame rate). The game itself still runs at its
  own 60 steps a second, so its speed, physics and timing stay the Switch's: the frames in between show the camera,
  the characters and the HUD partway to the next step
- Any resolution up to 8K: the whole picture is drawn at your display's resolution (Match display), or at a share
  of it, or at a fixed height; anisotropic texture filtering; SMAA or FXAA; AMD FSR 1 when drawing below the
  display's resolution; V-Sync off, mailbox, FIFO or FIFO relaxed
- A Steam Deck's 16:10 screen filled: the game keeps its whole height and a little of its sides is left off, nothing
  stretched; the HUD and menus keep their shape and move out to the screen's top and bottom (in Steam's Game Mode it
  starts fullscreen). Original 16:9, with bars, is an option. Wider screens (21:9, 32:9) show the game at 16:9 with bars
- HDR: the bright parts of the world - the sun on the clouds, fire, lava, glints - go past paper white up to your
  display's peak, while the HUD stays at its own white; peak, paper white and HUD brightness settings
- Gameplay tab: save after every course (on by default; the game saves as it does after a tower or castle), retry
  after losing a life (straight back into the course after the wipe, without the map), and the mid-air spin on the jump
  buttons off by default (A or B pressed again in the air no longer spins; R and ZR still do)
- Co-op for two to four players on one computer: connect a controller for each player and press any button on it, then
  choose how many are playing after picking a save file (or pause and pick Change Players). With one controller, the
  keyboard can be player 2 (Controls tab: Keyboard plays as). If a controller disconnects, the game waits for it
- Online co-op for two to four players, each on their own computer, through a private relay: with friends and a room
  code, or in a public room with whoever is there. See [Online co-op](#online-co-op)
- Button prompts that match your controller (Xbox, PlayStation, Nintendo or keyboard), drawn in the game's style, and
  every button rebindable from the Controls tab, each with the action it does in the game
- Blue Toad and Yellow Toad on the character select: a button over one Toad's card picks the other (Y, Triangle or a
  click)
- Every language the game has text for, Portuguese and Russian included (Controls tab: Language)
- Cheats tab: infinite lives (99, kept) and a course timer that stands still; Atmosphere cheat files from mods
- Emulator mods (F1 menu, Mods tab): game file (RomFS) mods made for Ryujinx / yuzu or a modded Switch, and
  texture mods (PNG or DDS) with a texture dump to make them from
- Save import: the start screen lists the saves Ryujinx, yuzu, suyu, Sudachi, Citron, Eden and torzu keep on this
  computer
- Fast-forward (the right stick pressed in, or the key left of 1), with its speed in the Gameplay tab
- Shaders built ahead of time, so nothing hitches the first time it's drawn
- A clean start screen: the game starts only from **Play** (or straight away with `--play`); Settings, setup and the game
  files from there. Settings (there and in the F1 menu) is set in the game's own lettering, read from your game files
- Report a bug from inside Reluxe (F1 menu: Report a bug): your answers and the log go to
  [Issues](https://github.com/gminustwo/reluxe/issues) under your own GitHub account
- Portable: everything it writes stays in its own folder

## Requirements

- **Windows:** Windows 10 or 11, 64-bit
- **Linux and Steam Deck:** a 64-bit x86 Linux with glibc 2.35 or newer (Ubuntu 22.04 or newer; a Steam Deck's
  SteamOS is fine), and its Vulkan driver (Mesa's RADV on AMD, NVIDIA's own)
- A graphics card with a Vulkan 1.3 driver (any current NVIDIA, AMD or Intel driver). A 64-bit x86 CPU with SSE4.2;
  AVX2 (2013 or newer) runs the game code faster
- 8 GB of RAM, and about 4 GB of disk once set up (the game files and the recompiled game)
- Your own New Super Mario Bros. U Deluxe game files, version 1.0.0, **extracted**: a folder holding `exefs` and
  `romfs` (in Ryujinx: right-click the game, Extract Data -> ExeFS, and again -> RomFS), or a
  [`.nup`](https://github.com/a55uka/nup) file of your dump. Reluxe never asks for keys.

## Getting started

### Windows

1. Download `Reluxe-<version>-windows.zip` from [Releases](https://github.com/gminustwo/reluxe/releases) and extract
   it somewhere you can write to (e.g. Documents or a games folder - not Program Files).
2. Run `reluxe.exe`. The start screen asks for your game files: choose the folder that holds `exefs` and `romfs` (or
   your `.nup` file), then **Set up**. It copies what it needs and recompiles the game on your PC. This happens once
   and takes a few minutes. **Use all processor cores**, above **Set up** (on by default), recompiles on every core
   of your CPU; if setup fails, or your PC freezes or restarts during it, turn it off (it's also in Settings >
   Prelaunch).
3. Press **Play**.

### Linux and Steam Deck

1. Download `Reluxe-<version>-linux-x86_64.AppImage` from [Releases](https://github.com/gminustwo/reluxe/releases)
   and put it in a folder of its own (e.g. `~/Games/Reluxe`): its game files, saves, settings and logs go next to it.
2. Make it executable (Properties > Permissions > "Is executable", or `chmod +x Reluxe-*.AppImage`) and run it. Setup
   is the same as on Windows.
3. Steam Deck: in Desktop Mode, add the AppImage to Steam (Add a Non-Steam Game) to play it in Game Mode, where it
   starts fullscreen and fills the Deck's 16:10 screen. [docs/linux.md](docs/linux.md) has more.

Everything Reluxe writes - game files, saves, settings (`reluxe.ini`), logs - stays in its own folder: saves and
logs in `user` next to `reluxe.exe` or the AppImage.

### Updating

The start screen checks for a new version and offers it: **Update now** downloads and installs it in place - your
shortcuts (Steam, Playnite) keep working; on Linux the AppImage replaces itself - and Reluxe restarts by itself. Your game files, saves and settings stay; if
the new version needs the game code built again, the start screen does that from the game files already there. The
check only asks GitHub for the newest release; turn it off in Settings > Prelaunch (Check for updates).

### Online co-op

Two to four players, each on their own computer (Windows, Linux and Steam Deck can play together), in the same course
as if you shared a couch. Everyone needs the same version of Reluxe and their own copy of the game.

1. The host opens **Online co-op** on the start screen, picks **Create a room** and sends friends the six-character code.
2. Friends open **Online co-op**, type the code under **Join a room** and press **Join**.
3. Once everyone is in the list, the host presses **Start game**. Player 1 (the host) goes through the menus and picks
   how many are playing; everyone picks a character and plays with their own controller or keyboard.

- **Public rooms:** **Join any public room** puts you in the public room with the most players that still has space. To
  host one, turn on **Public room** before you create the room: anyone with Reluxe can join it then, and they see your
  name. It's off by default: only players you give the code to can join.
- **Saves:** the game uses the host's save, and the host keeps the progress. Everyone else plays on a copy: their own
  save isn't touched.
- **Settings:** the host's Gameplay settings, Cheats tab switches and language count for everyone. Video settings are
  each player's own, but the picture is 16:9 at most (16:10 on a Steam Deck), so that everyone's game is the same one.
  Fast-forward, cheat files and mods that change the game's files are off; texture mods stay on.
- **Private relay** (on by default): everything goes through a relay, so players never see each other's internet
  address, and there are no ports to open. Turned off, Reluxe connects straight to the other player when it can, which
  can be quicker but shows them your address. If either of you has it on, the relay is used.
- **How it works:** every computer runs the whole game, and only the players' button presses travel between them. Your
  own presses wait a few frames so that they arrive everywhere in time; Reluxe keeps that as short as the connection
  allows (Settings > Controls > Online input delay). One computer that can't keep up slows the game down for everyone.
- Nobody can join once the game has started. If a friend drops out, the others play on; if the host leaves, the session
  ends.

### Starting from a launcher (Playnite, Steam, ...)

`--play` starts Reluxe without its start screen, for a game launcher's shortcut (Playnite: the game's Actions;
Steam: Properties -> Launch Options): it builds the shaders and goes straight into the game. Until the game files are
set up, it opens the start screen as usual.

**Reluxe's own menu** (graphics, controls, audio, cheats, quitting): **F1**, or on a controller Back + Start. Fullscreen: F11 or Alt+Enter. Screenshot: F12, or a controller's Capture / Share button; they go
in the `screenshots` folder next to the program.

## Reporting a problem

The quickest way is from Reluxe itself: **Report a bug** in the F1 menu (or in Settings on the start screen) asks the
form's questions, fills in your setup, and sends the report to [Issues](https://github.com/gminustwo/reluxe/issues)
with the log of the run you pick - this run's, or the run before's after a crash. You sign in with your GitHub account
(a code to enter at github.com/login/device), so the report is yours: GitHub tells you of replies, and you can add
screenshots there. In the log it sends, your home folder is written as `%USERPROFILE%`.

Or open an issue on the [Issues](https://github.com/gminustwo/reluxe/issues/new/choose) page and pick **Bug report**:
the form asks for what helps. Please check the open issues first, and report one problem per issue. What to have at
hand:

- **The version**: in the lower right corner of the start screen. A newer version may already fix it: the start
  screen offers it.
- **What happened and where**: the world and course (or the world map, menu, cutscene or start screen), the moment,
  whether it happens every time, and how to get there.
- **The log (required)**: a bug report needs the log of the run where the problem happened. Each start of Reluxe
  writes a new log in the `user\logs` folder next to `reluxe.exe` (Linux and Steam Deck: `user/logs` next to the
  AppImage), named by the date and time it started
  (`reluxe_2026-12-14_19-30-05.log`), and keeps the newest 10, so starting it again doesn't overwrite the one you need:
  attach the one from the run with the problem. Drag it into the issue. It notes your build, your PC and graphics
  card, your settings and what you change, each course you enter, the frame rate, and how the run ended, each line
  with the time. Nothing leaves your PC unless you attach it, and your home folder is written as `%USERPROFILE%` (`~` on
  Linux), so your user name isn't in it.
- **Your setup**: the controller (and whether you start Reluxe through Steam or another launcher), your display,
  aspect ratio and frame rate, HDR, mods or a texture pack, your CPU and graphics card.
- **A screenshot or a short video** for anything you can see.
- **For a problem in online co-op**: the logs of both the host and the player it happened to, if you can get them. No
  addresses or whole room codes are in them.
- **Your save** can help too: zip up the `save` folder under `user`.

Ideas and feature requests go on
[Discussions > Feature Requests](https://github.com/gminustwo/reluxe/discussions/categories/feature-requests) instead,
where others can upvote them; if someone asked already, upvote theirs.

## Building from source

[docs/BUILD-windows.md](docs/BUILD-windows.md) has the tools (MSYS2's UCRT64 clang, Python 3.12). With the game's
files in `extracted/reluxe/` (`exefs` and `romfs`):

    tools/build_netdeps.sh windows   # once: online co-op's libraries (without them: no online co-op)
    make gen        # the game's C code from your exefs (tools/gen32.py), about a minute
    make -j12       # build/reluxe.exe and the game code library, build/reluxe/reluxegame.dll
    build/reluxe.exe    # the start screen; --play goes straight into the game

`generated/`, `extracted/` and `build/` stay out of the repository: they hold the game's code and data.

## Credits

- Reluxe is built on [Spaceship](https://github.com/gminustwo/spaceship), the Pikmin port (its 32-bit ARM recompiler
  and runtime), which comes from [PrimeRecomp](https://github.com/gminustwo/primerecomp) (MIT), itself a fork of
  [LAS Recomp](https://github.com/peiikai/LASRecomp) (MIT).

## Legal

Reluxe is a fan project. It is not affiliated with, endorsed by or sponsored by Nintendo. *New Super Mario Bros. U
Deluxe*, *New Super Luigi U* and *Mario* are trademarks of Nintendo. No game files, game code, assets or fonts are
included - not in this repository and not in release builds. You must provide your own legally obtained copy of the
game.

## License

Reluxe's code - LAS Recomp's, PrimeRecomp's, Spaceship's and the changes made for New Super Mario Bros. U Deluxe - is
open source under the [MIT License](LICENSE). Third-party components keep their own licenses: Dear ImGui (MIT), Vulkan
Memory Allocator (MIT), SMAA (MIT), AMD FSR 1 (MIT), AMD's FSR API headers (MIT), bcdec (MIT), miniz (MIT), zstd (BSD),
code ported from Ryujinx (MIT), the Baloo 2 and Inter fonts (SIL OFL 1.1), SDL 3 (zlib), FFmpeg (LGPL 2.1+, linked dynamically),
shaderc (Apache 2.0), online co-op's libdatachannel and libjuice (MPL 2.0), usrsctp (BSD), plog (MIT) and Mbed TLS
(Apache 2.0) - linked statically, their texts and sources in the `licenses` folder -, the Zig compiler (MIT; its LLVM / Clang / LLD: Apache 2.0 with LLVM exceptions) and the game
code generator helper's bundled libraries (Capstone: BSD; Unicorn: GPL 2.0 - the helper is a separate program the
setup runs; python-lz4: BSD). The license covers Reluxe's code only - it grants nothing for Nintendo's game, which you
must supply yourself.
