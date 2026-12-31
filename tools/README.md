# Low-level FM test tools

Small C programs that talk directly to `/dev/fm` (ioctl magic `0xf5`) and were
used during bring-up on the ZTE 7552N. They must run as root (or with `/dev/fm`
accessible) and **after** force-stopping FMRadio so only one process owns the
FM device. Plug in a wired headset first — it is the FM antenna.

Build with the NDK (API 26+ static PIE):

```sh
CC=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android26-clang
$CC -O2 -fPIE -pie -o fmtest tools/fmtest.c
adb push fmtest /data/local/tmp/
adb shell 'su -c "am force-stop com.android.fmradio; /data/local/tmp/fmtest"'
```

| Tool | Purpose |
| --- | --- |
| `fmtest.c` | Basic open, chip ID, power-up, tune, mute, RDS toggle |
| `fmtest_seek.c` | Exercise `FM_IOCTL_SEEK` with different start frequencies, directions and `seekth` values |
| `fmtest_scan.c` | Power up and tune a list of frequencies, printing RSSI / SNR |
| `fmtest_scan2.c` | Sweep 87.5–108.0 MHz at 100 kHz, printing RSSI, SNR and BLER per channel (`GET_CUR_BLER 0x4C`, `GET_SNR 0x4D`) |
| `fmtest_updown.c` | Verify seek direction mapping (`seekdir=0` vs `1`) |
| `fmtest_prev.c` | Test next/previous seek with a ±100 kHz start offset |
| `fmtest_probe.c` | Probe where upward hardware seek lands from various start frequencies |
| `fmtest_criteria.c` | Read/write seek criteria (`GET 0x51`, `SET 0x4F`) and print thresholds |
| `fmtest_autoscan.c` | Reproduction of the original auto scan loop: back-to-back seeks with no settle delay |
| `fmtest_autoscan2.c` | Auto scan with a configurable settle delay in ms (`fmtest_autoscan2 1200`); used to find that ~1.2 s between seeks is needed for stable results |

All tools are for debugging only and are not part of the module.

## Observed results on the ZTE 7552N (office building, strong EMI, headset plugged)

- `fmtest_autoscan2` upward scan from 87.5 MHz, 4 runs each:
  - 0 ms / 200 ms: 0–1 stations
  - 500 ms: 1–5 stations
  - 800 ms: 5–6 stations
  - 1000 ms: 6–7 stations (97.4 MHz stable, 106.6 MHz in 2/4 runs)
  - 1500 ms: 5–9 stations (105.2, 106.6, 97.4/99.3 appear, with more false candidates)
- `fmtest_criteria`: `GET` returns `rssi_th=0 snr_th=0 fo_th=2400 pilot_th=400 noise_th=160`.
- Manual stations present in the area: 105.2, 106.6, 97.5 MHz; the default board
  config (`Seek_ch_th=2400`) is fine once the seek settle delay is in place.
