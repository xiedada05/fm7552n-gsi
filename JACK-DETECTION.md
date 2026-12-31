# 3.5mm 耳机插孔检测修复（附赠模块）

本仓库附带一个独立于 FM 模块的 Magisk 模块 `fm7552n-3.5mm-jack.zip`（id `zte7552n_jack_gsi`），解决 LineageOS GSI 22.2 下 3.5mm 耳机插入后系统检测不到、音频不切换、FMRadio 报 `earphone is not ready` 的问题。

该修复**不修改内核、vendor、FM 模块或 LSPosed**，只通过 `system.prop` 在开机时设置：

```properties
persist.sys.overlay.devinputjack=true
```

## 1. 根因

插拔耳机时：

- 内核/驱动侧正常：`snd_soc_sprd_codec_ump9620.ko` / HDST9620 能检测插拔并上报 `headset_type 1 / headphone plug in`。
- 内核创建了标准输入 switch 设备：

  ```
  /dev/input/event2   name: "sprdphone-sc2730 Headset Jack"
    SW  (0005): SW_HEADPHONE_INSERT*  SW_MICROPHONE_INSERT
  ```

  插入时 `getevent` 能看到 `EV_SW SW_HEADPHONE_INSERT 00000001`，拔出为 `0`。
- 但本机没有 `/sys/class/switch/h2w` 这类传统 switch 节点；Android 15 GSI 的 `config_useDevInputEventForAudioJack` 资源默认是 `false`，因此 `WiredAccessoryManager` 完全不看这个 input switch 设备：

  - `dumpsys audio` 没有 WIRED_HEADSET / WIRED_HEADPHONE 连接事件，活动设备一直是 speaker；
  - `AudioManager.isWiredHeadsetOn()` 恒为 `false`，LineageOS FMRadio 的 `FmUtils` 因而认为没有耳机天线。

这不是耳机硬件或内核检测的问题，而是**框架没有启用基于 input switch 事件的耳机检测**。

## 2. 修复方式

该 GSI 的 `/product/overlay/treble-overlay-devinputjack.apk`（PHH Treble 的 `me.phh.treble.overlay.devinputjack`）已经预置，正好用于把 `config_useDevInputEventForAudioJack` 覆盖为 `true`；只是它没有被启用。

模块只包含：

```
module.prop   id=zte7552n_jack_gsi
system.prop   persist.sys.overlay.devinputjack=true
```

Magisk 在开机时通过 `resetprop` 应用 `system.prop`，PHH GSI 检测到该属性后启用 `me.phh.treble.overlay.devinputjack`，框架改走 input switch 检测耳机。

## 3. 验证结果

修复后（`persist.sys.overlay.devinputjack=true`）：

```sh
adb shell getprop persist.sys.overlay.devinputjack
# true

adb shell cmd overlay list android | grep devinputjack
# [x] me.phh.treble.overlay.devinputjack

adb shell cmd overlay lookup android android:bool/config_useDevInputEventForAudioJack
# true

adb shell dumpsys audio | grep -iE 'h2w|headphone|WIRED'
# Active communication device: type=headphone addr=h2w
# STREAM_MUSIC Devices: headphone
```

- 插拔时 `dumpsys audio` 出现/移除 wired device（`headphone`，地址 `h2w`）
- 状态栏耳机图标、音频路由（媒体/通话）切换正常
- 3 节耳机（无麦）和 4 节带麦耳机均能正确识别
- FMRadio 中 `AudioManager.isWiredHeadsetOn()` 为 `true`，可作为 FM 天线正常搜台
- 不影响 FM 模块、内核或 vendor；两个模块可以独立安装/卸载

## 4. 与 FM 模块的关系

- **独立**：FM 模块 `fm7552n-gsi.zip` 不包含 `system.prop`；耳机模块也不碰 `/dev/fm`、APK 或 JNI。
- **配合**：FM 模块本身要求插耳机（本机无内置 FM 天线）。只装 FM 模块时，如果系统不能识别耳机，FMRadio 会拒绝上电；加上本模块（或 ROM 内置的对应 overlay）后系统能识别耳机，FMRadio 才能正常工作。
- 两个模块都从本仓库源码由流水线构建，仓库内只保留文本源文件。

## 5. 在定制 ROM / 镜像中集成（更推荐）

对未来的定制 ROM，不需要依赖 PHH 的 `persist.sys.overlay.devinputjack` 属性，直接在设备/产品 overlay 中设置框架资源即可：

```xml
<!-- frameworks/base/core/res/res/values/config.xml 或 device overlay -->
<bool name="config_useDevInputEventForAudioJack">true</bool>
```

同时确认：

1. 内核耳机驱动上报 `SW_HEADPHONE_INSERT`（/ `SW_MICROPHONE_INSERT`）的 input 设备 `sprdphone-sc2730 Headset Jack` 对 `system_server`/`InputReader` 可见（本机默认已满足）。
2. 框架侧 `WiredAccessoryManager` / `AudioDeviceBroker` 在 `config_useDevInputEventForAudioJack=true` 时会走 `InputManager` 的 switch 监听路径（监听 `SW_HEADPHONE_INSERT` 等事件）并上报 wired device 状态。
3. 如果 ROM 使用 `system/core` 的 switch class 方式而不是 input 事件方式，也可以在驱动/ueventd 层补 `/sys/class/switch/h2w` 节点；但对 7552N 的 stock 5.4.254 内核，input switch 已经存在，直接开框架配置是最小改动路径。

这样耳机图标、音频路由、FMRadio 天线判断都能在 ROM 内原生工作，不再需要 Magisk 模块或 PHH overlay。

## 6. 回滚

- 在 Magisk 中禁用/卸载 `zte7552n_jack_gsi` 并重启。
- 若 `persist` 属性已持久化为 `true`，可在 PHH Treble Settings 中关闭 “Use alternate way to detect headsets”，或以 root 执行 `setprop persist.sys.overlay.devinputjack false` 后重启。
- 回滚只影响耳机检测 overlay，不影响 FM 模块、内核或 vendor。
