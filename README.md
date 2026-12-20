# MCLOT

Minecraft Launcher on Terminal

一个使用 C 语言编写、运行在终端中的 Minecraft Java Edition 启动器。

- BMCLAPI 等多镜像源自动回退
- SHA1 完整性校验
- 离线账号 / 自定义 UUID / Microsoft 正版设备码登录
- 中文 / English 双语界面
- 配置持久化到 `~/.mclot.conf`

## 依赖

```bash
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-curl \
  mingw-w64-ucrt-x86_64-cjson \
  mingw-w64-ucrt-x86_64-pkgconf \
  make
