// SPDX-License-Identifier: Apache-2.0
//
// Marlin3 FM JNI backend for LineageOS FMRadio (com.android.fmradio.FmNative).
//
// Talks to the stock Unisoc `sprd_fm` driver through /dev/fm ioctl()s. The
// ABI below mirrors kernel_modules/kernel5.4/wcn/fm/driver/fm_sipc2/fmdrv.h
// (the variant used by UMS9230/WCN boards with "sprd,wcn_fm_internal_chip");
// ioctl numbers are the asm-generic _IOC encoding the kernel uses in
// fm_ioctl(). Keep the struct layouts in sync with the driver: the compile
// time asserts at the bottom of the ABI block guard the RDS copy size.

use std::ffi::{c_char, c_int, c_uint, c_void, CStr, CString};
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::sync::{Mutex, MutexGuard, OnceLock};
use std::time::Duration;

use jni::objects::{JClass, JObject, JShortArray, JValue};
use jni::sys::{jboolean, jbyte, jfloat, jint, jshort, jshortArray, JNI_FALSE, JNI_TRUE};
use jni::{JNIEnv, JavaVM};

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

const LOG_TAG: &CStr = c"FMLIB_7552N";
const LOG_DEBUG: c_int = 3;
const LOG_INFO: c_int = 4;
const LOG_WARN: c_int = 5;
const LOG_ERROR: c_int = 6;

#[link(name = "log")]
extern "C" {
    fn __android_log_print(prio: c_int, tag: *const c_char, fmt: *const c_char, ...) -> c_int;
}

fn log(prio: c_int, msg: &str) {
    if let Ok(cmsg) = CString::new(msg) {
        // SAFETY: LOG_TAG and the format/argument pointers are valid C strings.
        unsafe {
            __android_log_print(prio, LOG_TAG.as_ptr(), c"%s".as_ptr(), cmsg.as_ptr());
        }
    }
}

macro_rules! alogd {
    ($($arg:tt)*) => { crate::log(crate::LOG_DEBUG, &format!($($arg)*)) };
}
macro_rules! alogi {
    ($($arg:tt)*) => { crate::log(crate::LOG_INFO, &format!($($arg)*)) };
}
macro_rules! alogw {
    ($($arg:tt)*) => { crate::log(crate::LOG_WARN, &format!($($arg)*)) };
}
macro_rules! aloge {
    ($($arg:tt)*) => { crate::log(crate::LOG_ERROR, &format!($($arg)*)) };
}

fn last_err() -> String {
    std::io::Error::last_os_error().to_string()
}

// ---------------------------------------------------------------------------
// Kernel ABI: constants and ioctl numbers
// ---------------------------------------------------------------------------

const FM_DEVICE: &CStr = c"/dev/fm";
const FM_CHIP_ID: u32 = 0x2341;
const FREQ_MIN_10K: u16 = 8750;
const FREQ_MAX_10K: u16 = 10800;
const BAND_US_EUROPE: u8 = 1;
const STEP_100K: u8 = 1;
const SEEKTH_DEFAULT: u8 = 4;
const SCAN_INTER_STATION_MS: u64 = 1200;

// The driver passes `seekdir` straight to the chip firmware (payload[2] of
// FM_SEEK_CMD); on Marlin3 1 searches upwards and 0 downwards, which is the
// opposite of the FM_SEEK_UP/DOWN constants in the header.
const SEEK_UP: u8 = 1;
const SEEK_DOWN: u8 = 0;

const FM_IOC_MAGIC: u32 = 0xf5;
const IOC_RW: u32 = 3; // _IOC_READ | _IOC_WRITE

const fn ioc(dir: u32, nr: u32, size: usize) -> u32 {
    (dir << 30) | ((size as u32) << 16) | (FM_IOC_MAGIC << 8) | nr
}

/// `_IOWR(FM_IOC_MAGIC, nr, <pointer type>)`, as used by most fmdrv.h ioctls.
const fn iowr_ptr(nr: u32) -> u32 {
    ioc(IOC_RW, nr, std::mem::size_of::<*const c_void>())
}

/// `_IO(FM_IOC_MAGIC, nr)`.
const fn io_none(nr: u32) -> u32 {
    ioc(0, nr, 0)
}

const FM_IOCTL_POWERUP: u32 = iowr_ptr(0);
const FM_IOCTL_POWERDOWN: u32 = iowr_ptr(1);
const FM_IOCTL_TUNE: u32 = iowr_ptr(2);
const FM_IOCTL_SEEK: u32 = iowr_ptr(3);
const FM_IOCTL_MUTE: u32 = iowr_ptr(6);
const FM_IOCTL_GETRSSI: u32 = iowr_ptr(7);
const FM_IOCTL_STOP_SCAN: u32 = io_none(9);
const FM_IOCTL_GETCHIPID: u32 = iowr_ptr(10);
const FM_IOCTL_RDS_ONOFF: u32 = iowr_ptr(18);
const FM_IOCTL_RDS_SUPPORT: u32 = iowr_ptr(19);
const FM_IOCTL_SET_REGION: u32 = iowr_ptr(0x48);
const FM_IOCTL_SET_SCAN_STEP: u32 = iowr_ptr(0x49);
const FM_IOCTL_GET_CUR_BLER: u32 = iowr_ptr(0x4C);

// ---------------------------------------------------------------------------
// Kernel ABI: structures (must match fm_sipc2/fmdrv.h)
// ---------------------------------------------------------------------------

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct FmTuneParm {
    err: u8,
    band: u8,
    space: u8,
    hilo: u8,
    freq: u16,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct FmSeekParm {
    err: u8,
    band: u8,
    space: u8,
    hilo: u8,
    seekdir: u8,
    seekth: u8,
    freq: u16,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct CtInfo {
    month: u16,
    day: u16,
    year: u16,
    hour: u16,
    minute: u16,
    local_time_offset_signbit: u8,
    local_time_offset_half_hour: u8,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct RdsFlag {
    tp: u8,
    ta: u8,
    music: u8,
    stereo: u8,
    artificial_head: u8,
    compressed: u8,
    dynamic_pty: u8,
    text_ab: u8,
    flag_status: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct AfInfo {
    af_num: i16,
    af: [[i16; 25]; 2],
    addr_cnt: u8,
    ismethod_a: u8,
    isafnum_get: u8,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct PsInfo {
    ps: [[u8; 8]; 4],
    addr_cnt: u8,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct RtInfo {
    textdata: [[u8; 64]; 4],
    getlength: u8,
    isrtdisplay: u8,
    textlength: u8,
    istypea: u8,
    bufcnt: u8,
    addr_cnt: u16,
}

/// The kernel declares this with `unsigned int`; on arm64 `unsigned long`
/// would double its size and break the whole fm_rds_data copy.
#[repr(C)]
#[derive(Clone, Copy)]
struct RdsGroupCnt {
    total: u32,
    group_a: [u32; 16],
    group_b: [u32; 16],
}

#[repr(C)]
#[derive(Clone, Copy)]
struct FmRdsData {
    ct: CtInfo,
    rdsflag: RdsFlag,
    pi: u16,
    switch_tp: u8,
    pty: u8,
    af_data: AfInfo,
    afon_data: AfInfo,
    radio_page_code: u8,
    program_item_number_code: u16,
    extend_country_code: u8,
    language_code: u16,
    ps_data: PsInfo,
    ps_on: [u8; 8],
    rt_data: RtInfo,
    event_status: u16,
    gc: RdsGroupCnt,
}

// fm_read_rds_data() returns sizeof(struct fm_rds_data) and the driver copies
// exactly that many bytes. Sizes measured for the LP64 (arm64) kernel ABI.
const _: () = assert!(std::mem::size_of::<FmTuneParm>() == 6);
const _: () = assert!(std::mem::size_of::<FmSeekParm>() == 8);
const _: () = assert!(std::mem::size_of::<RdsGroupCnt>() == 132);
const _: () = assert!(std::mem::size_of::<FmRdsData>() == 688);

const RDS_EVENT_PROGRAMNAME: u16 = 0x0008;
const RDS_EVENT_LAST_RADIOTEXT: u16 = 0x0040;
const RDS_EVENT_AF: u16 = 0x0080;

// ---------------------------------------------------------------------------
// libc bindings used directly (bionic exposes ioctl(int, unsigned, ...))
// ---------------------------------------------------------------------------

extern "C" {
    fn ioctl(fd: c_int, request: c_uint, ...) -> c_int;
}

/// ioctl for ioctls that take a pointer argument.
fn ioctl_arg<T>(fd: c_int, request: u32, arg: &mut T) -> c_int {
    // SAFETY: callers pass a valid, properly sized object for the ioctl.
    unsafe { ioctl(fd, request, arg as *mut T as *mut c_void) }
}

/// ioctl for ioctls that take no argument (FM_IOCTL_STOP_SCAN).
fn ioctl_none(fd: c_int, request: u32) -> c_int {
    // SAFETY: the command takes no payload.
    unsafe { ioctl(fd, request) }
}

// ---------------------------------------------------------------------------
// Process-wide state
// ---------------------------------------------------------------------------

struct State {
    fd: c_int,
    rds: FmRdsData,
}

impl State {
    fn new() -> Self {
        // SAFETY: FmRdsData is a POD struct of integers and arrays of integers.
        let rds: FmRdsData = unsafe { std::mem::zeroed() };
        Self { fd: -1, rds }
    }
}

static STATE: OnceLock<Mutex<State>> = OnceLock::new();
/// Mirrors `State::fd` so stopScan() can abort a scan without taking STATE
/// (autoScan holds it for the whole scan).
static FD: AtomicI32 = AtomicI32::new(-1);
static SCAN_STOP: AtomicBool = AtomicBool::new(false);

fn state() -> MutexGuard<'static, State> {
    STATE
        .get_or_init(|| Mutex::new(State::new()))
        .lock()
        .unwrap_or_else(|poisoned| poisoned.into_inner())
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

fn mhz_to_10k(freq: f32) -> u16 {
    let val = (freq * 100.0).round() as i64;
    val.clamp(FREQ_MIN_10K as i64, FREQ_MAX_10K as i64) as u16
}

/// RDS text is ASCII; replace non-printable bytes with spaces.
fn sanitize_ascii(buf: &mut [u8]) {
    for b in buf.iter_mut() {
        if !(0x20..=0x7e).contains(b) {
            *b = b' ';
        }
    }
}

/// Calls `android.media.AudioSystem.setParameters(String)` through JNI.
/// Used to drive the Unisoc audio HAL FM capture route (handleFm/fm_record/
/// FM_mute/AudioFmPreStop); this is a vendor HAL contract, not kernel ABI.
fn set_audio_parameters(env: &mut JNIEnv, key_value: &str) {
    let result = (|| -> jni::errors::Result<()> {
        let cls = env.find_class("android/media/AudioSystem")?;
        let arg = env.new_string(key_value)?;
        let obj: &JObject = &arg;
        let ret = env.call_static_method(
            &cls,
            "setParameters",
            "(Ljava/lang/String;)I",
            &[JValue::Object(obj)],
        )?;
        let rc = ret.i()?;
        if rc != 0 {
            alogw!("AudioSystem.setParameters({}) -> {}", key_value, rc);
        }
        Ok(())
    })();
    if let Err(e) = result {
        let _ = env.exception_clear();
        alogw!("AudioSystem.setParameters({}) failed: {}", key_value, e);
    }
}

// ---------------------------------------------------------------------------
// JNI methods (com.android.fmradio.FmNative)
// ---------------------------------------------------------------------------

extern "system" fn open_dev(_env: JNIEnv, _class: JClass) -> jboolean {
    let mut st = state();
    if st.fd >= 0 {
        return JNI_TRUE;
    }

    // NOTE: the driver's fm_open() already issues FM_POWERUP at 87.5 MHz with
    // the board config, so the chip draws power as soon as this succeeds. The
    // following powerUp() ioctl re-sends POWERUP and tunes to the target.
    // SAFETY: FM_DEVICE is a NUL-terminated C string, open() is variadic.
    let fd = unsafe { libc::open(FM_DEVICE.as_ptr(), libc::O_RDWR | libc::O_CLOEXEC) };
    if fd < 0 {
        aloge!("open(/dev/fm) failed: {}", last_err());
        return JNI_FALSE;
    }

    // fmdrv_ops.c copies 4 bytes for FM_IOCTL_GETCHIPID even though the header
    // declares the argument as uint16_t*.
    let mut chip_id: u32 = 0;
    if ioctl_arg(fd, FM_IOCTL_GETCHIPID, &mut chip_id) < 0 {
        aloge!("FM_IOCTL_GETCHIPID failed: {}", last_err());
        // SAFETY: fd was just opened above.
        unsafe { libc::close(fd) };
        return JNI_FALSE;
    }
    if (chip_id & 0xffff) != FM_CHIP_ID {
        aloge!("unexpected FM chip id: 0x{:x}", chip_id);
        // SAFETY: fd was just opened above.
        unsafe { libc::close(fd) };
        return JNI_FALSE;
    }

    st.fd = fd;
    // SAFETY: FmRdsData is POD.
    st.rds = unsafe { std::mem::zeroed() };
    FD.store(fd, Ordering::Relaxed);
    alogi!("opened /dev/fm (chip 0x{:x})", chip_id);
    JNI_TRUE
}

extern "system" fn close_dev(_env: JNIEnv, _class: JClass) -> jboolean {
    let mut st = state();
    if st.fd >= 0 {
        FD.store(-1, Ordering::Relaxed);
        let fd = st.fd;
        st.fd = -1;
        // close() -> fm_release() -> fm_powerdown() in the driver.
        // SAFETY: fd is the descriptor we opened and no other thread can
        // close it while STATE is held.
        unsafe { libc::close(fd) };
    }
    JNI_TRUE
}

extern "system" fn power_up(mut env: JNIEnv, _class: JClass, frequency: jfloat) -> jboolean {
    let target = mhz_to_10k(frequency);

    {
        let st = state();
        if st.fd < 0 {
            aloge!("powerUp called while device closed");
            return JNI_FALSE;
        }

        let mut parm = FmTuneParm {
            band: BAND_US_EUROPE,
            space: STEP_100K,
            freq: target,
            ..FmTuneParm::default()
        };
        // The driver's FM_IOCTL_POWERUP runs fm_powerup() (always powers up at
        // 87.5 MHz with /odm/firmware/fm_board_config.ini) and then fm_tune()
        // to parm.freq, so no separate FM_IOCTL_TUNE is required here.
        if ioctl_arg(st.fd, FM_IOCTL_POWERUP, &mut parm) < 0 {
            aloge!("FM_IOCTL_POWERUP({}) failed: {}", target, last_err());
            return JNI_FALSE;
        }

        // All of these ioctls copy a single byte from user space.
        let mut region: u8 = BAND_US_EUROPE;
        if ioctl_arg(st.fd, FM_IOCTL_SET_REGION, &mut region) < 0 {
            alogw!("FM_IOCTL_SET_REGION failed: {}", last_err());
        }
        let mut step: u8 = STEP_100K;
        if ioctl_arg(st.fd, FM_IOCTL_SET_SCAN_STEP, &mut step) < 0 {
            alogw!("FM_IOCTL_SET_SCAN_STEP failed: {}", last_err());
        }
        let mut unmuted: u8 = 0;
        if ioctl_arg(st.fd, FM_IOCTL_MUTE, &mut unmuted) < 0 {
            alogw!("FM_IOCTL_MUTE(0) failed: {}", last_err());
        }
    }

    // Open the Unisoc audio HAL capture path before FMRadio starts
    // AudioRecord(RADIO_TUNER).
    set_audio_parameters(&mut env, "handleFm=1;fm_record=1;FM_mute=0");
    alogi!("powerUp tuned to {} (10 kHz)", target);
    JNI_TRUE
}

extern "system" fn power_down(mut env: JNIEnv, _class: JClass, type_: jint) -> jboolean {
    // Tear down the HAL FM route while the chip is still powered; closing the
    // route after FM_IOCTL_POWERDOWN leaves the capture path looping its last
    // DMA buffer on this audio HAL.
    set_audio_parameters(&mut env, "FM_mute=1;fm_record=0;handleFm=0");

    let mut ok = true;
    {
        let st = state();
        if st.fd >= 0 {
            let mut mode = type_;
            if ioctl_arg(st.fd, FM_IOCTL_POWERDOWN, &mut mode) < 0 {
                aloge!("FM_IOCTL_POWERDOWN failed: {}", last_err());
                ok = false;
            }
        }
    }

    set_audio_parameters(&mut env, "FM_mute=1;fm_record=0;handleFm=0");
    // Clear the pre-stop latch FmService sets when audio focus is lost.
    set_audio_parameters(&mut env, "AudioFmPreStop=0");
    if ok {
        JNI_TRUE
    } else {
        JNI_FALSE
    }
}

extern "system" fn tune(_env: JNIEnv, _class: JClass, frequency: jfloat) -> jboolean {
    let st = state();
    if st.fd < 0 {
        return JNI_FALSE;
    }

    let mut parm = FmTuneParm {
        band: BAND_US_EUROPE,
        space: STEP_100K,
        freq: mhz_to_10k(frequency),
        ..FmTuneParm::default()
    };
    if ioctl_arg(st.fd, FM_IOCTL_TUNE, &mut parm) < 0 {
        aloge!("FM_IOCTL_TUNE({}) failed: {}", parm.freq, last_err());
        return JNI_FALSE;
    }
    JNI_TRUE
}

extern "system" fn seek(_env: JNIEnv, _class: JClass, frequency: jfloat, is_up: jboolean) -> jfloat {
    let st = state();
    if st.fd < 0 {
        return 0.0;
    }

    let up = is_up != 0;

    // Hardware seek includes the start frequency, so skip the current channel
    // by one 100 kHz step and wrap at the band edges.
    let mut start = mhz_to_10k(frequency);
    if up {
        start = if start >= FREQ_MAX_10K {
            FREQ_MIN_10K
        } else {
            start + 10
        };
    } else {
        start = if start <= FREQ_MIN_10K {
            FREQ_MAX_10K
        } else {
            start - 10
        };
    }

    let mut parm = FmSeekParm {
        band: BAND_US_EUROPE,
        space: STEP_100K,
        seekdir: if up { SEEK_UP } else { SEEK_DOWN },
        seekth: SEEKTH_DEFAULT,
        freq: start,
        ..FmSeekParm::default()
    };

    if ioctl_arg(st.fd, FM_IOCTL_SEEK, &mut parm) != 0 {
        aloge!(
            "FM_IOCTL_SEEK({}, up={}) failed: {}",
            start,
            up as u8,
            last_err()
        );
        return 0.0;
    }

    // The driver only writes back parm.freq (it never sets parm.err and does
    // not propagate the chip's status byte), so validate the frequency.
    if !(FREQ_MIN_10K..=FREQ_MAX_10K).contains(&parm.freq) {
        return 0.0;
    }
    parm.freq as f32 / 100.0
}

extern "system" fn auto_scan(env: JNIEnv, _class: JClass) -> jshortArray {
    SCAN_STOP.store(false, Ordering::SeqCst);
    let mut stations: Vec<jshort> = Vec::new();
    let mut cancelled = false;

    {
        let st = state();
        if st.fd < 0 {
            return std::ptr::null_mut();
        }
        let fd = st.fd;

        // FM_IOCTL_SCAN is not usable: the driver's fm_scan_all() copies the
        // input struct back to user space instead of the response buffer, so
        // results never leave the kernel. Repeated hardware SEEK is the only
        // reliable way to enumerate stations on fm_sipc2.
        let mut cur: u16 = FREQ_MIN_10K;
        for _ in 0..220 {
            if SCAN_STOP.load(Ordering::Relaxed) {
                cancelled = true;
                break;
            }

            let mut parm = FmSeekParm {
                band: BAND_US_EUROPE,
                space: STEP_100K,
                seekdir: SEEK_UP,
                seekth: SEEKTH_DEFAULT,
                freq: cur,
                ..FmSeekParm::default()
            };
            if ioctl_arg(fd, FM_IOCTL_SEEK, &mut parm) != 0 {
                alogw!("autoScan seek at {} failed: {}", cur, last_err());
                break;
            }
            if parm.freq == 0 || parm.freq < cur || parm.freq > FREQ_MAX_10K {
                break;
            }

            let station = parm.freq / 10;
            if stations.last().copied() != Some(station as jshort) {
                stations.push(station as jshort);
            }

            if parm.freq >= FREQ_MAX_10K {
                break;
            }
            cur = parm.freq + 10;

            // Marlin3 needs ~1.2 s of settling between consecutive seeks;
            // back-to-back seeks often return 0 or an out-of-order frequency
            // and cut the scan short. Sleep in 100 ms slices so stopScan()
            // can still cancel promptly.
            let mut waited = 0u64;
            while waited < SCAN_INTER_STATION_MS && !SCAN_STOP.load(Ordering::Relaxed) {
                std::thread::sleep(Duration::from_millis(100));
                waited += 100;
            }
            if SCAN_STOP.load(Ordering::Relaxed) {
                cancelled = true;
                break;
            }
        }
    }

    if cancelled || SCAN_STOP.load(Ordering::Relaxed) {
        return std::ptr::null_mut();
    }

    match env.new_short_array(stations.len() as jint) {
        Ok(arr) => {
            if !stations.is_empty() {
                if let Err(e) = env.set_short_array_region(&arr, 0, &stations) {
                    aloge!("set_short_array_region failed: {}", e);
                    let _ = env.exception_clear();
                    return std::ptr::null_mut();
                }
            }
            alogi!("autoScan found {} stations", stations.len());
            arr.into_raw()
        }
        Err(e) => {
            aloge!("NewShortArray failed: {}", e);
            let _ = env.exception_clear();
            std::ptr::null_mut()
        }
    }
}

extern "system" fn stop_scan(_env: JNIEnv, _class: JClass) -> jboolean {
    SCAN_STOP.store(true, Ordering::SeqCst);
    let fd = FD.load(Ordering::Relaxed);
    if fd >= 0 {
        // fm_stop_scan() sends FM_SEARCH_ABORT to the chip. Deliberately no
        // STATE lock here: autoScan() holds it while waiting.
        ioctl_none(fd, FM_IOCTL_STOP_SCAN);
    }
    JNI_TRUE
}

extern "system" fn set_rds(_env: JNIEnv, _class: JClass, rdson: jboolean) -> jint {
    let mut st = state();
    if st.fd < 0 {
        return -1;
    }

    // fm_rds_onoff() copies a single byte; the driver also mirrors it to AF.
    let mut on: u8 = if rdson != 0 { 1 } else { 0 };
    if ioctl_arg(st.fd, FM_IOCTL_RDS_ONOFF, &mut on) < 0 {
        alogw!("FM_IOCTL_RDS_ONOFF({}) failed: {}", on, last_err());
        return -1;
    }
    if rdson == 0 {
        // SAFETY: FmRdsData is POD.
        st.rds = unsafe { std::mem::zeroed() };
    }
    0
}

extern "system" fn read_rds(_env: JNIEnv, _class: JClass) -> jshort {
    let mut st = state();
    if st.fd < 0 {
        return 0;
    }

    // SAFETY: FmRdsData is POD.
    let mut data: FmRdsData = unsafe { std::mem::zeroed() };
    // SAFETY: the buffer is exactly sizeof(fm_rds_data) bytes and fm_read_rds_data()
    // copies sizeof(fm_rds_data) bytes into it (count is ignored by the driver).
    let n = unsafe {
        libc::read(
            st.fd,
            &mut data as *mut FmRdsData as *mut c_void,
            std::mem::size_of::<FmRdsData>(),
        )
    };
    if n != std::mem::size_of::<FmRdsData>() as isize {
        return 0;
    }
    st.rds = data;
    st.rds.event_status as jshort
}

extern "system" fn get_ps(env: JNIEnv, _class: JClass) -> jni::sys::jbyteArray {
    let st = state();
    if (st.rds.event_status & RDS_EVENT_PROGRAMNAME) == 0 {
        return std::ptr::null_mut();
    }
    let mut ps = [0u8; 8];
    ps.copy_from_slice(&st.rds.ps_data.ps[3]);
    drop(st);

    sanitize_ascii(&mut ps);
    let signed: [jbyte; 8] = std::array::from_fn(|i| ps[i] as jbyte);

    match env.new_byte_array(signed.len() as jint) {
        Ok(arr) => {
            if let Err(e) = env.set_byte_array_region(&arr, 0, &signed) {
                aloge!("set_byte_array_region failed: {}", e);
                let _ = env.exception_clear();
                return std::ptr::null_mut();
            }
            arr.into_raw()
        }
        Err(e) => {
            aloge!("NewByteArray failed: {}", e);
            let _ = env.exception_clear();
            std::ptr::null_mut()
        }
    }
}

extern "system" fn get_lr_text(env: JNIEnv, _class: JClass) -> jni::sys::jbyteArray {
    let st = state();
    if (st.rds.event_status & RDS_EVENT_LAST_RADIOTEXT) == 0 {
        return std::ptr::null_mut();
    }
    // The driver recomputes textlength = strlen(textdata[3]) on every read().
    let len = st.rds.rt_data.textlength as usize;
    if len == 0 || len > 64 {
        return std::ptr::null_mut();
    }
    let mut rt = st.rds.rt_data.textdata[3][..len].to_vec();
    drop(st);

    sanitize_ascii(&mut rt);
    let signed: Vec<jbyte> = rt.iter().map(|&b| b as jbyte).collect();

    match env.new_byte_array(signed.len() as jint) {
        Ok(arr) => {
            if let Err(e) = env.set_byte_array_region(&arr, 0, &signed) {
                aloge!("set_byte_array_region failed: {}", e);
                let _ = env.exception_clear();
                return std::ptr::null_mut();
            }
            arr.into_raw()
        }
        Err(e) => {
            aloge!("NewByteArray failed: {}", e);
            let _ = env.exception_clear();
            std::ptr::null_mut()
        }
    }
}

extern "system" fn active_af(_env: JNIEnv, _class: JClass) -> jshort {
    let st = state();
    if (st.rds.event_status & RDS_EVENT_AF) == 0 || st.rds.af_data.af_num <= 0 {
        return 0;
    }

    // Same heuristic as the original implementation: AF[1][0] is the current
    // alternative frequency, in 10 kHz units after the driver's parsing.
    let freq = st.rds.af_data.af[1][0];
    if (FREQ_MIN_10K as i16..=FREQ_MAX_10K as i16).contains(&freq) {
        return freq / 10;
    }
    if (875..=1080).contains(&freq) {
        return freq;
    }
    0
}

extern "system" fn set_mute(mut env: JNIEnv, _class: JClass, mute: jboolean) -> jint {
    {
        let st = state();
        if st.fd < 0 {
            return -1;
        }
        let mut val: u8 = if mute != 0 { 1 } else { 0 };
        if ioctl_arg(st.fd, FM_IOCTL_MUTE, &mut val) < 0 {
            aloge!("FM_IOCTL_MUTE({}) failed: {}", val, last_err());
            return -1;
        }
    }

    set_audio_parameters(
        &mut env,
        if mute != 0 {
            "FM_mute=1"
        } else {
            "FM_mute=0"
        },
    );
    0
}

extern "system" fn is_rds_support(_env: JNIEnv, _class: JClass) -> jint {
    let st = state();
    if st.fd < 0 {
        return 0;
    }
    // fmdrv_ops.c overwrites the 4-byte argument with FM_RDS_ENABLE (1).
    let mut support: i32 = 0;
    if ioctl_arg(st.fd, FM_IOCTL_RDS_SUPPORT, &mut support) < 0 {
        alogw!("FM_IOCTL_RDS_SUPPORT failed: {}", last_err());
        return 0;
    }
    if support == 1 {
        1
    } else {
        0
    }
}

extern "system" fn switch_antenna(_env: JNIEnv, _class: JClass, antenna: jint) -> jint {
    // fm_sipc2 routes FM_IOCTL_ANA_SWITCH to fm_ana_switch_inner(), which drives
    // the device-tree `sprd,lna_gpio`. ZTE 7552N's wcn_fm node declares neither
    // `sprd,lna_gpio` nor `sprd,ana_inner`, so that path would poke GPIO 0.
    // There is no chip-side antenna switch on this board; report success
    // (0) as a no-op instead. The FM antenna is simply the wired headset.
    alogd!("switchAntenna({}) ignored (no DT lna_gpio on this board)", antenna);
    0
}

extern "system" fn read_rssi(_env: JNIEnv, _class: JClass) -> jint {
    let st = state();
    if st.fd < 0 {
        return -1;
    }
    let mut rssi: i32 = -1;
    if ioctl_arg(st.fd, FM_IOCTL_GETRSSI, &mut rssi) < 0 {
        alogw!("FM_IOCTL_GETRSSI failed: {}", last_err());
        return -1;
    }
    rssi
}

extern "system" fn stereo_mono(_env: JNIEnv, _class: JClass) -> jboolean {
    // fm_get_monostero() in fm_sipc2 is an empty stub (returns 0 without
    // writing user memory), and FM_IOCTL_GET_AUDIO_MODE's 0/1/2 encoding is
    // documented inconsistently in the driver. FmService never calls this.
    JNI_FALSE
}

extern "system" fn set_stereo_mono(_env: JNIEnv, _class: JClass, mono: jboolean) -> jboolean {
    // Unused by FMRadio; FM_IOCTL_SET_AUDIO_MODE exists but the mono/stereo
    // value mapping is ambiguous in the driver source. Keep the original
    // no-op success until the encoding can be verified on device.
    alogd!("setStereoMono({}) stubbed", mono as u8);
    JNI_TRUE
}

extern "system" fn read_cap_array(_env: JNIEnv, _class: JClass) -> jshort {
    // FM_IOCTL_GETCAPARRAY is a no-op in fm_sipc2.
    0
}

extern "system" fn read_rds_bler(_env: JNIEnv, _class: JClass) -> jshort {
    let st = state();
    if st.fd < 0 {
        return -1;
    }
    // FM_IOCTL_GETBLERRATIO (0x11) is a no-op in fm_sipc2; the implemented
    // counterpart is FM_IOCTL_GET_CUR_BLER (0x4C), which returns an int.
    let mut bler: i32 = -1;
    if ioctl_arg(st.fd, FM_IOCTL_GET_CUR_BLER, &mut bler) < 0 {
        alogw!("FM_IOCTL_GET_CUR_BLER failed: {}", last_err());
        return -1;
    }
    bler as jshort
}

extern "system" fn emcmd(env: JNIEnv, _class: JClass, _cmd: JShortArray) -> jshortArray {
    match env.new_short_array(0) {
        Ok(arr) => arr.into_raw(),
        Err(_) => {
            let _ = env.exception_clear();
            std::ptr::null_mut()
        }
    }
}

extern "system" fn emsetth(_env: JNIEnv, _class: JClass, a: jint, b: jint) -> jboolean {
    // Engineering-mode helper; not used by FMRadio. Thresholds can be changed
    // from userspace with FM_IOCTL_SET_SEEK_CRITERIA (0x4F) / SET_AUDIO_THRESHOLD
    // (0x50) if this is ever needed.
    alogd!("emsetth({}, {}) stubbed", a, b);
    JNI_TRUE
}

extern "system" fn get_hardware_version(env: JNIEnv, _class: JClass) -> jni::sys::jintArray {
    let values: [jint; 4] = [FM_CHIP_ID as jint, 0, 0, 0];
    match env.new_int_array(values.len() as jint) {
        Ok(arr) => {
            if let Err(e) = env.set_int_array_region(&arr, 0, &values) {
                aloge!("set_int_array_region failed: {}", e);
                let _ = env.exception_clear();
                return std::ptr::null_mut();
            }
            arr.into_raw()
        }
        Err(e) => {
            aloge!("NewIntArray failed: {}", e);
            let _ = env.exception_clear();
            std::ptr::null_mut()
        }
    }
}

extern "system" fn set_desense_channel(_env: JNIEnv, _class: JClass, _freq: jfloat, _rssi: jint) -> jboolean {
    // FM_IOCTL_DESENSE_CHECK (0x40) is a no-op in this driver.
    JNI_FALSE
}

extern "system" fn set_desense_list(_env: JNIEnv, _class: JClass, _rssi: jint, _freq: jfloat) -> jboolean {
    JNI_FALSE
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

#[no_mangle]
pub extern "system" fn JNI_OnLoad(vm: JavaVM, _reserved: *mut c_void) -> jint {
    let mut env = match vm.get_env() {
        Ok(env) => env,
        Err(e) => {
            aloge!("JavaVM::get_env failed: {}", e);
            return jni::sys::JNI_ERR;
        }
    };

    let class = match env.find_class("com/android/fmradio/FmNative") {
        Ok(class) => class,
        Err(e) => {
            let _ = env.exception_clear();
            aloge!("FindClass com/android/fmradio/FmNative failed: {}", e);
            return jni::sys::JNI_ERR;
        }
    };

    // Registered one by one so the same library still loads with older
    // FMRadio builds that export fewer native methods.
    let methods: &[(&str, &str, *mut c_void)] = &[
        ("openDev", "()Z", open_dev as *const () as *mut c_void),
        ("closeDev", "()Z", close_dev as *const () as *mut c_void),
        ("powerUp", "(F)Z", power_up as *const () as *mut c_void),
        ("powerDown", "(I)Z", power_down as *const () as *mut c_void),
        ("tune", "(F)Z", tune as *const () as *mut c_void),
        ("seek", "(FZ)F", seek as *const () as *mut c_void),
        ("autoScan", "()[S", auto_scan as *const () as *mut c_void),
        ("stopScan", "()Z", stop_scan as *const () as *mut c_void),
        ("setRds", "(Z)I", set_rds as *const () as *mut c_void),
        ("readRds", "()S", read_rds as *const () as *mut c_void),
        ("getPs", "()[B", get_ps as *const () as *mut c_void),
        ("getLrText", "()[B", get_lr_text as *const () as *mut c_void),
        ("activeAf", "()S", active_af as *const () as *mut c_void),
        ("setMute", "(Z)I", set_mute as *const () as *mut c_void),
        ("isRdsSupport", "()I", is_rds_support as *const () as *mut c_void),
        ("switchAntenna", "(I)I", switch_antenna as *const () as *mut c_void),
        ("readRssi", "()I", read_rssi as *const () as *mut c_void),
        ("stereoMono", "()Z", stereo_mono as *const () as *mut c_void),
        ("setStereoMono", "(Z)Z", set_stereo_mono as *const () as *mut c_void),
        ("readCapArray", "()S", read_cap_array as *const () as *mut c_void),
        ("readRdsBler", "()S", read_rds_bler as *const () as *mut c_void),
        ("emcmd", "([S)[S", emcmd as *const () as *mut c_void),
        ("emsetth", "(II)Z", emsetth as *const () as *mut c_void),
        (
            "getHardwareVersion",
            "()[I",
            get_hardware_version as *const () as *mut c_void,
        ),
        (
            "setDesenseChannel",
            "(FI)Z",
            set_desense_channel as *const () as *mut c_void,
        ),
        (
            "setDesenseList",
            "(IF)Z",
            set_desense_list as *const () as *mut c_void,
        ),
    ];

    let mut registered = 0u32;
    for &(name, sig, fn_ptr) in methods {
        let method = jni::NativeMethod {
            name: name.into(),
            sig: sig.into(),
            fn_ptr,
        };
        match env.register_native_methods(&class, &[method]) {
            Ok(()) => registered += 1,
            Err(_) => {
                let _ = env.exception_clear();
                alogw!("Skipping missing native method {}", name);
            }
        }
    }
    alogi!("Registered {} native methods", registered);
    if registered == 0 {
        return jni::sys::JNI_ERR;
    }

    jni::sys::JNI_VERSION_1_6
}
