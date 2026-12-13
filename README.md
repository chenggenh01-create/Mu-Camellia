# Mu-Camellia

Experimental [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium) port for Xiaomi **camellia / MT6833**. An engineering build reached Microsoft ARM64 Windows PE on real hardware on 2026-12-13. This repository contains source changes and host tools only.

## 实机记录

CPUPE 实验版从 Linux 预启动环境跳转到 Mu UEFI，通过 USB 接收 736 MiB FAT32 卷，启动 ARM64 Windows Boot Manager。测试者确认已进入 WinPE。仅凭 Windows 标志无法判断启动成功。

| 项目 | 已验证范围 |
| --- | --- |
| 显示 | 1080 × 2400 线性 GOP，帧缓冲区位于 0x9c000000 |
| CPU / ACPI | 启动线程固定在 CPU0，MADT 描述 8 核，仅启用 CPU0，计时器 13 MHz |
| 存储 | UEFI 阶段只读 UFS 和 GPT 探测。尚未验证 Windows UFS 驱动 |
| USB | 预启动阶段 WinUSB 传输、镜像摘要验证及启动命令 |
| 待验证 | 完整 Windows 安装、触摸、多核、网络、音频、电源管理及 Windows USB 驱动 |

实测版 boot 镜像 SHA-256 为
`7b93d5b5e51a7b5a24e795a50085b148a997aa8c53ae48e0101722243b064fc8`。
公开版替换了设备序列号，增加本地介质绑定工具。已测试补丁应用、预启动程序交叉编译、设备树生成和摘要绑定。公开版尚未完成整机复测，不能用上述摘要校验重新构建的文件。

## 构建前提

本项目是上游源码增量。需要 Linux 或 WSL、Python 3.11+、上游构建环境、LLVM 21、AArch64 GCC 和 binutils、device-tree-compiler、7z、wimtools、dosfstools 和 mtools。请按上游说明准备 Python 环境及依赖。不要在已有修改的源码树上应用补丁。

请自行提供有使用权的 ARM64 Windows 安装介质，以及适配本机的预启动环境。仓库不分发 Windows 文件、厂商设备树、内核、跳转模块或刷机包。缺少下列基线文件时无法完成打包。

- 将适配 camellia 的原始设备树放到上游 Resources/DTBs/camellia.dtb。
- 在本仓库 inputs/ 放入 camellia-preboot-uefi-v2026.10.26.img、SILICIUM_UEFI-hotjump-known-good.fd 和 uefi_jump-known-good.ko。打包器依赖该基线的内核、模块和内存布局，保留了版本检查。

## 构建步骤

从本仓库根目录运行。先准备独立上游检出目录。

```bash
git clone https://github.com/Project-Silicium/Mu-Silicium.git ../Mu-Silicium
git -C ../Mu-Silicium checkout 5588e3fe68159d37e795c42c7840e323d06b8dc2
git -C ../Mu-Silicium submodule update --init --recursive
bash tools/apply.sh ../Mu-Silicium
python3 tools/framebuffer.py
bash tools/media.sh /path/to/Windows-arm64.iso
python3 tools/bind.py
```

实测使用 Microsoft Windows Setup ARM64，boot.wim 启动索引 2，版本 26100.9457。卷大小固定，其他介质可能放不下。每次重新生成卷都要在编译之前重新绑定摘要。提取目录由 media.sh 输出，请勿上传该目录或 outputs/。

```bash
export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
(cd ../Mu-Silicium && python3 build_uefi.py -d camellia -r DEBUG)
python3 tools/prepare-cpupe.py --usb-winusb
python3 tools/repack-cpupe.py --usb-winusb
```

输出为 outputs/boot-camellia-mu-hotjump-cpupe.img。脚本包含断言校验，请勿启用 Python 优化模式。若上游工具链或基线不匹配，请先排查报错。

## USB 调试

仅在设备已经运行匹配的公开版固件且处于接收阶段时，在 Windows 端运行以下命令。一次只连接一台测试机，公开版使用固定测试标识 camellia00000001。电脑端和固件必须使用同一份 setup.img 和对应摘要。

```powershell
python outputs/send-setup-pe.py --status
python outputs/send-setup-pe.py --boot
```

本项目会改变启动流程和内存映射。错误镜像可能导致无法启动或数据丢失。请先备份并确保有可用的恢复路径。不要将此版本用于其他机型或直接运行分区安装操作。

## 源码与许可

- [平台代码](overlay/Platforms/Xiaomi/camelliaPkg) 包括 SEC、GOP、UFS、ACPI、Boot Manager 和 Linux 预启动程序。[ACPI 反汇编](acpi) 供核对二进制表。
- [核心补丁](core.patch) 针对上面固定的上游提交。[Mu 补丁](overlay/Resources/MuPatches) 由构建系统应用。
- 感谢 Project Silicium、Project Mu、TianoCore 及上游贡献者。UEFI 部分沿用 [上游许可](LICENSE) 和各文件 SPDX 标记。Linux Preboot 下两个文件采用 [GPL-2.0-only](COPYING.Preboot)。新增工具采用 BSD-2-Clause，其他上游文件保留原许可。
