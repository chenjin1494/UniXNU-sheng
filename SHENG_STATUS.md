# sheng 已知问题、待验证修复与待做任务

> 最后更新：2026-12-24 00:20 (+08:00)
> 维护规则：见 `AGENTS.md`（每次代码/补丁/脚本/镜像修改及每次实机测试结论后必须同步更新本文件；严格区分已实测事实、假设与未验证项）。

---

## 1. 当前设备与镜像基线

- **目标设备**：Xiaomi Pad 6S Pro 12.4 (`sheng`, SM8550, Adreno 740, `iPad17,3`)
- **系统版本**：iPadOS 27.0.1 (`24A446`, Darwin `25.5.0`)
- **唯一测试槽位**：`slot_b`（严禁触碰 `slot_a`）
- **调试方式约定**：已打通 root SSH 调试，后续不再使用 `sheng-debug`（`shengctl` / `sheng-debugd`）作为主要调试路径。
- **上游三仓同步状态（2026-12-24 已验证）**：
  - `UniXNU`（`main`）：`733ec93` → `6a8a363`（+21 commits，无冲突）；同步干净子模块 `AppleKeyStoreState`→`f08daaa`、`ArmDTPlatform`→`8491e98`、`NativeMetal`→`7b8620c`、`XnuPrelink`→`0ac4483`。
  - `UniXNU-sheng`（`main`）：`358df51` → `7ef6081`（+56 commits），已解决 7 个主仓文件（`ShengBattmgr.{h,c}`、`ShengBattery.cpp`、`TouchProbe.cpp`、`battmgr_host.c`、`build-gop-legacy-display-27.py`、`porting.toml`）及 `drivers/QcomDwc3`（`7c13943` → `61dec8a`，3 个文件）冲突；本地改动完整保留，原 stash 备份（`pre-sync-7ef6081` / `pre-sync-61dec8a`）保留未删。
  - `uefi-sheng`（`sheng`）：已是最新 `f8cd5789`。
  - 已提交并快进推送 5 个差异仓库到 `github.com/chenjin1494`（remote `fork` → `main`，保留 `origin` 指向官方上游）：`GopFramebuffer@318ffde`、`NativeIOA2Audio@ea42024`、`QcomDwc3@917e51d`、`UniXNU@43ac097`、`UniXNU-sheng@e575750`。
  - 宿主机单测结果：`check-battery-host.py` PASS（21638+25）、`check-charge-thermal-host.py` PASS（227+13）、`check-charger-auth-host.py` PASS（2214）、`check-touch-wake-host.py` PASS（11）、`QcomDwc3/tests/ucsi_host.cpp` PASS；`check-charge-policy-host.py` Phase 1/2 PASS，Phase 3 因 `BootDiagExport.c` 本就不含本地 charge-policy 区块失败；`check-dpu9-backend-host.py` 因宿主机路径缺少 `dpu/Sm8550Dpu9Catalog.h` 未跑通（未做实机构建/刷机）。
- **当前最新基线镜像（`fairplay-io36`，已刷入 `boot_b` 并完成实机肉眼验收：原生 144 Hz 双半屏完整点亮）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO36/boot.img`（`64,184,320` B）
  - `boot.img` SHA-256：`cdee87d6e50d4112336a6e7a111e53ae6a8b2f82736f93098495a7f17af71add`
  - `debug_build`：`0de95f0a4b054de52537725a`
  - `ShengDpu9Backend.o` SHA-256：`d39ce3460bee8d84cc2630a743f3336b4349c156bfe2143683a6d60a4277554f`
  - **根因 100% 锁定（二分法 + 120 Hz 对照实测）**：
    - `IO26`（120 Hz）双半屏完全正常；`IO27–IO31` 因未缩放 `INTF_PROG_FETCH_START` 导致全屏黑屏；将 `IO35` 内核改为 `display-hz=120`（完全跳过 144 Hz 切换）后**依然右半屏黑屏**，100% 排除 144 Hz 切换本身，直接锁定为 `IO31` 在 `UniXNU-sheng/package/ShengDpu9Backend.cpp` 中误引入的 `kCtlMixerBorderOut`（`CTL_LAYER_0/1` `BIT(24)`）与 `kCtlFlushCtl`（`BIT(17)`）导致右半屏 `LM1` 输出黑屏（该改动原为排查 50 ms 锁存超时所加，事后证明真正根因是 `IO32` 的 `PROG_FETCH_START`，`IO31` 改动完全多余且破坏右半屏）。
  - **核心修复**：在 `UniXNU-sheng/package/ShengDpu9Backend.cpp` 中回退 `IO31` 的 `kCtlMixerBorderOut` 与 `kCtlFlushCtl`，完整保留 `IO35` 零拆解视频模式动态 HFP 144 Hz、`IO32` `PROG_FETCH_START` 缩放与 `IO33` 240 Hz 触控。
  - 脚本与校验：`sheng-build/sheng-debug/scripts/build_fairplay_io36.py`（`--verify` PASS 30 files）。
  - **实机验收结果（2026-12-23，用户肉眼确认通过）**：
    - 用户确认左右双半屏均正常显示，无黑半边。
    - `kern.unixnu_display_hz: 144 (0x90)`；`kern.unixnu_display_timing: hz=144/144 mhz=138579 sw=1/0 e=0 i1=2730002/1378146/1362472 i2=2730002/1378146/1362472 dsi=8950272/8950272 ctl=0/6/2/3/0 dpu9=1/1228/1225/3/1227 b=1652896/1634097`（`1227/1228` VSYNC 锁存，命中率 99.92%，`ctl=0` 无卡死）。
    - `[disp intf]`：`i1` / `i2` 同步 `fc=70292 lc=1584/1585`；`[disp dsi0]` == `[disp dsi1]`（`ctrl=0x1f7 st0=0x2008`）；`[disp pm]` `dcs=4/0 err=0`；`[gpu dcvs]` `level=8 changes=75 failed=0 busy=36%`。
    - **待后续优化项（用户肉眼反馈）**：当前 `IO36` 虽已跑在物理 144 Hz 且双半屏完整显示，但用户肉眼操作体感仍偏卡顿；后续专项排查与完善（重点方向：IOMFB/QuartzCore 144 Hz 帧提交节拍与硬件 VBlank 相位对齐、触控采样率/上报延迟、ProMotion 自适应降频策略及高负载 CPU 调度）。
- **上一中间构建（`fairplay-io35`，已由 `IO36` 取代）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO35/boot.img`（`64,184,320` B）
  - `boot.img` SHA-256：`2e56836ccb3985bd0dab964b481313ef0cff5a6978453f2eeb131f97d1be4a5b`
  - `debug_build`：`cc6244d0a87f86753edebf02`
  - `ShengDisplayStandby.o` SHA-256：`490318a97eef55ddfe37c1748244100a63ca6b03a0f1e7ac297f3f0b1b693972`
  - **根因定位（`IO34` 实机二分法确认）**：用户实拍证实 `IO34` 右半屏（`1524..3047`）仍黑屏，且运行期 `sysctl -w kern.unixnu_display_hz=120` 切回 120 Hz 后依然黑屏，证明根因是 `applyRefreshRateHw()` 中停 `INTF_1/2` + `dsiSwReset(1/0)` + `kickCtl0Start()` 拆解了 UEFI 已锁相的 Dual-DSI/DSC 管线导致从链路（`DSI1`/`DSC_1`）无法恢复。
  - **核心修复（`UniXNU-sheng/package/ShengDisplayStandby.cpp`）**：
    1. **零拆解视频模式动态 HFP（DFPS）**：`applyRefreshRateHw()` 彻底移除 `0x28/0x10/0x11/0x29`、`INTF_TIMING_EN=0`、`dsiSwReset()`、`VID_MODE_EN=0` 与 `CTL_START`；直接在视频模式 BLLP 发送 4 条速率 DCS（`FF 10` / `FB 01` / `B2` / `B3`）并 `restoreDsiVideoRegs()` → 等待 `DSI0 VIDEO_DONE`（VFP 消隐边界）→ 原地写入 `DSI_TOTAL` 与 `INTF_1/2` 新 HFP / 等比缩放 `INTF_PROG_FETCH_START` → 仅触发 `CTL_INTF_FLUSH` + `CTL_PERIPH_FLUSH` + `CTL_FLUSH`（不触发 `CTL_START`）在下一 VSYNC 原子生效。
    2. **紧凑遥测输出（`< 240` 字节不截断）**：`kern.unixnu_display_timing` 完整输出 `i1`/`i2`、`dsi0/1`、`ctl0`（`flush/intf/master/dsc/m3d`）与 `dpu9`。
  - **实机硬件遥测（2026-12-23，已刷入 `boot_b` 运行中，待用户肉眼确认右半屏）**：
    - `kern.unixnu_display_hz: 144 (0x90)`；`kern.unixnu_display_timing: hz=144/144 mhz=139726 sw=1/0 e=0 i1=2730002/1378146/1362472 i2=2730002/1378146/1362472 dsi=8950272/8950272 ctl=0/6/2/3/0 dpu9=1/492/489/3/491 b=1652896/1634097`。
    - 双链路寄存器 100% 对齐：`i1:en=0x1 st=0x1 fc=71875 lc=1374 | i2:en=0x1 st=0x1 fc=71875 lc=1375`，`[disp dsi0]` == `[disp dsi1]`（`ctrl=0x1f7 st0=0x2008 vid0=0x2009130 lane_st=0x1f00 clk_st=0x8067c3 intr=0x10000`），`ctl0` `dsc_active=0x3`（`DSC_0` + `DSC_1` 均在线），`dcs=4/0`、`err=0`。
  - 脚本与宿主机单测：`sheng-build/sheng-debug/scripts/build_fairplay_io35.py`（`--verify` PASS 30 files）；`UniXNU-sheng/scripts/check-display-standby-host.py`（C & C++ 236x2 checks PASS）。
- **上一中间构建（`fairplay-io34`，已由 `IO35` 取代）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO34/boot.img`（`64,184,320` B）
  - `boot.img` SHA-256：`f17fe61a8d594688ce245e86e6a0067d39750a0822c1059bd43f47e6558df7aa`
  - `debug_build`：`bc30a0d46baa468c0d6308b8`
  - `ShengDisplayStandby.o` SHA-256：`ddf6c84bfcba0d8484cff3b199cae2aba06217418cf453feba5f52bcdb874e09`
  - 基于 `fairplay-io33` 完整保留 240 Hz 触控、零间隙 `bench144`、DPU 9.0 `INTF_PROG_FETCH_START` 与 GPU DCVS 调优，根治 `IO27`–`IO33` 从白苹果开始右半屏（`DSI1` / `INTF_2`）黑屏问题：
    1. **完整 `DISPLAY_OFF (0x28) -> SLEEP_IN (0x10)` / `SLEEP_OUT (0x11) -> DISPLAY_ON (0x29)` 切换序列（`ShengDisplayStandby.cpp`）**：`applyRefreshRateHw()` 切换 144 Hz 前先在视频 BLLP 发送 `0x28`（50 ms）与 `0x10`（120 ms）让 NT36532E 安全休眠，再停 `INTF_1/2` 与软复位 `DSI1/0`，在 `SLEEP_IN` LP 命令模式下发送 `FF 10` / `FB 01`（补齐 CMD2 no-reload）/ `B2 00` / `B3 00` 并写入新 HFP 时序，最后发送 `0x11`（120 ms）与 `0x29`（20 ms）唤醒双链路锁相。
    2. **Bonded Dual-DSI 从机优先、主机殿后启停顺序（`ShengDisplayStandby.cpp`）**：`restoreDsiVideoRegs()`、`executeExitStandby()` 与 `applyRefreshRateHw()` 恢复 `DSI_CTRL` 时改为先 `DSI1`（slave）后 `DSI0`（master），重启 `INTF_TIMING_EN` 改为先 `INTF_2`（slave）后 `INTF_1`（master）。
    3. **双链路寄存器全量可观测性（`ShengDisplayStandby.h` + `ShengDisplayStandby.cpp`）**：`kern.unixnu_display_timing` 新增 `i2` 全套时序、`dsi1_tot`、`INTF_SPLIT_LINK` 与 `CTL_0` `master`/`dsc`/`m3d` 读回。
  - **实机硬件遥测（2026-12-23，已刷入 `boot_b` 运行中，待用户现场肉眼确认右半屏）**：
    - **最关键硬件状态修复证据**：`IO28–IO33` 期间 `dsi0 st0=0x2008` 而 `dsi1 st0=0x8`（从链路失步）；`IO34` 实测 `[disp dsi0]` 与 `[disp dsi1]` 已 **100% 逐位一致**（均 `ctrl=0x1f7 st0=0x2008 vid0=0x2009130 lane_st=0x1f00 clk_st=0x8067c3 intr=0x10000`）！
    - `[disp intf]` 双路帧号与行号完全对齐：`i1:en=0x1 st=0x1 fc=9626 lc=1824 hs=0x2730002 vp=1378146 | i2:en=0x1 st=0x1 fc=9626 lc=1824`。
    - `[disp pm]`：`dcs=8/0`（8 条 DCS 零超时，`dcs_us=29`），`err=0`；`[direct scanout]`：`flips=1266 latch>50ms=0 max=7656us mean=4163us copied=0`。
  - 脚本与宿主机单测：`sheng-build/sheng-debug/scripts/build_fairplay_io34.py`（`--verify` PASS 30 files）；`UniXNU-sheng/scripts/check-display-standby-host.py`（C & C++ 236x2 checks PASS）。
- **上一实机基线（`fairplay-io33`，已刷入 `boot_b` 并完成 240 Hz 触控子步采样 + 板端零间隙 `bench144` 实机验收）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO33/boot.img`（`64,184,320` B）
  - `boot.img` SHA-256：`5b56eb9e44b548c7439022a3bbc7d6e85f78e4641c152ce04e8a70ef57008cc7`
  - `debug_build`：`1978945bda6d74da4dd8a7e8`
  - `TouchProbe.o` SHA-256：`76d8aa354513c9a523789d7b9a9dc6c390934c7e416efdc9327476037548adbe`
  - 基于 `fairplay-io32` 完整保留 144 Hz 物理刷新率、DPU 9.0 `INTF_PROG_FETCH_START` / `CTL_FLUSH_MASK_CTL` / `BORDER_OUT` 修复与 144 Hz GPU DCVS 调优，新增 Step 3b 触控采样与基准改进：
    1. **240 Hz 触控采样子步（`UniXNU-sheng/package/TouchProbe.cpp`）**：`stroke()` 将原 `8 ms`（~115 Hz）步进拆分为 `4 ms`（~240 Hz）子步，总时长不变，消除合成拖拽与 144 Hz (`6.944 ms`) 屏幕节拍的拍频掉帧。
    2. **板端进程内零间隙基准与小数 `sleep`（`sheng-build/sheng-debug/device/fairplay-io4/unixnu_util.m`）**：修复 `cmd_sleep` 支持小数秒（`strtod` + `usleep`）；新增进程内 `bench144` 子命令（后台线程直接 `sysctlbyname("kern.unixnu_touch_inject")` 消除 ~300 ms 进程启动间隙，主线程每 100 ms 采集 `kern.unixnu_disp_diag`）。
    3. **确认 `[mfb lag]` 为 0 的原因**：`UniXNU/drivers/GopFramebuffer/NativeLegacyDisplay.cpp:1563` 仅在 `#if defined(NATIVE_LEGACY_MACOS) && NATIVE_LEGACY_MACOS` 下统计，iPadOS 构建默认不启用。
  - **实机无人值守验收结果（2026-12-23，`sheng-build/logs/bench_io33.log` & `io32_144hz_home.jpg`）**：
    - **原生 SpringBoard 峰值突破 120 Hz，达 `134.6 fps`（14/15 VSYNC 命中，93.3% 144 Hz 满帧）**：
      - `RAPID6_0GAP`（6 次零间隙连续往返滑屏）：峰值 **`134.6 fps`**（`14 flips / 15 VSYNCs / 104.0 ms`，另有 `118.7 fps`、`113.8 fps`），活跃段均值 **`75.6 fps`**（`134 flips / 1.771 s`），`panel_fc=143.39 Hz`，`latch>50=0`，`mean=4007us`，`copied=0`。
      - `DRAG_240HZ`（1.2s 连续 240 Hz 拖拽）：峰值 **`118.4 fps`**（`12/14 VSYNCs`），活跃段均值 **`79.4 fps`**（`141 flips / 1.775 s`），`panel_fc=143.63 Hz`，`latch>50=0`，`mean=3967us`，`copied=0`。
      - `CC_BLUR`（控制中心全屏高斯模糊下拉/收起）：峰值 **`107.3 fps`**（`14/18 VSYNCs`），活跃段均值 **`57.0 fps`**（减速尾段 ProMotion 自适应降频至 28–49 fps），`panel_fc=143.89 Hz`，`latch>50=0`，`mean=3988us`，`copied=0`。
    - **DPU 9.0 与 GPU 硬件遥测（累计 1,271 次翻转）**：`dpu9:1/1271/1268/3/1270`（**99.92% 硬件 VSYNC 锁存**）、`latch>50ms=0/1271 (0%)`、`mean_latch=4.025 ms`、`max=7.538 ms`、`waits>=8ms=0`、`copied=0`（100% 零拷贝直扫）、`[mfb e1] sw=215us gw=213us`、`[gpu dcvs] level=5 busy=3% failed=0 therm_cap=0`。
    - **画面与瓶颈定位**：`io32_144hz_home.jpg`（`335,236 B`）实拍确认 3048×2032 桌面清晰无撕裂；GPU 仅 3% 负载、显示直扫完全无瓶颈，当前活跃段均值停留在 75–79 fps 而非全程 144 fps 的主因是：(1) SpringBoard/UIScrollView 惯性减速段 ProMotion 自适应降频；(2) 开机 80–90 s 内后台任务叠加高频触控事件导致 `cpu3-6` 满载 `100%`（`95.1°C`，`thermal_level=1`）。
    - 验证完毕后已自动切回 `bb064ca7 fastboot` 充电。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io33.py`（`--verify` PASS 31 files）；`sheng-build/sheng-debug/scripts/bench_144hz.py`（新增 `--bench144` / `--continuous-only` / `--inertial-probe`）。
- **上一实机基线（`fairplay-io32`，已刷入 `boot_b` 并完成原生 144 Hz 硬件 VSYNC 锁存与帧率实机验收）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO32/boot.img`
  - `boot.img` SHA-256：`70d4fc2a5f694655dbd863ddfc21c36d1499d3618b102c7489012088a09790a5`
  - `debug_build`：`6cf30ef3b42a45c1676d6857`
  - `ShengDisplayStandby.o` SHA-256：`d7923d4863c91989b81fd37ef3f8fb7d16072745245838b2ecfcc5dcb99c5049`
  - 基于 `fairplay-io27` 经 `io28 → io29 → io30 → io31 → io32` 演进，完整保留 144 Hz 物理刷新率、PSCI 关机/重启、Metal 色彩修复、FairPlay 与 Wi-Fi，新增 Step 3 核心修复与优化：
    1. **根治 144 Hz 下 DPU 9.0 `CTL_0` 锁存永久卡死（`ShengDisplayStandby.h` + `ShengDisplayStandby.cpp`）**：实测定位到 120 Hz ABL 预设 `INTF_CONFIG=0x80800000`（启用 `PROG_FETCH_START_EN`）且 `INTF_PROG_FETCH_START`（`INTF + 0x170`）为 `1,634,097`，切至 144 Hz 后 `vsync_period` 缩短至 `1,378,146` 导致计数器永远无法触发 `PROG_FETCH_START`，`CTL_FLUSH` 永不清空（`IO28–IO31` 全部出现 `latch>50ms=100%`、`mean_latch≈50 ms`、帧率被锁死在 `13–15 fps`）。现捕获 120 Hz 基线 `INTF_PROG_FETCH_START` / `INTF_PROG_ROT_START` 并按目标 `h_total` 等比缩放（144 Hz 下 `pf=1,362,472`，位于 `ve=1,361,843` 与 `vp=1,378,146` 之间），同时在 `INTF_TIMING_EN` 重启前执行 `kickCtl0Start()`。
    2. **DPU 9.0 `CTL_FLUSH` 与 `BORDER_OUT` 对齐主线（`ShengDpu9Backend.cpp`）**：`programCtl0Mixers()` 与 `dpu9Present()` fast-flip 补齐 `kCtlFlushCtl (1u << 17)`（`CTL_FLUSH_MASK_CTL`），`CTL_LAYER_0/1` 补齐 `kCtlMixerBorderOut (1u << 24)`（ASan/UBSan 宿主机单测 PASS）。
    3. **Adreno 740 GPU DCVS 144 Hz 调优（`GpuPowerProbe.cpp`）**：适配 144 Hz `6.944 ms` 帧预算（实机确认活跃滑动时顺滑拉升至 `L5`/`L8`，`busy=5–18%`，`failed=0`）。
    4. **工具与基准脚手架**：升级 `unixnu-util` 支持多 KB sysctl；新增可复现自动化基准脚本 `sheng-build/sheng-debug/scripts/bench_144hz.py`（自动重启用毕切回 fastboot 充电）。
    5. **已否决路径（`IO28` 实测证伪）**：SM8550 上 `dpu-vblank=1`（`MDP_INTR_EN` bit 27 / GIC SPI 83）不触发中断（`irqs=0`），保持 `gopVsyncPll=1 + gopLatch2Stage=1`。
  - **实机无人值守验收结果（2026-12-23，`sheng-build/logs/bench_io32.log`）**：
    - **硬件寄存器与 DPU 9.0 锁存彻底恢复**：`hz=144 target=144 measured_mhz=148476`，`i1:hs=0x2730002 vp=1378146 ve=1361843 pf=1362472 cfg=0x80800000`（`base_vp=1652896 base_pf=1634097`），**`ctl0:flush=0x0`**，**`dpu9:1/645/642/3/644`**（`latches=644/645` 命中率近 100%）。
    - **直扫延迟下降 12 倍、`latch>50ms` 归零**：`[direct scanout] flips=652 mapped=3 mapfail=0 latch>50ms=0 max=7532us mean=4321us released=0 copied=0`（对比 `IO30/IO31`：`latch>50ms=285/285 (100%)`、`mean_latch=50093us` → `IO32` 降至 **`0/652 (0%)`**、**`mean_latch=4.15–4.32 ms`**，最大单帧锁存 `7.53 ms` 贴合单帧 `6.944 ms` 节拍）。
    - **连续 4 次滑动窗口帧率**：`SUMMARY_CONT` 呈显帧率由 `IO31` 的 `10.6–15.5 fps` 跃升至 **`37.6 fps`**（`panel_fc=451 / 3.136s = 143.79 Hz`，`latch>50ms=0`，`mean_latch=4155us`，`gpu level=8 busy=5%`；因每次独立 SSH `swipe` 指令间存在 ~0.4 s 空闲/减速窗口，活跃动画段实际帧率已逼近 144 fps）。
    - **待继续项**：(1) 构造真正持续动画负载（如长列表惯性滚动或持续渲染基准）量化持续 144 fps 稳态帧率与 `P99` 帧时间；(2) 检查 `bench_io32.log` 中 `kern.unixnu_cpufreq` 高负载 CPU 占用与 `[mfb lag]` 采样条件；(3) `io32` 首次截屏在启动后即时执行偶发 `rc=1`，下轮复测截屏。
    - 验证完毕后已自动切回 `bb064ca7 fastboot` 充电。
  - 脚本与宿主机单测：`sheng-build/sheng-debug/scripts/build_fairplay_io32.py`（`--verify` PASS 30 files）；`UniXNU-sheng/scripts/check-display-standby-host.py`（C & C++ 236 checks PASS）；`ShengDpu9Backend` ASan/UBSan host test PASS。
- **上一实机基线（`fairplay-io27`，已刷入 `boot_b` 并完成原生 144 Hz 实机验收）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO27/boot.img`（`64,180,224` B）
  - `boot.img` SHA-256：`caed3d6d21e2fa7fefe2280afecd6e333d201b9eb4c692f38e3f8bb4802a98ad`
  - `debug_build`：`c7d73ae57e9d58f0041263c4`
  - `kernel.macho` SHA-256：`208bbf806823eece1282bd0f1e455a443619083b37e8a194f7910c87a5a73981`
  - 基于 `fairplay-io26` 完整保留 PSCI 关机/重启 + 电源键长按组合键、`v4-render-fix8` Metal 色彩修复、IO24 `libunixnu_fairplay_store.dylib`、IO22 Wi-Fi RSSI 边界修复、DTB 与 FD；仅更新 `EFI/UniXNU/unixnu.toml`（`vsync=120 vsync-fixed=1` → `vsync=144 vsync-fixed=1 display-hz=144`）与内核 3 个对象（`ShengDisplayStandby.o`、`ShengDpu9Backend.o`、`hvg_sysctl.o`）：
    1. **NT36532E 原生 144 Hz 物理刷新率切换（`ShengDisplayStandby.h` + `ShengDisplayStandby.cpp`）**：基于官方 DTBO `n81a_36_02_0a_duledsi_dsc_vid` 与 UEFI XML 时序（`1190.09 MHz` DSI bit clock / PHY timings / DSC 1.1 不变，仅动态缩短 `HFP: 196 → 71`，`Htotal: 752 → 627`，配合 Dual-DSI LP DCS `FF 10` / `B2 00` / `B3 00`），实现停 `INTF_1/2` → 切 LP CMD 发 DCS → 更新 `DSI_TOTAL` 与 `INTF_1/2` 时序寄存器 → 重启视频模式并校验帧计数递增（卡帧自动回退 120 Hz ABL 基线）；支持休眠/冷启唤醒保持目标刷新率及 `display-hz=<144|120|90>` 启动参数。
    2. **DPU 9.0 后端对齐（`ShengDpu9Backend.cpp`）**：修正 `kNt36532eVbp`（`14u → 138u` 对齐官方 DTBO/XML `VBP=138, VSW=2`），并将 `dpu9SetRefreshRate()` 接入 `sheng_display_set_refresh_rate()`。
    3. **实时刷新率控制与遥测（`hvg_sysctl.c`）**：新增 `kern.unixnu_display_hz`（R/W）与 `kern.unixnu_display_timing`（RO，输出实时 `INTF_1`/`DSI0` 寄存器、120 Hz 基线与 100 ms 帧计数实测频率 `measured_mhz`）。
  - **实机无人值守验收结果（2026-12-23，`sheng-build/logs/io27_144hz_boot.jpg` & `io27_144hz_home.jpg`）**：
    - **硬件 DPU/DSI 144 Hz 寄存器逐比特命中**：`kern.unixnu_display_hz: 144 (0x90)`，`sw=1 fail=0 err=0 base=1`；ABL 120 Hz 基线 `base_hs=0x2f00002`（`Htotal=752`）、`base_vp=1652896`（`2198×752`）、`base_dsi0_tot=0x89502ef`（`2197, 751`）；切换后实测 `i1:hs=0x2730002`（`Htotal=627`）、`vp=1378146`（`2198×627`）、`pw=1254`（`2×627`）、`vs=87780`（`140×627`）、`ve=1361843`（`2172×627-1`）、`hctl=0x22b0030`、`dsi0_tot=0x8950272`（`2197, 626`）；5 次连续 100 ms `INTF_1_FRAME_COUNT` 采样均值 **`144.50 Hz`**（对应理论 `1190090000/6/2198/627 = 143.924 Hz` 的 14/15 帧整数量化）。
    - **IOMFB / QuartzCore 层**：`IOMFBDisplayRefresh` 实测发布固定 144 Hz（`displayMinRefreshInterval = displayMaxRefreshInterval = 29826161 = 2^32/144`，`displayMinRefreshIntervalMachTime = displayMaxRefreshIntervalMachTime = 166666 = 24M/144`）。
    - **画面与零拷贝直扫**：锁屏（`io27_144hz_boot.jpg`，`263,115 B`）与解锁滑动桌面（`io27_144hz_home.jpg`，`335,059 B`）画面清晰无撕裂/偏色/错位；`ShengScanoutV1` 实测 `copies=0, map=0, flush=0, convert=0, drain=0, direct10=3516`（100% 零拷贝 DPU 直扫）；Wi-Fi 自动连接 `192.168.31.124` 与 `kern.unixnu_power_info` 均无回归。
    - **未实测项**：(1) 设备内 `/private/var/jb/bin/sysctl` 精简版不支持写操作，待后续通过 `unixnu-util` 或测试工具验证运行时 `144 ↔ 120` 热切换及休眠唤醒保持；(2) 下一步（Step 3）重点实测连续高负载滑动/滚动时的实际合成帧率、GPU fence 延迟与 `dpu-vblank=1` 硬件 VBlank 节拍优化，将系统帧率稳定拉满至 `>= 144 fps`。
    - 验证完毕后已自动执行 `reboot-fastboot --wait` 切回 `bb064ca7 fastboot` 充电。
  - 脚本与宿主机单测：`sheng-build/sheng-debug/scripts/build_fairplay_io27.py`（`--verify` PASS 30 files）；`UniXNU-sheng/scripts/check-display-standby-host.py`（C & C++ 236 checks PASS）。
  - 备注：此前规划的路线 B（`/dev/hakios_fp` 内核透明按页还原）顺延至后续镜像。
- **上一实机基线（`fairplay-io26`，已刷入 `boot_b` 并完成无人值守实机验收）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO26/boot.img`（`64,180,224` B）
  - `boot.img` SHA-256：`7d9893cbe6ecd3a1467852b9a9bc183ab8f71b4fcdecd07dfec76ddeb5038f6f`
  - `debug_build`：`1b826d9634047dc57ed4fe0f`
  - `kernel.macho` SHA-256：`10cbd5f9897ea6be82c38a2f32d648b5f8b26c383745575a6e0c5edf6dbe0e54`
  - 基于 `fairplay-io25` 完整保留 `v4-render-fix8` Metal 色彩修复、IO24 `libunixnu_fairplay_store.dylib`、IO22 Wi-Fi RSSI 边界修复、`unixnu.toml`、DTB 与 FD；仅更新内核 4 个对象（`BootReset.o`、`SourceStorage.o`、`ButtonProbe.o`、`hvg_sysctl.o`）：
    1. **打通 iPadOS 27 关机/重启平台回调（`BootReset.c` + `SourceStorage.cpp`）**：移除 `boot_reset_install_platform()` 与 `BootPower.h` 的 `XNU_TARGET_OS_OSX` 宏限制，将 XNU `PE_halt_restart` 挂载到 PSCI `SYSTEM_OFF`（`0x84000008`）/ `SYSTEM_RESET`（`0x84000009`），并导出 `boot_reset_platform_state[3]`。
    2. **单按物理电源键长按呼出原生“滑动来关机”界面（`ShengWake.h` + `ButtonProbe.cpp`）**：新增 `ShengPowerLongPressChord` 状态机（`power-longpress-chord=<0|1|ms>`，默认 `350 ms`，早于 SpringBoard `400 ms` `LockButton-longPress` 与 `750 ms` `terminalLockLongPress`）：单按电源键持续 `>= 350 ms` 时合成 `Power + VolumeUp` 组合键交给 `NativeHidInput` → `backboardd` → `SpringBoard` `SBSOSClawGestureObserver` → `SBPowerDownController`；短按（`< 350 ms`）正常锁屏/亮屏，物理同时按 `Power + VolUp` 保持原样不干扰截屏。
    3. **无人值守自测与遥测（`ButtonProbe.cpp` + `hvg_sysctl.c`）**：新增 root-only `kern.unixnu_touch_inject` `powerhold <ms>` / `tap -1 -1 <ms>`（走真实 `buttonsThread` → `ShengPowerKey` → `ShengPowerLongPressChord` → `NativeHidInput` 链路）及只读 `kern.unixnu_power_info`。
  - **实机无人值守验收结果（2026-12-23，`sheng-build/logs/io26-power-diag/`）**：
    - 首次实测 `1200 ms` 阈值时确认 `LockButton` 在 `400 ms`/`750 ms` 先行消费并灭屏；调整至 `350 ms` 重构刷入 `boot_b` 后：
    - `sysctl kern.unixnu_power_info` 实测返回：`platform=1 off=1 reset=1 chord_ms=350 sim_calls=1 chord_triggers=1 active=0`（证实 `PE_halt_restart` 成功安装、Gunyah/PSCI 同时支持 `SYSTEM_OFF` 与 `SYSTEM_RESET`、`ShengPowerLongPressChord` 正常触发与释放）。
    - 亮屏基线截屏 `io26v2_01_before.jpg`（`1,532,028 B`）后执行 `tap -1 -1 2500`，`t=2.0s` 实机截屏 `io26v2_02_during_2000ms.jpg`（`477,867 B`）**肉眼确认完整弹出原生中文“滑动来关机”滑块与“取消”按钮**。
    - 未实测项：因当前无人值守且需保持设备回到 fastboot 充电，尚未在真机上物理滑动触发 `SYSTEM_OFF` 彻底断电（需物理按开机键唤醒），留待人工手测确认。
    - 验证完毕后已自动执行 `reboot-fastboot` 切回 `bb064ca7 fastboot` 充电。
  - 脚本与宿主机单测：`sheng-build/sheng-debug/scripts/build_fairplay_io26.py`（`--verify` PASS）；`UniXNU-sheng/package/tests/boot_power_host.c` 与 `ShengPowerLongPressChord` ASan/UBSan 单测全部 PASS。
  - 备注：此前规划的路线 B（`/dev/hakios_fp` 内核透明按页还原）顺延至后续 `fairplay-io27`。
- **上一实机基线（`fairplay-io25`，已刷入 `boot_b` 并完成实机色彩验收）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO25/boot.img`（`64,176,128` B）
  - `boot.img` SHA-256：`3576a8232227d2b858e35513e246ebf37179d0f1359bc3bdcef4352c11b94258`
  - `debug_build`：`8481d48f6f065c97a2c0c44a`
  - 基于 `fairplay-io24` 完整保留 IO22 Wi-Fi 自动连接内核、IO24 `libunixnu_fairplay_store.dylib`（`buyProduct` 请求前剥离 `kbsync`）、`unixnu.toml`、DTB 与 FD；唯一更新 `addons/NativeAdrenoMetal.bundle` 至 **`v4-render-fix8`**（`driver_rev=24d15979cf470f90b312c2c5db42f41a80638e0b+sheng-render-fix8`，`UUID=C69CE352-575F-3BD1-820E-0AF4EB45ABB1`，`cdhash=34241bd40938e9532d56c1d4f8de69eeb620584f`，`signed_executable_sha256=6c51884d1a7f1f71727805dad1d7d268cc7d84c5150c32415300ca1162bf80bd`）：
    - 在 `NMShengRGB444` 新增 `mode=11`（`mtl=540` `MTLPixelFormatRGB8_420_2P`）与 `mode=12`（`mtl=543` `MTLPixelFormatRGB10_420_2P`），以 ARM64 NEON 直接解包 4:2:0 双平面原始码值 `(R=Cr, G=Y, B=Cb, A=255)`，不再误做二次 YCbCr→RGB 矩阵转换（保留 `500..505`/`520`/`525`/`564` 原有矩阵路径）。
  - **实机验收结果（2026-12-23，`sheng-build/logs/io25_appstore_today.jpg`）**：
    - 冷启 9s SSH 就绪、Wi-Fi 自动连接 `192.168.31.124`，解锁打开 App Store Today 页后，《原神》大型头图与腾讯视频宣传图色彩 100% 恢复自然准确，洋红/亮绿偏色彻底消除（**ISSUE-09 已实机闭环修复**）。
  - 脚本：`sheng-build/sheng-debug/scripts/build_native_metal_render_fix8.py`、`sheng-build/sheng-debug/scripts/native-metal-24d1597-sheng-render-fix8.patch`、`sheng-build/sheng-debug/scripts/build_fairplay_io25.py`
- **上一实机基线（`fairplay-io24`，已刷入 `boot_b` 并完成 `io24-buy.logarchive` 购买下载实测）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO24/boot.img`（`64,172,032` B）
  - `boot.img` SHA-256：`919d43086006c2f4c9c6e8eb93cdbc52d38a8e0874f2598e0029cfd24e2959b8`
  - `debug_build`：`b34f694ba7ad1cca6acb1391`
  - 内核与全部其他资产与 `fairplay-io22`/`io23` 逐字节一致；唯一更新 `lib/libunixnu_fairplay_store.dylib`（`422,256` B，UUID `958268A3-75E2-3D3D-9F0E-86C31D65542E`，cdhash `db893bc88d90d1967d422a73b608cb30e243ab1c`，SHA-256 `86cdc02c334e514bc1f8f05834f070205f28fe9a5160af95e13bfff4c4a5bdc0`）：
    - 在 `rw_buy_prepare_and_log_request` 中于重新生成 `X-Apple-ActionSignature`（`sha1_20`）之前主动移除 `buyProduct` 请求体中的合成 `kbsync`（与 `OSBuildType=internal` 并列剥离），确保首次与重试请求均直接命中 `MZBuy HTTP 200`（不再依赖 4s 冷却的 `probe500` 事后恢复）。
  - **实机验收里程碑（2026-12-23，`sheng-build/logs/io24-buy.logarchive`，`Persist/00000000000000de.tracev3`）**：
    1. **App Store 购买 + 下载 + 安装全链路 100% 跑通**：`buyProduct req ... tok=1 kb=0` 首包直接返回 `http=200 len=33941 err=0/none fail=none songs=1 dp=0 keys=[jingleDocType,keybag,metrics,pings,songList,status,+6]`；`tv.danmaku.bilibilihd` 成功下载并安装至 `/var/containers/Bundle/Application/F430FB8B-9617-4387-AE5B-08A97D92733A/bili-hd2.app`。
    2. **启动闪退根因 100% 实锤（FairPlay `cryptid=1` 未还原）**：点击打开应用时 `launchd` 报错 `posix_spawn(.../bili-hd2.app/bili-hd2) failed, error 0x55 - Bad executable (or shared library)`（`EBADEXEC`，errno 85），且安装阶段 `installd` 报 `FairPlay check for SINF validity ... returned error -42184`。设备虽已内置 `/usr/libexec/unixnu-fpdec` 与 `unixnu-anisetted` 自动监控器，但尚未导入 FairPlay 还原所需数据（`/private/var/db/unixnu-auth/fairplay/`）且镜像未含独立 `/usr/libexec/ldid` CLI（仅有 `/usr/lib/libunixnu-ldid.dylib`），内核也未移植 `/dev/hakios_fp` 透明按页还原器。
    3. **后续方向已定（路线 B：`/dev/hakios_fp` 内核透明按页还原，暂存待续）**：
       - 已确认 iPadOS 27（`24A446`）XNU 源码中 `bsd/kern/mach_loader.c`（L3992–4021）原生调用 `text_crypter_create` 且支持 `<kern/page_decrypt.h>` 的 `text_crypter_create_hook_set()`，`osfmk/vm/vm_apple_protect.c` 自带完整 `apple_protect_pager`，`redwood_fpdec.c` 已内置 4 个 `HAKIOS_FP_IOC_*` UAPI 与 `AUTO` 切换逻辑。
       - 当前前置阻塞项：宿主机为 Intel `x86_64` macOS `26.7.4` 且暂时无法在 Mac 上登录 Apple ID 下载打开软件导出 `SC Info` / `FPSENR2` 认证数据（本机 UU 远程与 `en1` 全局路由已修复恢复直连；FlClash 已配置 域名过滤 与 `UURemote*` `DIRECT` 并切回系统代理模式）。
       - 进度已保存，待后续决定先推进内核 `/dev/hakios_fp` 开发或解决认证数据来源后再继续 `fairplay-io25`。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io24.py`
- **上一实机基线（`fairplay-io23`，已完成 `io23-buy.logarchive` 5 路 A/B 实测并 100% 实锤 `buyProduct HTTP 500` 根因）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO23/boot.img`（`64,172,032` B）
  - `boot.img` SHA-256：`91a469429b9b0f8d687a6f3c9b286d5f29ae49e8f57c2c7059d71e1b7d0db81e`
  - `debug_build`：`3146179093e90e2dca582e80`
  - 内核与全部其他资产与 `fairplay-io22` 逐字节一致；唯一更新 `lib/libunixnu_fairplay_store.dylib`（`422,256` B，UUID `E477005E-D287-3FCC-B86C-5C1A933C6CC7`，cdhash `1b8e6e17e8847cd16f8251051ebd7103e99a60c8`，SHA-256 `fcbfeb53ac2a0988ef5215b5734e9adc8400d7f00af352846b9efe17ffde3f12`）：
    1. 基于 `io22-buy.logarchive` 实测证据：`thin_kept=1`（`taDev=iPad17,3`）与 `osbtStrip=1` 均已生效，但 `p60-buy.itunes.apple.com`（`MZBuy`）仍返回 `HTTP 500` 空体（`Content-Length=0`，`apple-timing-app=129 ms`），从而彻底排除 `OSBuildType=internal` 与剥离 `X-Apple-TA-Device` 两项嫌疑。
    2. `inject_store26.m` 补齐 `osVersion`/`osBuildNumber`/`Content-Type`/`User-Agent` 零 PII 日志，并在 `hook_decoder_result` 命中 `buyProduct HTTP 500 (0 B)` 时自动执行 5 路单变量 A/B 探测（`A:no_buy_tokens`、`B:ipad16_3_os26`、`C:no_kbsync`、`D:no_action_sig`、`E:mzfin_min`）；若任一路返回 `HTTP 200` 有效 plist，直接替换 `AMSURLResult` 响应放行下载。
    3. **实机定性结论（`sheng-build/logs/io23-buy.logarchive`，`Persist/00000000000000dd.tracev3`）**：`probe500[A:no_buy_tokens]` 与 `probe500[B:ipad16_3_os26]` 均仍返回 `HTTP 500 (0 B)`（排除 `buyTokens` 与 `iPad17,3`/`27.0.1` 机型版本）；**`probe500[C:no_kbsync]` 直接返回 `HTTP 200`（`33,852 B`，`fail=none`，`status=0`，`songs=1`，`dp=0`，含 `songList` 与 `keybag`）并触发 `RECOVERED!`**；随后 `appstored` 二次 `buyProduct` 重试命中 4s `probe500` 冷却期又带上合成 `kbsync` 导致再次 `HTTP 500` 中断——由此 100% 确认 `unixnu-anisetted` 合成 `kbsync` 是 `MZBuy HTTP 500` 的直接根因，遂出 `fairplay-io24` 请求前直接剥离 `kbsync`。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io23.py`；另修复 `sheng_auto.py` `start_usbmux_relay()` 每次建连动态解析 `DeviceID`（跨重启不掉线）。
- **上一实机基线（`fairplay-io22`，已验证冷启 Wi-Fi 自动连接与 `io22-buy.logarchive` 抓包）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO22/boot.img`（`64,167,936` B）
  - `boot.img` SHA-256：`2790f450ac88ffebd60ed4fb133a6aa64945d69ab44d76d0463e8767bfb04252`
  - `debug_build`：`51cea9027f6c094dfbf351b9`
  - `kernel.macho` SHA-256：`fd6604a65cb9893a32242610c3fbdb62430960eca5fd4804c60d924719b4d1ff`（基于 `fairplay-io18` 内核归档仅替换 `WifiNet.late.o`，保留全部 `fairplay-io21` 用户态资产含 `libunixnu_fairplay_store.dylib` `5f9f0d47...` 逐字节不变）
  - **开机不自动连 Wi-Fi 根因实锤与内核修复**：
    - 离线解压实机 `Persist/*.tracev3`（`0x600d` 块使用 Apple `ZBM` / `COMPRESSION_LZBITMAP` `0x702`）并反汇编 `/usr/sbin/wifid` 证实：`wifid` 冷启后正常执行 41 信道 Unified Auto-Join 扫描并发现了全部已保存 AP（如 `HOMEWAY2` `-18 dBm`、`HOMEWAY_5G` `-45 dBm`），但全部因 `1 'Below minimum RSSI threshold'`（`candidateNotAllowedReason=2 (LowRSSI)`、`bestRSSIDelta=-18`）被拒；根因为 `WifiNet.cpp` 未实现 `APPLE80211_IOC_RSSI_BOUNDS`（ioctl `106`），导致 `wifid` 将 `RSSI_THRESHOLD` 保持为默认 `0 dBm`，拒绝所有负 dBm 信号。
    - 修复：`UniXNU-sheng/package/WifiNet.cpp` 新增 `kRssiBounds = 106` GET 处理，返回 16 字节 `{version=1, min=-100, max=-10, threshold=-85}`。
  - **冷启实测验收（2026-12-23，零手动点击 Wi-Fi）**：刷入 `boot_b` 冷启后，SSH 上线 `T+0.9s` 即观测到 `en0 status: active`，`T+6.2s` 自动拿到 DHCP `192.168.31.124`（网关 `192.168.31.1`），NTP 时钟自动同步至 `2026-12-23T04:20:42Z`，`https://captive.apple.com/hotspot-detect.html` 返回 `Success`，Tailscale 远程触控投屏 `http://100.114.93.121:8788/` 返回 `HTTP 200`。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io22.py`
- **上一归档镜像（`fairplay-io21`，App Store `buyProduct` 用户态修复已完整继承至 `fairplay-io22`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO21/boot.img`（`64,167,936` B）
  - `boot.img` SHA-256：`fea66f347eb363a0c2e15b84dcf4088dd7fae8f4ade24c83403c4dbdeb961b42`
  - `debug_build`：`038e39c6473446e8f0c322a1`
  - 内核、`unixnu.toml`、`libunixnu_ios_auth_compat.dylib`、`NativeAdrenoMetal`、`unixnu-util`、`dropbear` 等全部资产与 `fairplay-io18` 逐字节一致。
  - 唯一改动：`lib/libunixnu_fairplay_store.dylib`（`421,840` B，16 KB 页适配，UUID `05275E68-F5D1-390A-BB7C-99AA7FCC6826`，cdhash `c9008accb91397c1a3d264bcc68f30b13d58260b`，SHA-256 `5f9f0d47be5e2ce2e0d92eecb9a9cd92dd6d63af13df70a073d99c18e7716e2f`）+ `wifi-bin/sheng-debugd`（UUID `CDEBBAD0-8130-3E6F-A6FD-0657888A82DD`）：
    1. `hook_ams_encode_purchase` 停止剥离 `X-Apple-TA-Device` 等 thinning 请求头（保留原生 thinning 头并记 `thin_kept`）。
    2. `rw_buy_prepare_and_log_request` 在生成校验值之前移除 `buyProduct` XML plist 中的 `OSBuildType=internal`，同步更新 `Content-Length` 并重新生成 `X-Apple-ActionSignature`。
    3. 补齐零 PII 兜底诊断：修正 `kbsync`/`buyTokens` 类型与长度日志（`kb=str:... bt=...`）、打印非敏感 `X-Apple-TA-Device` 值（`taDev=`），并在 `hook_decoder_result` 命中 `HTTP >= 400` 时打印过滤掉 Cookie/Token/Auth 后的完整 `NSHTTPURLResponse` 响应头（`buyProduct decRaw hdrs=[...]`）。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io21.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`；`sheng_auto.py pull-logs` 已加入 `"05"` uuidtext 前缀）。
- **当前实机运行镜像（`fairplay-io20`，已通过无人值守 `ram_boot.py fairplay-io20 --flash-boot-b` 刷入 `boot_b` 并上线，`kern.bootsessionuuid=664C9A75-3E17-4D83-BE28-7FD0C1003A9E`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO20/boot.img`（`64,167,936` B）
  - `boot.img` SHA-256：`d5a9aec09428ab7f307ebdddcca9cb3b4a9484f1a653ab17dcf1f5ca1d75b1ff`
  - `debug_build`：`2a8691aae998beb8b2328592`
  - 内核、`unixnu.toml`、`libunixnu_ios_auth_compat.dylib`、`NativeAdrenoMetal`、`unixnu-util`、`dropbear` 等全部资产与 `fairplay-io18` 逐字节一致。
  - 唯一改动：`lib/libunixnu_fairplay_store.dylib`（UUID `C4264E19-F8B6-3AF3-A3A1-3CA609E94C81`，cdhash `32a334a4702b190a3021cae27d767a15c1d2ef7f`，SHA-256 `91c3217aedb78018f716f7b68a64647ae875cef16839d6a7ad04f20e2727a855`）+ `wifi-bin/sheng-debugd`（UUID `BD02AB6C-D2DF-34B2-91C8-DBB77A804E76`）：
    1. 在 `g_is_appstored` 中挂载 `AMSURLResponseDecoder -resultFromResult:error:` 适配点（`hook_decoder_result` + `rw_buy_dump_raw_err`），在 `AMSURLSession` 抛 `AMSErrorDomain Code=301` 丢弃响应前，对任意 `buyProduct` `HTTP >= 400` 完整打印 `Content-Type`、长度以及最多 2048 B 的可打印 ASCII 原始响应体（按 384 B 分片输出 `buyProduct decRaw[off..end]: ...`）。
    2. 在 `rw_buy_prepare_and_log_request` 中保留 `io19` 的 `resign_sha1_20` 重新生成逻辑，并新增完整不截断的 `buyProduct keys=[...]`、脱敏非 PII 关键字段 `buyProduct meta=[...]`（`OSBuildType`/`ageCheck`/`ageRatingValue`/`asn`/`buySignatureTypes`/`hardwareFamily`/`hardwareModel`/`hasBeenAuthedForBuy`/`pricingParameters`/`productType`/`salableAdamId`/`appAdamId`/`appExtVrsId`/`mtApp`，及 `guid`/`kbsync`/`buyTokens` 仅长度）与 HTTP 请求头键名 `hdrs=[...]`。
  - **实机完整抓包与定性结论（2026-12-23 10:26，`kern.bootsessionuuid=61FFBFA7-F5B2-4E4E-9AC9-F6D4531AC677`，日志 `sheng-build/logs/io20-buy.logarchive`，拉完日志已自动切回 fastboot `bb064ca7` 充电）**：
    - **实锤 #1 — HTTP 500 响应体彻底为空（`0 B`）**：`hook_decoder_result` 成功命中，3 次 `tv.danmaku.bilibilihd`（`1093486973`，`pricingParameters=STDRDL` 已购重下）全部返回 **`buyProduct decRaw http=500 ctype=text/xml len=0`**，随后 `AMSURLSession` 报 `AMSErrorDomain Code=301`（`AMSStatusCode=500`，`AMSServerCorrelationKey=DXDY525BBN2KTSRMPF7DYKFUQE`）。此前 `CFNetwork` 统计的 `1378 B` 仅为响应头。
    - **实锤 #2 — 故障精确发生在资产签发/SINF 履约阶段（无关密码与 `asn`）**：`ProMovie`（`STDQ` 首次购买）第 1 次预检返回 `HTTP 200` 弹密码，而 `bilibili`（`STDRDL` 已购重下，跳过密码与 `asn` 直接履约）在第 1 次（`10:26:15`、`10:26:20`、`10:26:22`）全部当场返回 `HTTP 500` 空体。
    - **脱敏请求参数与 3 个核心根因嫌疑**：
      - `buyProduct req host=p60-buy.itunes.apple.com body=3577 hadSig=0 sigNow=1 sigAdd=sha1_20 amd=1/1 md=0/0 tok=1 kb=1`
      - `buyProduct meta=[OSBuildType=internal ageRatingValue=618 buySignatureTypes=[2] hardwareFamily=iPad hardwareModel=iPad17,3 pricingParameters=STDRDL productType=C salableAdamId=1093486973 appAdamId=1093486973 mtApp=com.apple.AppStore guidLen=40 kbLen=0 btLen=0]`（注：`kb=1` 实有 212 B `kbsync`，`kbLen=0` 为日志仅查 `NSData` 未查 `NSString`）
      - 请求头（28 个）：含 `X-Apple-ActionSignature`、`X-Apple-AMD`/`X-Apple-AMD-M`、`X-Apple-I-MD`/`X-Apple-I-MD-M`/`X-Apple-I-MD-RINFO`、`X-DSID`、`X-Token` 等，但 **`AMSPurchaseRequestEncoder` 主动剥掉了 `X-Apple-TA-Device`**（`stripped thinning headers (1: X-Apple-TA-Device)`）。
      - 3 大嫌疑：(1) **`OSBuildType=internal` + `hardwareModel=iPad17,3` + 剥掉 `X-Apple-TA-Device`** 导致 `MZBuy` 后端资产匹配/履约空指针抛 500；(2) **`AMSKeybag kbsync`（212 B, `tx=1`）与 `guid`（40 hex）/ `X-Apple-AMD` 配对或格式问题**；(3) **`AMSAnisette type=1 dsid=23038014486 unprovisioned (404)`**（`md=0/0`）。
    - **下一步**：离线审计 `inject_store26.m` 中 `OSBuildType`、`X-Apple-TA-Device`、`hardwareModel`、`kbsync`/`guid` 构造逻辑并与已验证能下载的 `DownloadDispatch` 路径对比定案。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io20.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`；`sheng_auto.py pull-logs` 已加入 `"C4"` uuidtext 前缀）。
- **上一实机基线（`fairplay-io19`，已归档保留，`kern.bootsessionuuid=D718962D-09EB-46F4-95B7-B29329E65FBF`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO19/boot.img`（`64,167,936` B）
  - `boot.img` SHA-256：`3368d6ca418a3ee412c3964493f08da8689654aee7e5590c7cab35c722434294`
  - `debug_build`：`9ee3aaad7f2890381d072e47`
  - 内核、`unixnu.toml`、`libunixnu_ios_auth_compat.dylib`、`NativeAdrenoMetal`、`unixnu-util`、`dropbear` 等全部资产与 `fairplay-io18` 逐字节一致。
  - 唯一改动：`lib/libunixnu_fairplay_store.dylib`（UUID `4312C334-DDAA-3E88-8A99-F7DD79BD8F7C`，cdhash `1ec3547789fcfe1185ba92a33e10e5b896ec13f1`，SHA-256 `b5637fadadd534bf68ecc8aa272cd7ba13b61a1be09ded64e067b1389fbebb3a`）+ `wifi-bin/sheng-debugd`（UUID `846782D7-DA61-3739-9417-3D9C27F53D00`）：
    1. `rw_buy_prepare_and_log_request` 移除 `!hadSig` 限制，所有 `body.length > 0` 的 `buyProduct` 请求（含确认 `AlwaysSometimes` 弹窗后的第 2/3 次重发）均重新计算 `X-Apple-ActionSignature`（覆盖复用 `NSMutableURLRequest` 携带的旧校验值，日志记为 `sigAdd=resign_sha1_20`）。
    2. 在 `g_is_appstored` 中为 `AMSURLSession` 挂载 `URLSession:dataTask:didReceiveData:` 适配点（`hook_sess_did_recv_data`），对 `buyProduct` `HTTP >= 400` 打印原始响应体前 256 可打印 ASCII 字节（`buyProduct rawErr http=%ld len=%lu head=[%s]`，零 PII），并在 `rw_buy_log_response` 提取 `error.userInfo["AMSStatusCode"]`。
  - **实机结论（`sheng-build/logs/io19-buy.logarchive`）**：排除旧校验值假设（第 2/3 次均成功 `resign_sha1_20`），第 3 次带 `asn` 的 `buyProduct`（`3957 B`）仍返回 `HTTP 500`（`1378 B`）并在 `AMSURLResponseDecoder` 抛 `Code=301`；`AMSURLSession -URLSession:dataTask:didReceiveData:` 未命中，已由 `fairplay-io20` 改挂 `AMSURLResponseDecoder -resultFromResult:error:` 接管。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io19.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io18`，已归档保留，`kern.bootsessionuuid=2782DE02-C778-43A0-AAF1-AABBC1D0BF79`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO18/boot.img`（`64,163,840` B）
  - `boot.img` SHA-256：`91de4b2b95f51d3d97cda11e42e2cc23625ee419b872ad26c348632a8ef50ec2`
  - `debug_build`：`6f0488893ac36583ddf92aa1`
  - `kernel.macho` SHA-256：`21862f9278af03494b41185e5725b94a265afb2a7953a643d6443ee4136fbd86`（receipt：`5bce57375cc1502dae5b4b88b75a7f3c9c07a09e72f3575ae6c0ab41e8a8bcfb`，`original_layout=true`，`branches=560`，`same_closure=true`，`ioa2_pac_matches=197`，`ioa2_thunks=46`）
  - `argument_bytes`：`{"install": 936, "xnu": 923}`（在 `unixnu.toml` 追加 `ca-triple-buffer=1`；内核 `BootWatchdogPolicy.o` `PE_builtin_boot_args` 内置 `timebase-user=1 armcpu-edge=1 cpufreq-boost=1 thermal=1 thermal-ms=100 thermal-level=1 gpu-owned-coherent=1`）
  - 4 大集成改动（全部离线验证通过）：
    1. **App Store `buyProduct` HTTP 500 修复与零 PII 诊断（`lib/libunixnu_fairplay_store.dylib`）**：UUID `708AFC2B-A5A3-364B-B77F-B6CB78DA0BD5`，cdhash `0cbd0827f2e33fab64da57ce2bbe5e1fc7ebfdfc`，SHA-256 `8fc4a7789b3df53fd67ad33a0b102aead1d6f3a0a179facbc1aea656dca61550`。链接 `-lMobileGestalt` 并以 `DYLD_INTERPOSE`（`__AUTH_CONST,__interpose`）替换失效 `MSHookFunction` 的 5 个 `MG*` 适配点；新增 `HardwarePlatform="t8150"` + `+[AMSDevice hardwarePlatform]` 回退；`appstored` `buyProduct` 自动补齐缺失的 `X-Apple-ActionSignature`（SHA-1 20B）并记录零 PII 请求头/体键名与 `HTTP >= 400` 响应摘要。
    2. **画面卡顿离线全链路审计与修复（ISSUE-06）**：在内核 `PE_builtin_boot_args` 开启与流畅 macOS 基线对齐的 5 项已验证开关——`timebase-user=1`（消除实测 `104,675/s` EL1 trap）、`ca-triple-buffer=1`（120 Hz CoreAnimation 三缓冲）、`armcpu-edge=1`（大小核 Edge 调度矩阵，减少 `backboardd` 落入 307–768 MHz A510 E 核）、`cpufreq-boost=1` + `thermal=1 thermal-ms=100 thermal-level=1`（P/Prime 升频 + 95°C 温控保护）、`gpu-owned-coherent=1`（通过一致性证明后免除冗余 CPU 缓存刷写）。
    3. **无人值守自动化系统（纯 root SSH + slot_b fastboot，零 `sheng-debugd` 依赖）**：
       - 内核层：`TouchProbe.o` 导出 `sheng_touch_inject()`；`hvg_sysctl.o` 新增 4 个 root-only（`uid==0`）`SYSCTL_PROC`：`kern.unixnu_fastboot_reboot`、`kern.unixnu_screen_scale`、`kern.unixnu_screen_shot`（RGB24 直读快照）、`kern.unixnu_touch_inject`。
       - 设备用户态：`unixnu-util`（UUID `CFE7A231-E2DF-33B9-82E3-5DE777BFE717`，cdhash `657ebafce8b0a7486068a82efe7491954bad7c22`）+ `dropbear`（UUID `AB88FE27-3026-3D2E-8AC1-C64EAE2ED36F`，cdhash `f88d2afe75b53eb29908349639d49d7d2ce063f0`）新增 `/private/var/jb/bin/{reboot-fastboot,screenshot,screenstream,tap,swipe,home,wake}`（链接 `CoreGraphics` + `ImageIO`）。
       - 宿主机控制器：`sheng-build/sheng-debug/scripts/sheng_auto.py`（支持 `ssh`、`status`、`reboot-fastboot`、`flash-boot-b`、`screenshot`、`tap`、`swipe`、`home`、`wake`、`stream` 本地 MJPEG 实时视频流与点击/拖拽网页控制台，已通过 `--self-test`）。
    4. **保留项**：`libunixnu_ios_auth_compat.dylib`（`IO17`）、`NativeAdrenoMetal`（`v4-render-fix7`）、`unixnu-sh`、`authorized_keys`、`launchd.plist`、DTB、FD 均与 `fairplay-io17` 逐字节一致；`owner_count=25`；`UniXNU/drivers/NativeMetal` 工作树干净。
  - **实机基线与自动化验收（2026-12-23，纯 root SSH + `sheng_auto.py`）**：
    - 首启 `kern.bootsessionuuid=02FD649B-EF98-42BE-8A29-1E189876679C`；`hw.tbfrequency: 24000000`、`hw.activecpu: 8`、**`machdep.timebase_traps: 0 (0x0)`**（1s 增量 `0`，对比 `fairplay-io15` 的 `104,675/s`，实锤 `timebase-user=1` 生效）；`kern.bootargs` 生效 `ca-triple-buffer=1`、`timebase-hz=24000000`、`vmm-hide=mobileactivationd,akd,adid,fairplayd`、`audio=4`、`fb-half=2`。
    - 实机 `/usr/lib/libunixnu_fairplay_store.dylib` SHA-256 `8fc4a7789b3df53fd67ad33a0b102aead1d6f3a0a179facbc1aea656dca61550`（`404,880` B）逐字节吻合；`unixnu-anisetted` `/health` 返回 `{"status":"ok","provisioned":true,"store_provisioned":true,"md_v1":true,"md_count":0,"kbsync":true,"rinfo":"84215040","version":"0.1.3"}`。
    - `IOMobileFramebufferLegacy` `ShengScanoutV1`：`direct=2767`、`copies=0`、`gpu8=0`、`gpu16=0`、`cpu8=0`、`cpu16=0`、`fence_waits=54`、`fence_us=24128`（平均 `0.447 ms`）、`slow_fences=0`、`fences_over_8ms=0`；`/private/var/mobile/Library/Logs/CrashReporter/` 零新增崩溃。
    - **无人值守全功能实测通过**：`kern.unixnu_fastboot_reboot: 1`、`kern.unixnu_screen_scale: 2`，7 个 `/private/var/jb/bin/*` 软链完整；`screenshot --scale 2`（`sheng-build/logs/io18-live-screen.png`，`1524x1016` 8-bit RGB PNG、`1,518,620` B、`0.77s`，像素分布 `min=0, max=255, avg=134.8, uniq=249` 非黑屏）；`screenstream --scale 4 --fps 12 --quality 0.65 --frames 6`（6 帧有效 JPEG，`61 KB/帧`，冷启含 SSH `0.98s`）；`wake`/`tap`/`swipe`/`home` 均返回 `0`；**`sheng_auto.py reboot-fastboot --wait` → fastboot `bb064ca7` → `fastboot reboot` → 自动回到 iPadOS SSH（`kern.bootsessionuuid` 切换为 `2782DE02-C778-43A0-AAF1-AABBC1D0BF79`）软件重启往返闭环通过**。
    - **待人工交互验证**：(1) 桌面/应用滑动 120 Hz 主观流畅度体感（ISSUE-06）；(2) 重新挂接宿主机 `8099`/`19836` 反向 SSH 隧道后在 App Store 点击“获取”实测 `buyProduct` 修复与零 PII 诊断日志（ISSUE-08）。
  - 脚本：`sheng-build/sheng-debug/scripts/fairplay_io18_kernel.py`、`sheng-build/sheng-debug/scripts/build_fairplay_io18.py`、`sheng-build/sheng-debug/scripts/sheng_auto.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io17`，已归档保留，`kern.bootsessionuuid=7A2CBEDE-AAC8-483E-A290-DBF2BB727D6C`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO17/boot.img`（`64,163,840` B）
  - `boot.img` SHA-256：`25369f4d264461823cc6c9629b75ca7a1baac91c6edd1d01e854a26e2e2a7ff4`
  - `debug_build`：`0ca27c8faf968401b1a5cb1f`
  - 内核、`unixnu.toml`、`libunixnu_fairplay_store.dylib`（`10640f1ab5bce2a55617f7c04129752b58e7886abf1d753a3160256fd1d24e80`）、`NativeAdrenoMetal`（`v4-render-fix7`）、`dropbear`、`unixnu-sh`、`unixnu-util` 均与 `fairplay-io16` 逐字节一致。
  - 唯一改动：`lib/libunixnu_ios_auth_compat.dylib`（UUID `02B8FDF4-68F7-3F21-8E94-C84379800B3B`，cdhash `cb0fc8b44d252bdd33ea594269cc0b69f06c04df`，SHA-256 `51f62fbbb9de92fe78f97bc6d1d46b944a42cf32c60852ff544e3c3a333b77dd`）+ `wifi-bin/sheng-debugd`（UUID `A931517F-7E26-3828-A4DA-1627EBCFD1BA`），严格限定 `g_is_accountsd` 移植 `inject_store26.m` 的 Store/AMS 兼容适配点（`AMSAnisette` type=1 `/md?dsid=` 与 type=2 `/store` + erase/sync、`AMSAnisetteProvisionTask` CoreADI 叶子、`AMSMescal`/`AMSMescalSession`/`AMSMescalFairPlay` → `http://127.0.0.1:8099/sign`、`AMSDefaults` `reversePushEnabled=2` / `enableRemoteSecuritySigning=NO`、`AMSUserAgent _sharedComponentFairPlayDeviceType=nil`、`AMSURLSession` `/auth/v1/native` 重写与零 PII 诊断日志、`NSBundle` 延迟加载重新对接）。
  - 实机基线验收（2026-12-23，纯 SSH）：实机 `libunixnu_ios_auth_compat.dylib`（`51f62fbb...`）与 `libunixnu_fairplay_store.dylib`（`10640f1a...`）SHA-256 逐字节一致；`hw.tbfrequency: 24000000`、`kern.hv_vmm_present: 1`（shell 侧）、`vmm-hide=mobileactivationd,akd,adid,fairplayd` 生效；`unixnu-anisetted` `/health` 返回 `{"status":"ok","provisioned":true,"store_provisioned":true,"md_v1":true,"md_count":0,"kbsync":true,"rinfo":"84215040","version":"0.1.3"}`；宿主机 `8099` Mescal relay（`/health=ok`）与 `19836` NAC relay 反向隧道均在线。
  - 脚本：`sheng-build/sheng-debug/scripts/build_fairplay_io17.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io16`，已归档保留，`kern.bootsessionuuid=796727C3-8E1E-43BD-9838-CC0963416612`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO16/boot.img`（`64,147,456` B）
  - `boot.img` SHA-256：`95bd828605008adff68c335a0fd1fa8d17f6a8c77825e5e9cb769353c225f4b6`
  - `debug_build`：`097158302720403a91b15905`
  - `kernel.macho` SHA-256：`953271539225ed433b46e7f7c074454d34de298ba09221a6c8a8ded750d9c613`（receipt：`92b07a9b1d0e1b931909914f82033e8ca90cd7414ad98f2e5c0de49b79fac177`，在 `fairplay-io14` 5 个 24 MHz 时基对象与 7 个板级库成员基础上新增重编 `kern_exec.o`、`mac_base.o`、`hvg_sysctl.o`；启动参数 `audio=4 timebase-hz=24000000 vmm-hide=mobileactivationd,akd,adid,fairplayd`，`fb-half=2`，`argument_bytes={"install": 917, "xnu": 904}`）
  - 补丁明细（一次性补全 ISSUE-08 核心缺口）：
    1. `UniXNU/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/owner-compat-inject.patch` + `kern_exec.o`/`mac_base.o`：将 `amsaccountsd`、`amsengagementd`、`jetpackassetd`、`storekitd`、`itunesstored` 及其精确 `LC_CODE_SIGNATURE` CSID（`com.apple.*`）加入 `kIosFairPlayStoreNames[]` 与 AMFI 90 `kIosFairPlayCsids[]`。
    2. `hvg_sysctl.o`：移植 `macos-vmm-present-proc-filter.patch`（`vmm-hide=mobileactivationd,akd,adid,fairplayd`），按进程对 `kern.hv_vmm_present` 返回 `0`（不干扰 AMFI 读取 `/defaults/vmm-present`）。
    3. `UniXNU/scripts/apple-auth-compat/fairplay/inject_store26.m` -> `libunixnu_fairplay_store.dylib`（UUID `04B20F3C-CABE-3552-A245-6B90F071AC71`，cdhash `12fb6794bbdd75325252471d38ad84524a76ecde`，SHA-256 `10640f1ab5bce2a55617f7c04129752b58e7886abf1d753a3160256fd1d24e80`）：以 `__AUTH_CONST,__interpose`（`DYLD_INTERPOSE`）替代失效 `libsubstrate` 的 `SecItemAdd`/`SecItemUpdate` 适配点，并向 `os_log("com.unixnu.fairplay", "store")` 镜像 `rw_log()`。
    4. `UniXNU/scripts/apple-auth-compat/ios_auth_compat.m` -> `libunixnu_ios_auth_compat.dylib`（UUID `7BC5F6A6-C309-3A29-9E71-D9C8C3F4E53D`，cdhash `5c7a56c85f962717d7deb36b8226acaacab32dd3`，SHA-256 `9d2115da1a5b4a011d57d4ab8f3ae31c6b33d03d3a5c02e42981b305c3afdc36`）：新增 `accountsd` 适配点，swizzle `ACDDatabaseConnection -managedObjectContext` 执行一次 `ACDDatabaseInitializer -_addiTunesStoreAccountType` + `saveWithError:`。
  - `NativeAdrenoMetal`：沿用 `v4-render-fix7`（UUID `869582C5-446F-362C-93D6-7FA5C3D5209C`，cdhash `48278c380b35d6d99f22d36722d6bd9892686826`）
  - `sheng-debugd` UUID：`F413C14A-792E-3C21-AA03-9567F4057C54`
  - 离线校验：`build.py --pagesize 16384 --skip-anisetted`、`codesign --verify --strict`、`otool -l`（确认 `__AUTH_CONST,__interpose` 含 `_SecItemAdd`/`_SecItemUpdate`）、`fairplay_io16_kernel.py`、`build_fairplay_io16.py --verify`（34 files）、`ram_boot.py fairplay-io16` 全部通过，`UniXNU/drivers/NativeMetal` 工作树干净。
  - 实机基线验收（2026-12-22，纯 SSH）：`kern.bootsessionuuid=796727C3-8E1E-43BD-9838-CC0963416612`；`hw.tbfrequency: 24000000`；`kern.hv_vmm_present: 1`（shell 侧保留）；`kern.bootargs` 生效 `audio=4 timebase-hz=24000000 vmm-hide=mobileactivationd,akd,adid,fairplayd ... fb-half=2`；实机 `/usr/lib/libunixnu_fairplay_store.dylib`（`10640f1a...`）与 `/usr/lib/libunixnu_ios_auth_compat.dylib`（`9d2115da...`）SHA-256 逐字节吻合；`amsaccountsd`、`jetpackassetd`、`storekitd`、`itunesstored`、`appstored`、`accountsd`、`akd`、`mobileactivationd`、`unixnu-anisetted` 全部在线运行且零新增崩溃；`NativeIOA2Device`（`Speaker` / `HPMic`）均 `registered, matched, active`。
  - 脚本：`sheng-build/sheng-debug/scripts/fairplay_io16_kernel.py`、`sheng-build/sheng-debug/scripts/build_fairplay_io16.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io15`，已归档保留）**：`debug_build=98c1e78d50a5a27180eb41ad`（纯 SSH 基线验收全过，且**已实测 Safari 网页版哔哩哔哩视频播放完全正常**——色彩、音频、24 MHz 时基与 `ycbcr-sh` shadow 重传均已闭环）
- **当前实机镜像元数据（`fairplay-io15`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO15/boot.img`（`64,143,360` B）
  - `boot.img` SHA-256：`c2f21827b04935fbeeec78ac47b938939269f1d988bcfbdcf70201c70abd0f1b`
  - `debug_build`：`98c1e78d50a5a27180eb41ad`
  - `kernel.macho` SHA-256：沿用 `fairplay-io14` 已实测内核 `92f51095b8b51d56dccfcd9c85a0c3bcd2d7c0875e22e0fe7d3c82943162e870`（receipt：`f067ac2e57b41005660ebdfed85d46de783b60499cc2eda88788e9bd46a26b72`，`audio=4 timebase-hz=24000000`，`fb-half=2`，`argument_bytes={"install": 871, "xnu": 858}`）
  - `NativeAdrenoMetal`：`driver_rev=24d15979cf470f90b312c2c5db42f41a80638e0b+sheng-render-fix7`
    - UUID：`869582C5-446F-362C-93D6-7FA5C3D5209C`
    - Bundle cdhash：`48278c380b35d6d99f22d36722d6bd9892686826`
    - Signed exe SHA-256：`82444ab28c2bf38eb73b62feed94e1ed71da3cb2931098ba2d39c7d495bd6fc1`
    - Patch：`sheng-build/sheng-debug/scripts/native-metal-24d1597-sheng-render-fix7.patch`（`77,857` B，SHA-256：`f24c889ebea6a660b5f5c2e6ad117108d042d8848d52db4dacae5ebbfa7dd071`）
  - `sheng-debugd` UUID：`D6D59DC0-AE75-3395-9D5C-C632BEDC1416`
  - 离线校验：`pm4_a740_test`、`test_sheng_rgb444`、arm64e release 编译、`codesign --verify --strict`、`nm -u`（`objc_sync_imports=0`/`objc_msgsend_stubs=0`/`cxx_objc_personality_imports=0`/`air_cache_entries=0`）、`build_fairplay_io15.py --verify`、`ram_boot.py fairplay-io15` 全部通过，`UniXNU/drivers/NativeMetal` 工作树干净。
  - 实机基线验收（2026-12-22，纯 SSH）：`kern.bootsessionuuid=9E3D5FD9-EBE5-470F-BB1A-3F04C83C0FE6`；设备内 `/System/Library/Extensions/NativeAdrenoMetal.bundle/NativeAdrenoMetal`（`15,752,784` B）SHA-256 实测 `82444ab28c2bf38eb73b62feed94e1ed71da3cb2931098ba2d39c7d495bd6fc1`（与 `v4-render-fix7` 逐字节一致）；`hw.tbfrequency: 24000000`、`machdep.timebase_traps: 9449858 -> 9554533`（1s 增量 `104,675`）；`NativeIOA2Device` 两个实例（`0x1000001bb` / `0x1000001bc`）均 `registered, matched, active`；`IOMobileFramebufferLegacy` 含正常 `ShengDisplayIOV1` / `ShengScanoutV1`。
  - 脚本：`sheng-build/sheng-debug/scripts/build_native_metal_render_fix7.py`、`sheng-build/sheng-debug/scripts/build_fairplay_io15.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io14`，已归档保留）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO14/boot.img`（`64,147,456` B）
  - `boot.img` SHA-256：`1a8ad49cece309cc206492cbcd2529426034cfba0f91f3e4adced880a8592376`
  - `debug_build`：`18296aa391b1e55162c53269`
  - `kernel.macho` SHA-256：`92f51095b8b51d56dccfcd9c85a0c3bcd2d7c0875e22e0fe7d3c82943162e870`（receipt：`f067ac2e57b41005660ebdfed85d46de783b60499cc2eda88788e9bd46a26b72`，`original_layout=true`，`branches=560`，`same_closure=true`，`same_missing=true`，`same_stubs=true`，`ioa2_pac_matches=197`，`ioa2_thunks=46`）
  - **内核与音频改动（方案 A）**：向 iPadOS `24A446`（`xnu-12377`）移植 macOS `27.3` 24 MHz 虚拟时基补丁（重编 `machine_routines.o` / `pe_identify_machine.o` / `vm_fault.o` / `sleh.o` / `sysctl.o`：无除法 5/4 缩放、128 位乘法 decrementer 换算、`sysctl machdep.timebase_traps`、可选 `timebase-user=1` 选项），在 `unixnu.toml` 与 HMAC 封印启动参数启用 `audio=4 timebase-hz=24000000`（`argument_bytes={"install": 871, "xnu": 858}`；`timebase-user=1` 默认未开，走内核 trap 保证 100% 24 MHz）；同步在 `AudioProbe.cpp` 增加 `ioa2Slew19_2` 时基频率判断（`tbHz < 20 MHz` 才启用 19.2 MHz 3-wrap ZTS slew，24 MHz 下以零 slew / 精确 500 ticks/frame 运行）。
  - `NativeAdrenoMetal`：沿用 `v4-render-fix6`（UUID `0D0015F8-8A7B-3D76-97F3-47C17818A8D3`，cdhash `eb668f104906235e65664ce1d2812b666c82b96f`）
  - `sheng-debugd` UUID：`791A043F-C6E7-3191-BF23-10FE05C6BB85`
  - 离线校验：`check-audio-lifecycle-host.py`（26635 checks）、`check-audio-ioa2-bridge-host.py`（1084 checks，含 19.2 MHz slew 与 24 MHz zero-slew 双模式）、`build_fairplay_io14.py --verify`（33 files）、`ram_boot.py fairplay-io14` 全部通过。
  - 实机基线验收（2026-12-22）：`verify_device.py` 通过（`readback_ok=true`，`committed/completed=8/8`，`blit_wall_ms` p50 `2.02ms`）；`display_state.py` 通过（`direct=2451`，`copies=0`，`ShengDisplayOn=1`，`ShengBlanked=false`，`ShengWriteErrors=0`）；SSH `sysctl` 实测 `hw.tbfrequency: 24000000`、`machdep.timebase_traps: 12239985 -> 12280770`（1s 增量 `40,785`）；`NativeIOA2Device` 注册为 `Speaker`（`exclusive access owner=118`，`is running=True`，`output latency=2880`，`output safety offset=144`）。
  - 脚本：`sheng-build/sheng-debug/scripts/fairplay_io14_kernel.py`、`sheng-build/sheng-debug/scripts/build_fairplay_io14.py`（已注册至 `sheng-build/sheng-debug/host/fairplay_build.py`）。
- **上一实机基线（`fairplay-io13`，已归档保留）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO13/boot.img`（`64,147,456` B）
  - `boot.img` SHA-256：`ccb7532cbc40884e4bbac785720ba41cd2d33767a8b0f1eb2a906b08fc599873`
  - `debug_build`：`aa1250615a7a427aad400a5c`
  - `kernel.macho` SHA-256：`0bd546da101fbafc7f2a72a2ade8893efc6cd5ffabf71a35d11e3713007647ab`（receipt：`7e1ca1f4814eed2e954002b7d73960e66995b74eead224940724cf2fef085d4a`，`original_layout=true`，`branches=560`，`audio=4`，`fb-half=2`，`ioa2_pac_matches=197`，`ioa2_thunks=46`）
  - `NativeAdrenoMetal`：沿用 `v4-render-fix6`（UUID `0D0015F8-8A7B-3D76-97F3-47C17818A8D3`，cdhash `eb668f104906235e65664ce1d2812b666c82b96f`）
  - `sheng-debugd` UUID：`4231B793-255F-333F-97CF-51893BA32657`
  - 离线校验：`check-audio-lifecycle-host.py`（26635 checks）、`check-audio-ioa2-bridge-host.py`（1067 checks，含 120ms 冷启动 priming 延迟与稳态滞后校验）、`build_fairplay_io13.py --verify`（33 files）、`ram_boot.py fairplay-io13` 全部通过。
- **上一实机基线（`fairplay-io12`，已归档保留）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO12/boot.img`（`64,147,456` B）
  - `boot.img` SHA-256：`5ee5c45d3ef1f3e2ed2338b31c685541633329ca558f26716b38aaefae432a4e`
  - `debug_build`：`f1ead987c84d4e82cf920170`
  - `kernel.macho` SHA-256：`2f18d4e152a507be83e5e9b28c641aa92186a08a11395d0bb8b32cda7fbde154`（receipt：`227069c9aa15b782ecec0541dfc2497c025e068d82ab15c18eb47d780eed41cc`，`original_layout=true`，`branches=560`，`audio=4`，`fb-half=2`，`ioa2_pac_matches=197`，`ioa2_thunks=46`，`audio_probe_ioa2_enabled=true`）
  - `NativeAdrenoMetal`：`driver_rev=24d15979cf470f90b312c2c5db42f41a80638e0b+sheng-render-fix6`
    - UUID：`0D0015F8-8A7B-3D76-97F3-47C17818A8D3`
    - Bundle cdhash：`eb668f104906235e65664ce1d2812b666c82b96f`
    - Signed exe SHA-256：`bf5f2a5d224b49e25c3f5fd18e2d192271a20d154805ada00c3e4be50bea8668`
    - Patch：`sheng-build/sheng-debug/scripts/native-metal-24d1597-sheng-render-fix6.patch`（SHA-256：`1a41f2e18bc47718e6168ade8d4d65144549ef25cf05c990141c40acf7fdf92d`）
  - `sheng-debugd` UUID：`E46837A9-7B59-30A8-B394-F72C7179301D`（cdhash：`51243bfe7d2ab4a701fb6a9dd07fe3c92a6c4b5d`）
  - `argument_bytes`：`{"install": 850, "xnu": 837}`
  - 离线校验：`pm4_a740_test`、`test_sheng_rgb444`、`codesign --verify --strict`、`air_cache_entries=0`、`build_fairplay_io12.py --verify`（33 files）、`ram_boot.py fairplay-io12` 全部通过，`UniXNU/drivers/NativeMetal` 工作树干净。
- **当前实机镜像元数据（`fairplay-io11`）**：
  - 路径：`sheng-build/sheng-debug/diagnostics/FairPlay-24A446-Debug-IO11/boot.img`（`64,147,456` B）
  - `boot.img` SHA-256：`5464ea7db0e9305564421d7586afdbba3afa7e4b03052f67267209571039187d`
  - `debug_build`：`b39e747a48956f90d1178b5a`
  - `kernel.macho` SHA-256：`c7fdbe95c490c249968441ff7334f20c08c01917838c1db61690a822f164fbd4`（receipt：`7cd6a84cc8a07daf83236201a75d7af63972d7e5873363b6dc5f99c3a63d6203`，`audio=4`，`fb-half=2`，`ioa2_pac_matches=197`，`ioa2_thunks=46`）
  - `NativeAdrenoMetal`：`driver_rev=24d15979cf470f90b312c2c5db42f41a80638e0b+sheng-render-fix5`
    - UUID：`0EDA2103-6E49-36D9-84A2-2E6E75F99A8B`
    - Bundle cdhash：`a93f71427fc7f3095780d5f2f6b63eb9b19270c9`
    - Signed exe SHA-256：`adcf93f7a97c41a19bbea9378ae52322955a38a54d70267229800f5096902cde`
    - Patch SHA-256：`0d3ceb8dd7a6f44f71faef30b88d2fe08c2fd389dbe4ed1869603f705b093253`
  - `sheng-debugd` UUID：`6A83C220-4D68-323D-86A1-7689C97E68E7`（cdhash：`66faf3eb1f9a3a075bc578a0798b5633647bffdf`）
  - `argument_bytes`：`{"install": 850, "xnu": 837}`
  - 离线校验：`pm4_a740_test`、`test_sheng_rgb444`、`codesign --verify --strict`、`build_fairplay_io11.py --verify`（33 files）全部通过，`UniXNU/drivers/NativeMetal` 工作树干净。
- **保留历史基线（均已离线校验 `RC=0`，保持未动）**：
  - `fairplay-io6`：`a9a4304bc25fa9c7a410d34d08078a54f83799f82b89c72877803bdec529e7e3`
  - `fairplay-io7`：`f395f7a56b622a5eeed5ea5dba02145235ddff0778db3d34168165702907e388`
  - `fairplay-io8`：`0cb746192b3e954650a075a47392583f2f314959892cdb9d36ca777a22568c6d`
  - `fairplay-io9`：`8054703ca3897610b78b0a0498c3201c57f31ee04c93597edbe86129d26404d7`
  - `fairplay-io10`：`ac8366f1479446aec73fca0e5f1276ebd1109f4a1fb1dcf4da4e8a1f1d773d0c`

---

## 2. 已知问题（Known Issues）

### [ISSUE-01] Safari (`bilibili.com`) 视频偏色 / `io8` 纯黑屏
- **状态**：**已在 `fairplay-io15` 实机验证全部修复**（色彩、音频、24 MHz 时基与 `ycbcr-sh` 复用 `IOSurface` 跳帧均已解决，Safari 网页版哔哩哔哩视频播放正常）。
- **实测现象演变**：
  - `fairplay-io6`：视频整体青绿色（暗部原始 `(Y, Cb, Cr) ≈ (0.1, 0.5, 0.5)` 直接按 RGB 输出）。
  - `fairplay-io7`：改为硬件 swizzle `(Z, X, Y, ONE)` 后整体发紫（`(Cr, Y, Cb) ≈ (0.5, 0.1, 0.5)`），实锤 Adreno 740 TPL1 采样 `FMT6_R8_G8B8_2PLANE_420_UNORM` 不做硬件 YCbCr→RGB 色彩矩阵转换。
  - `fairplay-io8`：改为 ARM64 NEON YCbCr→RGBA8 shadow 转换后，实机纯黑屏。
  - `fairplay-io10`（2026-12-22 实测）：**视频色彩已恢复正常**，`shadow_p1_direct_view_err` 归零，但播放持续停在“正在缓冲…”。
- **实锤根因**：
  - （已修复）`io8` 遗漏 8 处 `bindBiPlanarYCbCr -> effBiPlanarYCbCr` 导致 `shadow_p1_direct_view_err`（96x），已在 `v4-render-fix3/4` 消除。
  - （已在 `fairplay-io12` 离线修复，待实机验证）`io10.logarchive` / `io10_video.logarchive` 捕获两类可修复根因：(1) `com.apple.WebKit.GPU` 请求 Apple 私有 `MTLPixelFormat(540)`（经 macOS `Metal.framework` `MTLPixelFormatGetName` 实证为 `MTLPixelFormatRGB8_420_2P`），原 `NativeAdrenoMetalV2.mm` `bindBiPlanarYCbCr` 仅放行 `500..505` 导致返回 `nil`；`v4-render-fix6` 已扩展识别 `520`/`525`/`540`/`543`/`564`（当 `ycbcrFmt != NM_FMT_NONE`）；(2) `AudioVideoRendererAVFObjC::stall` 由未注册 `NativeIOA2Device` 导致的音频时钟阻塞引起（见 ISSUE-05，`fairplay-io12` 已修复）。
  - （硬件边界）`CoreMedia` 报 `AppleD5500CheckPlatform returned -1` / `AppleAVD` 缺失属于 SM8550 无 Apple AVD 硬件解码器的预期行为，自动回退软件解码。
  - **（`fairplay-io13` 实测新定位：视频画面反复跳动根因）**：`io13-video-jump.logarchive` 显示 `hostTime` 与墙钟严格 `1:1`（`21:15:45.514` `303.549s` → `21:15:58.514` `316.550s`），`mtlFmt=540` 绑定正常（`path=ycbcr-sh`），但 `LayerSync` **精确每隔 1.000 s** 调用 `figlayersync_setLayerTiming(timeOffset=0.000000, layer speed=0.800)`，同时 `WebContent` 报 `effectiveRateChanged = 0.799978..0.800033`（即 **`19.2 MHz / 24.0 MHz = 0.8000`**）。同时 `fairplay-io13` 内核未包含 `timebase-hz` / `timebase-user` 24 MHz 虚拟时基支持（macOS 侧已通过 `timebase-hz=24000000` 解决）。此外 `com.apple.WebKit.GPU` 在播放期每 16ms 打印一次 `IPC::Signal::signal Could not send mach message, error 10000003`（待同步评估）。
  - **（`fairplay-io14` 离线修复，待刷入 `boot_b` 实机验证）**：已按方案 A 将 macOS `27.3` 的 `timebase-hz=24000000` 24 MHz 虚拟时基补丁移植到 iPadOS `24A446` 内核，并同步将 `AudioProbe.cpp` 的 19.2 MHz 3-wrap ZTS slew 改为按时基频率条件启用（24 MHz 下自动关闭 slew、精确 500 ticks/frame），镜像已通过全套离线校验。
  - **（`fairplay-io14` 实机验证与新定位：`ycbcr-sh` shadow 缓存跳过重传根因）**：`io14-video-jump.logarchive`（`2026-12-22 21:46:00`–`21:47:41+0800`）证实 24 MHz 时基已彻底修复 `LayerSync`（`layer speed 0.999933..1.000170`、`effectiveRateChanged 1.000029`），且整个 `mediaplaybackd` 管线完全健康：`VMC` 软件解码 `420v 1920x1080`（`frames decoded: 182, dropped: 0, late: 0`），`IQ-CA`（`piqca_gmstats_dump`）上屏时间严格单调递增 `33.333 ms`（`display count 4`、`8.333 ms` 120 Hz、`dropped: 0`、`>16ms late: 0`、`skipped: 0`）。与此同时，`backboardd[64]` 将 `420v 1920x1080` 视频 `IOSurface` 通过 `path=ycbcr-sh` 绑定并长期命中 shadow 缓存（活跃播放 6.4s / 768 次 submit 期间 `ios_h=23 ios_ah=15 ios_m=124 ios_e=70` 保持不变）。核查 `NativeAdrenoMetalV2.mm` `_prepareShadowEntriesForSubmit`（行 8735–8775）发现：`needsUpload = !r->_shadowHasValidData || (curSeed != r->_lastSyncedSeed) || hasDirectAlias`，未像直绑 LRU 路径（行 6720）那样防范 `curSeed == 0` 或未递增；当 `videocodecd` 向复用的 `CVPixelBufferPool` `420v` `IOSurface` 写入新解码帧而未递增 `IOSurface` seed 时，缓存命中的 `NMV2IoSurfaceShadowRoot` 会跳过 `r->_rgb444.transfer<true>()` 并继续显示池中历史旧帧，与新建/重绑 surface 的新帧交替出现，形成音频与 `IQ-CA` 时序均正常但画面前后反复跳帧的现象。
  - **（`fairplay-io15` / `v4-render-fix7` 实机验证通过）**：在 `NMShengRGB444` 新增 `<1 µs` 采样哈希 `sampleHash()`（64 个 Y 平面 + 32 个 UV 平面 64-bit 词 FNV-1a 采样），在 `NMV2IoSurfaceShadowRoot` / `NMV2DeviceState` 追踪 `_lastYCbCrHash` 与 `_lastYCbCrBoGen`；`_prepareShadowEntriesForSubmit` 对 `r->_rgb444.isYCbCr()` 在 `!r->_shadowHasValidData || (curSeed != r->_lastSyncedSeed) || ycbcrSwitched || ycbcrHashDiff || hasDirectAlias` 时触发 `transfer<true>()`（既捕获 seed 未变的新帧，又避免 120 Hz 同一上屏帧重复 NEON 转换），并新增限频诊断日志 `nmv2-ycbcr-sync`。2026-12-22 刷入 `boot_b` 实机验证 Safari 网页版哔哩哔哩视频播放恢复正常。

### [ISSUE-02] 主屏小组件双界面水平拼接/半幅覆盖（同一组件上下分属两个不同界面）
- **状态**：**已在 `fairplay-io18` 实机目视恢复正常**（2026-12-23，待长期观察；单变量归因尚未做 A/B，推测与 `io18` 新增的 `gpu-owned-coherent=1` / `ca-triple-buffer=1` / `timebase-user=1` 相关）。
- **实机复测（2026-12-23，`fairplay-io18`）**：用户实机目视确认主屏小组件渲染已恢复正常，未再出现双界面水平拼接或半幅截断。
- **实测现象**：
  - `fairplay-io6` / `io7`：日历/天气小组件顶部约 85.8% 正常，底部约 14.2% 为纯黑条（受圆角裁切）。
  - `fairplay-io8`：地图小组件底部约 62%、天气小组件底部约 44% 呈水平截断，露出底层的灰底双横条 WidgetKit 占位骨架。
  - `fairplay-io10`（2026-12-22 实拍）：确认精确现象为**两个不同界面以锐利水平分界线拼接在同一小组件内**——天气小组件上半约 50% 为白底占位骨架（`--` + 蓝圆 + 三横条）、下半约 50% 为蓝底“天气不可用”（文字恰好位于垂直中线下方）；地图小组件上半约 38% 为地图快照（水平切线直接截断“汕尾”二字）、下半约 62% 为灰底双横条占位。
- **已验证事实**：
  - 通过 root SSH 拉取 `/private/var/mobile/Library/Caches/com.apple.chrono/snapshot-cache/.../maps_large.snapshot`（`520x520` JPEG）逐行采样，确认磁盘快照 0..520 行完全正常（地图到 y=360，底部 400..480 为完整底栏）。
  - 问题发生在**实时渲染/合成阶段**（上层实时纹理下半部分透明/未写入，透出底层占位或黑底），而非快照生成损坏。
  - 发现 `NativeAdrenoMetalV2.mm` 中 `nm_v2_diag_logf`（包含所有 PSO/shader 编译失败）默认只写 `stderr` 不进 `os_log`，导致此前日志不可见。

### [ISSUE-03] 锁屏界面时间数字不显示
- **状态**：**定位中**（`fairplay-io9` 已补齐 `nmv2-diag` OSLog 镜像）。
- **实测现象**：
  - `fairplay-io6` / `io7` / `io8` 锁屏均只显示日期与“正在充电”提示，主时间数字缺失。
- **已验证线索**：
  - `SpringBoard[30]` 正常打印 `CSProminentDisplayView updating effective display date`，`MercuryPosterExtension` 无崩溃。
  - `SpringBoard[30:883]` 在 `sheng-xr10` 将 `mtlFmt=550`（`BGR10_XR`）映射到 `RGBA16F`（`newHeapTex`/`newTex`/`newPSO`）后 8ms 触发 `[com.apple.renderbox:error] precondition failure: <private>`（`iconservicesagent` 与 `ScreenTimeWidgetExtension` 亦有同类 RenderBox precondition failure）。

### [ISSUE-04] 暂无法通过 SSH 在 iPadOS 内软件重启至 fastboot
- **状态**：**已在 `fairplay-io18` 实机验证修复**（2026-12-23）。
- **实机验证结果（`fairplay-io18`）**：通过 `kern.unixnu_fastboot_reboot` + `/private/var/jb/bin/reboot-fastboot` + `sheng_auto.py reboot-fastboot --wait` 实测从 iPadOS 27 软件重启进入 fastboot（`bb064ca7`），随后 `/opt/local/bin/fastboot reboot` 成功回到 iPadOS SSH（`kern.bootsessionuuid`：`02FD649B-EF98-42BE-8A29-1E189876679C` → `2782DE02-C778-43A0-AAF1-AABBC1D0BF79`）。
- **已验证事实（2026-12-22 `fairplay-io14` 实测复核）**：
  - `sysctl kern.bootargs` 确认当前 `fairplay-io14` 未启用 `sheng-restart=1 uefi-watchdog=1`，内核未编入 `sheng-debug/device/fastboot/Restart.c` 的 `PE_halt_restart` 回调，且 PMIC SDAM `BR_REBOOT_CELL` 未置位 `BR_REBOOT_BOOTLOADER`。
  - 设备 `/sbin`、`/usr/sbin`、`/bin`、`/usr/bin` 中无 `reboot`/`shutdown`/`halt`/`launchctl` 可执行文件，`shengctl status` 的 `capabilities` 亦不含 `fastboot.check`。

### [ISSUE-05] iPadOS 音频桥接时序缺陷与 `audio=12` 150s 合成电源键副作用
- **状态**：**已在 `fairplay-io13` 实机验证全部通过**——语音备忘录录音后可正常回放、网页版网易云音乐播放出声完整、控制中心音量滑块调节正常、Safari 网页版哔哩哔哩音频无杂音且播放连续（视频画面跳动已拆分归入 `ISSUE-01` 时基失配根因）。
- **问题来源**：`sheng-build/reports/sheng-macos-ipados-audio.md` 与 `sheng-build/reports/sheng-audio-host-replay.md`。
- **实锤构建回归根因与 `fairplay-io12` 修复（2026-12-22）**：
  - `fairplay_io10_kernel.py` 的 `compile_audio_probe()` 漏传了 `-DSHENG_NATIVE_IOA2_AUDIO=1`，导致 `AudioProbe.cpp` 将 `native_ioa2_audio_publish()` 整个编译剪裁掉并退回 macOS `ShengAudioUserClient`，虽已链接 `NativeIOA2Audio.late.o` 却从未发布 `NativeIOA2Device` / `IOAudio2Device`。
  - 新增 `sheng-build/sheng-debug/scripts/fairplay_io12_kernel.py`：在 `compile_audio_probe_ioa2()` 显式传入 `-DSHENG_NATIVE_IOA2_AUDIO=1` 与 `-Oz`，并新增 `nm -u AudioProbe.o` 硬校验断言 `_native_ioa2_audio_publish`、`_native_ioa2_on_output_dma`、`_native_ioa2_on_input_dma`、`_native_ioa2_audio_tick` 全部存在。新内核已通过 `original_layout=true`、`branches=560`、`vtable_pac_matches=197`、`thunk_count=46` 离线校验。
- **`fairplay-io12` 实机播放静默/杂音与 B 站视频跳转根因 + `fairplay-io13` 修复（2026-12-22）**：
  - **根因 1（输出读指针超前 `cpos` 致几乎全段被清零/杂音）**：`AudioProbe.cpp` 有 `4 * 480 = 1920` 帧（40 ms）在途 DSP 队列，`ioa2OutPos` 超前 `ioa2OutDone`（`ZeroTimeStamp` 播放头）1920 帧，而 CoreAudio 仅在播放头前方写入 `safety_offset(144) + io_cycle(512..1024) ≈ 656..1168` 帧；叠加前 3 圈 19.2 MHz slew（+1280 帧），导致 `pos >= cpos` 几乎恒成立，P1-3 断供保护把正常音频全段置零，仅偶发碎片透出形成杂音。
  - **根因 2（冷启动 `startOutput()` priming 耗时致 `ZeroTimeStamp` 冻结/跳变）**：`startOutput()` 功放上电与 4 周期静音 priming 耗时 ~80–150 ms，期间 `ioa2TickCallback` 已将 `clockState.wrap_count` 推至 1–2 圈，而 `AudioProbe` 仍从 `ioa2OutDone = 0` 起算并接管 DMA 时钟，导致 `ZeroTimeStamp` 冻结 100–200 ms 后骤跳，触发 `AVSampleBufferRenderSynchronizer` 反复跳转。
  - **`fairplay-io13` 修复**：`AudioProbe.cpp` 在新 `epoch` 首个 `submit()` 按 `speaker_anchor_host` 经过时间与 19.2 MHz 3-wrap slew 曲线计算当前采样位置 `S_now` 与剩余 slew，使读指针稳态滞后 `S_now` `kIoa2OutSteadyLag = 960` 帧（20 ms，完全位于 CoreAudio 已写入区且留足 1968+ 帧绕环余量），热启动不足时由 `ioa2OutWaitFrames` 补静音对齐；`handle(AR_OP_WRITE_DONE)` 首个完成包按 `ioa2ElapsedHwFrames(anchor, now)` 锁存 `ioa2OutDone` 后逐周期累加 `480` 帧，消除时钟冻结/跳变；`cfg.out_latency_frames` 同步设为 `960 + inFlightMax * periodFrames = 2880` 帧（60 ms）。
- **已修复项（2026-12-22 离线同步与修复）**：
  1. **P0-1 即时唤醒与竞态闭合**：`UniXNU/drivers/NativeIOA2Audio`（`NativeIOA2Audio.h` / `NativeIOA2Core.c` / `NativeIOA2Audio.cpp`）新增非阻塞 `on_state_change` 回调与事件掩码；`UniXNU-sheng/package/AudioProbe.cpp` 在 `publishService()` 注册 `ioa2StateChange -> wakeAudioLoop()`，且 `serve()` 在读取任何共享状态前快照 `wakeSeq` 传入 `nextServeAnswer()`，彻底消除空闲 1000ms 超时丢短音效与 check-then-sleep 丢唤醒竞态。
  2. **P0-2 代次 (`epoch`) 与帧起点对齐 + 正常/故障退避分离**：`AudioProbe.cpp` 为 IOAudio2 输出/输入分别维护 `ioa2OutEpoch`/`ioa2OutPos`/`ioa2OutDone`/`ioa2OutSlotEpoch[]` 与 `ioa2InEpoch`/`ioa2InPos`/`ioa2InSlotEpoch[]`；热/冷重启均按新代次归零起点，旧保持期/旧代次回包不推进新时钟，麦克风写环与 `native_ioa2_on_input_dma` 同以 0 为原点；`stopOutput()`/`stopInput()` 仅在故障或停图失败时设 1000ms 退避，正常停机退避清零。
  3. **P1-3 生产者断供防重放**：`submit()` 结合 `native_ioa2_client_output_pos()`（`cpos > 0` 时对 `pos + i >= cpos` 补零且不写共享环；`cpos == 0` 时消费后清零已读槽位），消除 85.33ms 绕环重播旧脉冲。
  4. **同步 macOS 音频配置**：`AudioProbe.cpp` 将 `audioThread` 线程优先级统一为 `BASEPRI_PREEMPT_HIGH`（与 macOS 一致）；`UniXNU-sheng/board.toml` iPadOS 27 `kernel_args` 由 `audio=12` 改为 `audio=4`（关闭开机 150s 合成电源键锁屏自测，保留扬声器与麦克风初始化）。
- **离线验证记录**：
  - `bash UniXNU/drivers/NativeIOA2Audio/scripts/run_host_tests.sh`：`RC=0`（`test_native_ioa2: ALL PASSED`、`test_patch_ioa2_asm: ALL PASSED`）。
  - `python3 UniXNU-sheng/scripts/check-audio-lifecycle-host.py`：`RC=0`（`PASS audio lifecycle: 26635 checks`）。
  - `python3 UniXNU-sheng/scripts/check-audio-ioa2-bridge-host.py`（新增回归脚本）：`RC=0`（`PASS audio ioa2 bridge: 848 checks`，ASan+UBSan 通过）。
  - `arm64e-apple-ios27.0` 真实内核工具链交叉编译 `NativeIOA2Core.o`（18,480B）、`NativeIOA2Audio.late.o`（276,632B，`patch_ioa2_asm` 6 slots）、`AudioProbe.o`（393,264B）全部 `RC=0`。

### [ISSUE-06] iPadOS 桌面卡顿（`RGhA` FP16 直扫缺陷与 `24A446` 8-bit BGRA 合成路径缺失）
- **状态**：**`fairplay-io11` 实机验证 GMEM 补丁大幅生效（`backboardd` GMEM 占比由 `3.5%` 跃升至 `47.3%`，非 FB-fetch pass 达 `87.9%` GMEM，GPU fence 平均等待 `0.436 ms` 且 `fences_over_8ms=0`），但用户实测桌面仍存在卡顿**——已用实验排除 GPU 渲染耗时为主因，下一步需排查 **VSync/刷新节奏、Touch HID 采样/事件投递、CPU 侧 `backboardd`/`SpringBoard` 提交耗时**。
- **离线根因定位（2026-12-22，基于 `03_desktop_backboardd_metal.log` 与 `NativeMetal` 源码）**：
  1. **主因（`pm4-a740/src/emitter.cpp`）**：`a740_prefer_sysmem_1x_active()`（行 138–153）在 `TARGET_OS_IOS` 下**默认硬编码返回 `true`**，同时 `hw_vsc_disabled(A740)` 默认 `true`、`a740_gmem_clear_ubwc_enabled()` 默认 `false`（`keep_a750_vsc_transient` 恒为 `false`）。这导致：(a) **所有非 FB-fetch 的 1x 多 tile（`total_tiles > 1`）或 TILED6_3/UBWC4 pass** 在行 4417–4422 被提前短路强制打回 `NM_RENDER_MODE_SYSMEM`（且不计入 `a740_demote`）；(b) **所有多 tile 1x 持久 FB-fetch pass** 在行 5621–5642 因 `fb_persistent_1x_ok=true` 触发 `fb_fetch_pre_vsc_demote`（行 5737–5747、6378–6380），导致 89.5% 的 FB-fetch pass（`fb_sysmem=60210` vs `fb_gmem=7035`）落入 SYSMEM；而 `a750_linear_fb_candidate` / `a750_vsc_fb_keep_gmem` 仅对 `NM_ADRENO750_CHIP_ID` 开放。在 `fb-bgra=1` 关闭压缩、主帧缓冲为 24.97 MiB Linear BGRA 且 Adreno 740 仅有 1.5 MiB Color CCU 的条件下，SYSMEM FB-fetch 每次 mid-pass barrier 均会刷爆 CCU 造成严重带宽抖动。
  2. **次因 1（`metal-plan/src/batch_builder.rs`）**：`single_draw_load_store_prefers_sysmem()`（行 5948–5966、9792–9980）对 Adreno 740 上无 FB-fetch、1–16 draws 的多 tile Linear `Load+Store` 单 RT pass（`is_linear_multi_tile_ui`）以及小尺寸 2D pass 直接在计划层路由至 `SYSMEM`。
  3. **次因 2（`backend-xnu-adreno/src/lib.rs` + `metal-plan/src/layout.rs`）**：`03_desktop_backboardd_metal.log` 中 29/56 条 `backboardd` `nmv2-ios-bind` 的 `pH` 非 4 的倍数（如 `2096x2127`、`2096x2435`、`2048x90`、`821x83`），导致 `alloc < bpr * align4(pH)` 无法获得 `GMEM_APPROVED_BY_BACKEND`；其 `LoadAction::Load` pass 无法走 `exact_rect_color_store_ok`，在 `layout.rs:1260–1270` 被判为 `attachment_not_gmem_approved_by_backend`。
- **定向修复（`v4-render-fix5` → `fairplay-io11`，2026-12-22，待实机验证）**：
  - 补丁：`sheng-build/sheng-debug/scripts/native-metal-24d1597-sheng-render-fix5.patch`（构建脚本：`build_native_metal_render_fix5.py` + `build_fairplay_io11.py`）。
  - 改动：(1) `NativeAdrenoMetalV2.mm` 在 `backboardd` + `fb-bgra=1` 启动构造函数中设置 `NATIVE_METAL_PREFER_SYSMEM_1X=0` 与 `NATIVE_METAL_ENABLE_A740_GMEM_CLEAR_UBWC=1`（`overwrite=0` 保留手动覆盖并输出 `os_log`）；(2) `pm4-a740/src/emitter.cpp` 将 `a750_linear_fb_candidate` 自适应 GPU 时间戳探测晋升 GMEM 路径扩展至 `NM_ADRENO740_CHIP_ID`（`>=1M px`、`<=16 tiles`、`<=32 draws`、`store_action=STORE`）；(3) `native-metal-v2-ffi/src/lib.rs` 将 `LinearFbAdaptTracker` 的 SYSMEM→GMEM 晋升阈值由 `1600 us` 降至 `900 us` 以匹配 120Hz 帧预算与 A740 1.5 MiB CCU。
- **实机验证结果（`fairplay-io11`，2026-12-22，日志 `sheng-build/sheng-debug/reports/io11-short.logarchive`）**：
  - `verify_device.py`：`RC=0`，`build=b39e747a48956f90d1178b5a`，`NativeAdrenoMetal` UUID `0EDA2103-6E49-36D9-84A2-2E6E75F99A8B`，`readback_ok=true`，`committed=8`/`completed=8`，`blit_wall_ms` p50 `6.28 ms` / p95 `8.82 ms`。
  - `display_state.py`（开机 `time_us=207019252`，约 3m27s）：`direct=6250`、`copies=0`（100% DPU 直扫）、`gpu8=0`、`gpu16=0`、`cpu8=0`、`cpu16=0`、`fence_waits=150`、`fence_us=65442`（平均 GPU fence 等待 **`0.436 ms`**）、`slow_fences=0`、`fences_over_8ms=0`。
  - `backboardd` `nmv2-pass-emit`（`submits=15872`）：`gmem=58358`（**47.3%**，较 `io10` 的 `3.5%` 提升 13.5 倍）vs `sysmem=64995`（`52.7%`），`a740_demote=9`、`msaa_gmem=0`；`fb_gmem=18389`（**31.5%**，较 `io10` 的 `10.5%` 提升 3 倍）vs `fb_sysmem=40034`（`68.5%`）；活跃滑动窗口（53.3s、`+1024 submits`）非 FB-fetch pass 达 **87.9% GMEM**（`+738 gmem` vs `+102 sysmem`）。
  - 另捕获 4 条 `com.apple.coreanimation:Metal` 报错：`Failed to allocate MTLTexture from IOSurface 0x5. Row bytes (12192) not 64 aligned`。
  - **阶段结论**：DPU 100% 直扫、GMEM 占比大幅提升且 GPU fence 平均仅 `0.436 ms`（零帧超 8 ms），实验证明**剩余卡顿已非 GPU 渲染耗时瓶颈**，需转向定位 VSync/刷新节奏（`vsync=120 vsync-fixed=1`）、Touch HID 采样抖动（`touch=4 touch-hid=1`）或 CPU 侧提交/编码耗时（`cpufreq=4` / `nc_m=3102`）。
- **问题来源**：`sheng-build/sheng-debug/reports/fix5-perf/desktop-stutter-offline-20261221.md`。
- **已修复项（2026-12-22）**：
  1. **内核 DPU 9.0 FP16 (`RGhA`) 直扫与静态缺陷修复（`UniXNU/drivers/GopFramebuffer/NativeLegacyDisplay.cpp`）**：
     - 扩大 `kDirectMaxPages=16384`（64 MiB）并保留循环边界保护；补齐 `stagedFormat` / `stagedTransfer` / `stagedHalf` / `pendingHalf` / `shownHalf` 状态字段，在 `clearStaged()` / `directToBoot()` 重置并在 `latchTick()` 晋升；`tryStageNext()` 按 `half ? 8u : 4u` 校验边界并以 `!half` 调用 `directSlot()`（含 `!allowUbwc && ubwc.active` 失效检查）；`flipStagedNow()` 传递完整 `format`/`transfer` 并检查 `flip()` 返回值。
     - 将 `flip(...)` 返回类型改为 `bool`：仅在 `ops->present(...)` 成功或线性 BGRA8 legacy VIG 寄存器写入时返回 `true`；对 UBWC 或非 BGRA8 后端拒绝时不改写 `shownStride` 并返回 `false`；`kickOnce()` 失败时递增 `native_legacy_direct[7]` 并干净回退至 GPU/CPU16 路径（保留 `fb-half=2`）；`flipStagedNow()` 失败时递增 `native_legacy_direct[7]`、调用 `untake(request)`、清理 `transferred` 并安全重触发。
     - 修复 `snapshotLocked()` 传入 `shownHalf`，在 `args.half` 为真时通过 `convertHalfRows()` 转换 FP16 帧缓冲行。
  2. **iPadOS 27 (`24A446`) `fb-bgra=1` 8-bit BGRA 合成器开关支持（`NativeAdrenoMetal` `v4-render-fix4`）**：
     - 补丁：`sheng-build/sheng-debug/scripts/native-metal-24d1597-sheng-render-fix4.patch`（构建脚本：`build_native_metal_render_fix4.py`；`UniXNU/drivers/NativeMetal` 仓库保持干净）。
     - 在 `nm_v2_init_ca_pacing_from_bootargs()` 中针对 iPadOS 27 (`!TARGET_OS_OSX && __arm64e__`) 的 `backboardd` 且 bootargs 含 `fb-bgra=1` 时：设置 `CA_DISABLE_FRAMEBUFFER_COMPRESSION=1`、`CA_DISPLAY_EDR_HEADROOM=1`、`CA_FP16_MIN_HEADROOM=1e30`、`CA_ALLOW_EDR_MIRRORING=0`；写入 QuartzCore `__DATA_DIRTY` 槽位（`0x1e7021014+slide=1.0f`、`0x1e7021104+slide=1e30f`、`0x1e702116c+156+slide=0`）；使用 `vm_protect(COPY)` + `vm_write` + `sys_icache_invalidate` 将 `IOMFBDisplay::framebuffer_pixel_format` 在 `0x184461928+slide` 的分支指令 `0x37000608` 修补为 NOP `0xd503201f` 并通过 `os_log` 记录结果。
- **`fairplay-io18` 离线全链路卡顿审计与实机遥测验证（2026-12-23，遥测已通过，待主观手感确认）**：
  - 对比流畅的 SM8550 macOS 基线（`macos128`）与 `fairplay-io17` 内核/驱动源码，定位 5 项已编入内核或驱动但 iPadOS 未启用的关键性能开关并已在 `fairplay-io18` 全部开启：
    1. `timebase-user=1`（消除 `fairplay-io15` 实测 `104,675` 次/秒的 `machdep.timebase_traps` EL1 陷阱）；
    2. `ca-triple-buffer=1`（启用 `v4-render-fix7` 已实现的 `CA_FORCE_TRIPLE_BUFFERED_LATENCY`，缓解 120 Hz 双缓冲掉帧）；
    3. `armcpu-edge=1`（开启双簇 Edge 调度矩阵，解决 `backboardd` 23% 样本落入 307–768 MHz A510 E 核的问题）；
    4. `cpufreq-boost=1` + `thermal=1 thermal-ms=100 thermal-level=1`（开启 P/Prime 核 boost 并启用 95°C/92°C 滞回温控）；
    5. `gpu-owned-coherent=1`（启动一致性自检通过后免除 GPU 缓冲冗余 CPU 缓存维护）。
  - 实机遥测（`fairplay-io18`）：`machdep.timebase_traps` 已实测归零（`0`，1s 增量 `0`）；`ca-triple-buffer=1` 已写入 `kern.bootargs`；`ShengScanoutV1` 维持 100% 直扫（`direct=2767, copies=0`）、平均 GPU fence 等待 `0.447 ms`（`slow_fences=0, fences_over_8ms=0`）；待用户实机滑动确认主观 120 Hz 流畅度。

### [ISSUE-07] 开机后一段时间内屏幕自动熄灭（单次开机仅触发一次）
- **状态**：**`fairplay-io10` 首轮实测未复现（开机 7 分 26 秒全程亮屏）**，待更长驻留与用户目视最终关闭。
- **实测现象**：
  - 当前实机运行的 `fairplay-io8` 在开机后一段时间内屏幕会自动熄灭，疑似稳定复现，且一次开机周期内仅发生一次，无二次触发。
- **已验证事实（2026-12-22 `fairplay-io10` 实测）**：
  - `fairplay-io8` 的 bootargs 仍为 `audio=12`，包含开机后约 150s 触发一次合成电源键锁屏自测的副作用（见 ISSUE-05）；该特征与“开机后一段时间单次熄屏、无二次复现”高度吻合。
  - `fairplay-io10` 刷入后实测 `kern.bootargs` 已生效 `audio=4`；持续监测至开机 `time_us=615079261`（约 **10 分 15 秒**，远超原 150s 窗口），`display_state.py` 确认 `ShengBlanked=false`、`ShengDisplayOn=1`、`ShengPanelOff=0`、`ShengWakeRestores=0`、`ShengLevel=2047`、`ShengWriteErrors=0`，全程未发生自动熄屏。

### [ISSUE-08] App Store 连接失败
- **状态**：**`fairplay-io19` 实机复测已排除“重发跳过重新生成过期 `X-Apple-ActionSignature`”根因，第 3 次 `buyProduct` 重新生成后仍返回苹果 `HTTP 500`（`1378 B`），待对接 `AMSURLResponseDecoder` / `AMSURLTaskInfo` 捕获 `1378 B` 原始响应体以定性**。
- **`fairplay-io19` 实机 `buyProduct` 复测与日志分析（2026-12-23 `06:47`，日志 `sheng-build/logs/io19-buy.logarchive`，`BUY7439AB3B/tv.danmaku.bilibilihd:1093486973`）**：
  1. **三次 `buyProduct` 完整链路（全部通过 `8099` 正常处理）**：
     - 第 1 次（`06:47:22.639`，`Task <E7CEDBB2-...>.<1>`）：`body=3634`，`hadSig=0 → sigAdd=sha1_20` → **`HTTP 200`**（`response_bytes=3833`）。
     - 第 2 次（`06:47:39.442`，`Task <F9E0CD7E-...>.<2>`）：`body=3921`，`hadSig=1 → sigAdd=resign_sha1_20`（`io19` 覆盖重新生成生效）→ **`HTTP 200`**（`response_bytes=3337`），弹出 `MZCommerce.ASN.AlwaysSometimes.MediaAndPurchases`。
     - 第 3 次（`06:47:42.948`，`Task <881944D0-...>.<3>`，追加 `asn`）：`body=3957`，`hadSig=1 → sigAdd=resign_sha1_20`（经 `127.0.0.1:8099` 重新生成，`request_bytes=6601`）→ **`HTTP 500`**（`response_bytes=1378`，`AMSServerCorrelationKey=WOUDQUORL6BHHV5ZYFW7YXOUJ4`），`AMSURLSession` 报 `Object decoding produced no object` / `Session decoder failed (AMSErrorDomain Code=301)` 并取消安装退回“获取”。
  2. **已排除项**：第 2、3 次重发均已成功执行 `resign_sha1_20`，因此“复用旧校验值”不是 `HTTP 500` 的根因。
  3. **`buyProduct rawErr` 未触发打印的原因**：`hook_sess_did_recv_data` 已成功挂在 `AMSURLSession`（`ams:15`），但 `AMSURLSession` 内部通过代理对象接收 `NSURLSessionDataDelegate` 回调，未直接走到 `AMSURLSession -URLSession:dataTask:didReceiveData:`；而日志显示响应体在 `AMSURLSession` 交给 `AMSURLResponseDecoder` 解码失败（`Object decoding produced no object` → `Session decoder failed`），下一步直接对接 `AMSURLResponseDecoder -resultFromResult:error:`（读取 `AMSURLResult.data`）或 `AMSURLTaskInfo -appendData:` 即可 100% 拿到 `1378 B` 原文。
  4. **当前主要嫌疑（待 1378 B 响应体定性）**：第 1、2 次仅做鉴权与密码频率弹窗均 200，第 3 次才是真正下发购买/签发许可证（SINF）事务；可能触发服务端 500 的点包括：(a) `AMSAnisette type=1` 仍为 404（`md=0/0`，缺少 `X-Apple-MD`/`X-Apple-MD-M`）；(b) `buyProduct` 的 Mescal 校验算法/校验输入与服务端预期不一致（原生 `AMSMescal` 报 `Skipping mescal - unable to locate data to sign`，当前由适配点补齐 `SHA1(body)`）；(c) `kbsync`（212 B）/ `guid` / `hardwareModel` / `OSBuildType` 等设备或购买参数在真正成单时触发苹果后端异常。
  5. **工具补充**：`sheng_auto.py pull-logs` 已补充拉取 `uuidtext/43` 前缀以解码 `io19` dylib 日志。
- **`fairplay-io18` 实机 `buyProduct` 复测结果（2026-12-23 `06:18–06:19`，日志 `sheng-build/logs/io18-buy.logarchive`）**：
  1. 宿主机 `8099`（Mescal）/ `19836`（NAC）反向隧道与 `6969`（`unixnu-anisetted`）全在线；`AppStore[658]` 正常签发 `apiToken`（284 chars），点击 `tv.danmaku.bilibilihd:1093486973` “获取”后再次在确认 `AlwaysSometimes` 弹窗后的第 3 次 `buyProduct` 收到苹果 **`HTTP 500`**（`AMSErrorDomain Code=301 "Invalid Status Code"`，`AMSServerCorrelationKey=ZQCOC3RMAHRZH6VIVDZI2DY4VM`）退回“获取”。
  2. **新定位的两处 `io18` 适配点缺陷（零 PII 日志实锤）**：
     - **重发 `buyProduct` 时未重新生成过期 `X-Apple-ActionSignature`**：第 1 次 `buyProduct`（`06:18:42.025`，`body=3627`）因 `hadSig=0` 成功补齐 `sigAdd=sha1_20`；但第 2 次（`06:19:02.254`，`body=3914`）与第 3 次（`06:19:07.094`，`body=3950`，追加 `asn`）中 `AMSMescal` 仍报 `Skipping mescal - unable to locate data to sign`，且复用的 `NSMutableURLRequest` 仍携带第 1 次的旧 `X-Apple-ActionSignature`（`hadSig=1`），导致 `rw_buy_prepare_and_log_request` 的 `if (!hadSig)` 跳过重新生成（`sigAdd=no`），发往苹果的是**与 3950B 请求体不匹配的过期校验值**。
     - **HTTP 500 响应体被 `AMSURLSession` 截断未打印**：`HTTP 500` 触发 `AMSErrorDomain Code=301` 时 `AMSURLSession` 回调 `result=nil`，导致 `rw_buy_log_response` 打印 `http=-1 len=0 errHead=[]`，需在 `URLSession:dataTask:didReceiveData:` 层捕获原始 `HTTP >= 400` 响应体前 256 字节。
  3. **同步观测**：`appstored[199]` 在 `06:18:41.969` 仍出现 1 次 `AMSDevice: Failed to obtain hardware platform: 0`（因 `orig_ams_device_hw_platform()` 先被调用才回退 `"t8150"`）；`AMSAnisette type=1`（`/md?dsid=23038014486`）仍为 `404`（`md=0/0`），`amd=1/1`、`tok=1`、`kb=1` 均正常。
- **`fairplay-io17` `00:52` 已登录态干净复测结果（`BUYA5FB403B/tv.danmaku.bilibilihd:1093486973`，日志 `io16-pw-err.logarchive`）**：
  1. **已登录态无需重新输密码即可进入购买**：`ACAccount` 直接命中持久化 `iTunesStore` 账号（`active=true`，20 cookies），支付表认证通过（`Authentication request succeeded`），首次 `buyProduct`（`00:52:34.300`）再次返回 `HTTP 200` 与 `MZCommerce.ASN.AlwaysSometimes.MediaAndPurchases` 弹窗。
  2. **确认弹窗后第二次 `buyProduct` 稳定复现 `HTTP 500`**：`00:52:36.203` 确认弹窗并更新 `buyParams` 后，`appstored[204]` 重发 `buyProduct`（`Task <D3763108-...>.<3>`，`request_bytes=4652`，`body=3945 B`），再次收到苹果 **`HTTP 500`**（`response_bytes=1375`，与 `00:44` 的 `1376 B` 一致），导致 `AMSURLSession` 报 `Session decoder failed`（`AMSErrorDomain code=301`）、`AppStore[558]` 报 `Purchase failed` 并退回“获取”按钮。
  3. **已核实的 3 项异常信号（均为 `buyProduct` 发出前实测）**：
     - `AMSMescal` 连续打印 `Skipping mescal - unable to locate data to sign` → `AMSURLRequestDecoration` 未向 `buyProduct` 附加任何 Mescal 校验头；
     - `AMSAnisette type=1`（`127.0.0.1:6969/md?dsid=23038014486`）返回 `404`（未发 `X-Apple-MD`/`X-Apple-MD-M`，且全程未收到苹果下发 `X-Apple-MD-Action: SP`）；
     - `AMSPurchaseRequestEncoder` 阶段报 `AMSDevice: Failed to obtain hardware platform: 0`（`inject_store26.m` 中 `install_store_compat_mg_hooks` 仍走失效的 `MSHookFunction`）。
     - `AMSKeybag kbsync fallback OK (dsid=23038014486 tx=1 -> 212 B)` 与 `AMSAnisette type=2`（`/store` HTTP 200）均正常命中。
  4. **待验证根因与下一步**：需在 `inject_store26.m` 为 `buyProduct` 增加零 PII 请求/响应诊断日志（打印实际 `HTTP 500` 的 `1375 B` 响应体摘要与请求头/体键名），以精确区分根因是 (a) 缺少 Mescal 校验、(b) 缺少 Store V1 `X-Apple-MD*`、(c) `kbsync`/`guid`/`hardwarePlatform=0` 字段异常还是 (d) `AlwaysSometimes` 更新后的 `buyParams` 触发服务端报错。
- **`fairplay-io17` `00:44` 复测结果（`kern.bootsessionuuid=FA4F0A76-DF19-400C-B832-7C413737EEDA`，日志 `io16-pw-err.logarchive`）**：
  1. **登录与账户落盘成功**：`amsaccountsd[90]` `AMSAuthKitUpdateTask [5A12DB04]` 成功，`Accounts3.sqlite` 已持久化写入真实 `com.apple.account.iTunesStore`（`Z_PK=15, is_local=False, active=1`）。
  2. **购买推进至服务端弹窗**：`appstored[204]` 发起 `BUY501061F1/tv.danmaku.bilibilihd:1093486973`，`com.unixnu.fairplay:store` 确认 `mescal signaturePromiseFromData (20 -> 485 B)`、`AMSKeybag kbsync fallback OK (tx=1 -> 212 B)` 与 Store AMD（`127.0.0.1:6969` HTTP 200）全部命中；首次 `buyProduct` 成功返回苹果 `MZCommerce.ASN.AlwaysSometimes.MediaAndPurchases` 弹窗。
  3. **当前阻塞点（HTTP 500）**：确认弹窗后 `appstored[204]` 更新 buyParams 并重发 `buyProduct`（`Task <79136599-...>.<3>`，`body=3950 B`），期间 `AMSAnisette type=1`（`/md?dsid=...`）仍为 `404 unprovisioned -> empty dict (await SP)`，苹果服务端返回 **`HTTP 500`**（`response_bytes=1376`），`AppStore[558]` 报 `Purchase failed` 并将按钮退回“获取”。
- **`fairplay-io17` 实机首轮测试结论（2026-12-23 `00:02–00:04`，日志 `io17-spin.logarchive`）**：
  1. **`accountsd[36]` Store/AMS 适配点生效，iTunes Store 登录成功**：`AMSAnisette[accountsd] type=2 http=200 ok=1 keys=[X-Apple-AMD,X-Apple-AMD-M]`、`Mescal[accountsd] in=1284/1285 http=200 sig=485`、`ACD auth_native path=/auth/v1/native/fast mode=1 has_amd=1 has_md=0 has_sig=1 has_gs=0 has_aaci=1`；`AMSVerifyCredentialsTask [506892FD]` 与 `itunescloudd [068C9B8E]` 均成功完成（`accountWasOriginallyActive=true, isActive=true`），`appstored` 获取 12 cookies、`AppStore` 获取 15 cookies，`PurchaseHistoryManager` 与 `speedysub.itunes.apple.com` 正常返回。
  2. **“点击获取一直转圈”实锤链路**：
     - `00:02:26.686`（尚未登录时）点击 `tv.danmaku.bilibilihd` (`1093486973`) → `appstored[183]` 起 `BUYC22651F0`（coordinator `7F201A9B`），因 `No active iTunes account found` 向 `AppStore[426]` 发认证请求 `AMSUIAuthenticateTask [6C1DD544]` / `AMSUIAuthKitUpdateTask [6C1DD544]`。
     - `00:02:28.841` 登录弹窗关闭，`00:02:48.859` 进入 `akd` signpost `BEGIN [679]: ClientUIPresentServerProvided`（`AppStore` `RUIParser` 二级 UI），**至日志结束（`00:04:50`）始终未出现 `END [679]` 或 `6C1DD544` / `BUYC22651F0` 任何完成/失败回调**。
     - 随后 `00:02:52–00:03:06` 走 `2004B45C` 完成 iTunes Store 登录（`D85D7275` Finished），但 `00:04:03.588` 点击 `com.google.chrome.ios` (`535886823`) 时，`BUYF6C30D51` 调 `installcoordinationd` 返回常规 `IXErrorDomain Code=6` 后即停滞（未继续打印 `No installed app found`）。
  3. **同步观测项（待复测购买阶段核实）**：`unixnu-anisetted /health` 当前 `md_count: 0`，`00:03:04.138` 首次 `AMSAnisette[accountsd] type=1` 返回 `http=404 ok=1`；`AppStore[426]` 多次打印 `AMSKeychain: Failed to create keypair`（`SecKeyCreateRandomKey` `NSOSStatusErrorDomain Code=-4`）与 `com.apple.xpc.amsengagementd` `Code=4099`。
  4. **当前操作（2026-12-23 `00:12`）**：已通过 root SSH `kill -9 426 183` 清理挂死的 `AppStore` 与 `appstored`（保留 `accountsd`/`amsaccountsd`/`unixnu-anisetted` 与 `8099`/`19836` 反向隧道在线），等待在已登录态重新打开 App Store 单击“获取”抓取干净购买链路日志。
- **`fairplay-io16` 实机点击“获取”并登录后的完整实锤链路（2026-12-22 `23:41`，日志 `io16-appstore-buy.logarchive`）**：
  1. `AppStore[646]` 正常加载 `libunixnu_fairplay_store.dylib`，`8099` Mescal 中继正常（`128 -> 485 B`、`20 -> 485 B`），捕获 `storefront apiToken (256 chars)`，发起 `BUY6C512771`（`1093486973`/`tv.danmaku.bilibilihd`）；`vmm-hide=mobileactivationd,akd,adid,fairplayd` 生效（`mobileactivationd` 不再报 `"UCRT not supported on virtual machines."`，现转为 `Failed to bump UIK` / `libaks -536870201`）。
  2. `akd[178]` SRP HTTP 200 完成并保存 master/HB token，随后 `accountsd[36]` 执行 `AMSVerifyCredentialsTask` 向 `POST https://auth.itunes.apple.com/auth/v1/native` 校验。
  3. **直接根因**：`accountsd[36]` 仅加载 `libunixnu_ios_auth_compat.dylib`（未加载 `libunixnu_fairplay_store.dylib`），缺失 `AMSAnisette`（type=2 报 `-45017`）、`AMSMescal`（`AMSFairPlayGetHardwareInfo -42184` / `AMSErrorDomain code=12`）、`reversePushEnabled=2` 与 `/auth/v1/native` 重写，无 `X-Apple-AMD*` / `X-Apple-ActionSignature` 发出后 Apple 返回 HTTP 200（702 B）导致 `Object decoding produced no object` → `AMSVerifyCredentialsTask` 报 `AMSErrorDomain Code=0` → `appstored` 报 `Code=100` 取消安装（第二次 `BUY27B59E67` 为取消弹窗 `-7003`）。
  4. 实机 `curl http://127.0.0.1:6969/store` 已确认 `store_provisioned:true` 并正常返回 `X-Apple-AMD` / `X-Apple-AMD-M`。
  5. `fairplay-io17` 已在 `ios_auth_compat.m` 中补齐上述 `g_is_accountsd` 适配点并打包离线校验通过。
- **实机点击“获取”并输入账号密码后自动取消安装、再次点击仍要求登录（2026-12-22 `23:05–23:11`，`fairplay-io15`，日志 `io15-appstore-buy.logarchive`）**：
  1. **现象**：在未重新拉起 `8099` 反向隧道的新开机周期内，点击 `tv.danmaku.bilibilihd`（`1093486973`）“获取”提示“登录以完成购买”；输入 Apple ID 账号密码后返回应用页自动取消安装，再次点击“获取”仍要求登录。
  2. **日志实锤链路**：
     - **购买事务取消**：`appstored[197]` 两次购买事务（`BUYE28D4F83`、`BUY5AE3176C`）均因未拿到有效 `iTunesStore` 账号登录态报错 `AMSErrorDomain Code=6 "Authentication Failed User cancelled"`（底层 `AMSErrorDomain Code=100`、`AMSErrorDomain Code=2 "Password reuse not available for account"`、`AKAuthenticationError Code=-7003`），随后取消安装协调器（`IXUserPresentableErrorDomain Code=1 "无法安装“tv.danmaku.bilibilihd”"`）。
     - **Mescal 隧道断开**：因重启后 `8099` 隧道未重连，`AppStore[480]` 报 `AMSMescal: Failed to mescal-sign data (AMSErrorDomain code=204)`，请求 `sf-api-token-service.itunes.apple.com/apiToken` 返回 `AMSErrorDomain Code=301`（`status = verificationFailure`）。
     - **AuthKit / iTunesStore 账号未落盘**：`23:11:09` 提交账号后，`akd[201]` 报 `com.apple.MobileActivation.ErrorDomain Code=-3 "UCRT not supported on virtual machines."`、`Invalid state found, sending no BAA headers.`，向 IDMS 签到与拉取设备列表返回 `HTTP 401`（`AKAuthenticationError Code=-7026` / `AKAuthenticationServerError Code=401`）；虽然 `accountsd[36]` 保存了 `idms` 账户变更，但 `amsaccountsd[90]` 随即报 `AMSErrorDomain Code=7 "Account Not Found Could not find an account for this media type."`，`AppStore[480]` 仍持续返回 `No signed in user - returning nil`（仅存 `username = local` 占位账户），故再次点击“获取”仍会反复弹出登录。
- **实机日志实锤链路（2026-12-22，`fairplay-io15`）**：
  1. `unixnu-anisetted`（PID 63）运行正常，`/var/log/unixnu-anisetted.log` 确认已加载持久化 ADI（`636 B, rinfo=84215040`）与 Store AMD（`508 B`）并在 `127.0.0.1:6969` 监听。
  2. `AppStore[944]` 已成功加载 `libunixnu_fairplay_store.dylib`，网络/TLS/DNS 均正常：`https://bag.itunes.apple.com/bag.xml` 返回 `StatusCode: 200`，`https://s.mzstatic.com/sap/setupCert.plist` 返回 `StatusCode: 200`。
  3. **主阻塞点**：`AppStore[944]` 请求 `https://sf-api-token-service.itunes.apple.com/apiToken` 时，`inject_store26.m` 的 `rw_sapd_sign()` 接管 `AMSMescal` 并向 `http://127.0.0.1:8099/sign` 发起校验请求，因本地无服务监听被拒（`nw_endpoint_flow_failed_with_error [C9 IPv4#c090d3d2:8099] error Connection refused` / `NSURLErrorDomain -1004`）；随后回退原生 `AMSMescal` 失败（`Failed to add Mescal headers. AMSErrorDomain code=204`），无校验头发往 `sf-api-token-service` 被苹果服务端返回 **`AMSStatusCode=401`**（`AMSErrorDomain Code=301`）。
  4. 无 Media API Token 后，`https://amp-api-edge.apps.apple.com/v1/editorial/cn/today` 返回 **`StatusCode: 401`**（`AMSErrorDomain code=306`），触发 `Unable to dispatch intent TodayPageIntent`，界面呈现“无法连接到 App Store”。
  5. **次要同步现象**：`AMSEngagementConnection` 报 `com.apple.xpc.amsengagementd` 连接失效（`Code=4099`），`AMSDevice` 报 `Failed to obtain hardware platform: 0` 与 `libMobileGestalt.dylib: invalid product id '(null)'`，且 `amsaccountsd`/`amsengagementd`/`jetpackassetd`/`itunesstored`/`storekitd` 尚未加入 `owner-compat-inject.patch` 白名单。
- **已核实离线根因（基于 `owner-compat-inject.patch`、`inject_store26.m`、`ios_auth_compat.m` 与 `FairPlay-24A446-Debug-IO8/IO10` 镜像解包）**：
  1. **内核加载白名单遗漏 5 个核心 Store/AMS 进程**：`UniXNU/profiles/os/macos-27.3-26C5035r/patches/xnu-12377/owner-compat-inject.patch` 仅对 `AppStore` 与 `appstored` 加载 `libunixnu_fairplay_store.dylib`（AMFI 90 允许列表亦仅含这两者）；而 `inject_store26.m`（行 14765–14771）实际需要覆盖 `amsaccountsd`、`amsengagementd`、`jetpackassetd`、`itunesstored`、`storekitd`。缺少加载会导致这些守护进程的 `AMSBag`、Storefront 默认回退、Anisette V1/V1.5 转发、`ReversePush` 关闭、`enableRemoteSecuritySigning` 关闭及 `amp-api`/`mzstatic.com` 的 HTTP/3 & AppSSO 规避全部不生效。
  2. **`accountsd` 缺少 iTunes Store 账户类型初始化与 AMS 适配点**：`accountsd` 当前加载 `libunixnu_ios_auth_compat.dylib`，核查 `ios_auth_compat.m` 确认其不含任何 `AMS*` 适配点与 `_addiTunesStoreAccountType`；而 `inject_store26.m`（行 5318–5340、6010–6036）依赖在 `accountsd` 中触发 `ACDDatabaseInitializer _addiTunesStoreAccountType` 及 `AMSURLSession` / `AMSDefaults` 兼容适配点。
  3. **`inject_store26.m` 全部 C 层适配点在 UniXNU 上静默失效**：`rw_resolve_mshook()`（行 3915–3935）仅 `dlopen("/var/jb/usr/lib/libsubstrate.dylib")` / `CydiaSubstrate` 查找 `MSHookFunction`（全文无 `DYLD_INTERPOSE`）。由于 UniXNU 无 `/var/jb` 或 `libsubstrate`，`install_akd_kc_hooks()`（`SecItemAdd`/`SecItemUpdate` 保护类降级，行 6186–6215）、`install_fp_ipc_hooks()`（`bootstrap_look_up*` / `xpc_connection_create_mach_service` 的 `fairplayd` IPC 短路，行 4838–4910）及 `install_store_compat_mg_hooks()`（`MGCopyAnswer*`，行 6417–6475）在 `AppStore`/`appstored` 中全部空转。
  4. **`sapd` 未部署导致 Mescal/SAP 校验处理回退原实现失败**：`inject_store26.m`（行 57、4100–4185）将 `AMSMescal*` / `SSVFairPlaySAPSession` 校验处理转发至 `http://127.0.0.1:8099/sign`，但 UniXNU 未安装 `sapd`，失败后回退原生无 SEP/`fairplayd` 路径（影响需 `X-Apple-ActionSignature` 的请求）。
  5. **实机运行态前提与日志盲区**：镜像已打包 `org.unixnu.anisetted.plist` 与 `bin/unixnu-anisetted`（已登记进 `xpc/launchd.plist`），但实机上 `unixnu-anisetted` 是否成功启动并完成 ADI provisioning 监听 `127.0.0.1:6969` 尚未验证；且 `inject_store26.m` 的 `rw_log()`（行 3766–3798）仅写 `/dev/console` 不进 `os_log`，沙盒内的 `AppStore` 无法输出诊断日志。

### [ISSUE-09] App Store 宣传图与 App 截图渲染偏色（洋红/青绿异常）
- **状态**：**已修复并实机验证通过（`fairplay-io25` / `v4-render-fix8`，2026-12-23）**。
- **实机抓包与复现证据（2026-12-23，`fairplay-io24`，`sheng-build/logs/color_appstore_today.jpg` & `sheng-build/logs/io24-appstore-color.logarchive`，拉取后设备已自动回 fastboot `bb064ca7` 充电）**：
  - Today 首页大型宣传图（《原神》、腾讯视频）高光呈霓虹洋红/粉红、暗部呈亮绿色；同屏小尺寸 App 图标、文字 UI 与侧边栏色彩完全正常。
  - 解码 `io24-appstore-color.logarchive`（`00000000000000dd.tracev3`、`00000000000000de.tracev3`）全部 `nmv2-ios-bind` 记录，发现 App Store 大图对应的 2-plane `420f` IOSurface 全部以 **`mtl=540` (`MTLPixelFormatRGB8_420_2P`)** 绑定，命中 `path=ycbcr-sh`（`nm=70` / `NM_FMT_RGBA8_UNORM`）：
    - `fc=420f(0x34323066) mtl=540 nm=70 658x878 bpr=704 pH=878 alloc=929280 pCnt=2 pl=0 path=ycbcr-sh`
    - `fc=420f(0x34323066) mtl=540 nm=70 512x512 bpr=512 pH=512 pCnt=2 pl=0 path=ycbcr-sh`
  - 同屏正常图标与 Widget 走 `fc=BGRA (mtl=80/81)`、`fc=RGhA (mtl=115)` 或 `fc=_RB4 (mtl=542, path=rgb444, mode=1)`（无 YCbCr 矩阵）。
- **100% 实锤根因（`NativeAdrenoMetal` `v4-render-fix6`/`fix7` 对 `mtl=540`/`543` 误做 YCbCr→RGB 二次转换）**：
  - 按 Apple Metal 规范，`MTLPixelFormatYCBCR8_420_2P`（`500`）/ `YCBCR10_420_2P`（`505`）/ `520`/`525`/`564` 需按 `IOSurfaceYCbCrMatrix` 执行 YCbCr→RGB 矩阵转换；而 **`MTLPixelFormatRGB8_420_2P`（`540`）与 `MTLPixelFormatRGB10_420_2P`（`543`）是“原始码值直出”格式**，采样器不执行 YCbCr→RGB 矩阵，而是直接返回归一化双平面原始码值 **`(R=Cr, G=Y, B=Cb, A=1.0)`**，由上层 CoreAnimation / VideoToolbox / WebKit 自行在着色器中乘以精确色彩矩阵。
  - `native-metal-24d1597-sheng-render-fix6.patch` / `fix7.patch` 将 `rawMtlFmt == 540u || rawMtlFmt == 543u` 并入 `isApplePrivate420Fmt` → `bindYCbCrShadow`（`NMShengRGB444` `mode=6..10`），在 CPU 阴影上传时已把 `(Y, Cb, Cr)` 转为 `(R, G, B)`；随后 CoreAnimation 着色器把已转好的 `(R, G, B)` 当成 `(Cr, Y, Cb)` 再乘一次 YCbCr→RGB 矩阵，导致**二次 YCbCr→RGB 转换**：白色 `(1,1,1)` 变为 `(1.0, 0.47, 1.0)` 霓虹洋红，黑色 `(0,0,0)` 变为 `(0.0, 0.53, 0.0)` 亮绿，与实拍截图逐像素吻合。
- **修复与验收（`v4-render-fix8` + `fairplay-io25`）**：在 `NMShengRGB444` 新增 `mode=11`（`mtl=540`）与 `mode=12`（`mtl=543`）ARM64 NEON 原始码值解包路径（`R=Cr, G=Y, B=Cb, A=255`），打包进 `FairPlay-24A446-Debug-IO25/boot.img` 刷入 `boot_b` 实测，App Store Today 首页《原神》头图与腾讯视频宣传图色彩完全恢复正常（`sheng-build/logs/io25_appstore_today.jpg`）。

### [ISSUE-10] App Store 活跃浏览期间偶发整机卡死并自动硬复位回 fastboot
- **状态**：**已采集首轮日志并完成排查（无内核 panic 文件落盘，持续观察复现）**。
- **已验证事实（2026-12-22，`fairplay-io15`，`bootSessionUUID=9E3D5FD9-EBE5-470F-BB1A-3F04C83C0FE6`）**：
  1. **卡死前 99 秒的独立事件（非直接致死原因）**：`22:48:12.80 +0800`（`uptime=1200s`）产生 `stacks+mediaplaybackd-2026-12-22-224812.ips`（`bug_type=288`）与 `mediaplaybackd-2026-12-22-224813.ips`；根因是 `AppStore[1389]` 调用 `mediaplaybackd[460]` 播放预览视频时，线程 `6630983`（`com.apple.coremedia.streamplayer.notification(AppStore).P/UR`）向 `com.apple.lskdd.xpc` 发起 IPC 阻塞（`lskdd` 每秒崩溃重启一次被 `launchd` 限流），触发 `FigXPCCommonServerTimeoutHandler`（`RPCTimeout`）主动 `SIGTRAP` 终止 `mediaplaybackd`。当时全系统内存完全健康（`memoryPressure=False`，`pagesWanted=0`，`free=12061` 页），无用户态 `TH_UNINT` 线程，且随后 99 秒内系统与 `AppStore[1389]` 仍持续正常响应。
  2. **确切硬卡死/断流时刻**：卡死前最后一个 `Persist` 日志分片 `00000000000000ae.tracev3` 中，`AppStore[1389]` 在 `22:49:50.056` 刚完成第 93 次 `127.0.0.1:8099` Mescal 校验（HTTP 200），`SpringBoard`/`backboardd`/`launchd` 持续记日志至 **`22:49:51.799`**，随后在无任何用户态关机、无 Jetsam/OOM、无温控关机、无 `watchdogd`（`boot-args` 含 `disable-watchdogd=1`）告警的情况下瞬间中断。
  3. **硬复位落入 fastboot 特征**：`/private/var/mobile/Library/Logs/CrashReporter/`、`Panics/`、`PanicReporter/` 下均无任何 `panic*.ips` 或 `ResetCounter*.ips`；`/var/log/unixnu-sshd.log` 未写入断连日志即切入新开机周期；重启后 `Analytics-2026-12-22-225337.ips.ca.synced` 记录上次复位为 `resetType: "unknown"`（`cpu_therm`/`gpu_therm`/`sochot`/`crash`/`timeout`/`btn_rst` 均为 `false`）。设备由高通硬件级复位直接落回 fastboot 模式。
- **当前判断（区分假设）**：已排除内存耗尽（Jetsam）、软件看门狗（`watchdogd`）与 `mediaplaybackd` XPC 超时直接致死；高度指向**内核态硬锁死 / 不可恢复同步异常（在无串口抓屏且 `debug=0x14e` / 硬件 WDT 触发前未落盘 panic）**，可能与 App Store 高频大图/视频预览合成期间的 GPU/内核路径有关，若再次复现需通过串口或保留 `ramoops`/panic 缓冲捕获内核现场。

---

## 3. 待验证修复（Pending Verification — `fairplay-io10` 统一打包）

1. **桌面卡顿修复（针对 ISSUE-06）**
   - 内核 `NativeLegacyDisplay.cpp` 完整 FP16 (`RGhA`) DPU 9.0 直扫与失败安全回退 + `snapshotLocked()` FP16 转换，保留 `fb-half=2`。
   - `NativeAdrenoMetal` `v4-render-fix4` 新增 `24A446` `fb-bgra=1` 8-bit BGRA 合成器路径（按需在 bootargs 启用 `fb-bgra=1` 做 A/B 对比）。
   - 验证标准：刷入 `fairplay-io10` 后观察桌面滑动流畅度、`native_legacy_direct` 统计与截屏色彩；确认 FP16 直扫是否命中及无黑屏/回退异常。
2. **iPadOS 音频驱动同步与修复（针对 ISSUE-05）**
   - 内核已合入 `AudioProbe.o` / `NativeIOA2Core.o` / `NativeIOA2Audio.late.o`（`ioa2_pac_matches=197`、`ioa2_thunks=46`），`unixnu.toml` bootargs 已由 `audio=12` 改为 `audio=4`。
   - 验证标准：实机验证系统短音效不丢声、音频热/冷重启无延迟或重播、麦克风录音正常、开机 150s 不再触发合成电源键锁屏。
3. **视频 YCbCr→RGBA8 NEON 路径修复（针对 ISSUE-01，继承自 `v4-render-fix3`）**
   - `v4-render-fix4` 包含全部 `v4-render-fix3` 修复（剩余 8 处 `bindBiPlanarYCbCr -> effBiPlanarYCbCr`）。
   - 验证标准：打开 Safari `bilibili.com` 播放视频，色彩正常且 `io10.logarchive` 中无 `shadow_p1_direct_view_err`。
4. **`nm_v2_diag_logf` 镜像至 OSLog（针对 ISSUE-02 & ISSUE-03 诊断，继承自 `v4-render-fix3`）**
   - 对 `backboardd`、`SpringBoard`、`PosterBoard`、`chronod`、`*Widget*`、`*Poster*`、`*WebKit*` 将前 64 条 `nm_v2_diag_logf` 同步写入 `os_log`（`nmv2-diag`）。
   - 验证标准：拉取 `io10.logarchive` 检查 `nmv2-diag` 输出，定位 `SpringBoard` 与 `WidgetRenderer_Default` 的 shader/PSO 报错。
5. **SSH 双公钥写入镜像（继承自 `fairplay-io9`）**
   - `etc/ssh/authorized_keys` 同时包含 `build/root-ssh/authorized_keys` 与 `keys/ssh_ed25519.pub`。
   - 验证标准：使用两把私钥均可通过 `scripts/ssh_sheng.py` 登录 `root@127.0.0.1`。

---

## 4. 待做任务（TODO）

- [x] **P0**：设备进入 fastboot 后校验 `product=sheng` 与 `current-slot=b`，使用 `ram_boot.py fairplay-io10 --flash-boot-b` 刷入 `boot_b` 并开机验证 `debug_build=ebebeadc795acd68644228b3`（2026-12-22 实测通过）。
- [ ] **P0**：完成 `fairplay-io10` 人工交互验证——音频短音效/热冷重启/麦克风录音（ISSUE-05）、桌面滑动手感与截屏色彩（ISSUE-06 遥测已 100% 直扫命中）、Safari 视频画面（ISSUE-01 已在 `io10.logarchive` 抓出 `mtlFmt=540` 未映射新阻塞点）及小组件/锁屏时间目视状态（ISSUE-02/03）。
- [ ] **P0**：针对 `io10.logarchive` 抓出的 `com.apple.WebKit.GPU` `mtlFmt=540 (nmFmt=0)` 未映射错误进行离线定位与修复，并继续补充抓取小组件刷新/锁屏触发时的 `nmv2-diag` 日志。
- [x] **P1**：**使用 SSH 重启 iPadOS 至系统或 fastboot（针对 ISSUE-04）**：已在 `fairplay-io18` 实机验收通过（`kern.unixnu_fastboot_reboot` + `reboot-fastboot` + `sheng_auto.py reboot-fastboot --wait` → fastboot `bb064ca7` → `fastboot reboot` 回 iPadOS SSH 全闭环）。
- [ ] **P1**：**在 iPadOS 内长按电源键呼出关机/重启菜单**：排查并打通物理电源键（`buttons=1`）长按事件从内核 HID 驱动到 `backboardd` / `SpringBoard` 的上报链路与关机/重启 UI 触发条件，使长按电源键可正常呼出系统关机/重启菜单，并与内核 `PE_halt_restart`（PSCI 关机/重启）闭环。
- [ ] **P1**：修复 ISSUE-08（App Store 连接失败）：先在实机通过 SSH 检查 `unixnu-anisetted`（`127.0.0.1:6969`）与 `AppStore`/`amsaccountsd`/`jetpackassetd` 日志；再按离线分析结果扩展 `owner-compat-inject.patch` 进程/AMFI 白名单、将 `inject_store26.m` 的 C 层 `SecItem`/FairPlay IPC 适配点改为 `DYLD_INTERPOSE`（不依赖 `libsubstrate`）、补齐 `accountsd` 的 `_addiTunesStoreAccountType` 与 AMS 适配点，并评估 `os_log` 诊断镜像。
- [ ] **P2**：将设备呈现为一台正常 iPad 设备（离线分析已完成）：分阶段收敛非原厂指纹——(1) 内核/ADT/sysctl 层：将 macOS 27.3 的 `macos-vmm-present-proc-filter.patch`（`vmm-hide`）移植至 iPadOS 27 以按进程隐藏 `kern.hv_vmm_present`（保留 `/defaults/vmm-present=1` 供 AMFI 跳过 `ApplePMGRNub`），过滤/收敛用户态可见的 `kern.bootargs`（`-v`/`debug=0x14e`/`no-lc=1`/`appsync=1` 等 UniXNU/调试标记），核对 `board.toml` 中 `adt.product.string."model" = "J120AP"` 与 `iPad17,3`（`J820AP`）的一致性并评估 `FairPlayIdentity`（`platform-serial=1`）移植；(2) 用户态与镜像分级：拆分调试/发布镜像（剥离 `dropbear`/`sheng-debugd`/`unixnu-sh`/`ldid` 等非原厂守护进程与二进制），并用 `DYLD_INTERPOSE` 替代 `inject_store26.m` 中依赖失效 `libsubstrate` 的 `MobileGestalt` 适配点；(3) 硬件密码学边界：无苹果 SEP/ECID 烧录密钥、BAA/DCAppAttest/DeviceCheck 与硬件 FairPlay，苹果服务端强硬件鉴权无法纯软件模拟。

---

## 5. 已完成记录（Done / Verified）

- [x] **2026-12-22 — `fairplay-io10` 刷入 `boot_b` 与首轮实机遥测/日志验证**：
  - 通过 `ram_boot.py fairplay-io10 --flash-boot-b` 校验 `product=sheng`、`current-slot=b`、`unlocked=yes` 与镜像 SHA-256，刷入 `boot_b` 并成功开机进入 iPadOS 27。
  - `verify_device.py` 与 `ui_status.py` 确认 `debug_build=ebebeadc795acd68644228b3`、`NativeAdrenoMetal` UUID=`DFD1A536-BA30-3143-8B1A-B86690C2D247`、Metal blit `readback_ok=true`（`p50=3.78ms, p95=7.13ms`）、`kern.bootargs` 生效 `audio=4` 与 `fb-half=2`。
  - **ISSUE-06（DPU 9.0 直扫）**：`display_state.py` 实测 `direct=15889`、`copies=0`、`gpu8=0`、`gpu16=0`、`cpu8=0`、`cpu16=0`、`slow_fences=0`（100% 直扫命中，零回退拷贝）。
  - **ISSUE-07（开机自动熄屏）**：开机运行 `time_us=446243860`（约 7 分 26 秒，超过原 150s 窗口）时 `ShengBlanked=false`、`ShengDisplayOn=1`、`ShengPanelOff=0`、`ShengWakeRestores=0`、`ShengLevel=2047`，未发生自动熄屏。
  - **双公钥 SSH & 崩溃检查**：`build/ssh-keys/id_ed25519` 与 `keys/ssh_ed25519` 均验证 `uid=0` 登录成功；`apple_crashes.py` 确认零新增崩溃日志；`unixnu-anisetted`（PID 63）进程在线。
  - **ISSUE-01（`io10.logarchive`）**：`shadow_p1_direct_view_err` 已归零，但 `nmv2-diag` 捕获 `com.apple.WebKit.GPU` 报 `mtlFmt=540 (nmFmt=0)` 未映射导致 `newTextureWithDescriptor:iosurface:plane:` 返回 `nil`。
  - **全量诊断日志归档**：已采集并分类导出完整日志包至 `sheng-build/sheng-debug/reports/io10-full-diag-20261222/`（`io10_full.logarchive`、`01_audio_voicememos_volume.log` 4.68MB、`02_video_webkit_buffering.log` 16.1MB、`03_desktop_backboardd_metal.log` 2.91MB、`04_widgets_springboard.log` 6.04MB、`05_appstore_anisette.log` 2.13MB、`06_backlight_power.log`、`07_ssh_snapshot.log`、`ioreg_dump.json`、`display_state.json`、`verify_device.json`）。

- [x] **2026-12-22 — 修复桌面卡顿问题（ISSUE-06）并构建离线校验一体化镜像 `fairplay-io10`**：
  - 修复 `UniXNU/drivers/GopFramebuffer/NativeLegacyDisplay.cpp` FP16 直扫 3 处缺陷（`kDirectMaxPages=16384` + 状态字段、`bool flip()` 安全回退、`snapshotLocked()` FP16 转换）。
  - 新建 `build_native_metal_render_fix4.py` 编出 `v4-render-fix4`（补齐 iPadOS 27 `24A446` `fb-bgra=1` 8-bit BGRA 合成器路径，继承 `v4-render-fix3` 全部修复；`codesign --verify --strict` 与 PAC trampoline 校验通过，`UniXNU/drivers/NativeMetal` 工作树干净）。
  - 新建 `fairplay_io10_kernel.py` 与 `build_fairplay_io10.py` 统一打包内核（桌面直扫 + ISSUE-05 音频 + `audio=4`）、`v4-render-fix4` 与双公钥 SSH；`build_fairplay_io10.py --verify`（`PASS 33 files`）与 `ram_boot.py fairplay-io10`（`RC=0`）全部通过，`fairplay-io6`/`io7`/`io8`/`io9` 校验均保持未动。
- [x] **2026-12-22 — 打通并工具化 Root SSH**：
  - 实机验证 `dropbear_2025.87` 在 `usbmux:2222` 正常工作，使用 `sheng-build/sheng-debug/build/ssh-keys/id_ed25519` 登录成功（`uid=0`，`RC=0`）。
  - 新增宿主机一键脚本 `sheng-build/sheng-debug/scripts/ssh_sheng.py` 并实机验证通过。
- [x] **2026-12-22 — 构建并离线校验 `fairplay-io9`**：
  - `build_native_metal_render_fix3.py` 编出 `v4-render-fix3` 并通过 `pm4_a740_test` + `SHENG_RGB444_XR10_YCBCR_PASS`。
  - `build_fairplay_io9.py --verify`（`RC=0`）与 `ram_boot.py fairplay-io9`（`RC=0`）全部通过，`fairplay-io6`/`io7`/`io8` 未动，`UniXNU/drivers/NativeMetal` 工作树干净。
- [x] **2026-12-22 — `fairplay-io8` 实机测试与二分定位**：
  - 刷入 `boot_b` 正常开机；通过 `io8_after.logarchive` 抓出 `shadow_p1_direct_view_err`（96x）与 `RenderBox precondition failure`；通过 SSH 确认 `maps_large.snapshot` 磁盘快照完整。
- [x] **2026-12-22 — `fairplay-io7` 实机测试**：
  - 通过绿→紫色彩变化 100% 实锤 Adreno 740 TPL1 不做硬件 YCbCr→RGB 矩阵转换。
- [x] **2026-12-22 — 离线同步 macOS 音频驱动改进并修复 iPadOS IOAudio2 音频桥接问题（ISSUE-05）**：
  - 修改 `NativeIOA2Audio`（非阻塞状态回调）、`AudioProbe.cpp`（竞态闭合、代次/帧起点对齐、防重放、正常/故障退避分离、`BASEPRI_PREEMPT_HIGH`）、`board.toml`（`audio=12 -> audio=4`），新增 `check-audio-ioa2-bridge-host.py`，宿主单测与 `arm64e-apple-ios27.0` 交叉编译全部通过。
