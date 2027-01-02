# ZTE 7552N FMRadio for LineageOS GSI (Android 15)

在 **ZTE 7552N**（P720S20 / changxing60，紫光展锐 UMS9620 / T760）的 **LineageOS GSI 22.2（Android 15）** 上，通过 Magisk 模块 + CorePatch 让 LineageOS `FMRadio` 工作，**不修改内核、vendor、odm、vendor_dlkm，也不构建 ROM**。

- App：LineageOS FMRadio（`lineage-22.2`，固定上游 commit）+ 少量补丁
- 后端：自写 Rust 版 `libfmjni.so`（`rust/`），直接通过 `/dev/fm` ioctl 驱动展锐 Marlin3 FM（chip ID `0x2341`）
- 附赠：独立 3.5mm 耳机插孔检测修复模块 `fm7552n-3.5mm-jack.zip`，启用 GSI 的 `devinputjack` overlay，让系统识别 `sprdphone-sc2730 Headset Jack` 的 input switch 事件（详见 **[JACK-DETECTION.md](JACK-DETECTION.md)**）
- 二进制与上游源码**不放进仓库**：APK、JNI、两个模块 zip 全部由 GitHub Actions 流水线从本仓库源码和固定上游 commit 构建；`plat_mac_permissions.xml` 覆盖文件在模块安装时由手机自身的文件生成

完整的技术细节、踩坑记录、测试数据及“未来定制 ROM 如何集成”见 **[PORTING.md](PORTING.md)**。

## 功能状态

已验证：

- 打开/调台/上下搜台/自动搜台
- 音频播放；停止后无残留循环音
- 插有线耳机时 3.5mm 耳机作为 FM 天线（依赖本仓库附赠的 `fm7552n-3.5mm-jack.zip` 修复 GSI 耳机检测；3 节/4 节耳机均验证）

代码已实现但未充分验证：

- RDS（PS / RadioText / AF）：JNI 侧 `fm_rds_data` 结构体已按 `fm_sipc2/fmdrv.h` 修正为 688 字节（编译期断言；旧 C++ 实现把 `rds_group_cnt` 写成 `unsigned long`，导致 `readRds()` 恒返回 0），仍需在真实 RDS 电台环境复测

暂为存根或未实现：

- `setStereoMono`（驱动中 0/1/2 取值编码未确认）、`readCapArray`、`emsetth`、desense、工程模式命令

## 仓库结构

```
rust/                   自定义 Marlin3 JNI 实现（Rust crate，产出 libfmjni.so）
src/jni/libfmjni.cpp    早期 C++ 实现（保留作参考，scripts/build.sh 不再编译）
patches/                对 LineageOS FMRadio 的补丁（构图/停止残留音修复）
stubs/                  仅编译期使用的隐藏 API 源码存根（不打包进 APK）
module/                 FM Magisk 模块模板：module.prop、service.sh、customize.sh.in
jack-module/            3.5mm 耳机检测 Magisk 模块：module.prop、system.prop
JACK-DETECTION.md       3.5mm 耳机检测根因、验证与定制 ROM 集成方法
tools/                  直接操作 /dev/fm 的 C 测试工具
scripts/build.sh        完整构建脚本（APK + libfmjni.so + 两个模块 zip）
.github/workflows/      GitHub Actions 流水线
```

## 安装

1. 从 Releases（或 Actions 的 `fm7552n-gsi` artifact）下载 `fm7552n-gsi.zip` 和 `fm7552n-3.5mm-jack.zip`
2. 在 Magisk 中安装 **两个**模块并重启
   - `fm7552n-3.5mm-jack.zip` 与 FM 模块互相独立：前者让 GSI 通过 input switch 识别耳机（否则 `isWiredHeadsetOn()` 恒为 false，FMRadio 会报 `earphone is not ready`），后者提供 FMRadio App 与 FM 驱动后端
3. 安装并启用 LSPosed + CorePatch，开启以下四项后强制停止并重新打开 FMRadio：
   - `bypass_verification`（跳过签名校验）
   - `bypass_digest`（跳过 digest 校验）
   - `bypass_shared_user`（跳过 shared user 校验）
   - `allow_hidden_apis_for_system_apps`
4. **插上有线耳机**（耳机线作为 FM 天线；本机没有内置 FM 天线）

FM 模块内容：

- `/system/priv-app/FMRadio/FMRadio.apk` + `lib/arm64/libfmjni.so`
- `/system/etc/permissions/privapp-permissions-com.android.fmradio.xml`
- `/system/etc/selinux/plat_mac_permissions.xml`：**安装时**由 `customize.sh` 读取手机原有文件，并追加当前 APK 签名证书的 `<signer ...><seinfo value="platform"/></signer>` 映射，因此仓库里不保存任何 ROM 文件
- `service.sh`：把 `/dev/fm` 权限从 `media:media 0660` 改为 `0666`（App 运行在 UID 1000）

耳机检测模块内容（`zte7552n_jack_gsi`）：

- `system.prop`：`persist.sys.overlay.devinputjack=true`，使 GSI 预置的 `me.phh.treble.overlay.devinputjack` 生效
- 不修改内核、vendor、FM 模块或 LSPosed；回滚与验证命令见 [JACK-DETECTION.md](JACK-DETECTION.md)

## 构建

### GitHub Actions

- push / PR 自动构建并上传 artifact
- 推送 `v*` tag 时创建 GitHub Release 并附带 `fm7552n-gsi.zip`、`fm7552n-3.5mm-jack.zip`、`FMRadio.apk`、`libfmjni.so`、`SHA256SUMS`
- 未配置签名 secret 时，每次构建会生成一次性签名密钥；模块内的 `customize.sh` 会同步更新证书映射，因此产物仍可直接使用，只是不同次构建签名不同
- 想固定签名，在仓库 Secrets 中设置：
  - `FM_KEYSTORE_BASE64`：keystore 文件的 base64（`base64 -w0 fm.keystore`）
  - `FM_KEYSTORE_PASSWORD`：keystore 密码
  - `FM_KEY_ALIAS`（可选，默认 `fm`）
  - `FM_KEY_PASSWORD`（可选，默认同 keystore 密码）

### 本地构建（Linux）

需要 JDK 17、Android SDK（platform `android-35`、build-tools `35.0.0`、NDK `26.1.10909125`）、Rust 工具链（`rustup target add aarch64-linux-android`）以及 `git zip base64 od openssl`：

```sh
export ANDROID_SDK_ROOT=/path/to/android-sdk
bash scripts/build.sh
```

输出在 `dist/`。可选环境变量见 `scripts/build.sh` 顶部（`FM_KEYSTORE`、`FM_KEYSTORE_PASSWORD`、`FM_KEY_ALIAS`、`FM_KEY_PASSWORD` 等）。

构建脚本做的事：

1. 从 `LineageOS/android_packages_apps_FMRadio` 拉取固定 commit `2aff74f96daa9461281534329d75234ba2418a69`，应用 `patches/`
2. 用 `aapt2` 编译资源，用本仓库 `stubs/` + 公开 `android.jar` 编译 Java 源码，`d8` 生成 dex，`zipalign` + `apksigner` 签名
3. 用 Rust 交叉编译 `rust/`（`cargo build --release --target aarch64-linux-android`，NDK clang 作为链接器）生成 `libfmjni.so`
4. 将 APK、JNI、权限白名单、模块脚本组装成 FM 模块 zip，并把签名证书写入 `customize.sh`
5. 将 `jack-module/` 的 `module.prop` + `system.prop` 打包为 3.5mm 耳机检测模块 zip

## 许可

[Apache License 2.0](LICENSE)，见 [NOTICE](NOTICE)。
