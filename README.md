# VoxelTerm

一个用 C 编写的轻量级终端 Minecraft 启动器（TUI / CLI），支持 Linux 与 Windows（MSYS2 UCRT64）。

> **声明**：VoxelTerm 是独立第三方项目，与 Mojang Studios、Microsoft 及 Minecraft 官方无任何关联、认可或背书关系。

## 特性

- 终端 TUI 界面，支持中文 / English
- Microsoft 正版登录（Device Code Flow → Xbox Live → XSTS → Minecraft Services）
- 离线模式、自定义 UUID、离线 MD5 UUID
- 版本清单获取、版本 JSON 解析、多线程并行下载
- SHA1 校验、镜像回退（BMCLAPI / BSMirror / Mojang 官方）
- 自动探测 Java 版本（`release` 文件、`java -version`、Windows 注册表、常见安装目录）
- 自动解压 natives、构建 classpath、实时追踪 `logs/latest.log`
- 可配置内存、窗口大小、窗口标题、进程优先级、实例隔离、IP 协议等

## 构建

依赖：`gcc`、`make`、`pkg-config`、`libcurl`、`cJSON`。

### Arch Linux

```bash
sudo pacman -S --needed base-devel curl cjson pkgconf
make
```

### Windows（MSYS2 UCRT64 终端）

```bash
pacman -S --needed mingw-w64-ucrt-x86_64-gcc \
                  mingw-w64-ucrt-x86_64-curl \
                  mingw-w64-ucrt-x86_64-cjson \
                  mingw-w64-ucrt-x86_64-pkgconf
make
# 可选：静态单文件 exe
make STATIC=1
```

## 使用

```bash
./voxelterm                 # 启动 TUI
./voxelterm --login         # 微软正版登录
./voxelterm --version       # 版本与声明
./voxelterm <版本ID> [用户名] [Java路径]   # CLI 直接下载并启动
```

### 正版登录配置

`auth.c` 中的 `AZURE_CLIENT_ID` 默认为占位符：

```c
#define AZURE_CLIENT_ID "YOUR_AZURE_CLIENT_ID"
```

使用正版登录前，请替换为你自己在 Azure 注册的公共客户端应用 ID。

## TUI 快捷键

| 按键 | 功能 |
|---|---|
| `j` / `k` | 上下移动 |
| `gg` / `G` | 顶部 / 底部 |
| `1`–`6` | 切换版本分类（最近 / 正式 / 快照 / 愚人节 / 远古 / 全部） |
| `Enter` | 下载并启动 |
| `i` | 仅下载安装 |
| `/` | 搜索版本 |
| `n` | 下一个匹配 |
| `:` | 命令模式 |
| `m` | 控制中心菜单 |
| `s` | 保存配置 |
| `r` | 重载版本清单 |
| `?` | 帮助 |
| `Tab` | 切换面板（版本 / 详情 / 日志） |
| `q` / `Esc` | 退出 |

### 常用命令

```text
:login
:menu
:account
:launchopts
:language zh|en
:username <name>
:uuid <auto|hex>
:cat recent|release|snapshot|april|legacy|all
:set max_memory=4096
:set min_memory=512
:set java=/path/to/java
:reload
:clear
:w
:q
```

## 配置文件

配置保存在：

```text
~/.voxelterm.conf
```

## 目录结构

```text
src/
  main.c            入口与 CLI
  tui.c             终端界面与交互
  auth.c            Microsoft / Xbox / Minecraft 登录
  config.c          配置读写
  detect.c          Java 与游戏目录探测
  download.c        多线程下载与 natives 解压
  http.c            libcurl 封装与镜像回退
  launch.c          启动参数构建与进程启动
  manifest.c        版本清单
  version_detail.c  版本 JSON 解析
  md5.c / sha1.c    哈希与离线 UUID
  platform_posix.c  POSIX 进程启动
  platform_win32.c  Win32 进程启动与窗口选项
```

## 许可

本项目仅供学习与个人使用。使用 Minecraft 及相关服务须遵守 Mojang / Microsoft 的最终用户许可协议。
