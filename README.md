# 控制中心（ControlCenter）

面向 **神舟战神 K610D（广达 TWS 平台 / SMBIOS QTK5 / Insyde BIOS）** 的 Win32 原生控制中心。
原厂 Control Center 与第三方 COSMOS 都依赖 `CLEVO_GET` WMI，而这块广达固件从未启用该分支
（`CUNM != 2`，只有 `WMI2/CBWMI` 在线），所以它们在这台机器上注定打不开。本程序绕开 WMI，
直接走 EC 端口（与已验证的 FanCtrl 同一套 EC 访问栈），把本机**真正可用**的功能做成一个统一界面。

![preview](preview.png)

## 直接下载运行（免编译）

到 [Releases](https://github.com/weijiawei137/hasee-control-center/releases/latest) 下载
`HaseeControlCenter-v1.0.0-win32.zip`，解压后双击 `ControlCenter.exe` 即可（压缩包已内含
`ClevoEcInfo.dll` 与 manifest；仍需先装好 NTPort 驱动并以管理员身份运行）。

## 功能

- **实时状态**：CPU 温度（EC 0x58 · PECI）、CPU 占用率（GetSystemTimes）、两把风扇的当前设定
  （原厂自动 / 曲线设定值 / 100%）、内存、C 盘可用与已用比例、系统运行时间、电池电量与供电状态
- **风扇策略**（三选一，立即生效并写入配置）
  - 原厂自动：交还 EC 固件，程序不再写占空比
  - 温控曲线：按「温度 → 占空比 %」表调速（CPU/GPU 两行各 10 点，45~90°C），支持**线性平滑**、**过渡温度**（降温滞回）、**刷新间隔** 1~10 秒
  - 满转 100%：两把风扇立即全速
- **安全退出**：点 X 或退出托盘即恢复 1/2/3 号风扇为 EC 原厂自动；最小化到托盘继续运行
- **系统信息**：操作系统版本、CPU 型号、内存、显示适配器、BIOS 版本与日期、系统型号、主板、电池、EC 状态
- **配置文件**：`%APPDATA%\FanCtrl\config.ini`（与 FanCtrl 共用，旧设置直接继承）

## 本机数据来源与限制（实测）

| 项目 | 来源 | 状态 |
|---|---|---|
| CPU 温度 | EC RAM 0x58（RTMP，PECI） | ✅ 可用 |
| 风扇调速 | EC 命令 `0x99 <fan> <duty>`（255=全速，0xFF 恢复自动） | ✅ 可用 |
| 占空比读数 / 转速 | EC 命令 `0x9E`、EC RAM 0xD0 计数区 | ❌ 本机 EC 固件不支持（`0x9E` 无应答、计数区为静态表值），故界面不显示占空比/转速读数，只显示**设定值** |
| GPU 温度 | 原走 `0x9E` 远端温度 | ❌ 同上，已从界面移除 |
| 电池 / 内存 / CPU 占用 / 磁盘 / 运行时间 | Windows API | ✅ 可用 |

## 构建

```sh
bash scripts/build.sh      # 需要 zig（x86_64-windows 版即可，交叉编译 32 位目标）
```

产物：`dist/ControlCenter.exe`（32 位静态链接，约 250 KB）+ `dist/ControlCenter.exe.manifest`。

> `ClevoEcInfo.dll` 是厂商提供的 32 位 EC 访问组件，**本仓库不随源码分发**；运行前请把
> `ClevoEcInfo.dll` 放到 `dist/`（与 exe 同目录）。该 DLL 可从蓝天/神舟官方控制中心包或
> NTPort 相关工具中获取。

## 运行前提（与 FanCtrl 相同）

1. 已安装 NTPort Library 驱动（`ntport.dll` 位于 `SysWOW64`，`NTPortDrvSetup` 安装后重启一次生效）；
2. `ClevoEcInfo.dll` 与 `ControlCenter.exe` 同目录；
3. 以管理员身份运行（程序启动时会自行请求提权）。

## 目录

```
control-center/
├─ src/control_center.cpp   # 界面 + 采样 + 策略（约 1000 行，单文件）
├─ src/ec.cpp / ec.h        # EC 访问层（与 fan-control 共用，已实测）
├─ scripts/build.sh         # zig 交叉编译脚本
├─ ControlCenter.exe.manifest
├─ preview.png              # 界面预览
└─ dist/                    # 可直接运行：ControlCenter.exe + manifest + 使用说明（需自备 ClevoEcInfo.dll）
```

## 第三方组件

- `ClevoEcInfo.dll`：厂商 EC 访问库，仅以二进制形式被本程序动态加载（`InitIo` 等导出），
  未包含在本仓库中，请自行从官方驱动包获取并放入 `dist/` 目录。
