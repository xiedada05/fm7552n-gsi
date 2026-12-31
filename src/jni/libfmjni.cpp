/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "FMLIB_7552N"

#include <errno.h>
#include <fcntl.h>
#include <jni.h>
#include <android/log.h>
#include <sys/ioctl.h>

#ifndef ALOGE
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGD(...) __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG, __VA_ARGS__)
#endif
#include <unistd.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

namespace {

constexpr const char* kFmDevice = "/dev/fm";
constexpr uint32_t kSprdFmChipId = 0x2341;
constexpr uint16_t kMinFreq10kHz = 8750;
constexpr uint16_t kMaxFreq10kHz = 10800;
constexpr uint8_t kBandUsEurope = 1;
constexpr uint8_t kStep100kHz = 1;
// On the ZTE 7552N / Marlin3 5.4 driver the hardware seek direction is
// inverted relative to the header's FM_SEEK_UP/FM_SEEK_DOWN constants:
//   1 = search upwards, 0 = search downwards.
// Verified on device with FM_IOCTL_SEEK from 9000: dir=0 -> 8900, dir=1 -> 9540.
constexpr uint8_t kSeekUp = 1;
constexpr uint8_t kSeekDown = 0;
constexpr uint8_t kDefaultSeekThreshold = 4;

// Kernel ABI from kernel5.15/wcn/fm/driver/fm_515/fmdrv.h
constexpr uint8_t kFmIocMagic = 0xf5;

struct fm_tune_parm {
    uint8_t err;
    uint8_t band;
    uint8_t space;
    uint8_t hilo;
    uint16_t freq;
};

struct fm_seek_parm {
    uint8_t err;
    uint8_t band;
    uint8_t space;
    uint8_t hilo;
    uint8_t seekdir;
    uint8_t seekth;
    uint16_t freq;
};

struct ct_info {
    uint16_t month;
    uint16_t day;
    uint16_t year;
    uint16_t hour;
    uint16_t minute;
    uint8_t local_time_offset_signbit;
    uint8_t local_time_offset_half_hour;
};

struct rdslag {
    uint8_t TP;
    uint8_t TA;
    uint8_t music;
    uint8_t stereo;
    uint8_t artificial_head;
    uint8_t compressed;
    uint8_t dynamic_pty;
    uint8_t text_ab;
    uint32_t flag_status;
};

struct af_info {
    int16_t AF_NUM;
    int16_t AF[2][25];
    uint8_t addr_cnt;
    uint8_t ismethod_a;
    uint8_t isafnum_get;
};

struct ps_info {
    uint8_t PS[4][8];
    uint8_t addr_cnt;
};

struct rt_info {
    uint8_t textdata[4][64];
    uint8_t getlength;
    uint8_t isrtdisplay;
    uint8_t textlength;
    uint8_t istypea;
    uint8_t bufcnt;
    uint16_t addr_cnt;
};

struct rds_group_cnt {
    unsigned long total;
    unsigned long groupA[16];
    unsigned long groupB[16];
};

struct fm_rds_data {
    struct ct_info CT;
    struct rdslag RDSFLAG;
    uint16_t PI;
    uint8_t switch_tp;
    uint8_t PTY;
    struct af_info af_data;
    struct af_info afon_data;
    uint8_t radio_page_code;
    uint16_t program_item_number_code;
    uint8_t extend_country_code;
    uint16_t language_code;
    struct ps_info ps_data;
    uint8_t ps_on[8];
    struct rt_info rt_data;
    uint16_t event_status;
    struct rds_group_cnt gc;
};

#define FM_IOCTL_POWERUP _IOWR(kFmIocMagic, 0, struct fm_tune_parm*)
#define FM_IOCTL_POWERDOWN _IOWR(kFmIocMagic, 1, int32_t*)
#define FM_IOCTL_TUNE _IOWR(kFmIocMagic, 2, struct fm_tune_parm*)
#define FM_IOCTL_SEEK _IOWR(kFmIocMagic, 3, struct fm_seek_parm*)
#define FM_IOCTL_MUTE _IOWR(kFmIocMagic, 6, uint32_t*)
#define FM_IOCTL_GETRSSI _IOWR(kFmIocMagic, 7, int32_t*)
#define FM_IOCTL_STOP_SCAN _IO(kFmIocMagic, 9)
#define FM_IOCTL_GETCHIPID _IOWR(kFmIocMagic, 10, uint16_t*)
#define FM_IOCTL_GETMONOSTERO _IOWR(kFmIocMagic, 13, uint16_t*)
#define FM_IOCTL_GETBLERRATIO _IOWR(kFmIocMagic, 17, uint16_t*)
#define FM_IOCTL_RDS_ONOFF _IOWR(kFmIocMagic, 18, uint16_t*)
#define FM_IOCTL_RDS_SUPPORT _IOWR(kFmIocMagic, 19, int32_t*)
#define FM_IOCTL_ANA_SWITCH _IOWR(kFmIocMagic, 30, int32_t*)
#define FM_IOCTL_GETCAPARRAY _IOWR(kFmIocMagic, 31, int32_t*)
#define FM_IOCTL_SETMONOSTERO _IOWR(kFmIocMagic, 37, int32_t)
#define FM_IOCTL_SET_REGION _IOWR(kFmIocMagic, 0x48, int32_t*)
#define FM_IOCTL_SET_SCAN_STEP _IOWR(kFmIocMagic, 0x49, int32_t*)

constexpr uint16_t RDS_EVENT_PROGRAMNAME = 0x0008;
constexpr uint16_t RDS_EVENT_LAST_RADIOTEXT = 0x0040;
constexpr uint16_t RDS_EVENT_AF = 0x0080;

std::mutex gLock;
int gFd = -1;
std::atomic<bool> gScanStop{false};
fm_rds_data gRdsData{};

uint16_t mhzTo10kHz(jfloat freqMhz) {
    long val = std::lroundf(freqMhz * 100.0f);
    if (val < kMinFreq10kHz) return kMinFreq10kHz;
    if (val > kMaxFreq10kHz) return kMaxFreq10kHz;
    return static_cast<uint16_t>(val);
}

void sanitizeAscii(uint8_t* buf, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] < 0x20 || buf[i] > 0x7e) {
            buf[i] = 0x20;
        }
    }
}

void setAudioParameters(JNIEnv* env, const char* keyValue) {
    if (env == nullptr || keyValue == nullptr) {
        return;
    }
    jclass cls = env->FindClass("android/media/AudioSystem");
    if (cls == nullptr) {
        env->ExceptionClear();
        ALOGW("AudioSystem class not found");
        return;
    }
    jmethodID mid = env->GetStaticMethodID(cls, "setParameters", "(Ljava/lang/String;)I");
    if (mid == nullptr) {
        env->ExceptionClear();
        env->DeleteLocalRef(cls);
        ALOGW("AudioSystem.setParameters method not found");
        return;
    }
    jstring param = env->NewStringUTF(keyValue);
    if (param != nullptr) {
        jint rc = env->CallStaticIntMethod(cls, mid, param);
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
            ALOGW("AudioSystem.setParameters(%s) threw", keyValue);
        } else if (rc != 0) {
            ALOGW("AudioSystem.setParameters(%s) -> %d", keyValue, rc);
        }
        env->DeleteLocalRef(param);
    } else {
        env->ExceptionClear();
    }
    env->DeleteLocalRef(cls);
}

jboolean openDev(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd >= 0) {
        return JNI_TRUE;
    }

    int fd = TEMP_FAILURE_RETRY(open(kFmDevice, O_RDWR | O_CLOEXEC));
    if (fd < 0) {
        ALOGE("open(%s) failed: %s", kFmDevice, strerror(errno));
        return JNI_FALSE;
    }

    // fmdrv_ops.c copies 4 bytes (u32) on FM_IOCTL_GETCHIPID despite the uint16_t* macro type.
    uint32_t chipId = 0;
    if (ioctl(fd, FM_IOCTL_GETCHIPID, &chipId) < 0) {
        ALOGE("FM_IOCTL_GETCHIPID failed: %s", strerror(errno));
        close(fd);
        return JNI_FALSE;
    }

    if ((chipId & 0xffff) != kSprdFmChipId) {
        ALOGE("unexpected FM chip id: 0x%x", chipId);
        close(fd);
        return JNI_FALSE;
    }

    gFd = fd;
    std::memset(&gRdsData, 0, sizeof(gRdsData));
    ALOGI("opened %s (chip 0x%x)", kFmDevice, chipId);
    return JNI_TRUE;
}

jboolean closeDev(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd >= 0) {
        close(gFd);
        gFd = -1;
    }
    return JNI_TRUE;
}

jboolean powerUp(JNIEnv* env, jclass, jfloat frequency) {
    uint16_t tunedFreq = 0;
    {
        std::lock_guard<std::mutex> lock(gLock);
        if (gFd < 0) {
            ALOGE("powerUp called while device closed");
            return JNI_FALSE;
        }

        fm_tune_parm parm{};
        parm.band = kBandUsEurope;
        parm.space = kStep100kHz;
        parm.freq = mhzTo10kHz(frequency);

        if (ioctl(gFd, FM_IOCTL_POWERUP, &parm) < 0) {
            ALOGE("FM_IOCTL_POWERUP(%u) failed: %s", parm.freq, strerror(errno));
            return JNI_FALSE;
        }

        uint32_t region = kBandUsEurope;
        if (ioctl(gFd, FM_IOCTL_SET_REGION, &region) < 0) {
            ALOGW("FM_IOCTL_SET_REGION failed: %s", strerror(errno));
        }

        uint32_t step = kStep100kHz;
        if (ioctl(gFd, FM_IOCTL_SET_SCAN_STEP, &step) < 0) {
            ALOGW("FM_IOCTL_SET_SCAN_STEP failed: %s", strerror(errno));
        }

        uint32_t mute = 0;
        if (ioctl(gFd, FM_IOCTL_MUTE, &mute) < 0) {
            ALOGW("FM_IOCTL_MUTE(0) failed: %s", strerror(errno));
        }

        tunedFreq = parm.freq;
    }

    // Activate Unisoc audio HAL FM capture path before FMRadio opens AudioRecord(RADIO_TUNER).
    setAudioParameters(env, "handleFm=1;fm_record=1;FM_mute=0");

    ALOGI("powerUp tuned to %u (10 kHz)", tunedFreq);
    return JNI_TRUE;
}

jboolean powerDown(JNIEnv* env, jclass, jint type) {
    // Tear down the HAL FM audio route while the chip is still powered.
    // Sending handleFm=0 only after FM_IOCTL_POWERDOWN leaves the capture
    // path holding/looping its last DMA buffer on the 7552N audio HAL.
    setAudioParameters(env, "FM_mute=1;fm_record=0;handleFm=0");

    jboolean ok = JNI_TRUE;
    {
        std::lock_guard<std::mutex> lock(gLock);
        if (gFd >= 0) {
            int32_t mode = type;
            if (ioctl(gFd, FM_IOCTL_POWERDOWN, &mode) < 0) {
                ALOGE("FM_IOCTL_POWERDOWN failed: %s", strerror(errno));
                ok = JNI_FALSE;
            }
        }
    }

    // Make sure the route stays off and clear the pre-stop latch that
    // FmService sets on audio-focus loss.
    setAudioParameters(env, "FM_mute=1;fm_record=0;handleFm=0");
    setAudioParameters(env, "AudioFmPreStop=0");
    return ok;
}

jboolean tune(JNIEnv*, jclass, jfloat frequency) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return JNI_FALSE;
    }

    fm_tune_parm parm{};
    parm.band = kBandUsEurope;
    parm.space = kStep100kHz;
    parm.freq = mhzTo10kHz(frequency);

    if (ioctl(gFd, FM_IOCTL_TUNE, &parm) < 0) {
        ALOGE("FM_IOCTL_TUNE(%u) failed: %s", parm.freq, strerror(errno));
        return JNI_FALSE;
    }
    return JNI_TRUE;
}

jfloat seek(JNIEnv*, jclass, jfloat frequency, jboolean isUp) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return 0.0f;
    }

    fm_seek_parm parm{};
    parm.band = kBandUsEurope;
    parm.space = kStep100kHz;
    parm.seekdir = isUp ? kSeekUp : kSeekDown;
    parm.seekth = kDefaultSeekThreshold;

    // The Marlin3 seek result is inclusive of the start frequency: seeking
    // up from 8900 returns 8900 again. Skip the current channel (one 100 kHz
    // step) so next/previous station actually moves; wrap at band edges.
    uint16_t start = mhzTo10kHz(frequency);
    if (isUp) {
        start = (start >= kMaxFreq10kHz) ? kMinFreq10kHz
                                         : static_cast<uint16_t>(start + 10);
    } else {
        start = (start <= kMinFreq10kHz) ? kMaxFreq10kHz
                                         : static_cast<uint16_t>(start - 10);
    }
    parm.freq = start;

    int rc = ioctl(gFd, FM_IOCTL_SEEK, &parm);
    if (rc != 0) {
        ALOGE("FM_IOCTL_SEEK(%u, up=%d) failed: rc=%d errno=%d", parm.freq, isUp ? 1 : 0, rc, errno);
        return 0.0f;
    }

    if (parm.freq < kMinFreq10kHz || parm.freq > kMaxFreq10kHz) {
        return 0.0f;
    }
    return static_cast<jfloat>(parm.freq) / 100.0f;
}

jshortArray autoScan(JNIEnv* env, jclass) {
    gScanStop.store(false);
    std::vector<jshort> stations;
    uint16_t start = kMinFreq10kHz;
    uint16_t firstFound = 0;
    uint16_t lastFound = 0;

    {
        std::lock_guard<std::mutex> lock(gLock);
        if (gFd < 0) {
            return nullptr;
        }

        // Hardware seek returns a station at or after the start frequency
        // (inclusive). Continue from found+10 kHz (one 100 kHz channel) so the
        // same station is not returned forever. Upward seek wraps around at
        // the top of the band and returns a lower frequency; treat any
        // frequency below the current start as end-of-band.
        uint16_t cur = start;
        for (int i = 0; i < 220 && cur <= kMaxFreq10kHz; ++i) {
            if (gScanStop.load()) {
                return nullptr;
            }

            fm_seek_parm parm{};
            parm.band = kBandUsEurope;
            parm.space = kStep100kHz;
            parm.seekdir = kSeekUp;
            parm.seekth = kDefaultSeekThreshold;
            parm.freq = cur;

            int rc = ioctl(gFd, FM_IOCTL_SEEK, &parm);
            if (rc != 0) {
                ALOGW("autoScan seek at %u failed: rc=%d errno=%d", cur, rc, errno);
                break;
            }

            if (parm.freq == 0 || parm.freq < cur || parm.freq > kMaxFreq10kHz) {
                break;
            }

            jshort station100kHz = static_cast<jshort>(parm.freq / 10);
            if (stations.empty() || stations.back() != station100kHz) {
                stations.push_back(station100kHz);
                if (firstFound == 0) {
                    firstFound = parm.freq;
                }
                lastFound = parm.freq;
            }

            if (parm.freq >= kMaxFreq10kHz) {
                break;
            }
            cur = static_cast<uint16_t>(parm.freq + 10);

            // The Marlin3 seek command needs settling time between searches.
            // Issuing the next seek immediately often returns 0 or an
            // out-of-order frequency, which cut the scan short (missing
            // weaker stations such as 105.2/106.6). Sleep in 100 ms chunks so
            // stopScan() can still cancel promptly.
            for (int wait = 0; wait < 12 && !gScanStop.load(); ++wait) {
                usleep(100000);
            }
            if (gScanStop.load()) {
                return nullptr;
            }
        }
    }

    if (gScanStop.load()) {
        return nullptr;
    }

    jshortArray result = env->NewShortArray(static_cast<jsize>(stations.size()));
    if (result != nullptr && !stations.empty()) {
        env->SetShortArrayRegion(result, 0, static_cast<jsize>(stations.size()), stations.data());
    }
    if (!stations.empty()) {
        ALOGI("autoScan found %zu stations (%u..%u, last %u)", stations.size(),
              firstFound, lastFound, static_cast<unsigned>(stations.back()) * 10);
    } else {
        ALOGI("autoScan found no stations");
    }
    return result;
}

jboolean stopScan(JNIEnv*, jclass) {
    gScanStop.store(true);
    int fd = gFd;
    if (fd >= 0) {
        ioctl(fd, FM_IOCTL_STOP_SCAN);
    }
    return JNI_TRUE;
}

jint setRds(JNIEnv*, jclass, jboolean rdson) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return -1;
    }

    uint32_t on = rdson ? 1 : 0;
    if (ioctl(gFd, FM_IOCTL_RDS_ONOFF, &on) < 0) {
        ALOGW("FM_IOCTL_RDS_ONOFF(%u) failed: %s", on, strerror(errno));
        return -1;
    }
    if (!rdson) {
        std::memset(&gRdsData, 0, sizeof(gRdsData));
    }
    return 0;
}

jshort readRds(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return 0;
    }

    fm_rds_data data{};
    ssize_t n = TEMP_FAILURE_RETRY(read(gFd, &data, sizeof(data)));
    if (n != static_cast<ssize_t>(sizeof(data))) {
        return 0;
    }
    gRdsData = data;
    return static_cast<jshort>(gRdsData.event_status);
}

jbyteArray getPs(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if ((gRdsData.event_status & RDS_EVENT_PROGRAMNAME) == 0) {
        return nullptr;
    }

    uint8_t ps[8];
    std::memcpy(ps, gRdsData.ps_data.PS[3], sizeof(ps));
    sanitizeAscii(ps, sizeof(ps));

    jbyteArray arr = env->NewByteArray(sizeof(ps));
    if (arr != nullptr) {
        env->SetByteArrayRegion(arr, 0, sizeof(ps), reinterpret_cast<const jbyte*>(ps));
    }
    return arr;
}

jbyteArray getLrText(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if ((gRdsData.event_status & RDS_EVENT_LAST_RADIOTEXT) == 0) {
        return nullptr;
    }

    size_t len = gRdsData.rt_data.textlength;
    if (len == 0 || len > sizeof(gRdsData.rt_data.textdata[3])) {
        return nullptr;
    }

    uint8_t rt[64];
    std::memcpy(rt, gRdsData.rt_data.textdata[3], len);
    sanitizeAscii(rt, len);

    jbyteArray arr = env->NewByteArray(static_cast<jsize>(len));
    if (arr != nullptr) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(len), reinterpret_cast<const jbyte*>(rt));
    }
    return arr;
}

jshort activeAf(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if ((gRdsData.event_status & RDS_EVENT_AF) == 0 || gRdsData.af_data.AF_NUM <= 0) {
        return 0;
    }

    int16_t freq = gRdsData.af_data.AF[1][0];
    if (freq >= kMinFreq10kHz && freq <= kMaxFreq10kHz) {
        return static_cast<jshort>(freq / 10);
    }
    if (freq >= 875 && freq <= 1080) {
        return freq;
    }
    return 0;
}

jint setMute(JNIEnv* env, jclass, jboolean mute) {
    {
        std::lock_guard<std::mutex> lock(gLock);
        if (gFd < 0) {
            return -1;
        }

        uint32_t val = mute ? 1 : 0;
        if (ioctl(gFd, FM_IOCTL_MUTE, &val) < 0) {
            ALOGE("FM_IOCTL_MUTE(%u) failed: %s", val, strerror(errno));
            return -1;
        }
    }

    setAudioParameters(env, mute ? "FM_mute=1" : "FM_mute=0");
    return 0;
}

jint isRdsSupport(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return 0;
    }

    int32_t support = 0;
    if (ioctl(gFd, FM_IOCTL_RDS_SUPPORT, &support) < 0) {
        return 0;
    }
    return support == 1 ? 1 : 0;
}

jint switchAntenna(JNIEnv*, jclass, jint antenna) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return 1;
    }

    int32_t ana = antenna;
    if (ioctl(gFd, FM_IOCTL_ANA_SWITCH, &ana) < 0) {
        ALOGW("FM_IOCTL_ANA_SWITCH(%d) failed: %s", ana, strerror(errno));
        return 1;
    }
    return 0;
}

jint readRssi(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return -1;
    }
    int32_t rssi = -1;
    if (ioctl(gFd, FM_IOCTL_GETRSSI, &rssi) < 0) {
        ALOGW("FM_IOCTL_GETRSSI failed: %s", strerror(errno));
        return -1;
    }
    return rssi;
}

jboolean stereoMono(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return JNI_FALSE;
    }
    uint16_t mono = 0;
    if (ioctl(gFd, FM_IOCTL_GETMONOSTERO, &mono) < 0) {
        ALOGW("FM_IOCTL_GETMONOSTERO failed: %s", strerror(errno));
        return JNI_FALSE;
    }
    return mono != 0 ? JNI_TRUE : JNI_FALSE;
}

jboolean setStereoMono(JNIEnv*, jclass, jboolean mono) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return JNI_FALSE;
    }
    // Unused by current FMRadio UI; report success without a risky ABI call.
    ALOGI("setStereoMono(%d) stubbed", mono ? 1 : 0);
    return JNI_TRUE;
}

jshort readCapArray(JNIEnv*, jclass) {
    return 0;
}

jshort readRdsBler(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gLock);
    if (gFd < 0) {
        return -1;
    }
    uint16_t bler = 0;
    if (ioctl(gFd, FM_IOCTL_GETBLERRATIO, &bler) < 0) {
        return -1;
    }
    return static_cast<jshort>(bler);
}

jshortArray emcmd(JNIEnv* env, jclass, jshortArray) {
    return env->NewShortArray(0);
}

jboolean emsetth(JNIEnv*, jclass, jint, jint) {
    return JNI_TRUE;
}

jintArray getHardwareVersion(JNIEnv* env, jclass) {
    jint values[4] = {static_cast<jint>(kSprdFmChipId), 0, 0, 0};
    jintArray arr = env->NewIntArray(4);
    if (arr != nullptr) {
        env->SetIntArrayRegion(arr, 0, 4, values);
    }
    return arr;
}

jboolean setDesenseChannel(JNIEnv*, jclass, jfloat, jint) {
    return JNI_FALSE;
}

jboolean setDesenseList(JNIEnv*, jclass, jint, jfloat) {
    return JNI_FALSE;
}

const JNINativeMethod gMethods[] = {
    {"openDev", "()Z", reinterpret_cast<void*>(openDev)},
    {"closeDev", "()Z", reinterpret_cast<void*>(closeDev)},
    {"powerUp", "(F)Z", reinterpret_cast<void*>(powerUp)},
    {"powerDown", "(I)Z", reinterpret_cast<void*>(powerDown)},
    {"tune", "(F)Z", reinterpret_cast<void*>(tune)},
    {"seek", "(FZ)F", reinterpret_cast<void*>(seek)},
    {"autoScan", "()[S", reinterpret_cast<void*>(autoScan)},
    {"stopScan", "()Z", reinterpret_cast<void*>(stopScan)},
    {"setRds", "(Z)I", reinterpret_cast<void*>(setRds)},
    {"readRds", "()S", reinterpret_cast<void*>(readRds)},
    {"getPs", "()[B", reinterpret_cast<void*>(getPs)},
    {"getLrText", "()[B", reinterpret_cast<void*>(getLrText)},
    {"activeAf", "()S", reinterpret_cast<void*>(activeAf)},
    {"setMute", "(Z)I", reinterpret_cast<void*>(setMute)},
    {"isRdsSupport", "()I", reinterpret_cast<void*>(isRdsSupport)},
    {"switchAntenna", "(I)I", reinterpret_cast<void*>(switchAntenna)},
    {"readRssi", "()I", reinterpret_cast<void*>(readRssi)},
    {"stereoMono", "()Z", reinterpret_cast<void*>(stereoMono)},
    {"setStereoMono", "(Z)Z", reinterpret_cast<void*>(setStereoMono)},
    {"readCapArray", "()S", reinterpret_cast<void*>(readCapArray)},
    {"readRdsBler", "()S", reinterpret_cast<void*>(readRdsBler)},
    {"emcmd", "([S)[S", reinterpret_cast<void*>(emcmd)},
    {"emsetth", "(II)Z", reinterpret_cast<void*>(emsetth)},
    {"getHardwareVersion", "()[I", reinterpret_cast<void*>(getHardwareVersion)},
    {"setDesenseChannel", "(FI)Z", reinterpret_cast<void*>(setDesenseChannel)},
    {"setDesenseList", "(IF)Z", reinterpret_cast<void*>(setDesenseList)},
};

}  // namespace

jint JNI_OnLoad(JavaVM* vm, void*) {
    JNIEnv* env = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
        return JNI_ERR;
    }

    jclass clazz = env->FindClass("com/android/fmradio/FmNative");
    if (clazz == nullptr) {
        ALOGE("FindClass com/android/fmradio/FmNative failed");
        return JNI_ERR;
    }

    // Register method by method so both old (16 native methods) and new
    // (26 native methods) FMRadio builds can load the same library.
    int registered = 0;
    for (const auto& method : gMethods) {
        if (env->RegisterNatives(clazz, &method, 1) == 0) {
            registered++;
        } else {
            env->ExceptionClear();
            ALOGW("Skipping missing native method %s", method.name);
        }
    }
    ALOGI("Registered %d native methods", registered);
    if (registered == 0) {
        return JNI_ERR;
    }

    return JNI_VERSION_1_6;
}
