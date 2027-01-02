# ZTE 7552N LineageOS GSI FMRadio 移植报告

本文记录在 ZTE 7552N 的 LineageOS GSI（Android 15）上让 LineageOS `FMRadio` 正常工作的完整过程、关键发现、验证数据和面向未来定制 ROM 的集成建议。

- 仓库：`fm7552n-gsi`（Apache-2.0）
- 目标设备：ZTE 7552N / P720S20 / changxing60（紫光展锐 UMS9620 / T760）
- 系统：LineageOS GSI 22.2，Android 15（`lineage_arm64_bvN4-userdebug 15 BP1A.250505.005`）
- 内核：官方 5.4.254（未修改）
- 分区：stock vendor / odm / vendor_dlkm 未修改，活动槽位 `_a`
- Root / 框架：Magisk 31.1 + LSPosed + CorePatch 1.1
- 前提：插上有线耳机（耳机线作为 FM 天线）；3.5mm 耳机检测由另一项独立改动修复，不属于本模块

---

## 1. 目标与约束

1. 使用 LineageOS `FMRadio`，不使用 ZTE 原厂 FM App。
2. 不改内核、不重编 vendor，也不构建完整 ROM；只通过 Magisk 模块 + CorePatch 注入 App 和 JNI 库。
3. 设备在 slot A 运行，曾尝试从 slot B 恢复原厂 FM App/库用于参考；检查 super 分区布局后发现 `system_b`、`product_b`、`system_ext_b`、`vendor_b` 等 B 槽逻辑分区没有分配 extent（为空），无法恢复原厂 FM 组件，因此后端完全按公开的展锐 FM 驱动 ABI 自行实现。

## 2. 硬件与系统现状

### 2.1 FM 硬件与内核接口

- 内核已加载原厂 `sprd_fm.ko`，FM 芯片为展锐 Marlin3 系列，驱动日志前缀 `sprd-fm sprd-marlin3:sprd-fm`。
- 设备节点 `/dev/fm`，由 `/vendor/etc/ueventd.rc` 创建为 `media:media 0660`。
- 控制接口全部走 `/dev/fm` ioctl，magic 为 `0xf5`；`FM_IOCTL_GETCHIPID` 返回 `0x2341`。
  - 头文件宏写的是 `uint16_t*`，但驱动实际拷贝 4 字节，用户态缓冲区需按 `uint32_t` 准备。
- 驱动在**每次 `FM_IOCTL_POWERUP`** 时重新读取 `/odm/firmware/fm_board_config.ini`，把整份配置随 power-up 命令下发（可调参数包括 `Seek_ch_th`、`Seek_vldch_fo_th1/2`、`Pdp_th`、`Noise_pwr_th*` 等）。
- ioctl ABI 参考展锐 `fm_515/fmdrv.h` 结构体，在实际 5.4.254 驱动上逐项验证可用。

### 2.2 App 身份与 SELinux

- LineageOS `FMRadio` 包名 `com.android.fmradio`，`AndroidManifest.xml` 声明 `android:sharedUserId="android.uid.system"`，正常应由平台密钥签名。
- 我们用本地测试密钥 `CN=FM7552N` 签名，因此需要 CorePatch 绕过签名和 shared user 校验；App 成功以 UID 1000（`system`）运行。
- `plat_seapp_contexts` 中 UID 1000 的映射规则是：

  ```
  user=system seinfo=platform domain=system_app type=system_app_data_file
  ```

  没有 `seinfo=platform` 的 UID 1000 进程没有匹配项。因此必须让 App 签名证书在 `plat_mac_permissions.xml` 中映射为 `seinfo=platform`，App 才能进入 `u:r:system_app:s0`。
- 进入 `system_app` 后，原厂 vendor SELinux 策略已经允许访问 `fm_device`，无需额外 sepolicy；模块只覆盖 `/system/etc/selinux/plat_mac_permissions.xml`。
- `/dev/fm` 默认 `media:media 0660`，UID 1000 没有读写权限，模块的 `service.sh` 会等待节点出现后 `chmod 0666 /dev/fm`。

### 2.3 3.5mm 耳机 / 天线

- App 的 `FmUtils` 检查 `ro.vendor.builtin_fm_antenna_support`；该属性不为 `1` 时要求 `AudioManager.isWiredHeadsetOn()` 为真。
- 本机没有内置 FM 天线，必须插耳机。
- 初始状态下内核 HDST9620 能检测插拔并创建 input switch 设备 `sprdphone-sc2730 Headset Jack`（`/dev/input/event2`，`SW_HEADPHONE_INSERT` / `SW_MICROPHONE_INSERT`），但 Android 15 GSI 的 `config_useDevInputEventForAudioJack` 默认是 `false`，`WiredAccessoryManager` 不使用 input switch 事件，导致 `AudioManager.isWiredHeadsetOn()` 恒为 `false`、FMRadio 报 `earphone is not ready`。
- **修复**：本仓库附赠独立 Magisk 模块 `fm7552n-3.5mm-jack.zip`（id `zte7552n_jack_gsi`），仅通过 `system.prop` 设置 `persist.sys.overlay.devinputjack=true`，启用 GSI 预置的 PHH overlay `me.phh.treble.overlay.devinputjack`，把 `config_useDevInputEventForAudioJack` 覆盖为 `true`。修复后 `dumpsys audio` 出现 `type:8 sink name:h2w` / `Active communication device: type=headphone addr=h2w`，3 节与 4 节耳机均能正确识别。
- FM 模块保留原版天线判断，不绕过耳机检测；两个模块互相独立，可单独安装/卸载。详细根因、验证命令、回滚和定制 ROM 集成方式见 [JACK-DETECTION.md](JACK-DETECTION.md)。

## 3. 整体架构

```
FMRadio.apk (LineageOS FMRadio lineage-22.2 + 补丁)
   │  Java: FmMainActivity / FmService / FmNative
   │  音频：FmService 内 AudioRecord(RADIO_TUNER) → AudioTrack 渲染线程
   ▼ JNI
libfmjni.so (本仓库 rust/，Rust 实现的 26 个 native 方法)
   │  open/ioctl/read /dev/fm (magic 0xf5)
   │  AudioSystem.setParameters("handleFm=...;fm_record=...;FM_mute=...")
   ▼
sprd_fm.ko (stock) → Marlin3 FM 芯片
   ▲
   └─ /odm/firmware/fm_board_config.ini（每次 POWERUP 读取）
```

- 音频通路不在 JNI 里直接读写 PCM：沿用 LineageOS `FmService` 原有逻辑，通过隐藏的 AudioManager/AudioRecord/AudioTrack API 把 `RADIO_TUNER` 采集流渲染到耳机/扬声器，JNI 只负责 FM 芯片控制以及通知展锐音频 HAL 打开/关闭 FM 采集通路。
- 因为使用了隐藏 API 和 `sharedUserId=system`，CorePatch 必须开启：

  | LSPosed 偏好键 | 作用 |
  | --- | --- |
  | `bypass_verification` | 跳过签名校验 |
  | `bypass_digest` | 跳过签名摘要校验 |
  | `bypass_shared_user` | 允许加入 `android.uid.system` 共享 UID |
  | `allow_hidden_apis_for_system_apps` | 允许 system app 使用隐藏 API |

## 4. 对 LineageOS FMRadio 的修改

上游固定为 `LineageOS/android_packages_apps_FMRadio` 分支 `lineage-22.2` 的 commit `2aff74f96daa9461281534329d75234ba2418a69`。仓库不保存上游源码，构建时拉取并应用 `patches/0001-FMRadio-gsi-fixes.patch`。

### 4.1 去掉 AndroidX CardView 依赖

`res/layout/favorite_gridview_item.xml` 唯一使用 `<androidx.cardview.widget.CardView>` 作为根布局，替换成同属性的 `<FrameLayout>`。这样不需要引入 AndroidX，可直接用 `aapt2 + javac + d8` 独立构建 APK。

### 4.2 修复停止播放后的残留循环音

原版 `FmService.stopRender()` 只把 `mIsRender` 设为 false 并把 `AudioTrack` 音量设为 0，渲染线程可能正阻塞在 `AudioRecord.read()`，导致旧的 FM 采集数据在输出缓冲里循环。补丁做了三件事：

1. 在 UI 线程同步 `pause()/flush()/stop()` 正在播放的 `AudioTrack`，并停止正在录音的 `AudioRecord`（捕获 `IllegalStateException`）。
2. 把 `mIsRender` 改为 `volatile`，保证渲染线程及时看到状态变化。
3. 配合 JNI 的 `powerDown()` 顺序（见 5.4），彻底停掉音频 HAL 通路。

## 5. 自定义 JNI：`libfmjni.so`

`FmNative.java` 声明了 26 个 native 方法，`JNI_OnLoad` 逐个调用 `RegisterNatives`，缺失的方法只告警不致命，因此同一份库也能兼容 16 个方法的老版本 FMRadio。

> 实现已改为 Rust（`rust/src/lib.rs`，产出同名 `libfmjni.so`；旧 C++ 版 `src/jni/libfmjni.cpp` 保留作参考，不再参与构建）。对照 UMS9230 同源驱动 `kernel5.4/wcn/fm/driver/fm_sipc2` 后，新实现修正了以下 ABI 细节：`fm_rds_data` 中的 `rds_group_cnt` 为 `unsigned int`（arm64 下 `sizeof=688`，旧实现误用 `unsigned long` 导致 `readRds()` 恒返回 0，现加编译期断言）；ioctl 参数按驱动实际读取的宽度传 1 字节；`readRdsBler` 改用已实现的 `GET_CUR_BLER (0x4C)`；`switchAntenna` 不再发 `ANA_SWITCH`（`fm_sipc2` 把它路由到 DT `sprd,lna_gpio`，本机无该属性，会操作 GPIO 0），改为无害的成功空操作。

### 5.1 关键常量

| 项 | 值 | 说明 |
| --- | --- | --- |
| ioctl magic | `0xf5` | 展锐 FM 驱动 |
| FM chip ID | `0x2341` | `openDev` 时用 `GETCHIPID` 校验 |
| 频率范围 | `8750 .. 10800` | 单位 10 kHz（87.5–108.0 MHz） |
| `band` | `1` | US/Europe |
| `space` | `1` | 100 kHz 步进 |
| 设备节点 | `/dev/fm` | `O_RDWR | O_CLOEXEC` |

### 5.2 使用的 ioctl

| ioctl | nr | 用途 |
| --- | --- | --- |
| `FM_IOCTL_POWERUP` | 0 | 上电并调谐到初始频率；驱动同时下发 `fm_board_config.ini` |
| `FM_IOCTL_POWERDOWN` | 1 | 下电 |
| `FM_IOCTL_TUNE` | 2 | 手动调谐 |
| `FM_IOCTL_SEEK` | 3 | 硬件搜台（结构：`err,band,space,hilo,seekdir,seekth,freq`） |
| `FM_IOCTL_MUTE` | 6 | 静音/取消静音 |
| `FM_IOCTL_GETRSSI` | 7 | 读 RSSI |
| `FM_IOCTL_STOP_SCAN` | 9 | 取消正在进行的扫描 |
| `FM_IOCTL_GETCHIPID` | 10 | 读芯片 ID |
| `FM_IOCTL_GETMONOSTERO` | 13 | 读单声道/立体声状态 |
| `FM_IOCTL_GETBLERRATIO` | 17 | 读 BLER |
| `FM_IOCTL_RDS_ONOFF` | 18 | RDS 开关 |
| `FM_IOCTL_RDS_SUPPORT` | 19 | 查询 RDS 支持 |
| `FM_IOCTL_ANA_SWITCH` | 30 | 天线切换 |
| `FM_IOCTL_GETCAPARRAY` | 31 | 读频点能力表（JNI 中暂返回 0） |
| `FM_IOCTL_SETMONOSTERO` | 37 | 设置单声道/立体声（JNI 中未实际调用） |
| `FM_IOCTL_SET_REGION` | 0x48 | 设置区域 |
| `FM_IOCTL_SET_SCAN_STEP` | 0x49 | 设置扫描步进 |

调试工具还用到：`GET_CUR_BLER (0x4C)`、`GET_SNR (0x4D)`、`SET_SEEK_CRITERIA (0x4F)`、`GET_SEEK_CRITERIA (0x51)`。

### 5.3 搜台方向与包含起始频率

- 7552N 上硬件 seek 的 `seekdir` 与常见头文件常量相反，实测（从 9000 出发）：
  - `seekdir=0` → 8900（向下）
  - `seekdir=1` → 9540（向上）
  
  因此代码中定义 `kSeekUp = 1`、`kSeekDown = 0`。
- 硬件 seek 的结果**包含起始频率**。JNI 的 `seek()` 会从当前频率加/减 10（100 kHz）开始，并在频段端点回绕：

  ```cpp
  if (isUp) start = (start >= 10800) ? 8750 : start + 10;
  else      start = (start <= 8750)  ? 10800 : start - 10;
  ```

  实测从 88.9 MHz 向下会回绕并找到 105.2 MHz，从 89.1 MHz 向上能找到 89.3 MHz。

### 5.4 上电、下电与音频 HAL 参数

展锐音频 HAL 通过 `AudioSystem.setParameters()` 的键值串控制 FM 采集通路，JNI 用 JNI 反射调用：

- `powerUp(freq)`：先发 `POWERUP` → `SET_REGION` → `SET_SCAN_STEP` → `MUTE(0)`，然后下发：

  ```
  handleFm=1;fm_record=1;FM_mute=0
  ```

  再返回，随后 FmService 才能打开 `AudioRecord(RADIO_TUNER)`。

- `powerDown(type)`：**先**下发 `FM_mute=1;fm_record=0;handleFm=0`，再发 `FM_IOCTL_POWERDOWN`，**之后**再下发一次 `FM_mute=1;fm_record=0;handleFm=0`，最后下发 `AudioFmPreStop=0` 清除音频焦点丢失时置位的预停止锁存。顺序很重要：下电后才清 HAL 路由会导致采集通路继续循环最后一块 DMA 缓冲（停止残音）。
- `setMute(bool)`：同时发 `FM_IOCTL_MUTE` 和 HAL 参数 `FM_mute=1/0`。

### 5.5 自动搜台（`autoScan`）与关键修复：连续 seek 之间需要等待

`autoScan()` 从 8750 开始循环向上调用 `FM_IOCTL_SEEK`，每次从 `found + 10` 继续，返回结果以 100 kHz 单位（`freq / 10`）的 `short[]` 交给 Java。

**核心问题**：如果两次 `FM_IOCTL_SEEK` 紧接着连续发送，Marlin3 经常直接返回 `0` 或返回顺序错误的频点，扫描很早就中断。最初版本只稳定找到 89.0、95.4，用户手动能收到的 97.5、105.2、106.6 经常漏掉。

修复前后对比（同一地点、同一耳机、`fmtest_autoscan2`，从 87.5 向上硬扫，各跑 4 次）：

| 两次 seek 间隔 | 每次搜到的台数 | 典型结果 |
| --- | --- | --- |
| 0 ms | 0–1 | 经常直接返回 0；仅偶尔扫到 105.2 |
| 200 ms | 0–1 | 与 0 ms 近似 |
| 500 ms | 1–5 | 有一次扫到 5 个台，仍不稳定 |
| 800 ms | 5–6 | 89.0、93.6、95.4、97.4、105.2 等，但偶有杂台 |
| 1000 ms | 6–7 | 97.4 稳定出现，106.6 在 4 次中出现 2 次 |
| 1500 ms | 5–9 | 出现 105.2、105.4、106.6、97.5 附近的 97.4、99.3 等；仍受信号波动影响 |

最终 JNI 在每次找到台之后等待 **1.2 秒**再发下一次 seek，拆成 12 段 100 ms 睡眠，每段检查 `gScanStop`，因此用户按“停止扫描”仍能很快中断；同时：

- `autoScan` 和 `seek` 都严格检查 ioctl 返回值，只有 `rc == 0` 才接受结果；
- 结果等于 0、超出频段、或小于当前起点（向上扫到顶回绕）即结束；
- 最多 220 次循环，相邻重复台去重。

用户实测修复后自动搜台“确实好多了”。

### 5.6 其他 native 方法说明

| 方法 | 状态 |
| --- | --- |
| `openDev/closeDev/powerUp/powerDown/tune/seek/autoScan/stopScan` | 已实现并验证 |
| `setRds/readRds/getPs/getLrText/activeAf/isRdsSupport/readRdsBler` | 按内核 `fm_rds_data` 结构体实现，RDS 显示尚未在强台环境充分验证 |
| `readRssi/stereoMono/setMute/switchAntenna/getHardwareVersion` | 已实现 |
| `setStereoMono` | 存根（直接返回成功，不调用 ABI 不明的 ioctl） |
| `readCapArray` | 返回 0 |
| `emcmd/emsetth` | 存根（空数组 / 返回 true） |
| `setDesenseChannel/setDesenseList` | 存根（返回 false） |

## 6. 搜台灵敏度与 SNR / 阈值排查记录

现象：自动搜台只稳定出 89.0、95.4，而手动能收到 105.2、106.6、97.5。最初的怀疑是“自动搜台的 SNR 阈值太高”。

### 6.1 驱动实际行为

- JNI 中 `fm_seek_parm.seekth=4` 只是旧 ABI 的残留字段；这版驱动 `fm_seek()` 只把频率和方向下发给芯片，**不使用 `seekth` 判断 SNR**。
- 通过 `/dev/fm` 查询 `GET_SEEK_CRITERIA (0x51)` 得到：

  ```
  rssi_th=0  snr_th=0  fo_th=2400  pilot_th=400  noise_th=160
  ```

  即 SNR 阈值本来就已经是 0。
- 驱动每次 `POWERUP` 会重新读取 `/odm/firmware/fm_board_config.ini`，默认值包括：

  ```
  Seek_ch_th = 2400
  Seek_vldch_fo_th1 = 1200
  Seek_vldch_fo_th2 = 1000
  Pdp_th = 400
  Noise_pwr_th* = 250
  ```

### 6.2 `Seek_ch_th` 对比实验

通过 `mount --bind` 临时替换 `/odm/firmware/fm_board_config.ini`，修改 `Seek_ch_th` 后重启 FM power-up（无需重启手机），在**耳机已插好**的情况下每档跑 3 次自动搜台：

| `Seek_ch_th` | 3 次结果（MHz） | 每次台数 |
| --- | --- | --- |
| 600 | 89.0/91.4/95.4；95.4；92.0/95.4 | 3 / 1 / 2 |
| 1200 | 89.0/95.4；95.4；95.4 | 2 / 1 / 1 |
| 2400（默认） | 89.0/95.4；89.0/95.4；95.4 | 2 / 2 / 1 |
| 3600 | 89.0/95.4；89.0/95.4；95.4 | 2 / 2 / 1 |
| 4800 | 89.0/95.4；89.0/95.4；89.0/95.4 | 2 / 2 / 2 |

结论：放宽到 600 偶尔多出 91.4/92.0 等边缘台，但每次不一致，EMI 环境里更多是信号波动；升高阈值反而只有 89.0/95.4 最稳定。**阈值不是主要瓶颈**。测试后配置已恢复默认，模块不覆盖该 ini。

> 注意：第一轮测试时耳机在 16:48 被拔掉，所有档位都只报 104.0 MHz 假台，该轮数据无效；必须确认耳机连接后再测。

### 6.3 SNR / RSSI 逐频点扫描

用 `fmtest_scan2` 在 87.5–108.0 MHz 之间按 100 kHz 逐点 TUNE，读取 RSSI、SNR、BLER：

- 底噪 SNR 大约 10–13；95.4 MHz 的 SNR 可达 17，但 89.0 MHz 的 SNR 只有 5–9，与底噪无法可靠区分。
- RSSI 随频率段整体抬升（95.4 附近约 54，89.0 附近约 68，97.5 附近约 80，105+ 约 87–90），不是绝对信号强度指标。
- 因此软件逐点 TUNE + SNR/RSSI 判据不可靠，硬件 seek + 足够等待时间仍是本机最稳的方案。

### 6.4 最终结论

真正的瓶颈是**连续硬件 seek 的间隔时间**，不是 SNR 阈值。修复后保持默认 `Seek_ch_th=2400`，把等待时间做进 JNI。

## 7. SELinux 覆盖文件与安装期生成

`plat_mac_permissions.xml` 是 ROM 特定文件（包含该 GSI 平台/蓝牙/媒体/NFC 等一堆签名者证书），仓库不能携带它，也不能只放我们自己的 signer（那会让其他平台签名应用失去 seinfo 映射）。

做法：

1. `scripts/build.sh` 从最终签名 keystore 导出证书 DER，转成十六进制（`keytool -exportcert | od -An -tx1 | tr -d ' \n'`）写入 `customize.sh` 的 `@FM_SIGNER_HEX@` 占位符。
2. 模块 zip 安装时 Magisk 执行 `customize.sh`，它读取设备当前的 `/system/etc/selinux/plat_mac_permissions.xml`，先删除已有的同证书条目（避免覆盖安装时重复），再在 `</policy>` 前插入：

   ```xml
   <signer signature="<DER hex>"><seinfo value="platform"/></signer>
   ```

3. 写入 `$MODPATH/system/etc/selinux/plat_mac_permissions.xml`，重启后由 Magisk 挂载到 `/system/etc/selinux/plat_mac_permissions.xml`。

验证：用 `plat_mac_permissions.orig.xml` 生成的输出与当前工作模块里的 XML 逐字节一致（SHA-256 相同）。

## 8. 构建流水线

仓库只包含源码、补丁、存根、模块模板与脚本；不含 APK、so、zip、工具链、后端 jar 或原厂文件。

`scripts/build.sh` 步骤：

1. **签名密钥**：优先 `FM_KEYSTORE_BASE64`（CI secret），其次 `FM_KEYSTORE` 路径；都没有则生成一次性 RSA 密钥。证书通过 `keytool -exportcert | od -An -tx1 | tr -d ' \n'` 得到 hex。
2. **上游源码**：`git fetch` LineageOS FMRadio 固定 commit，应用补丁。
3. **资源**：`aapt2 compile` + `aapt2 link`（minSdk 26 / targetSdk 30 / auto-add-overlay）。
4. **隐藏 API 编译存根**：`stubs/src/` 下 13 个最小 Java 存根源文件（`AudioManager`、`AudioSystem`、`AudioPort*`、`AudioPatch`、`MediaRecorder.AudioSource.RADIO_TUNER`、`SystemProperties`、`DisplayManagerGlobal`、`DisplayInfo`、`com.android.internal.R.dimen.status_bar_height` 等），先用公开 `android.jar` 编译成 `stubs.jar`，再作为 bootclasspath 第一项编译 FMRadio。存根只提供编译期符号与常量，**不进入 DEX**。
   - 用这套存根编出的 `classes.dex` 与之前用设备提取 framework jar 编出的 `classes.dex` 的 SHA-256 完全一致（`BEEDDC00D937787BB2487299F8B3D22A50531E10537ED84DC8FF58FB9DC51FF0`），说明常量与签名精确匹配。
5. **dex**：`d8 --release --lib android.jar --min-api 26`。
6. **打包签名**：`zip` 加入 `classes.dex` → `zipalign -f 4` → `apksigner`（v1+v2）。
7. **JNI**：`cargo build --release --target aarch64-linux-android`（`rust/Cargo.toml`），以 NDK 的 `aarch64-linux-android26-clang` 作链接器，`RUSTFLAGS="-C link-arg=-Wl,-soname,libfmjni.so -C link-arg=-Wl,-z,now"`；产物 `libfmjni.so`（`panic=abort`、`opt-level=z`、LTO、strip）。
8. **模块组装**：复制 APK、so、上游 `privapp_whitelist_com.android.fmradio.xml`、`module.prop`、`service.sh`，渲染 `customize.sh`，打包 zip 到 `dist/` 并生成 `SHA256SUMS`。

GitHub Actions：push/PR 构建并上传 artifact；`v*` tag 发布 Release。

## 9. 安装与验证

```sh
# 模块安装并重启后
adb shell dumpsys package com.android.fmradio | grep -E "User 0|sharedUserId|codePath|versionName"
adb shell ps -A -Z | grep fmradio     # 期望 u:r:system_app:s0 system ... com.android.fmradio
adb shell ls -l /dev/fm               # 期望 crw-rw-rw- ... /dev/fm
adb shell logcat -d -s FMLIB_7552N FMRadio FmService FmNative
```

正常启动时 `FMLIB_7552N` 应打印：

```
Registered 26 native methods
opened /dev/fm (chip 0x2341)
powerUp tuned to ... (10 kHz)
```

测试工具编译（把 `tools/*.c` 编译为 PIE 可执行文件，推送到 `/data/local/tmp` 并以 root 运行；运行前先强制停止 FMRadio，避免两个进程同时占用 `/dev/fm`）：

```sh
CC=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang
$CC -O2 -fPIE -pie -o fmtest tools/fmtest.c
adb push fmtest /data/local/tmp/ && adb shell 'chmod 755 /data/local/tmp/fmtest && su -c /data/local/tmp/fmtest'
```

各工具用途见 `tools/README.md`。

## 10. 已知限制与未验证项

- 频段硬编码 87.5–108.0 MHz、100 kHz 步进（`band=1, space=1`），不支持日本频段或 50 kHz 步进。
- RDS 代码按内核结构体移植，但测试地点没有验证 RDS 文本/AF 显示；`setStereoMono` 等未实现完整。
- 自动搜台每找到一个台等待 1.2 s，整段扫描约 10–15 秒；这是为了稳定性付出的时间。
- 搜台结果受耳机线长度、位置和 EMI 影响大（本次测试地点在写字楼内，邻近山地/增城从化方向，底噪和假台明显）。
- 依赖 CorePatch 及 LSPosed；需要系统 App 签名/共享 UID 绕过与隐藏 API 放行。
- 模块每次构建如果不配置签名 secret 会生成新签名，App 升级时签名会变（CorePatch 可绕过，但最好固定签名 secret）。
- `customize.sh` 从设备当前文件生成覆盖 XML；在已安装旧模块的系统上覆盖安装且换了签名密钥时，旧证书条目可能被保留（无害，但如需彻底清理可卸载旧模块重启后再安装）。

## 11. 给未来定制 ROM 的集成建议

如果把 FMRadio 直接编进 ROM，可以完全去掉 CorePatch、Magisk 和 `plat_mac_permissions.xml` 绕过：

1. **App**：把本仓库的 `patches/0001-FMRadio-gsi-fixes.patch` 应用到 `packages/apps/FMRadio`（lineage-22.2）。若 ROM 已带 AndroidX，可保留 `CardView`；否则也用补丁里的 `FrameLayout` 版本。`Android.bp` 原本就是 `certificate: "platform"`、`privileged: true`、`platform_apis: true`，平台签名后自然以 system_app 运行。
2. **JNI**：使用本仓库 `rust/` 编译出的 `libfmjni.so`（`cargo build --release --target aarch64-linux-android`，链接器指向 NDK clang），作为 prebuilt 放进 FMRadio（`jni_libs: ["libfmjni"]` 保持不变），或直接替换原 `jni/fmr` 默认实现。平台构建下如需源码编译，可由 Soong 调 cargo 生成或直接引用 prebuilt `.so`。
3. **权限白名单**：把上游 `privapp_whitelist_com.android.fmradio.xml` 安装为 `/system/etc/permissions/privapp-permissions-com.android.fmradio.xml`（SDK 35 强制要求）。
4. **/dev/fm 权限**：ROM 的 ueventd/init 规则里把 `/dev/fm` 设为 `0666`，或让 system_app 所属组可读写；stock vendor 的 `/vendor/etc/ueventd.rc` 是 `media:media 0660`，否则 App 打不开节点。
5. **SELinux**：确认 vendor 策略允许 `system_app` 访问 `fm_device`（stock 7552N 已允许）。平台签名后不需要改 `plat_mac_permissions.xml`。
6. **音频 HAL 参数**：JNI 依赖展锐音频 HAL 的 `handleFm`、`fm_record`、`FM_mute`、`AudioFmPreStop` 参数；若换 ROM 的音频 HAL 不同，需要适配 `setAudioParameters()` 的参数串。
7. **天线与 3.5mm 检测**：确保 `ro.vendor.builtin_fm_antenna_support` 不为 `1`（本机无内置天线），FmUtils 会要求插入耳机；同时必须在 ROM 中启用 input switch 耳机检测——在设备/产品 overlay 中设置 `android:bool/config_useDevInputEventForAudioJack=true`（或保留 PHH GSI 的 `devinputjack` overlay 并在首次开机设置 `persist.sys.overlay.devinputjack=true`）。否则即使内核 HDST9620 能检测耳机，`AudioManager.isWiredHeadsetOn()` 仍为 false，FMRadio 无法上电。详见 [JACK-DETECTION.md](JACK-DETECTION.md)。
8. **板级配置**：保留 `/odm/firmware/fm_board_config.ini`；默认 `Seek_ch_th=2400` 即可，无需为搜台数量盲目降低阈值，先确认 `rust/src/lib.rs` 中每次 seek 之间的等待时间（`SCAN_INTER_STATION_MS`）。
9. **RDS / 立体声控制**：如需在 ROM 中补齐 RDS 与立体声控制，可基于 `rust/src/lib.rs` 的 `FmRdsData` 结构继续实现，并用 `tools/` 里的测试程序在真实 RDS 电台环境验证。

## 12. 参考

- LineageOS FMRadio：https://github.com/LineageOS/android_packages_apps_FMRadio （lineage-22.2）
- 展锐 marlin3 FM 驱动（仅用于核对 ABI）：`kernel_modules/kernel5.4/wcn/fm/driver/fm_sdio/`、`fm_rf_marlin3.c`、`fmdrv_main.c`
- 展锐 FM 用户指南中关于 `fm_board_config.ini` 的 ini 参数说明（搜台少/假台涉及 `Seek_ch_th`、`Pdp_th` 等）
- 3.5mm 耳机插孔检测：见 [JACK-DETECTION.md](JACK-DETECTION.md)（HDST9620 input switch + `config_useDevInputEventForAudioJack` + `devinputjack` overlay）
