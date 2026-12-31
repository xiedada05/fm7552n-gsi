// SPDX-License-Identifier: Apache-2.0
package android.media;

import java.util.ArrayList;

/** Compile-time stub of hidden framework APIs used by LineageOS FMRadio. Not packaged. */
public class AudioManager {
    public static final int STREAM_MUSIC = 3;
    public static final int AUDIOFOCUS_GAIN = 1;
    public static final int AUDIOFOCUS_LOSS = -1;
    public static final int AUDIOFOCUS_LOSS_TRANSIENT = -2;
    public static final int AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK = -3;
    public static final int AUDIOFOCUS_REQUEST_GRANTED = 1;
    public static final int SUCCESS = 0;

    public interface OnAudioFocusChangeListener {
        void onAudioFocusChange(int focusChange);
    }

    public interface OnAudioPortUpdateListener {
        void onAudioPortListUpdate(AudioPort[] portList);
        void onAudioPatchListUpdate(AudioPatch[] patchList);
        void onServiceDied();
    }

    public int requestAudioFocus(OnAudioFocusChangeListener l, int streamType, int durationHint) { return 0; }
    public int abandonAudioFocus(OnAudioFocusChangeListener l) { return 0; }
    public void setParameters(String keyValuePairs) {}
    public boolean isWiredHeadsetOn() { return false; }
    public static int listAudioPorts(ArrayList<AudioPort> ports) { return 0; }
    public static int listAudioPatches(ArrayList<AudioPatch> patches) { return 0; }
    public static int createAudioPatch(AudioPatch[] patch, AudioPortConfig[] sources, AudioPortConfig[] sinks) { return 0; }
    public static int releaseAudioPatch(AudioPatch patch) { return 0; }
    public void registerAudioPortUpdateListener(OnAudioPortUpdateListener l) {}
    public void unregisterAudioPortUpdateListener(OnAudioPortUpdateListener l) {}
}
