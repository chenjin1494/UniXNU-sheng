# UniXNU sheng

[English](README.md)

属于 [UniXNU](https://github.com/UniXNU/UniXNU)。小米平板 6S Pro 12.4 (`sheng`, SM8550)，基于 [UniXNU-sm8550-common](https://github.com/UniXNU/UniXNU-sm8550-common)。

主力目标：**macOS 27.3 (`26C5035r`)** (16K CPU / 4K GPU 混合页，`NativeMetal`)。
当前工作区同步适配 **iPadOS 27.3.1 (`24C101`)**（16K CPU / 4K GPU 混合页，`NativeMetal` `19d7e70` + 本地修复；已同步上游 `ArmCpu` `3c8744f`、`DarwinBoot` `e27fa7b`、`NativeIOA2Audio` `7811db0`、`GopFramebuffer` `526b52c`、`Adreno740` `9bf9160`、`Ath12kWifi` `73de387`、`QcomCamera` `8d4d131`、`QcomDwc3` `7a21e1b`；旧版 iPadOS `26` / `17` 仍未维护）。

## 硬件与特性状态 (macOS 27.3)

| 项目 | 状态 | 关键特性 |
| --- | --- | --- |
| CPU | ✅ 可用 | SM8550 8 核，16K/4K 混合页，Edge，DVFS，DDR BCM，温控 |
| GPU | ✅ 可用 | Adreno 740 (`NativeMetal`)，DCVS，LLCC |
| 内屏显示 | ✅ 可用 | 120 Hz 双 DSI，DPU 9.0 四层直出，UBWC 4.0，硬件 VSync，背光 |
| 外接显示器 | ✅ 可用 | USB-C DP Alt-Mode，DPU 9.0 UBWC 4.0，硬件 VSync，热插拔 |
| 视频硬解 | ✅ 可用 | `QcomIris` + VideoToolbox 硬解 (H.264 / HEVC / VP9 / AV1) |
| 存储 | ✅ 可用 | 原生 UFS 根分区，持久化 APFS Data |
| 触控 | ✅ 可用 | Novatek SPI 触控，防误触，唤醒及负向基线自愈恢复，root-only KVM 注入（已实机验证） |
| 键盘与输入 | ✅ 可用 | 磁吸 Pogo 键盘套，触控板，背光，霍尔合盖，外接 USB/蓝牙键鼠 |
| USB-C 与 OTG | ✅ 可用 | DWC3 Device + xHCI Host/OTG (硬盘/扩展坞)，UCSI，PS5169 |
| Wi-Fi 与网络 | ✅ 可用 | WCN7850 2.4/5 GHz，AWDL，USB 有线网卡，缓存过期重扫与 `APPLE80211_IOC_FILTER_MONITOR_EVENTS (564)` 修复 `wifid` DynamicStore/60 s 闪断（`FIX-47`，`boot-12gb-authdiag15.img`） |
| AirDrop | ✅ 可用 | 仅所有人 |
| 蓝牙 | ✅ 可用 | WCN7850 HCI，音频与 HID |
| 音频与麦克风 | ✅ 可用 | 8 扬声器 Dolby/CS35L43 HAL，4 麦 SoundWire |
| 电池与充电 | ✅ 可用 | 双电量计，PD/MiPPS，官方温控与旁路，Pogo 协同 |
| 休眠与唤醒 | ✅ 可用 | 息屏待机，合盖/电源键休眠唤醒，核级 PSCI 休眠 |
| 光线传感器 | ✅ 可用 | QMI/SNS ALS 自动亮度 |
| Touch ID | ✅ 可用 | 原生 Touch ID（FPC1020 + `NativeTouchID` / `sheng-biometricd`，支持 macOS 27 与 iPadOS 27，自动提取 TA；iPadOS 27 XPC 与软件 `AppleCredentialManager` 设密已于 `24C101` 实机验证，iPadOS 指纹录入 `checkCatacombForUser err:0x13` 已归档为 `ISS-21`） |
| 按键与指示灯 | ✅ 可用 | 电源/音量键（单所有者 sink、受限 IRQ SPMI 清锁存、读失败保状态，`FIX-34` 待实机验证），状态 LED |
| 摄像头 | ✅ 可用 | Virtual UVC 1.1 (物理 `QcomCamera` 需 `cam=1`) |
| Apple 服务 | ✅ 可用 | Apple ID / iCloud，App Store，AirPlay，Apple Music |

### 核对内屏实际图层数

在 macOS 27.3（`26C5035r`）内屏播放原生视频时，间隔几秒运行两次
`sysctl -n kern.unixnu_disp_diag`，比较 `[dpu9 layers]` 中 **latched**
从零层到四层的各项增量。默认启用 4 层（槽位 3 为专用光标），合成器可能把多个窗口合成一张表面。

`[dpu9 motion]` 统计成功提交。`flip` 更新地址，`cursor` 移动光标，
`combined` 在同一次刷新中移动专用光标并切换桌面缓冲区，`video` 移动视频层，
`full` 完整配置显示通路。`split_crop` 和 `fallback` 是其中的子集。
提交后可能还在等待面板，请单独检查锁存计数。

`[dpu9 video]` 统计视频提交和退出视频的过渡帧。提交后，只有 CTL 刷新位清零、
左右两路 DSI 计数都推进，`done` 才会增加。`wait_left` 和 `wait_right`
分别统计单独等待左路和右路的提交次数。`catchup` 记录较慢一路追赶、另一路未动的情况。
若停显替换了待确认的刷新，可查看 `superseded`。

在 `26C5035r` 上，sheng 构建脚本会校验固定版本 GopFramebuffer
`9c23b508` 的两个源文件，只在构建目录内为副本应用补丁。
升级依赖时，请一并复核补丁和 `scripts/sheng_dpu9_frontend.py` 中的两组摘要。
iPadOS 继续使用共享前端。可用 `dpu-layers=1` 对照单层模式。

**待实机复测。** 关闭录屏和镜像，使用两路不同的原生视频，分别测试并排和画中画。
每段测试时移动光标，对比前后计数。

- `[planes in]` 显示各槽位的表面更新与 YUV 请求接收情况。若 YUV 计数没有增加，
  视频可能已被应用或合成器合并。
- `[planes out] desktop_pair_cursor` 只在同一帧确认显示覆盖内屏的 RGB 层、两块独立
  视频缓冲区和第 3 号槽位的小型顶层 RGB 表面后增加。掩码记录最后确认的一帧，
  `active=f yuv=6` 是其中一种布局。
- `[video store]` 记录等待生产者完成后对更新的 NV12、P010 视频平面的写回。
  检查 `fail`、`stale` 的增量和高分辨率播放时的 `max_us`。

在平板上为每个场景各采集一对样本。首行包含本次启动的标识，请勿公开原始文件。

```sh
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > before.txt
# 完成本段测试后再运行下一行。
(sysctl kern.bootsessionuuid && sysctl -n kern.unixnu_disp_diag) > after.txt
```

在主机上运行 `python3 scripts/read-dpu9-frames.py before.txt after.txt`。
退出码 0 表示 `latched4`、`four_dual` 和 `desktop_pair_cursor` 均有增加。
退出码 1 表示本段没有确认这一组合，2 表示样本不可比较。
即使确认了层数，也要检查 `store_fail`、`stale` 和实际画面。

[主机检查命令](README.md#checking-internal-display-layers)使用相邻目录中的固定版本依赖。
也可用 `--gop` 和 `--kit` 指定前端测试的依赖路径。

## 构建、CI 与刷入教程

### 1. Fork 并选择 Release Commit

Fork [UniXNU/UniXNU-sheng](https://github.com/UniXNU/UniXNU-sheng)。从最新 Release Tag 或 `main` 运行 CI。

> **说明**：[configs/companion-pins.toml](configs/companion-pins.toml) 会自动固定 `UniXNU`、`NativeMetal` 与 `uefi-sheng` 提交，`unixnu_ref` 和 `nativemetal_ref` 留空即可。

### 2. 账号、Seed 与 Data 大小

- **用户名 / 密码**：默认管理员 `unixnu` (自动登录、跳过 OOBE)。在仓库 Secret 添加 `UNIXNU_LAB_PASSWORD` (未设置则默认 `password`，首次登录后请修改)。本地构建可用 `make-macos-data-seed.py --user NAME:PASSWORD`。
- **Seed (可选)**：输入 `unique_chip_id` 或 Secret `UNIXNU_UNIQUE_CHIP_ID` (8 位十六进制，默认 `00000001`)。`aks-data-identity=2` 首次启动自动生成独立 AKS 身份；自定义 Seed 同时分配独立 Wi-Fi/蓝牙 MAC。
- **Data 大小 (`data_size_gib`)**：默认 `210` GiB (iPadOS 27 为 `215` GiB)。双系统或分区小于 210 GiB 时按需填写 (仅 `init_data=true` 时生效)。

### 3. 可选专有文件 (指纹 / Apple Music)

- **指纹 TA (可选)**：从本机 `sheng` 固件提取校验匹配的 `fpcsheng.mbn` + `keymint.mbn` (`firmware/fingerprint/manifest.json`，或使用 `stage-fingerprint-firmware.py`)，放入 `.cache/firmware/qcom/sm8550/sheng/` (本地构建) 或平板 `/private/var/ngpu/firmware/qcom/sm8550/sheng/`，重启后在系统设置 -> 触控 ID（`sheng-biometricd`）中录入。
- **Apple Music FairPlay (可选)**：默认通过 `MusicBridge` (EME) 播放。如需原生 FairPlay，从 `arm64-v8a` Android 版 Apple Music APK 提取 `libCoreFP.so`、`libFPDIFor3P.so`、`libCoreADI.so`、`libCoreLSKD.so`、`libstoreapi.so` 到平板 `/private/var/db/unixnu-corefp/lib/` 并重载 `org.unixnu.corefp-helper`。

### 4. 下载 Apple 官方固件并构建根镜像 (首次安装)

1. 下载官方 `UniversalMac_27.3_26C5035r_Restore.ipsw` (链接见 `UniXNU/profiles/os/macos-27.3-26C5035r/profile.toml`)。
2. 按 [双系统分区指南](https://unixnu.com/porting/dual-system-partition) 分区 (或独占 `userdata`)。
3. 将 `UniXNU` 检出到 `configs/companion-pins.toml` 中固定的提交，并生成 `userdata-root.img`：

```sh
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw --dry-run
./unixnu build userdata -D ../UniXNU-sheng --os macos-27 --ipsw /path/to/UniversalMac_27.3_26C5035r_Restore.ipsw
```

### 5. 运行 CI

在 Fork 中进入 **Actions -> `package` -> Run workflow**，选择最新 Release Tag 或 `main`，`unixnu_ref` 和 `nativemetal_ref` 留空即可（由 `configs/companion-pins.toml` 自动固定），设置 `os=macos`、`page_size=16k`、`ram` (`8gb`/`12gb`/`16gb`/`all`)、`init_data=true` 及 `data_size_gib` (按需)。下载 `images-macos-16k-*` (建议备份 `installation-seed-macos-16k`)。

### 6. 刷入 (按内存 SKU 匹配 Boot)

```sh
# 首次安装：刷入根镜像
fastboot flash userdata out/sheng/macos-27.3-26C5035r/sheng_macos/userdata/userdata-root.img
fastboot reboot bootloader

# 按内存选择 boot-8gb.img / boot-12gb.img / boot-16gb.img
fastboot boot boot-8gb.img
# 或刷入当前槽位 (boot_a / boot_b)
fastboot flash boot_a boot-8gb.img
```

## 开发记录与许可证

FIX-12 安装测试所用的 EnvCheck 现有 [146 项检测说明](../iOS-Env-Check/DETECTION_GUIDE.md)。新版桌面图标和分栏界面仍待在 sheng 上复核。

无人值守测试说明：`scripts/run-sheng-unattended.sh` 默认 `BOOT_MODE=flash-boot-b`（强制校验 `current-slot=b` 并默认开启 `UEFI_LOG=1` 实时采集 `uefi-usb-log.py`），`fastboot boot` 仅用于 fastboot-boot-only Linux 日志读取镜像；`scripts/build-uefi-sheng.sh` 默认开启 `SHENG_BOOT_GUARD=1`。iPadOS 27.3.1（`24C101`，已验证基准镜像 `e0224532...`，最新待验证含越狱镜像 `boot-12gb.img` `d22a727f...`）已实机验证通过 `FIX-07`（`audio=4`，消除开机 150 s 模拟电源键锁屏）、`FIX-08`（`iconservicesagent` 配置 `CI_ENABLE_METAL_GPU="1"`、`CI_ENABLE_MPS="0"`、`FORCE_SOFTWARE_RENDERER="0"`，设置 42/42 图形图标全部恢复）与 `FIX-09`（从 `lite_jobs` 移除 `com.apple.siriactionsd`，控制中心计时器/相机/计算器图标全部恢复）；`FIX-10`/`FIX-11`/`FIX-12` 已适配并实机验证通过隐藏目录版 Rootless 越狱（`9f25dfa1...`）与 AppSync `24C101`（`2c463148...`，`appsync=true`、`jb=1`、`appsync=1`、`kernel_args=956 B`）：物理前缀 `/private/var/db/.sysdata.9c4e7a2b` 与隐藏应用目录 `.sysdata-apps`，磁盘无 `/var/jb`，内核 `namei()` 仅对 root/越狱/系统进程重定向，`#if !XNU_TARGET_OS_OSX` 隔离 macOS，修复 `unixnu-sh` `PATH` 覆盖，已实机跑起 Procursus、ElleKit 1.2（已中和 `loader`）、Sileo 2.5.1 及 `UserApps` 第三方视角下的 `iOSEnvCheck`（详见 [tools/rootless-jb/](tools/rootless-jb/README.md)）；`FIX-14`（`8d512538...`，已实机验证通过，参考 `Allenwdk/UniXNU-uke`，取代 `FIX-13` `05bfd83b...`）：`ipados-27.3.1-24C101` 通过 ADT 设置 `/chosen/display-rotation = 270`（`LegacyDisplayProbe.cpp` 保留 ADT `display-rotation`），QuartzCore `MetalContext::get_surface` `text_fixup`（`.01 +0x3f8a61c`，`88101037` → `1f2003d5` 使渲染目标留在物理 `3048×2032` 轴，零 CPU 转置且保留 UBWC=`2` 与多层直扫），并在 `NativeHidInput.cpp` 读取 `/chosen/display-rotation` 完成触控轴变换与边缘手势阈值互换（已移除 `ShengLandscapeLayout.{dylib,plist}`；KVM 实测竖屏锁屏/4×6 桌面/控制中心及《崩坏：星穹铁道》原生全屏横屏均正常，`flips=14696 mapfail=0 copied=0`）；`FIX-15`（已实机验证通过）部署 [ShengFullScreenFix.m](tools/rootless-jb/src/ShengFullScreenFix.m)（`arm64e`、`--pagesize 16384`、仅注入 `SpringBoard`、无文件日志）禁用 iPad Classic Mode 两侧黑边（《崩坏：星穹铁道》左右黑边由 `72/68 phys px` 降至 `0/0 phys px`）；`FIX-16`（已实机完成 CoverSheet/息屏唤醒/控制中心旋转锁定/隐蔽性全矩阵验证通过）通过 [build_orientation_fix.py](tools/rootless-jb/scripts/build_orientation_fix.py) 部署 [ShengOrientationFix.m](tools/rootless-jb/src/ShengOrientationFix.m) + [sheng_orient_math.h](tools/rootless-jb/src/sheng_orient_math.h)（`arm64e`、`-Wl,-segalign,0x4000`、`--pagesize 16384`、仅注入 `SpringBoard`、无文件日志，宿主机 ASan/UBSan 单测 `scripts/check_orient_math.py` 全过），在 `display-rotation = 270` 环境下保持开机/respring、CoverSheet 与电源键/深度休眠唤醒均为正立横屏（`3`），完整尊重控制中心横/竖屏旋转锁定且不因临时竖屏 App 污染锁屏方向，并已内置 `kern.unixnu_imu` 4 向硬件自动旋转引擎。最新整合构建的 `24C101` 镜像（`boot-12gb.img` `c810d1a0...`，`90927104 B`、`kernel.macho` `94ded420...`、`payload.img` `53ae3193...`、`owner-trust.bundle` `73a3b1be...`、`kernel_args=951 B`，完整保留回滚归档 `boot-12gb-07744b67.img` 与 `boot-12gb-8d512538.img`）在 `39cb352f...` 实机 **5/8 全通**的基础上（Wi-Fi 开机自动连 `APPLE80211_IOC_RSSI_BOUNDS=106`、Apple ID 通过 `X-Apple-I-SRL-NO` + 非破坏 `/reprovision` + `24C101` BAA hook 直达双重认证、B 站 HD 静音音频 `4 ms` 漂移 + `Device-GRE` `dc cvac` + `NativeIOA2Audio` 即时唤醒 + `kern.unixnu_audio_diag`、`ISS-12` 小组件 YCbCr→BGRA8 compute CSC 修复、Portrait-natural `FIX-17` 自动旋转 `4f907587...` + GLINK 锁 + 禁用 `fskitd` + `ISS-07` 修复 + `usbmux-forward.py` `--quiet` 免疫 EIO + 全局 `0%` `BoMap` 错误 / `5–7×` 更快 `BoFree` / `-96%` `mem_bcm` 抖动），新增合入 3 项待刷 `boot_b` 实机复核修复：`FIX-19` `BUG-1D/1E`（`kEnvPoolInfo` `0x19/69`、两阶段 `sel 15` 句柄、空密码 ACM 上下文校验）、`FIX-22` `BUG-8b`（SM8550 DPU 9.0 `WB_2` `CTL_LAYER_EXT2/3/4` 偏移修正、`VBIF_RT` xin6、`native_dpu9_wb_diag[10]`、`native_adreno_clear_ubwc_by_anchor`、`ubwcStoreEntry` 先 `retain` 后发布、`native_legacy_direct_snapshot_ok`、`g_kvm_fb_lock`）与 `FIX-23` `OPT-7`（《崩坏：星穹铁道》`Shared-RT UBWC 4.0` 实测 `26.36 -> 46.76–47.54 FPS`、`rdTP -95%`；A740 `HW-VSC` 与 `TILE6_3` mips 恢复默认关闭）。在 `c810d1a0...` 上 `BUG-2` Apple ID / iCloud 全流程登录已完成实机闭环：GSA `o=init`/`o=complete` `http=200` 后，`setup.icloud.com/setup/signin/v2/login` 报错 `http=400 reason=3005 bridge=0`；通过自动探测 `MacOSX*.sdk` `-isysroot` 的 `build_macos_nac_relay.sh` 启动宿主 `macos_nac_relay` + 自动重连 SSH `-R 19836:127.0.0.1:19836` + 平板 `root:wheel 0644` `/private/var/db/unixnu-auth/nac_signer.conf` 后，3 次 NAC 签名全 `OK`（`533 B` / `1221 B`）并实机登录成功。针对 App Store 无法打开（`http://127.0.0.1:8099/sign` `Connection refused` 引发 `AMSErrorDomain 306`），新增 `macos_sapd_relay` / `build_macos_sapd_relay.sh`（macOS `AMSMescal` `type=1`、`127.0.0.1:8099`）并复用同一条 SSH `-R` 反向隧道后，`AppStore` 已实测签出 `128 -> 501 B` 签名并成功获取 `256` 字符 storefront `apiToken`，用户已确认 App Store 可正常打开。针对 App Store 登录后弹窗关闭且未登录（`BUG-2c`，`55.tracev3` 捕获 `accountsd[36]` `ACM constraint verification failed: -6` 与 `-25330`），`FIX-24` 在 `ios_auth_compat.m` 新增零 PII `KC interpose[accountsd]` 与 `ACD auth_native_done` 观察（宿主机 `arm64e` 16K `CDHash=deaf1c7b...`、`__AUTH_CONST,__interpose` `0x20`、单测 6/6 PASS）。当前运行于 `slot_b` 的 `boot-12gb.img`（`8631fe07...`，`90931200 B`、`kernel.macho` `8798c6e8...`、`payload.img` `8e1b3f41...`、`gpuaddon.bin` `f0ba355f...`、`owner-trust.bundle` `162956a5...`，已包含 `FIX-24`，回滚归档 `boot-12gb-c810d1a0.img` 完好保留）合入了 `FIX-25`（`NativeIOA2Audio` 音量范围由 `-36..0 dB` 扩至 `-60..0 dB`、`0.60 dB/step`，`v=1: 541->35`、`v=6: 666->50`，低格约轻 `22.6 dB` 且保留 `+18.5 dB` CS35L43 最大音量，`kernel.macho` 二进制断言 `old_vol=False new_vol=True`；**已实机验证通过**，`IOAudio2Device` IOReg 确认 `start db value = -60 << 32`、`db per step = (60 << 32) / 100`，用户实耳确认正常）与 `FIX-26`（`NativeMetal` UBWC 4.0 `0x1F` 标志面初始化补 `dsb sy` 与 `nm_v2_resource_mark_cpu_written_range()`、回收非 UBWC 纹理默认清零并支持 `NM_V2_SKIP_POOL_ZERO=1` 回开、非 UBWC `NO_CPU_MAP` `Private`/`Memoryless` RT 退出池化复用、`rot_iosurf_gpu` 池化清零、`RealtimeExecutor` 线程栈升至 `4 MiB`，以及 `ShengDpu9Backend.cpp` `kSsppSrcImgSize`/`kSsppMultirectOpV9` 修正；宿主机单测通过，但实机应用启动上方乱块仍复现，已归档为 [TRACKING.md](TRACKING.md) 中的 `ISS-15`，上述栈大小与 DPU9 寄存器修正本身有益予以保留；另记录哔哩哔哩 HD 间歇性黑屏、`VtHost` `dfin` `-19092` 超时与 120 Hz `SID: 0x0` 刷屏为 `ISS-16`）。`FIX-27`（`boot-12gb.img` `04c88c87...`，`90931200 B`、`payload.img` `3950be1c...`、干净底包 `gpuaddon.bin` `bedc9c7d...`、最终 `appsync-addon.bin` `7441a21b...`、`owner-trust.bundle` `5b8476d6...`，复用 `kernel.macho` `8798c6e8...`、`kernel_args=951 B`，已刷入 `slot_b` 并保留 `boot-12gb-8631fe07.img` 回滚备份）在 `NativeAdrenoMetalV2.mm` 仅对 `com.apple.WebKit.GPU` 放行 `MTLGPUFamilyApple4..7`（支持 `NM_V2_DISABLE_WEBKIT_GPU_APPLE_FAMILY` / `NM_V2_FORCE_WEBKIT_GPU_APPLE_FAMILY`，保持 `supportsTileShaders=NO` / `supportsImageBlocks=NO` 及非 WebKit.GPU 应用零影响），**已实机验证通过**：`MobileSafari` 直接打开 `https://ruanyoutech.com/test`，「Metal / GPU 特性体检」由 **`2/35 · 23 异常` 跃升至 `35/35` 全绿通过（`0` 异常）**，覆盖 WebGL 2、GLSL ES 3.00、FP16/FP32/HDR/sRGB/Depth24Stencil8/4x MSAA、ASTC/ETC2/BC/16x 各向异性、WebGPU 适配器/计算与高级特性集及全部转译着色器；Safari `rAF` `Measured Refresh: 60 Hz` 而底层 `IOMFB`/`CADisplay`/`CADisplayLink` 为真 `120.00 Hz` 已归档为 `ISS-17` 并还原 `com.apple.mobilesafari.plist`）。`FIX-28` v2（`boot-12gb.img` `543e4069...`，`90927104 B`、`payload.img` `db0c884e...`、`kernel.macho` `97ccfa1c...`、干净底包 `gpuaddon.bin` `bedc9c7d...`、`owner-trust.bundle` `5b8476d6...`，保留 `boot-12gb-29e0dc06.img` 回滚备份）已在 `slot_b` **实机验证通过两大根因**：1）将 `kCredTypePasscodeValidated (1)` TTL 缩短至 `5 s` 且始终写入 `kScopeGlobal`（若句柄可解析则镜像至 `kScopeContext`），打通 `LocalAuthenticationUIService` → `coreauthd` `BiometricRatchetAuthentication` 跨上下文校验，`AKS sel=15` 返回 `0x0`（`has_passcode=0 locked=0 sls=3 epoch=3`、`/private/var/.unixnu-aks-keybag-v1` `slot0` `flags=0 gen=3`、`LocalAuthentication` 切换至 `Disabled`、`appprotection` 输出 `Device has no passcode!`）；2）修正 `kAksMsgLockStateChanged` (`0xe3ffd00d`) / `kAksMsgFirstUnlock` (`0xe3ffd00f`) 反转并仅在真实 `Unlocked -> Locked` 边沿派发锁屏事件（消除 `First unlock occurred` 风暴与 `sel=8` 刷屏，`SpringBoardFoundation` 正常输出 `Revoking -> Locked -> Revoked`），并在 `kern.unixnu_aks_diag` `acm:` 行追加 `verified=`/`cleared=` 计数（4 套宿主机单测含 ASan/UBSan/TSan 与 arm64 0 FP/NEON 全 PASS）。实机同时定位到根因 3：`sel=15` 成功后 `keybagd` 执行 `KBChangeSystemNonSeSecret` 因缺 `AppleEffaceableStorage` 报错（触发「密码更改失败」弹窗及 4 位真密码与 6 位锁屏键盘错配）。`FIX-28` v3（已刷入 `slot_b` 并完成**全流程实机验证通过**：`boot-12gb.img` `3f382f04...`，`90927104 B`、`payload.img` `5155990e...`，复用 `kernel.macho` `97ccfa1c...`，保留 `boot-12gb-543e4069.img` 回滚备份）在 `board.toml` `["adt"."defaults"."u32"]` 新增 `"no-effaceable-storage" = 1`（`IODeviceTree:/defaults` 实测 `<01000000>`），让 `keybagd` 直接通过原子 `rename` + `F_FULLFSYNC` 读写 `/private/var/keybags/*.kb`：实测 5 次设/改/删密（`sel=15` ×5 `0x0`、`sel=105` ×5 `0x0`、`verified=20 cleared=17`、`epoch=7`）与 3 次锁屏/解锁（`Revoking -> Locked -> Revoked -> Unlocked`），`tracev3` 零 `EffaceableStorage` / `unable to save bag` / `First unlock` 风暴报错，无 `.writing` 残留（`systembag.kb` `4314 B`），用户确认全程通过、零「密码更改失败」弹窗。在同一实机镜像 `3f382f04...` 上，`FIX-18`（`bright_save=0`、空闲 `d1=499`/`d2=595 MHz`、`m3` `0` 报错、`m4` `212.7 us`、`touch doze 57/0`、`ufs timeouts=0`、`LITE_JOBS_CLEAN`）、`FIX-19`、`FIX-22`（`ubwc=2` KVM `99.96%` 非黑、`touch_diag`/`disp_diag` `5/5`）与 `FIX-23`（设备端 `NativeAdrenoMetal` `c641153d...` 含 `SHARED_RT_UBWC` 且 `0 _fsync`，静音 `hkrpg` 全屏 3:2 清晰、`+369 flips/~5s`、`mapfail=0`）亦已**实机验证通过并移入已完成里程碑**；`FIX-17` Phase B 内核采样、息屏 `on=0` 停采与人工 4 向手持物理旋转均已**实机核实完成（2026-12-28）**，剩余 `FIX-01`（掌压复现）、`FIX-03`（panic 演练）及 `FIX-24`（App Store 交互式登录）保留待验证。另在 `24C101` 上通过 `InstallCoordination`（`+[IXAppInstallCoordinator installApplication:consumeSource:options:legacyProgressBlock:completion:]`）成功安装并跨重启保留 `iOSEnvCheck`、`Clash`（`com.hako.network`）与 `Chrome`（`com.google.chrome.ios`）。零依赖 Tailscale 无人值守控制台位于 [tools/unattended-console/](tools/unattended-console/README.md)（Phase 1–5、`FIX-05` Dropbear `root` 登录、`FIX-06` 16B/8B/4B ASCII 解码与活跃计时刷新、及 `jobs.py` `RLock` 死锁修复均已实机验证通过；仅限 Tailnet 内网 `https://dctc1494-macos.taildaec0a.ts.net:8787` 访问，声明式 `features.toml` 由 `scripts/check-console-sync.py` 校验）。最新 `24C101` 洁净镜像（`boot-12gb.img` `b7034739...`，`91713536 B`、`kernel.macho` `1d182cf0...`、`payload.img` `862bdee7...`、干净底包 `runtime/gpuaddon.bin` `bedc9c7d...`、`runtime/owner-trust.bundle` `5b8476d6...`，保留回滚备份 `boot-12gb-45b53b48.img`、`boot-12gb-dd3099d5.img`、`boot-12gb-4b3e9d88.img`、`boot-12gb-934d0ca7.img` 与 `boot-12gb-3f382f04.img`）在 `45b53b48...` 基础上合入 **`FIX-31`（`VtParavirt.cpp` 新增 `NativeSandboxGrantProcess = "*"`）**，放行 `com.apple.WebKit.GPU` 等无 user-client entitlement 的沙箱进程打开 `AppleVideoToolboxParavirtualizationUserClient`（`buffers()` 直接在内核态调用 `createMappingInTask`，无需改 XNU 补丁）；无权限探针已由 `count=16` / 全 `0` / MACF 拒绝恢复为 `count=21`（5 个 `paravirtualized:UniXNU` 解码器均 `hw=1 rate=400`）、`VTIsHardwareDecodeSupported` `avc1=1 hvc1=1 hev1=1 vp09=1 av01=1`（`vp09` 需注册 supplemental）及零 MACF 拒绝，待 MobileSafari 刷新 `https://ruanyoutech.com/test/` 复核。此前 `FIX-29`（Touch ID 自动解锁，已归档待实测）、`FIX-30`（4 编码硬解 21/21 支持流实测通过）与 `FIX-31`（`VtParavirt.cpp` `NativeSandboxGrantProcess = "*"`，放行 `com.apple.WebKit.GPU` 恢复 `H.264 HW` / `VP9 HW`）均完整保留。最新 `24C101` 洁净镜像（`boot-12gb.img` `cb8a846c...`，`91717632 B`、`kernel.macho` `97eb5cb4...`、`payload.img` `78250717...`，回滚备份 `boot-12gb-b7034739.img` 已保留）合入 **`FIX-32`（`VtHost.cpp` 新增 `vtpv` `dcap` 处理函数）**，按 SM8550 与 `decodableFormat()` 实际能力向 `VTCopyHEVCDecoderCapabilitiesDictionary()` / `VTCopyAV1DecoderCapabilitiesDictionary()` 回复 `bplist00` 字典（`avc1` 66/77/100、`hvc1`/`hev1` 1/2、`av01` 0 4:2:0 8/10-bit；`dvh1` 等不支持编码返回 `-12900`）；实机 `vt_caps_probe` 已验证 `HEVC` 含 `VTSupportedProfiles=(1,2)` 与 `VTPerProfileSupport`、`AV1` 非空含 `VTSupportedProfiles=(0)` / `ChromaSubsampling=("110")` / `ColorDepth=("08","10")` 且均 `VTIsHardwareAccelerated=1`，用户在 `MobileSafari` 刷新 `https://ruanyoutech.com/test/` 实测为 **`H.264 HW  HEVC HW  VP9 HW  AV1 SW`**（`FIX-31` 与 `FIX-32` HEVC 已验证完成，剩余 `AV1 SW` 已归档为 `ISS-18`）。`FIX-35` + `FIX-36` + `FIX-37` + `FIX-38`（XnuSU Stage 2A/2B/2C 与 `ISS-20` 修复，已在 `boot-12gb-fbe05320.img` `fbe05320...`、`91885568 B`、`kernel.macho` `f7a1722d...`、`payload.img` `230eec88...`、`launchd.plist` `cdhash d3fa1842...` 上实机验证 `jb=0 xnusu=1` 独立接管通过，保留回滚备份 `boot-12gb-77a7725b.img`、`boot-12gb-ff989e73.img`、`boot-12gb-a9d1e6e8.img`、`boot-12gb-b4fe87bd.img` 与 `boot-12gb-pre-xnusu.img` `980a45d5...`；`board.toml` 已切换 `jb=0 xnusu=1` `kernel_args=973 B` 并经 `extra_daemons` 合入 `configs/daemons/org.unixnu.xnusud.plist`）将 `patches/xnu-12377/sheng-xnusu.patch`（`77834 B`）接入 `series`：`org.unixnu.xnusu` kctl、内核级 `XSTF` tweak 过滤下沉（`SET_TWEAK_FILTERS`/`GET_TWEAK_FILTERS` 与严格零注入闸门）、`launchd` 冷启动自启 `xnusud` 与 `kqueue EVFILT_PROC NOTE_EXIT` 回收、`maybe_restart_springboard_once()`、`vfs_context_kernel()` 检查 `XnuSULoader.dylib`（修复 `xpcproxy` 隐身拒绝）、最小权限 `xnusu_k_tweak_allow_hidden_path()`、`mac_vfs.c`/`mac_file.c` `jb=0` 严格隔离、`kern.unixnu_xnusu_diag`，以及 `XnuSU/modules/sheng-display-fixes/` 将 `ShengFullScreenFix.dylib` 与 `ShengOrientationFix.dylib` 迁入零 `root` `SpringBoard` 规则 `id=2`（`profile=0x6`；`SpringBoard` PID `233` 实测同时映射三 dylib，`injects=1/897 exec`、`out=0xff`、`hdeny=0`、`/private/var/jb` 不存在、`18` 条原装 `bindfs`；`XNUSU_PROF_PLATFORM_BIN` 仍预留未消费；详见 [../XnuSU/](../XnuSU/README.md)）。`FIX-39`（Stage 2D SwiftUI Manager App + 高清 KVM `1524×1016`，已在 `boot-12gb-95795ea7.img` `95795ea7...`、`kernel.macho` `3af1b1d7...`、`sheng-xnusu.patch` `82800 B`、`XnuSUManager.ipa` `211811 B`/`f557c12f...`/`CDHash 1f390da4...` 上实机验证，保留 `boot-12gb-fbe05320.img` 回滚）新增 `XnuSU/manager/`（零 `root`/零 `no-sandbox` `org.unixnu.xnusu.manager`，规则 `id=3` `profile=0x40`）、`kern_control.c`/`mac_socket.c` 唯一 kctl `XNUSU_K_PROF_MANAGER` 放行、`XNUSU_CMD_GET_DIAG (13)`、`xnusud` 3 s 内核→磁盘自动持久化回写，以及 root-only `kern.unixnu_fb_frame_hd`（`1524×1016` 24-bit RGB888 PNG `/api/kvm/frame-hd`）。`FIX-40` 与上游非 Touch ID 同步（`boot-12gb-438c0b39.img`，保留回滚）已在 `slot_b` 实机验证。当前最新运行于 `slot_b` 的 **`boot-12gb-9a952e6c.img`**（`9a952e6c...`，`91910144 B`，源 `kernel.macho` `ef01f800...`、`payload.img` `20a6b68b...` `176 MiB`、`trust_cache` `a13c0732...` 保留 `8bf3ef9e...` 与 `046e8ae4...`，保留回滚 `boot-12gb-bbd328ef.img`）在 `FIX-41`/`FIX-42` 基础上合入 **`FIX-43`**（冷启卡顿治理与 `XnuSU` Pre-`launchd` 预加载）：1）在 `BootWatchdogPolicy.c` 的 iPadOS `lite_jobs` 追加 21 项经 `24C101` `launchd.plist` 核实的纯遥测/OTA 上报任务（宿主机 ASan/UBSan 双端 PASS；冷启 SSH `38s → 25s`，稳态进程数 `382 → 292`，19/21 已消失，仅 `analyticsd` `0.06%` 与 `osanalyticshelper` 被 `launchd` 强拉）；2）新增 `xnusu_boot_preload_from_disk()` 在 `exec launchd` 前预加载策略/叠加/过滤表（实测 `pre=1`），并在 `xnusud`（`5b9a815a...`）补齐 `sb_exec=1/0` 防漏注入护栏（实测 `SpringBoard` `PID 30` 首启因 `csvnode_get_blob()==NULL` 报 `r=2`、`injects=0`，热重启至 `PID 386` 后恢复 `injects=1 sb_exec=2/1`）；3）实锤 `/private/var/tmp/` 重启必清且 `iconservicesagent` 沙箱拒绝写 `/private/var/db/NativeAdrenoMetal.cache`（空 `64 B`），已从工作区 `board.toml`/`BootWatchdogPolicy.c` 撤回该覆盖（下次重打 `payload` 生效）；4）定位冷启 `t=35..70s` 飙至 `95.5–96.3°C` 的真正突发大户为 `lsd`（`154%`）、`audiomxd`（`58%`）、`containermanagerd`（`28%`）、`linkd`（`65.6%`）、`iconservicesagent`（`64.8%`）、`PosterBoard`（`56.6%`）、`WeChat`（`55.8%`）、`amsengagementd`（`54.6%`），`t=85s` 回落至 `total_cpu=13.1%`；5）优化 `UniXNU/scripts/build-fileset-release-reference.py` 支持持久增量工作区与 `lto-seeds.json` 单遍 LTO 链接（`9 stubs, 67 omitted exports`，11/11 单测 PASS）。`FIX-41`/`FIX-42` Chrome `UniXNU-Bench v2.3` 成绩（冷 `8,988` / 热 `8,942`、`GPU 41,220` / `40,955`、`Metal 36/36 - 227ms`、`WebGPU 456.8/457.6 GFLOPS`、`PSO 31.9/33 ms/PSO`）与 `FIX-33` 均完整保留。当前最新运行于 `slot_b` 的 **`boot-12gb-b8457484.img`**（`b845748475667f2d965fc65a18fc1a78bb49ff40915a51e1c41928f2464ec544`，`91910144 B`，源 `kernel.macho` `82a526b4...`、`boot.json` `kernel_sha256` `9eb5c060...`、`payload.img` `45aafbc7...` `184549376 B`，保留回滚 `boot-12gb-f0657c57.img` / `boot-12gb-9a952e6c.img`）合入并实机验证了 **`FIX-44`**（修复 4 层重复 black blank 触发 `SwapWait 5.00 s` 超时、导致息屏后 5 s 内按电源键无法唤醒的根因）：先在诊断镜像 `boot-12gb-f0657c57.img` 上经只读 `native_legacy_swap_dbg[16]` 实锤每次第 2 帧 blank 命中 `!displayMmioReady()`（`kskip=0x10`、`flg=0x12`、`to=2`）且未检查 `!directBoot`，滞留 `head` 5.00 s 直到 `cancelSwapsAfterTimeout()` 触发，期间 SpringBoard 把按压误判为 `_performSleep`。补上 `if (!directBoot)` 护栏后，已 `directBoot=true` 且 MMIO 关闭时的冗余黑帧不再触碰 DPU MMIO、直接退休（`check-multilayer.py` 用例 `6d` 双模式、`check-pm-standby.py`、`check-button-probe-host.py`、`test_power_key.py` 全 PASS）。实机验证：冷启 SSH `20.5 s`、8/8 息屏唤醒矩阵全过（`0.5/1.0/2.0/3.0 s` 延迟及 `20/40/60/150 ms` 脉宽全部一按即醒）、`to=0`、`kskip=0x0`、`rfail=0`、`validated=retires=1423`（`1403+20`）、`vb=vwb=kblk=blank=20`；本次开机 `tracev3`（`07:50:09..07:53:07`）内 `IOMobileFramebufferSwapWait took 5.00 seconds` 为 **0 次**，`on->off` 过渡耗时由 `~5.02 s` 降至 **`9.0..22.0 ms`（均值 `16.8 ms`，`n=9`）**。同批重打的 `payload.img` 已带入撤回后的 `iconservicesagent` 环境变量，并修复了 `UniXNU/scripts/build-fileset-release-reference.py` 增量同步丢失可执行位（`st_mode`）的问题（11/11 单测 PASS）。`kern.unixnu_disp_diag` 保留只读 `[btn diag]`，待下次人工按压实体电源键确认 `btn_irqs`（`FIX-34`）。当前最新运行于 `slot_b` 的 **`boot-12gb-7de920ba.img`**（`7de920bad727f72d27453fae1e9f6a6c89fe74383fd727909c8c22dc60a51cc7`，`91914240 B`，源 `kernel.macho` `256226fa...`、`boot.json` `kernel_sha256` `95316556...`、`payload.img` `0f7fa726...` `184549376 B`，保留回滚 `boot-12gb-b8457484.img`）合入并实机验证 **`FIX-45`（`XnuSU` Stage 3A/3B/3C）**：新增 kctl `19..24` RPC 邮箱与 `<= 16 MiB` 分片传输槽、安全 `.zip` 安装/升级（保留 `moddata/`）、`customize`/`uninstall`/`action` 钩子、`64 KiB` 分块流式 SHA-256 应用扫描（63 个应用，全 8 个用户应用 `CDHash` 含微信 `f62f222e...` 与哔哩哔哩 HD `a47b158f...`）、4 内置 + 自定义能力模板、`mod-health.json`、`backup/restore`、`bugreport.zip`、`GET_LOG` `8193 B` 边界修复与离线 `ModuleWebUIView`（`xnusu-mod://` `HTTPURLResponse` + 错误兜底页，严禁 `ksu.exec`），保持 `XnuSUManager`（`b6089709...`、`591729 B`、`CDHash=ec4ddf9b...`）零 `root`/零 `no-sandbox`（新版 `ManagerStyle.swift` UI 与 `AppIcon.png` 已完成真机修复验证：改用 `Bundle.main` + `UIImage(contentsOfFile:)` 加载 `AppIcon76x76@2x~ipad.png` 修复 `ManagerMark` 空白、将 `managerCard()` 阴影移入背景形状层消除花屏、重启按钮组改用 `ViewThatFits(in: .horizontal)` + `.fixedSize()` 修复按钮文字消失）。实机 CLI、全量 kctl `19..24` RPC 与 HD KVM 全界面（概览、授权、模块、`ModuleWebUIView`、`Action` 弹窗、`AppPickerSheet`、`8 KiB` 守护进程日志）全部验证通过（`warnings: []`、`GopFramebuffer` `validated=retires=11572 uerr=0`、`ufs timeouts=0`）。当前最新刷入 `slot_b` 的 **`boot-12gb-authdiag10.img`**（`9484cba150056516f9ded12cfa56d7fe61425e950ed26c38b482ea91fc082fa3`，`91942912 B`，源 `kernel.macho` `e05b218e...`、`payload.img` `e3787045...`、`trust_cache` `fa4a9f73...`、`gpu_addon` `1137fede...`、`fd` `2c7fe77a...`、`libunixnu_fairplay_store.dylib` `CDHash=b1623465...`、`libunixnu_ios_auth_compat.dylib` `CDHash=b04fb712...`，保留回滚 `boot-12gb-authdiag9.img` / `boot-12gb-authdiag8.img` / `boot-12gb-authdiag7.img`）基于 `authdiag9` 定位结果（`MZAuth` 已被打入 `retry-after=2885 -> 2819` 空 `200` 锁定、`MZPurchaseDaap` `401` 被 `AMSURLProtocolHandler` `-999` 取消、`AppStore` 延迟加载错过 `AMSDevice` hook），新增 `AMSURLSession` `didReceiveResponse:completionHandler:` 零 PII `resp_diag`/`resp_diag_req` 诊断、惰性 `AMSDevice`/`SSDevice` 身份与 `hardwarePlatform` hook，以及 `accountsd` `MZAuth` 冷却与 `4 次/60s` 突发限流（`127.0.0.1:1/unixnu-mzauth-cooldown`）；待设备重新连接并完成启动核验。此前 **`boot-12gb-authdiag9.img`**（`e080086e4931e46aa75a40e05454b7e715b7cf2c7b473c8e46784d2eeffdebd5`，`91942912 B`，源 `kernel.macho` `e05b218e...`、`payload.img` `c4ea6a4a...`、`trust_cache` `bc1e70fa...`、`gpu_addon` `d765a698...`、`fd` `2c7fe77a...`、`libunixnu_fairplay_store.dylib` `CDHash=641ecd1e...`，保留回滚 `boot-12gb-authdiag8.img` / `boot-12gb-authdiag7.img`）在 `authdiag8` **实机已验证 App Store 登录成功**（`auth_native_mode.txt=mas-ua` + `/store?reprovision=1` → `MZAuth /auth/v1/native/fast` `HTTP 200`、`2373 B`、`status=0`、`m-allowed=1`、`dsPersonId`/`passwordToken`）的基础上，修复软件安装失败（`buyProduct` `http=200 len=0 err=100/AMSErrorDomain` 与 `appstored` `body=2045` `HTTP 401` 循环）：1）移除 `hook_fp_devtype()` 中的假标识 `"REDWOOD-STORE-CLIENT"`（`RW_STORE_ALIGN_DT` 返回 `dt:1`，默认返回 `nil`）；2）`rw_fetch_store_amd_headers()` 补齐 `X-Apple-AMD-RINFO` 透传；3）接入 `rw_store_aligned_request()`（`store_align=ua` 可选开关，默认保持 `guid`），并在 `inject_store26.m` 增加零 PII `http_diag` / `buyProduct resp_meta` / `magic=` 诊断（`6/6` 单测 PASS）。此前 `authdiag6` 已验证：1）[sheng-amfi-interpose.patch](patches/xnu-12377/sheng-amfi-interpose.patch) 在非 macOS 端补齐 `AMFI_DYLD_OUTPUT_ALLOW_LIBRARY_INTERPOSING`（`0x40`，`0xbf -> 0xff`，`out=0xff` 且 `dlsym("SecItemAdd")==hook`）；2）`ios_auth_compat.m` 新增 `ACDKeychain` swizzle、10 个 `CDPDKeychainSync`/`CDPDClientHandler` hook、后台 `fmflocatord` `svc=1` `setShouldPreventInteractiveAuth:YES`（`noUI=1 sup=1`）及 `X-Apple-AMD-RINFO` 透传；60 s 冷启 `cap_loop6.logarchive`（`250,066` 行）确认 `SBUserNotificationAlert`、`Apple账户验证`、`Synchronize Keychain State`、`Passcode not set`、`-25293`、`accounts Code=13`、`-5700` 全为 **`0`** 且零新崩溃；3）设备当前已置 `auth_native_mode.txt=mzfinance`（待用户完成 App Store 交互登录与免费应用下载实测）。已知问题、待验证修复与待做任务见 [TRACKING.md](TRACKING.md)，子系统记录见 [porting.toml](porting.toml)。采用 [BSD-2-Clause-Patent](LICENSE) 许可证。
