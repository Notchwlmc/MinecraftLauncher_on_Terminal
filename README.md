# MCLOT

Minecraft Launcher on Terminal

一个使用 C 语言编写、运行在终端中的 Minecraft Java Edition 启动器。

- BMCLAPI 等多镜像源自动回退
- SHA1 完整性校验
- 离线账号 / 自定义 UUID / Microsoft 正版设备码登录
- 中文 / English 双语界面
- 配置持久化到 `~/.mclot.conf`

本启动器不分发 Minecraft 游戏本体或原版资源文件。

资源与游戏本体均从 Mojang 官方或镜像站按用户请求下载。

请使用自己拥有的 Microsoft / Minecraft 账号登录正版。

公开分发前请遵守 Mojang EULA 与所在地区相关法规。

不使用 Mojang / Minecraft 官方标志暗示官方出品。

## 目录结构（示例）

```bash
.minecraft/
├── versions/
│   └── 1.20.1/
│       └── 1.20.1.jar
├── libraries/
├── assets/
│   ├── indexes/
│   └── objects/
├── natives/
│   └── 1.20.1/
└── logs/
    ├── latest.log
    └── mclot-jvm.log
```

## login
```bash
:login

```
或
```bash
./mclot --login

```

## command
```bash
:launch 1.20.1
:install 1.20.1
:cat recent
:cat release
:cat snapshot
:cat april
:cat legacy
:cat all
:username Steve
:uuid auto
:uuid xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx
:set max_memory=4096
:set min_memory=1024
:set java=C:/Program Files/Zulu/zulu-17/bin/java.exe
:set game_dir=D:/MC/.minecraft
:login
:reload
:clear
:menu
:account
:launchopts
:language zh
:language en
:w
:q
```

## 依赖

```bash
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-curl \
  mingw-w64-ucrt-x86_64-cjson \
  mingw-w64-ucrt-x86_64-pkgconf \
  make
```
