# 在 macOS（Apple 芯片）上构建并运行太阳神三国杀

本仓库可在 Apple Silicon Mac（M1/M2/M3/M4…）上原生（arm64）构建 QSanguosha，
生成一个可以双击打开的 `QSanguosha.app`。构建由一个脚本 `scripts/build-macos.sh` 完成。

> 与原版的唯一功能差异：发动技能时的全屏动画（原 QtQuick 1 实现）不再显示，
> 其余玩法与界面保持不变。

## 一、准备（只需做一次）

1. **Xcode 命令行工具**：在「终端」里运行
   `xcode-select --install`
   如果提示已经安装，就跳过这一步。
2. **Homebrew**：如果还没有，按 <https://brew.sh> 首页的一行命令安装，
   安装结束后按它打印的 “Next steps” 把 brew 加入 PATH，然后**新开一个终端窗口**。
   （构建脚本不会自动安装 Homebrew，缺少时会提示并退出。）

Qt、CMake、SWIG、FreeType 不需要手动装，脚本会通过 Homebrew 自动安装缺少的部分。

## 二、构建（一行命令）

```bash
git clone https://github.com/AyumiHanayaki/QSanguosha-mac-arm64.git ~/QSanguosha-mac-arm64 && cd ~/QSanguosha-mac-arm64 && bash scripts/build-macos.sh
```

已经克隆过的话：

```bash
cd ~/QSanguosha-mac-arm64 && git pull && bash scripts/build-macos.sh
```

- 第一次运行要下载 Qt 等依赖并编译，可能需要 10～30 分钟；之后再运行是增量编译，快很多。
- 成功时最后会显示 `==> Done`，并列出 app 的两个位置：构建产物 `dist/QSanguosha.app`，以及自动安装后的位置（通常是 `/Applications/QSanguosha.app`）。
- 全部输出同时保存在仓库根目录的 `build-macos.log`。**失败时**脚本会打印日志最后 50 行并以非零码退出——请把 `build-macos.log` 整个文件发回来。
- 选项：`--clean` 删除旧的编译目录、从头构建；`--no-install` 只检查依赖、不执行 `brew install`；
  `--skip-install` 只生成 `dist/QSanguosha.app`，不拷到「应用程序」文件夹。
- 脚本可以重复运行：失败不会留下半成品，`dist/QSanguosha.app` 只在完整构建并签名后才被替换。

### 自动安装到「应用程序」

构建成功后，脚本会自动把 app 安装到 `/Applications/QSanguosha.app`（替换旧版；`dist/` 里的产物保留）：

- 新版先完整拷到同目录的临时名，拷贝成功后才换掉旧版；中途失败时旧版保持原样。
- **游戏正在运行时不会替换**：脚本提示后跳过安装（构建仍算成功）。退出游戏（⌘Q）后重跑脚本即可，
  或按提示手动 `ditto dist/QSanguosha.app /Applications/QSanguosha.app`。
- `/Applications` 不可写时（例如非管理员账户），改装到 `~/Applications/QSanguosha.app` 并提示；脚本不会使用 `sudo`。
- 安装结果（成功位置／跳过／失败原因）显示在结尾 `Installed app:` 一行。

## 三、打开游戏

构建脚本已自动安装到「应用程序」，直接从启动台或访达 →「应用程序」打开，或在终端：

```bash
open /Applications/QSanguosha.app
```

（如果安装被跳过或装到了 `~/Applications`，以脚本结尾 `Installed app:` 显示的位置为准；
也可以直接打开构建产物 `open dist/QSanguosha.app`。）

### 如果 macOS 提示「无法打开」/「无法验证开发者」

本机自己编译的 app 通常可以直接打开。如果 app 是从别处拷来的（例如通过 AirDrop、网盘、
压缩包传到这台 Mac），系统会给它加上「隔离」标记，首次打开会被 Gatekeeper 拦下。处理方法任选其一：

- **方法 A（图形界面）**：先双击一次（会被拦），然后打开「系统设置 → 隐私与安全性」，
  在页面下方找到关于 QSanguosha 的提示，点「仍要打开」，再输入密码确认。
  （较旧的 macOS 上也可以在访达中按住 Control 点按 app →「打开」→「打开」。）
- **方法 B（终端）**：去掉隔离标记后再打开
  ```bash
  xattr -dr com.apple.quarantine /Applications/QSanguosha.app
  ```
  （路径换成 app 实际所在位置。）

## 四、文件放在哪里

| 内容 | 位置 |
|---|---|
| 游戏数据（图片、音效、Lua 脚本、字体…） | `QSanguosha.app/Contents/Resources/` |
| 设置（原 Windows 版的 config.ini） | `~/Library/Preferences/` 下名字含 `QSanguosha` 的 `.plist` 文件 |
| 自动保存的对局记录 | `~/Library/Application Support/QSanguosha/record/` |

对局记录和设置都不在 app 里，重新构建、替换或删除 `QSanguosha.app` 都不会影响它们。
菜单里的「录像回放」「录像转换」「对局分析」打开文件时，默认定位到上面的对局记录目录（「录像回放」「录像转换」在你选过一次文件后会改为记住上次的目录）。
在 Finder 里打开：按 ⇧⌘G，粘贴 `~/Library/Application Support/QSanguosha/record`。

## 五、常见问题

| 现象 | 原因 / 处理 |
|---|---|
| `ERROR: Homebrew is not installed` | 按上面第一节安装 Homebrew，并新开终端窗口。 |
| `ERROR: Xcode Command Line Tools are not installed` | 运行 `xcode-select --install`，装完重跑脚本。 |
| `This shell runs under Rosetta` | 终端被设成「使用 Rosetta 打开」。在访达 → 应用程序 → 实用工具 → 终端 → 显示简介，取消勾选后重开终端。 |
| `Homebrew prefix is /usr/local` 警告 | 装的是 Intel 版 Homebrew，无法构建 arm64 程序。请按 brew.sh 安装原生版（位于 `/opt/homebrew`）。 |
| `brew install` 失败 / 很慢 | 网络问题居多。可先单独运行 `brew update`、`brew install qt cmake swig freetype` 看具体报错；`brew doctor` 可检查 Homebrew 自身问题。 |
| CMake 报 `Could not find a package configuration file provided by "Qt6"` | 运行 `brew reinstall qt` 后重跑脚本。 |
| 编译报错 | 运行 `bash scripts/build-macos.sh --clean` 从头再试一次；仍失败请发回 `build-macos.log`。 |
| 构建日志里有 `still reference Homebrew paths` 警告 | app 在本机能正常运行，但拷到没装 Homebrew 的 Mac 上可能打不开。请发回日志。 |
| 构建日志里有 `No FFmpeg multimedia plugin` 警告，游戏没有声音 | 游戏音效是 .ogg 格式，需要 Qt 的 FFmpeg 多媒体后端。请发回日志。 |
| 结尾显示 `Installed app: SKIPPED: QSanguosha was running` | 构建时游戏开着。退出游戏后重跑脚本（增量构建很快），或手动 `ditto dist/QSanguosha.app /Applications/QSanguosha.app`。 |
| 结尾显示 `FAILED: could not replace /Applications/QSanguosha.app`，或 `Operation not permitted` | macOS 不允许终端修改「应用程序」里的 app。到「系统设置 → 隐私与安全性 → App 管理」允许「终端」，或在访达里先删掉旧版再重跑脚本。旧版不会被破坏。 |
| 打开后立刻闪退 | 在终端运行 `dist/QSanguosha.app/Contents/MacOS/QSanguosha`，把终端里的输出发回来。 |
| 界面文字是英文 | 中文翻译文件没生成：确认日志里没有 `sanguosha.qm was not generated` 错误；用 `--clean` 重新构建。 |
| 提示「已损坏，无法打开」 | 多半是 app 被拷贝后签名失效或带了隔离标记：先试第三节方法 B；不行就在本机重新运行构建脚本。 |
