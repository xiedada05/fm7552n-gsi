# Compile-time framework stubs

`src/` contains the minimal Java stub sources needed to compile LineageOS
FMRadio against the public `android.jar` (API 35) with a plain `javac` + `d8`
pipeline. FMRadio uses hidden framework APIs/classes that are not present in
the public SDK stub jar:

- `android.media.AudioManager` (hidden audio patch / port listener APIs + constants)
- `android.media.AudioSystem`
- `android.media.AudioPort`, `AudioDevicePort`, `AudioMixPort`, `AudioPortConfig`,
  `AudioDevicePortConfig`, `AudioPatch`
- `android.media.MediaRecorder.AudioSource.RADIO_TUNER`
- `android.os.SystemProperties`
- `android.hardware.display.DisplayManagerGlobal`, `android.view.DisplayInfo`
- `com.android.internal.R.dimen.status_bar_height`

These files are **only** placed on `javac`'s bootclasspath. They are never
packaged into the APK and are not compiled into `classes.dex`. Constant values
and method descriptors match the Android 15 framework; with them, the APK's
`classes.dex` is byte-identical to a build made against the device framework.

Each stub carries `SPDX-License-Identifier: Apache-2.0`.
