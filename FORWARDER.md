# HOME 入口开发组件

这份可选组件仅供应用打包开发使用。普通用户请安装客户端 ZIP，通过 hbmenu 打开。组件本身不能直接安装，也不会创建 HOME 图标。请勿将它改名为 NSP 安装，或替换系统和大气层自带的 hbloader。

转发器基于 [switchbrew/nx-hbloader](https://github.com/switchbrew/nx-hbloader/tree/82b95122c5ae8dc059bf23893ba7623c72c86773)，固定启动 `sdmc:/switch/qqmusic/switch-qqmusic.nro`。启动前检查文件是否存在，找不到时尝试通过系统错误弹窗提示完整路径。客户端退出时结束进程，更新时仅替换 NRO。

构建需要 devkitPro、libnx 和已编译的主程序。在项目根目录执行以下命令。

```sh
git clone https://github.com/switchbrew/nx-hbloader.git ../nx-hbloader
git -C ../nx-hbloader checkout 82b95122c5ae8dc059bf23893ba7623c72c86773
python3 scripts/forwarder.py ../nx-hbloader release/forwarder
```

构建结果包括 ExeFS PFS0、图标、NACP 和上游许可。开发模板把程序标识留为零，避免沿用上游的系统小程序标识。正式应用还需在有授权的打包环境中为独立应用分配标识、匹配权限与元数据、生成并签署可安装包。尚未验证 HOME 图标、应用模式、退出、文件缺失提示或覆盖升级。
