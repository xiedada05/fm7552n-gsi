// SPDX-License-Identifier: Apache-2.0
package android.media;

import java.util.ArrayList;

/** Compile-time stub of hidden framework APIs used by LineageOS FMRadio. Not packaged. */
public class AudioSystem {
    public static final int FORCE_NONE = 0;
    public static final int FORCE_SPEAKER = 1;
    public static final int DEVICE_IN_FM_TUNER = -2147475456;
    public static final int DEVICE_OUT_WIRED_HEADSET = 4;
    public static final int DEVICE_OUT_WIRED_HEADPHONE = 8;

    public static int setForceUse(int forceUse, int config) { return 0; }
    public static int getForceUse(int forceUse) { return 0; }
    public static String getOutputDeviceName(int device) { return null; }
}
