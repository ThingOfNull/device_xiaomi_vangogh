/*
 * Copyright (C) 2016 The Android Open Source Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * Copied as it is from device/amlogic/generic/hal/audio/
 */

#define LOG_TAG "audio_hw_vangogh"
//#define LOG_NDEBUG 0

#include <errno.h>
#include <inttypes.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <string.h>

#include <log/log.h>
#include <cutils/sockets.h>
#include <cutils/str_parms.h>
#include <cutils/properties.h>

#include <hardware/hardware.h>
#include <system/audio.h>
#include <hardware/audio.h>

#include <audio_effects/effect_aec.h>
#include <audio_route/audio_route.h>
#include <audio_utils/clock.h>
#include <audio_utils/echo_reference.h>
#include <audio_utils/resampler.h>
#include <hardware/audio_alsaops.h>
#include <hardware/audio_effect.h>
#include <sound/asound.h>
#include <tinyalsa/asoundlib.h>

#include <sys/ioctl.h>

#include "audio_aec.h"
#include "audio_hw.h"

static int adev_get_mic_mute(const struct audio_hw_device* dev, bool* state);
static int adev_get_microphones(const struct audio_hw_device* dev,
                                struct audio_microphone_characteristic_t* mic_array,
                                size_t* mic_count);
static size_t out_get_buffer_size(const struct audio_stream* stream);
static int adev_set_parameters(struct audio_hw_device* dev, const char* kvpairs);
static void adev_ultrasound_yield(struct alsa_audio_device *adev, const char *owner);
static void adev_ultrasound_resume(struct alsa_audio_device *adev);

/*
 * Mixer routing for the upstream "ZoomVangogh" sound card.
 *
 * The controls live in the device tree mixer XML (installed as
 * /vendor/etc/mixer_paths_vangogh.xml) and are applied through libaudioroute,
 * so the routing can be inspected/changed without rebuilding the HAL:
 *   - each output device selects one playback path ("speaker", "earpiece",
 *     "headphones"); the path enables the matching q6routing frontend mixer
 *     and the LPASS RX macro / WCD9385 controls,
 *   - capture enables "handset-mic" on the TX macro + WCD9385 AMIC1 path,
 *   - an active CS call selects "voice-earpiece"/"voice-speaker" (or the
 *     "-mmode2" variants when the call is on subscription 2), which also
 *     programs the q6voice (VoiceMMode1/VoiceMMode2) RX/TX mixers.
 */
#define MIXER_XML_PATH "/vendor/etc/mixer_paths_vangogh.xml"

#define PATH_SPEAKER "speaker"
#define PATH_EARPIECE "earpiece"
#define PATH_HEADPHONES "headphones"
#define PATH_HANDSET_MIC "handset-mic"
#define PATH_VOICE_EARPIECE "voice-earpiece"
#define PATH_VOICE_SPEAKER "voice-speaker"
#define PATH_VOICE_EARPIECE_MMODE2 "voice-earpiece-mmode2"
#define PATH_VOICE_SPEAKER_MMODE2 "voice-speaker-mmode2"
#define PATH_ULTRASOUND_INPUT "ultrasound-input"
#define PATH_ULTRASOUND_PROXIMITY "ultrasound-proximity"
#define PATH_ULTRASOUND_OUTPUT "ultrasound-proximity-output"
#define PATH_ULTRASOUND_ON "ultrasound-on"
#define PATH_ULTRASOUND_RAMPDOWN "ultrasound-rampdown"

/* Modem voice session IDs handed to the HAL through setParameters().
 * Subscription 1 runs in the VoiceMMode1 session (MVM "11C05000") and
 * subscription 2 in the VoiceMMode2 session (MVM "11DC5000"). */
#define VSID_VOICEMMODE2 0x11DC5000u

/* LPASS RX macro RX0 digital volume (-84..40 dB in hardware, 1 dB steps);
 * used as the in-call volume, capped at 0 dB to avoid clipping. */
#define VOICE_VOLUME_CONTROL "RX_RX0 Digital Volume"
#define VOICE_VOLUME_MIN_DB (-84)
#define VOICE_VOLUME_MAX_DB 0

static void set_mixer_int_by_name(struct mixer *mixer, const char *name, int value) {
    unsigned int num_ctls = mixer_get_num_ctls(mixer);
    bool found = false;
    for (unsigned int i = 0; i < num_ctls; i++) {
        struct mixer_ctl *ctl = mixer_get_ctl(mixer, i);
        if (ctl == NULL || strcmp(mixer_ctl_get_name(ctl), name) != 0) {
            continue;
        }
        found = true;
        unsigned int num_values = mixer_ctl_get_num_values(ctl);
        for (unsigned int v = 0; v < num_values; v++) {
            if (mixer_ctl_set_value(ctl, v, value) != 0) {
                ALOGE("%s: failed to set %s[%u]=%d", __func__, name, v, value);
            }
        }
    }
    if (!found) {
        ALOGW("%s: control \"%s\" not found", __func__, name);
    } else {
        ALOGI("%s: set \"%s\"=%d", __func__, name, value);
    }
}

/* The vendor ultrasound engine registers its own kcontrols; without them the
 * kernel driver is not loaded and claiming the route was applied would fake a
 * working sensor. */
static bool mixer_control_exists(struct mixer *mixer, const char *name) {
    unsigned int num_ctls = mixer_get_num_ctls(mixer);

    for (unsigned int i = 0; i < num_ctls; i++) {
        struct mixer_ctl *ctl = mixer_get_ctl(mixer, i);

        if (ctl != NULL && strcmp(mixer_ctl_get_name(ctl), name) == 0) {
            return true;
        }
    }
    return false;
}

static const char *get_output_path(audio_devices_t devices) {
    if (devices & AUDIO_DEVICE_OUT_EARPIECE) {
        return PATH_EARPIECE;
    }
    if (devices & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) {
        return PATH_HEADPHONES;
    }
    return PATH_SPEAKER;
}

/* Front end that carries the current call.  vsid is parsed as a decimal or
 * 0x-prefixed value; anything but the subscription 2 VSID (including an
 * unknown VSID) uses VoiceMMode1. */
static const char *voice_frontend_name(struct alsa_audio_device *adev) {
    unsigned long vsid = strtoul(adev->mvm_vsid, NULL,
                                 (adev->mvm_vsid[0] == '0' &&
                                  (adev->mvm_vsid[1] == 'x' || adev->mvm_vsid[1] == 'X')) ?
                                 16 : 10);

    return vsid == VSID_VOICEMMODE2 ? "VoiceMMode2" : "VoiceMMode1";
}

static const char *get_voice_path(struct alsa_audio_device *adev, audio_devices_t devices) {
    int mmode2 = strcmp(voice_frontend_name(adev), "VoiceMMode2") == 0;

    if (devices & AUDIO_DEVICE_OUT_EARPIECE) {
        return mmode2 ? PATH_VOICE_EARPIECE_MMODE2 : PATH_VOICE_EARPIECE;
    }
    return mmode2 ? PATH_VOICE_SPEAKER_MMODE2 : PATH_VOICE_SPEAKER;
}

/* Devices that select a voice path.  Telephony Tx is only the policy's proxy
 * for the downlink and must not override the user-selected communication
 * device. */
static bool is_voice_output_device(audio_devices_t devices) {
    return (devices & (AUDIO_DEVICE_OUT_EARPIECE | AUDIO_DEVICE_OUT_SPEAKER |
                       AUDIO_DEVICE_OUT_WIRED_HEADSET |
                       AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) != 0;
}

/* Outputs that play through the WCD9385 AIF1, which the ultrasound engine
 * also needs (the speaker goes to the WSA amplifiers instead). */
static bool output_uses_codec_aif1(audio_devices_t devices) {
    return (devices & (AUDIO_DEVICE_OUT_EARPIECE | AUDIO_DEVICE_OUT_WIRED_HEADSET |
                       AUDIO_DEVICE_OUT_WIRED_HEADPHONE)) != 0;
}

/* must be called with adev->lock held */
static void adev_apply_output_path(struct alsa_audio_device *adev, const char *path) {
    if (adev->ar == NULL) {
        return;
    }
    if (adev->current_path[0] != '\0' && strcmp(adev->current_path, path) == 0) {
        return;
    }
    if (adev->current_path[0] != '\0') {
        audio_route_reset_and_update_path(adev->ar, adev->current_path);
    }
    adev->current_path[0] = '\0';
    if (audio_route_apply_and_update_path(adev->ar, path) != 0) {
        ALOGE("%s: failed to apply path \"%s\"", __func__, path);
        return;
    }
    strlcpy(adev->current_path, path, sizeof(adev->current_path));
    ALOGI("%s: applied path \"%s\"", __func__, path);
}

/* must be called with adev->lock held */
static void adev_apply_capture_path(struct alsa_audio_device *adev) {
    if (adev->ar == NULL) {
        return;
    }
    /* Refcount the route so several capture streams (app recorder + an
     * AEC/ECHO_REFERENCE stream, or a voice uplink) share it.  The mixer
     * controls are only programmed on the 0 -> 1 transition. */
    if (adev->capture_refs == 0) {
        adev_ultrasound_yield(adev, "a microphone stream");
        if (audio_route_apply_and_update_path(adev->ar, PATH_HANDSET_MIC) != 0) {
            ALOGE("%s: failed to apply path \"%s\"", __func__, PATH_HANDSET_MIC);
            return;
        }
        ALOGI("%s: applied path \"%s\"", __func__, PATH_HANDSET_MIC);
    }
    adev->capture_refs++;
}

/* must be called with adev->lock held */
static void adev_reset_capture_path(struct alsa_audio_device *adev) {
    if (adev->ar == NULL || adev->capture_refs == 0) {
        return;
    }
    /* Another stream is still capturing: keep the route programmed. */
    if (--adev->capture_refs > 0) {
        return;
    }
    if (adev->voice_active && adev->current_path[0] != '\0') {
        /* The voice path shares mic-codec with handset-mic.  Re-apply it
         * before committing so that only the MultiMedia2 route changes:
         * toggling "ADC1 Switch" under a running call drops the SoundWire
         * TX port and silences the uplink until the next call. */
        audio_route_reset_path(adev->ar, PATH_HANDSET_MIC);
        audio_route_apply_path(adev->ar, adev->current_path);
        audio_route_update_mixer(adev->ar);
    } else {
        audio_route_reset_and_update_path(adev->ar, PATH_HANDSET_MIC);
    }
    adev_ultrasound_resume(adev);
}

/* Force the cached output path back onto the mixer without disturbing the
 * libaudioroute refcount.  pcm_open() fails with "no backend DAIs enabled
 * for MultiMedia1" when the DSP route to the backend is missing even though
 * adev->current_path still claims it is applied; rewriting the controls is
 * the only way to recover.  Mirrors the voice-aware sequence above.
 * must be called with adev->lock held */
static void adev_force_output_path(struct alsa_audio_device *adev) {
    if (adev->ar == NULL || adev->current_path[0] == '\0') {
        return;
    }
    ALOGI("%s: re-applying output path \"%s\"", __func__, adev->current_path);
    audio_route_reset_path(adev->ar, adev->current_path);
    audio_route_apply_path(adev->ar, adev->current_path);
    audio_route_update_mixer(adev->ar);
}

/* Same recovery for the capture route.  must be called with adev->lock held */
static void adev_force_capture_path(struct alsa_audio_device *adev) {
    if (adev->ar == NULL || adev->capture_refs == 0) {
        return;
    }
    ALOGI("%s: re-applying capture path \"%s\"", __func__, PATH_HANDSET_MIC);
    audio_route_reset_path(adev->ar, PATH_HANDSET_MIC);
    audio_route_apply_path(adev->ar, PATH_HANDSET_MIC);
    audio_route_update_mixer(adev->ar);
}

static bool is_aec_input(const struct alsa_stream_in* in) {
    /* If AEC is in the app, only configure based on ECHO_REFERENCE spec.
     * If AEC is in the HAL, configure using the given mic stream. */
    bool aec_input = true;
#if !defined(AEC_HAL)
    aec_input = (in->source == AUDIO_SOURCE_ECHO_REFERENCE);
#endif
    return aec_input;
}

static int get_audio_output_port(audio_devices_t devices) {
    /* All output devices (speaker now; headset later) are played through the
     * MultiMedia1 frontend PCM, hw:0,0. */
    (void)devices;
    return PORT_MULTIMEDIA1;
}

/*
 * Whether PCM 'device' of 'card' exists in the given direction.  This must
 * not open the PCM: an upstream DPCM frontend refuses open() with -EINVAL
 * ("no backend DAIs enabled") until a mixer route connects it to a backend,
 * and the routes are only applied when a stream starts.
 */
static bool pcm_device_exists(int card, int device, int direction) {
    char path[64];

    snprintf(path, sizeof(path), "/proc/asound/card%d/pcm%d%c", card, device,
             (direction & PCM_IN) ? 'c' : 'p');
    return access(path, F_OK) == 0;
}

static int get_audio_card(int direction, int port) {
    for (int card = 0; card < 8; card++) {
        if (pcm_device_exists(card, port, direction)) {
            return card;
        }
    }
    ALOGE("%s: no card with pcm device %d (%s)", __func__, port,
          (direction & PCM_IN) ? "capture" : "playback");
    return -1;
}

/* Device number of the 'name' (e.g. "VoiceMMode1") frontend on 'card', or -1
 * if absent. */
static int find_voice_pcm_device(int card, const char *name) {
    FILE *fp = fopen("/proc/asound/pcm", "r");
    char line[256];
    int device = -1;

    if (fp == NULL) {
        ALOGE("%s: cannot open /proc/asound/pcm: %s", __func__, strerror(errno));
        return -1;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        int line_card, line_device;
        if (sscanf(line, "%d-%d:", &line_card, &line_device) != 2) {
            continue;
        }
        if (line_card != card || strstr(line, name) == NULL) {
            continue;
        }
        device = line_device;
        break;
    }
    fclose(fp);
    return device;
}

/* must be called with adev->lock held */
static int start_voice_session(struct alsa_audio_device *adev) {
    struct pcm_config config = {
        .channels = 1,
        .rate = VOICE_CODEC_SAMPLING_RATE,
        .period_size = VOICE_PERIOD_SIZE,
        .period_count = VOICE_PERIOD_COUNT,
        .format = PCM_FORMAT_S16_LE,
        .start_threshold = VOICE_PERIOD_SIZE,
        .stop_threshold = 0,
        .silence_threshold = 0,
        .avail_min = VOICE_PERIOD_SIZE,
    };
    const char *frontend = voice_frontend_name(adev);
    int device;

    if (adev->voice_active) {
        return 0;
    }
    device = find_voice_pcm_device(adev->card, frontend);
    if (device < 0) {
        ALOGE("%s: %s frontend not found on card %d", __func__, frontend, adev->card);
        return -ENODEV;
    }

    if (adev->voice_devices == AUDIO_DEVICE_NONE) {
        /* No stream was opened for the call yet: calls default to the handset. */
        adev->voice_devices = AUDIO_DEVICE_OUT_EARPIECE;
    }

    /* A call always wins over the proximity engine: both need the codec
     * AIF1 and the earpiece chain. */
    adev_ultrasound_yield(adev, "a call");

    /* q6voice latches the RX/TX AFE ports when the CVP session starts (the
     * second substream open), so the voice path must be applied before the
     * PCMs are opened. */
    adev_apply_output_path(adev, get_voice_path(adev, adev->voice_devices));

    adev->voice_pcm_out = pcm_open(adev->card, device, PCM_OUT, &config);
    if (adev->voice_pcm_out == NULL || !pcm_is_ready(adev->voice_pcm_out)) {
        ALOGE("%s: cannot open %s playback: %s", __func__, frontend,
              adev->voice_pcm_out ? pcm_get_error(adev->voice_pcm_out) : "pcm_open failed");
        goto error;
    }
    adev->voice_pcm_in = pcm_open(adev->card, device, PCM_IN, &config);
    if (adev->voice_pcm_in == NULL || !pcm_is_ready(adev->voice_pcm_in)) {
        ALOGE("%s: cannot open %s capture: %s", __func__, frontend,
              adev->voice_pcm_in ? pcm_get_error(adev->voice_pcm_in) : "pcm_open failed");
        goto error;
    }

    /* pcm_open() only leaves the frontend in SETUP.  The AFE ports are
     * started by the DPCM backend prepare, which only runs from the frontend
     * prepare (SNDRV_PCM_IOCTL_PREPARE).  Nothing here ever reads or writes
     * the voice PCMs, so both directions must be prepared explicitly or
     * RX_CODEC_DMA_RX_0 / TX_CODEC_DMA_TX_3 never start and the DAPM
     * stream-start that powers the codec widgets never runs (silent call). */
    if (pcm_prepare(adev->voice_pcm_out) != 0 || pcm_prepare(adev->voice_pcm_in) != 0) {
        ALOGE("%s: cannot prepare %s PCMs (out: %s, in: %s)", __func__, frontend,
              pcm_get_error(adev->voice_pcm_out), pcm_get_error(adev->voice_pcm_in));
        goto error;
    }

    /* q6voice only starts the MVM/CVP path once both directions are open. */
    adev->voice_active = true;
    ALOGI("%s: voice session started (%s, pcm device %d, devices 0x%x)",
          __func__, frontend, device, adev->voice_devices);
    return 0;

error:
    if (adev->voice_pcm_in != NULL) {
        pcm_close(adev->voice_pcm_in);
        adev->voice_pcm_in = NULL;
    }
    if (adev->voice_pcm_out != NULL) {
        pcm_close(adev->voice_pcm_out);
        adev->voice_pcm_out = NULL;
    }
    /* Drop the voice path so the next normal stream re-applies its own. */
    if (adev->ar != NULL && adev->current_path[0] != '\0') {
        audio_route_reset_and_update_path(adev->ar, adev->current_path);
    }
    adev->current_path[0] = '\0';
    adev_ultrasound_resume(adev);
    return -ENODEV;
}

/* must be called with adev->lock held */
static void stop_voice_session(struct alsa_audio_device *adev) {
    if (adev->voice_pcm_in != NULL) {
        pcm_close(adev->voice_pcm_in);
        adev->voice_pcm_in = NULL;
    }
    if (adev->voice_pcm_out != NULL) {
        pcm_close(adev->voice_pcm_out);
        adev->voice_pcm_out = NULL;
    }
    if (!adev->voice_active) {
        return;
    }
    if (adev->ar != NULL && adev->current_path[0] != '\0') {
        audio_route_reset_and_update_path(adev->ar, adev->current_path);
    }
    adev->current_path[0] = '\0';
    adev->voice_active = false;
    adev->voice_devices = AUDIO_DEVICE_NONE;
    ALOGI("%s: voice session stopped", __func__);
    adev_ultrasound_resume(adev);
}

/*
 * Elliptic Labs ultrasound proximity bridge.
 *
 * The vendor sensor HAL (sensors.elliptic.so -> libultrasound.so) does not
 * program the mixer or the DSP itself: it connects to the audio HAL socket
 * that init declares for this service ("socket audio_hw_socket seqpacket
 * 0666 system system") and sends fixed 264-byte requests.  In 4.19 the
 * audio HAL (audio.primary.lito.so) was the only party that applied the
 * ultrasound mixer paths and ran the engine PCMs; this is the mainline
 * equivalent:
 *   - a request applies "ultrasound-input" (MultiMedia3 -> TX_CODEC_DMA_TX_4
 *     on the TX macro), "ultrasound-proximity" (engine mode) and
 *     "ultrasound-proximity-output" (RX_CODEC_DMA_RX_1 -> RX2 -> earpiece),
 *   - the HAL opens the engine PCMs: MultiMedia3 is bidirectional, so one
 *     PCM_OUT (chirp out of the earpiece) and one PCM_IN (echo from the
 *     microphone) both run at 96 kHz mono, and their frontend prepare is
 *     what starts the DPCM backends (see start_voice_session).
 *
 * Request layout (reverse engineered from the 4.19 blobs):
 *   u32 command, u32 argument/offset, payload[...]
 *     0x11: payload[0] = 0/1, stop/start the engine
 *     0x12: argument = length of the NUL-terminated parameter string at
 *           offset 8, forwarded to the HAL parameter parser (vsid, ...)
 *     0x13: refresh the dynamic route overlay.  4.19 only; the mainline
 *           libaudioroute has no overlay support, so it is a logged no-op.
 * Every message is answered with 2 bytes; the client treats the first byte
 * as success and retries up to three times otherwise.
 */
#define ULTRASOUND_CMD_ENABLE 0x11
#define ULTRASOUND_CMD_SET_PARAMETERS 0x12
#define ULTRASOUND_CMD_UPDATE_ROUTES 0x13

/* In the 4.19 vendor kernel both ultrasound backends are hostless
 * (SND_SOC_DAI_LINK_NO_HOST, kona.c "CDC_DMA Hostless_ULTRA" and
 * "TX3_CDC_DMA Hostless_ULTRA"): soc_new_pcm() sets hw_no_buffer, and
 * snd_pcm_pre_start() skips the "playback buffer has data" check, so the
 * vendor HAL could pcm_start() an empty playback stream.  Mainline 7.3 has
 * no no_host_mode, so snd_pcm_pre_start() returns -EPIPE on an empty
 * playback stream (ellfix4 on device).  Queue one period of silence before
 * starting, and keep both directions out of XRUN by using a stop threshold
 * no fill level can reach.  The DSP owns these streams; the host only uses
 * them to trigger the DPCM backends, and never reads or writes them again.
 * A start threshold above one period stops pcm_write() from auto-starting
 * the stream, so the explicit pcm_start() below is what runs the trigger. */
#define ULTRASOUND_START_THRESHOLD 0x7fffffffu /* above one period; no auto-start */
#define ULTRASOUND_STOP_THRESHOLD 0xffffffffu  /* below boundary; never XRUN */

static const int16_t ultrasound_silence[ULTRASOUND_PERIOD_SIZE];

/* must be called with adev->lock held */
static int adev_ultrasound_enable(struct alsa_audio_device *adev) {
    static const char *const paths[] = {
        PATH_ULTRASOUND_INPUT, PATH_ULTRASOUND_PROXIMITY, PATH_ULTRASOUND_OUTPUT,
    };
    struct pcm_config config = {
        .channels = 1,
        .rate = ULTRASOUND_CODEC_SAMPLING_RATE,
        .period_size = ULTRASOUND_PERIOD_SIZE,
        .period_count = ULTRASOUND_PERIOD_COUNT,
        .format = PCM_FORMAT_S16_LE,
        .start_threshold = ULTRASOUND_START_THRESHOLD,
        .stop_threshold = ULTRASOUND_STOP_THRESHOLD,
        .silence_threshold = 0,
        .avail_min = ULTRASOUND_PERIOD_SIZE,
    };
    int device;
    int device_in;
    size_t i;
    bool on_applied = false;

    if (adev->ultrasound_enabled) {
        return 0;
    }
    if (adev->ar == NULL) {
        return -ENODEV;
    }
    if (!mixer_control_exists(adev->mixer, "Ultrasound Enable")) {
        ALOGE("%s: Elliptic engine not loaded (no \"Ultrasound Enable\" control)",
              __func__);
        return -ENODEV;
    }
    /* The engine, CS calls and earpiece/headset playback all go through the
     * WCD9385 AIF1, and the engine needs it at 96 kHz while 4.19 could give
     * it the separate AIF2.  One AIF1 cannot carry two rates, so refuse
     * while the codec frontend is busy with a call, a microphone stream or
     * AIF1 playback instead of reconfiguring (and glitching) it. */
    if (adev->voice_active) {
        ALOGE("%s: refusing, a call owns the codec AIF1", __func__);
        return -EBUSY;
    }
    if (adev->capture_refs > 0) {
        ALOGE("%s: refusing, a microphone stream owns the codec AIF1", __func__);
        return -EBUSY;
    }
    if (adev->active_output != NULL &&
        output_uses_codec_aif1(adev->active_output->devices)) {
        ALOGE("%s: refusing, earpiece/headset playback owns the codec AIF1", __func__);
        return -EBUSY;
    }

    /* Playback runs on MultiMedia3.  Capture cannot share it: q6asm-dai
     * keeps one ASM session per frontend, so a second open reuses the
     * session already opened for write ("Audio Client already active") and
     * the DSP rejects the capture direction with ENOTREADY, failing prepare.
     * MultiMedia2 is the only other capture frontend and it is free because
     * the microphone streams above are refused while the engine runs. */
    device = find_voice_pcm_device(adev->card, "MultiMedia3");
    if (device < 0) {
        ALOGE("%s: MultiMedia3 frontend not found on card %d", __func__, adev->card);
        return -ENODEV;
    }
    device_in = find_voice_pcm_device(adev->card, "MultiMedia2");
    if (device_in < 0) {
        ALOGE("%s: MultiMedia2 frontend not found on card %d", __func__, adev->card);
        return -ENODEV;
    }

    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (audio_route_apply_path(adev->ar, paths[i]) != 0) {
            ALOGE("%s: failed to apply path \"%s\"", __func__, paths[i]);
            goto reset_paths;
        }
    }
    audio_route_update_mixer(adev->ar);

    adev->ultrasound_pcm_out = pcm_open(adev->card, device, PCM_OUT, &config);
    if (adev->ultrasound_pcm_out == NULL || !pcm_is_ready(adev->ultrasound_pcm_out)) {
        ALOGE("%s: cannot open ultrasound playback: %s", __func__,
              adev->ultrasound_pcm_out ? pcm_get_error(adev->ultrasound_pcm_out)
                                       : "pcm_open failed");
        goto error;
    }
    adev->ultrasound_pcm_in = pcm_open(adev->card, device_in, PCM_IN, &config);
    if (adev->ultrasound_pcm_in == NULL || !pcm_is_ready(adev->ultrasound_pcm_in)) {
        ALOGE("%s: cannot open ultrasound capture: %s", __func__,
              adev->ultrasound_pcm_in ? pcm_get_error(adev->ultrasound_pcm_in)
                                      : "pcm_open failed");
        goto error;
    }

    /* Only the frontend prepare starts the DPCM backends, and nothing ever
     * reads or writes these PCMs (the engine runs in the DSP), so both
     * directions must be prepared explicitly, exactly like the voice
     * frontend. */
    if (pcm_prepare(adev->ultrasound_pcm_out) != 0 ||
        pcm_prepare(adev->ultrasound_pcm_in) != 0) {
        ALOGE("%s: cannot prepare the ultrasound PCMs (out: %s, in: %s)", __func__,
              pcm_get_error(adev->ultrasound_pcm_out),
              pcm_get_error(adev->ultrasound_pcm_in));
        goto error;
    }

    /* The vendor HAL does not stop at pcm_prepare(): ultrasound_extn_start
     * (audio.primary.lito.so) runs start_tx then start_rx, and each does
     * pcm_open() followed by pcm_start().  Without the trigger the streams
     * stay PREPARED (trigger_time 0, hw_ptr 0) and the DSP never runs the
     * engine, which is what ellfix3 showed on device.  Playback (TX) first,
     * then capture (RX), as the vendor does.  The pseudo port is still
     * started last, unlike the vendor: it works on our kernel and keeps it
     * out of a torn-down DPCM path.
     *
     * Playback needs data before pcm_start() on 7.3 (see the threshold
     * comment above): queue one period of silence, which cannot auto-start
     * because the start threshold is higher.  Capture has no such check.
     * Start and report the directions separately so a failure names the
     * direction that actually failed. */
    if (pcm_write(adev->ultrasound_pcm_out, ultrasound_silence,
                  sizeof(ultrasound_silence)) != 0) {
        ALOGE("%s: cannot queue silence on the ultrasound playback PCM: %s",
              __func__, pcm_get_error(adev->ultrasound_pcm_out));
        goto error;
    }
    if (pcm_start(adev->ultrasound_pcm_out) != 0) {
        ALOGE("%s: cannot start the ultrasound playback PCM: %s", __func__,
              pcm_get_error(adev->ultrasound_pcm_out));
        goto error;
    }
    if (pcm_start(adev->ultrasound_pcm_in) != 0) {
        ALOGE("%s: cannot start the ultrasound capture PCM: %s", __func__,
              pcm_get_error(adev->ultrasound_pcm_in));
        goto error;
    }

    /* "Ultrasound Rx Port"=On starts AFE pseudo-port 0x8001, which makes
     * the DSP own the codec-DMA ports; the vendor only sets it through the
     * separate "ultrasound-on" path (mixer_paths_mtp.xml), never together
     * with "Ultrasound Enable".  Starting it before the frontends are
     * prepared leaves it running under a torn-down DPCM path, and the AFE
     * then stops answering every later command (0x12). */
    if (audio_route_apply_path(adev->ar, PATH_ULTRASOUND_ON) != 0) {
        ALOGE("%s: failed to apply path \"%s\"", __func__, PATH_ULTRASOUND_ON);
        goto error;
    }
    audio_route_update_mixer(adev->ar);
    on_applied = true;

    adev->ultrasound_enabled = true;
    ALOGI("%s: engine started (pcm device %d/%d)", __func__, device, device_in);
    return 0;

error:
    if (on_applied) {
        audio_route_reset_path(adev->ar, PATH_ULTRASOUND_ON);
        audio_route_update_mixer(adev->ar);
    }
    if (adev->ultrasound_pcm_in != NULL) {
        pcm_close(adev->ultrasound_pcm_in);
        adev->ultrasound_pcm_in = NULL;
    }
    if (adev->ultrasound_pcm_out != NULL) {
        pcm_close(adev->ultrasound_pcm_out);
        adev->ultrasound_pcm_out = NULL;
    }
reset_paths:
    for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        audio_route_reset_path(adev->ar, paths[i]);
    }
    audio_route_update_mixer(adev->ar);
    return -ENODEV;
}

/* must be called with adev->lock held */
static void adev_ultrasound_disable(struct alsa_audio_device *adev) {
    static const char *const paths[] = {
        PATH_ULTRASOUND_PROXIMITY, PATH_ULTRASOUND_OUTPUT,
    };
    size_t i;

    if (!adev->ultrasound_enabled && adev->ultrasound_pcm_in == NULL &&
        adev->ultrasound_pcm_out == NULL) {
        return;
    }
    /* Mirror the vendor teardown (audio.primary.lito.so): ramp the engine
     * down while both streams still run, stop the playback (TX) stream,
     * ramp down again, stop pseudo-port 0x8001 while the capture (RX)
     * stream still drains the engine data, then tear the route down and
     * close the capture stream last.  ellfix3 stopped the pseudo port
     * first, with both streams never started, and the DSP never answered
     * that stop (-110), wedging AFE service 4:4 for every later command. */
    if (adev->ar != NULL) {
        audio_route_apply_path(adev->ar, PATH_ULTRASOUND_RAMPDOWN);
        audio_route_update_mixer(adev->ar);
    }
    if (adev->ultrasound_pcm_out != NULL) {
        pcm_close(adev->ultrasound_pcm_out);
        adev->ultrasound_pcm_out = NULL;
    }
    if (adev->ar != NULL) {
        audio_route_reset_path(adev->ar, PATH_ULTRASOUND_OUTPUT);
        audio_route_apply_path(adev->ar, PATH_ULTRASOUND_RAMPDOWN);
        audio_route_update_mixer(adev->ar);
        audio_route_reset_path(adev->ar, PATH_ULTRASOUND_ON);
        audio_route_update_mixer(adev->ar);
        audio_route_reset_path(adev->ar, PATH_ULTRASOUND_INPUT);
        for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
            audio_route_reset_path(adev->ar, paths[i]);
        }
        audio_route_update_mixer(adev->ar);
        audio_route_reset_path(adev->ar, PATH_ULTRASOUND_RAMPDOWN);
    }
    if (adev->ultrasound_pcm_in != NULL) {
        pcm_close(adev->ultrasound_pcm_in);
        adev->ultrasound_pcm_in = NULL;
    }
    if (adev->ultrasound_enabled) {
        adev->ultrasound_enabled = false;
        ALOGI("%s: engine stopped", __func__);
    }
}

/*
 * The engine shares the codec AIF1 and the earpiece chain with calls,
 * microphone streams and earpiece/headset playback, and the mainline wcd938x
 * has no second AIF to give it.  Those always take priority: the engine is
 * stopped when one of them starts and restarted once the codec is free again,
 * as long as the sensor HAL still asks for it (ultrasound_requested).
 * Both must be called with adev->lock held.
 */
static void adev_ultrasound_yield(struct alsa_audio_device *adev, const char *owner) {
    if (!adev->ultrasound_enabled) {
        return;
    }
    ALOGI("%s: pausing the engine for %s", __func__, owner);
    adev_ultrasound_disable(adev);
}

static void adev_ultrasound_resume(struct alsa_audio_device *adev) {
    if (!adev->ultrasound_requested || adev->ultrasound_enabled) {
        return;
    }
    /* A device or VSID switch restarts the voice session (stop, then start)
     * while the mode stays IN_CALL; do not bounce the engine in between.
     * adev_set_mode() updates the mode before stopping the call. */
    if (adev->mode == AUDIO_MODE_IN_CALL) {
        return;
    }
    /* adev_ultrasound_enable() refuses (-EBUSY) while anything else still
     * owns AIF1; the next release retries. */
    if (adev_ultrasound_enable(adev) == 0) {
        ALOGI("%s: engine resumed", __func__);
    }
}

static void adev_ultrasound_handle_message(struct alsa_audio_device *adev,
                                           const uint8_t *msg, size_t len,
                                           uint8_t *reply) {
    uint32_t cmd;

    reply[0] = 0;
    reply[1] = 0;
    if (len < sizeof(cmd)) {
        ALOGW("%s: short message (%zu bytes)", __func__, len);
        return;
    }
    memcpy(&cmd, msg, sizeof(cmd));

    switch (cmd) {
    case ULTRASOUND_CMD_ENABLE: {
        bool enable;
        int ret;

        if (len < 9) {
            ALOGW("%s: enable message without payload", __func__);
            return;
        }
        enable = msg[8] != 0;
        pthread_mutex_lock(&adev->lock);
        adev->ultrasound_requested = enable;
        if (enable) {
            ret = adev_ultrasound_enable(adev);
        } else {
            adev_ultrasound_disable(adev);
            ret = 0;
        }
        pthread_mutex_unlock(&adev->lock);
        /* -EBUSY: a call, recording or earpiece playback owns AIF1.  The
         * request is kept and the engine starts once it is released, so
         * report success rather than make the client retry and give up. */
        ALOGI("%s: ultrasound %s -> %s", __func__, enable ? "enable" : "disable",
              ret == 0 ? "ok" : ret == -EBUSY ? "deferred" : "failed");
        if (ret == 0 || ret == -EBUSY) {
            reply[0] = 1;
        }
        break;
    }
    case ULTRASOUND_CMD_SET_PARAMETERS: {
        char params[ULTRASOUND_MSG_SIZE];
        uint32_t length;

        if (len < 9) {
            ALOGW("%s: parameter message without payload", __func__);
            return;
        }
        memcpy(&length, msg + 4, sizeof(length));
        if (length > len - 9) {
            length = len - 9;
        }
        memcpy(params, msg + 8, length);
        params[length] = '\0';
        ALOGI("%s: parameter request \"%s\"", __func__, params);
        adev_set_parameters(&adev->hw_device, params);
        reply[0] = 1;
        break;
    }
    case ULTRASOUND_CMD_UPDATE_ROUTES:
        ALOGI("%s: dynamic route overlay requested, not supported", __func__);
        reply[0] = 1;
        break;
    default:
        ALOGW("%s: unknown command 0x%x", __func__, cmd);
        reply[0] = 1;
        break;
    }
}

static void adev_ultrasound_server_loop(struct alsa_audio_device *adev) {
    int clients[ULTRASOUND_MAX_CLIENTS];
    struct pollfd fds[2 + ULTRASOUND_MAX_CLIENTS];
    int slots[2 + ULTRASOUND_MAX_CLIENTS];
    int i;

    for (i = 0; i < ULTRASOUND_MAX_CLIENTS; i++) {
        clients[i] = -1;
    }

    while (1) {
        int nfds = 0, ret;

        /* [0] listen socket, [1] shutdown pipe, [2..] clients.  Closed
         * client slots stay in the array; poll() ignores fd -1. */
        fds[nfds].fd = adev->ultrasound_listen_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        slots[nfds++] = -1;
        fds[nfds].fd = adev->ultrasound_wakeup_fd[0];
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        slots[nfds++] = -2;
        for (i = 0; i < ULTRASOUND_MAX_CLIENTS; i++) {
            fds[nfds].fd = clients[i];
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            slots[nfds++] = i;
        }

        ret = poll(fds, nfds, -1);
        if (ret < 0) {
            if (errno == EINTR) {
                continue;
            }
            ALOGE("%s: poll failed: %s", __func__, strerror(errno));
            break;
        }
        if (fds[1].revents != 0) {
            break;
        }
        if ((fds[0].revents & POLLIN) != 0) {
            int fd = accept(adev->ultrasound_listen_fd, NULL, NULL);
            int slot = -1;

            if (fd < 0) {
                ALOGE("%s: accept failed: %s", __func__, strerror(errno));
            } else {
                for (i = 0; i < ULTRASOUND_MAX_CLIENTS; i++) {
                    if (clients[i] < 0) {
                        slot = i;
                        break;
                    }
                }
                if (slot < 0) {
                    ALOGE("%s: no free client slot, refusing connection", __func__);
                    close(fd);
                } else {
                    clients[slot] = fd;
                    ALOGI("%s: sensor HAL connected (slot %d)", __func__, slot);
                }
            }
        }
        for (i = 2; i < nfds; i++) {
            uint8_t msg[ULTRASOUND_MSG_SIZE + 1];
            uint8_t reply[2];
            int slot = slots[i];
            ssize_t n;

            if (clients[slot] < 0 || fds[i].revents == 0) {
                continue;
            }
            n = recv(clients[slot], msg, sizeof(msg), 0);
            if (n <= 0) {
                bool any_left = false;

                ALOGI("%s: sensor HAL disconnected (slot %d)", __func__, slot);
                close(clients[slot]);
                clients[slot] = -1;
                for (int c = 0; c < ULTRASOUND_MAX_CLIENTS; c++) {
                    any_left |= clients[c] >= 0;
                }
                if (!any_left) {
                    /* Nobody can consume the engine output anymore, and a
                     * paused request must not be resumed for a dead client. */
                    pthread_mutex_lock(&adev->lock);
                    adev->ultrasound_requested = false;
                    adev_ultrasound_disable(adev);
                    pthread_mutex_unlock(&adev->lock);
                }
                continue;
            }
            adev_ultrasound_handle_message(adev, msg, (size_t)n, reply);
            if (send(clients[slot], reply, sizeof(reply), MSG_NOSIGNAL) !=
                    (ssize_t)sizeof(reply)) {
                ALOGW("%s: cannot send reply: %s", __func__, strerror(errno));
            }
        }
    }

    for (i = 0; i < ULTRASOUND_MAX_CLIENTS; i++) {
        if (clients[i] >= 0) {
            close(clients[i]);
        }
    }
}

static void *adev_ultrasound_server_thread(void *arg) {
    adev_ultrasound_server_loop((struct alsa_audio_device *)arg);
    return NULL;
}

static void adev_ultrasound_server_start(struct alsa_audio_device *adev) {
    int fd = android_get_control_socket(ULTRASOUND_SOCKET_NAME);

    if (fd < 0) {
        ALOGE("%s: init did not pass \"%s\" (%s), ultrasound disabled", __func__,
              ULTRASOUND_SOCKET_NAME, strerror(errno));
        return;
    }
    /* init creates the socket node; the service only has to listen on it. */
    if (listen(fd, ULTRASOUND_MAX_CLIENTS + 1) != 0) {
        ALOGE("%s: listen on \"%s\" failed: %s", __func__, ULTRASOUND_SOCKET_NAME,
              strerror(errno));
        close(fd);
        return;
    }
    if (pipe(adev->ultrasound_wakeup_fd) != 0) {
        ALOGE("%s: pipe failed: %s", __func__, strerror(errno));
        close(fd);
        return;
    }
    adev->ultrasound_listen_fd = fd;
    if (pthread_create(&adev->ultrasound_thread, NULL, adev_ultrasound_server_thread,
                       adev) != 0) {
        ALOGE("%s: cannot start the server thread", __func__);
        close(adev->ultrasound_wakeup_fd[0]);
        close(adev->ultrasound_wakeup_fd[1]);
        adev->ultrasound_wakeup_fd[0] = adev->ultrasound_wakeup_fd[1] = -1;
        close(fd);
        adev->ultrasound_listen_fd = -1;
        return;
    }
    adev->ultrasound_thread_started = true;
    ALOGI("%s: serving \"%s\"", __func__, ULTRASOUND_SOCKET_NAME);
}

static void adev_ultrasound_server_stop(struct alsa_audio_device *adev) {
    char c = 0;

    if (adev->ultrasound_thread_started) {
        if (write(adev->ultrasound_wakeup_fd[1], &c, 1) < 0) {
            ALOGW("%s: cannot wake the server thread: %s", __func__, strerror(errno));
        }
        pthread_join(adev->ultrasound_thread, NULL);
        adev->ultrasound_thread_started = false;
        close(adev->ultrasound_listen_fd);
        adev->ultrasound_listen_fd = -1;
        close(adev->ultrasound_wakeup_fd[0]);
        close(adev->ultrasound_wakeup_fd[1]);
        adev->ultrasound_wakeup_fd[0] = adev->ultrasound_wakeup_fd[1] = -1;
    }
    pthread_mutex_lock(&adev->lock);
    /* No client is left: nothing may restart the engine during teardown. */
    adev->ultrasound_requested = false;
    adev_ultrasound_disable(adev);
    pthread_mutex_unlock(&adev->lock);
}

/* must be called with adev->lock held */
static void adev_update_voice_device(struct alsa_audio_device *adev,
                                     audio_devices_t devices) {
    if (!is_voice_output_device(devices) || adev->voice_devices == devices) {
        return;
    }
    adev->voice_devices = devices;
    if (adev->voice_active) {
        /* The running CVP session keeps the ports it was started with, so
         * reprogram them by restarting the session on the new device. */
        stop_voice_session(adev);
        adev->voice_devices = devices;
        start_voice_session(adev);
    }
}

static void timestamp_adjust(struct timespec* ts, ssize_t frames, uint32_t sampling_rate) {
    /* This function assumes the adjustment (in nsec) is less than the max value of long,
     * which for 32-bit long this is 2^31 * 1e-9 seconds, slightly over 2 seconds.
     * For 64-bit long it is  9e+9 seconds. */
    long adj_nsec = (frames / (float) sampling_rate) * 1E9L;
    ts->tv_nsec += adj_nsec;
    while (ts->tv_nsec > 1E9L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1E9L;
    }
    if (ts->tv_nsec < 0) {
        ts->tv_sec--;
        ts->tv_nsec += 1E9L;
    }
}

/* Helper function to get PCM hardware timestamp.
 * Only the field 'timestamp' of argument 'ts' is updated. */
static int get_pcm_timestamp(struct pcm* pcm, uint32_t sample_rate, struct aec_info* info,
                             bool isOutput) {
    int ret = 0;
    if (pcm_get_htimestamp(pcm, &info->available, &info->timestamp) < 0) {
        ALOGE("Error getting PCM timestamp!");
        info->timestamp.tv_sec = 0;
        info->timestamp.tv_nsec = 0;
        return -EINVAL;
    }
    ssize_t frames;
    if (isOutput) {
        frames = pcm_get_buffer_size(pcm) - info->available;
    } else {
        frames = -info->available; /* rewind timestamp */
    }
    timestamp_adjust(&info->timestamp, frames, sample_rate);
    return ret;
}

static int read_filter_from_file(const char* filename, int16_t* filter, int max_length) {
    FILE* fp = fopen(filename, "r");
    if (fp == NULL) {
        ALOGI("%s: File %s not found.", __func__, filename);
        return 0;
    }
    int num_taps = 0;
    char* line = NULL;
    size_t len = 0;
    while (!feof(fp)) {
        size_t size = getline(&line, &len, fp);
        if ((line[0] == '#') || (size < 2)) {
            continue;
        }
        int n = sscanf(line, "%" SCNd16 "\n", &filter[num_taps++]);
        if (n < 1) {
            ALOGE("Could not find coefficient %d! Exiting...", num_taps - 1);
            return 0;
        }
        ALOGV("Coeff %d : %" PRId16, num_taps, filter[num_taps - 1]);
        if (num_taps == max_length) {
            ALOGI("%s: max tap length %d reached.", __func__, max_length);
            break;
        }
    }
    free(line);
    fclose(fp);
    return num_taps;
}

static void out_set_eq(struct alsa_stream_out* out) {
    out->speaker_eq = NULL;
    int16_t* speaker_eq_coeffs = (int16_t*)calloc(SPEAKER_MAX_EQ_LENGTH, sizeof(int16_t));
    if (speaker_eq_coeffs == NULL) {
        ALOGE("%s: Failed to allocate speaker EQ", __func__);
        return;
    }
    int num_taps = read_filter_from_file(SPEAKER_EQ_FILE, speaker_eq_coeffs, SPEAKER_MAX_EQ_LENGTH);
    if (num_taps == 0) {
        ALOGI("%s: Empty filter file or 0 taps set.", __func__);
        free(speaker_eq_coeffs);
        return;
    }
    out->speaker_eq = fir_init(
            out->config.channels, FIR_SINGLE_FILTER, num_taps,
            out_get_buffer_size(&out->stream.common) / out->config.channels / sizeof(int16_t),
            speaker_eq_coeffs);
    free(speaker_eq_coeffs);
}

/* must be called with hw device and output stream mutexes locked */
static int start_output_stream(struct alsa_stream_out *out)
{
    struct alsa_audio_device *adev = out->dev;

    /* default to low power: will be corrected in out_write if necessary before first write to
     * tinyalsa.
     */
    out->write_threshold = PLAYBACK_PERIOD_COUNT * PLAYBACK_PERIOD_SIZE;
    out->config.start_threshold = PLAYBACK_PERIOD_START_THRESHOLD * PLAYBACK_PERIOD_SIZE;
    out->config.avail_min = PLAYBACK_PERIOD_SIZE;
    out->unavailable = true;
    unsigned int pcm_retry_count = PCM_OPEN_RETRIES;
    int out_port = get_audio_output_port(out->devices);
    int out_card = get_audio_card(PCM_OUT, out_port);

    /* Route MultiMedia1 to the current output device (speaker/earpiece/
     * headphones).  During a CS call the voice path owns the mixer. */
    if (!adev->voice_active) {
        if (output_uses_codec_aif1(out->devices)) {
            adev_ultrasound_yield(adev, "earpiece/headset playback");
        }
        adev_apply_output_path(adev, get_output_path(out->devices));
    }

    while (1) {
        out->pcm = pcm_open(out_card, out_port, PCM_OUT | PCM_MONOTONIC, &out->config);
        if ((out->pcm != NULL) && pcm_is_ready(out->pcm)) {
            break;
        } else {
            ALOGE("cannot open pcm_out driver: %s", pcm_get_error(out->pcm));
            if (out->pcm != NULL) {
                pcm_close(out->pcm);
                out->pcm = NULL;
            }
            /* First failure: the cached route may be stale (e.g. the
             * backend was disabled by a voice/session switch).  Force it
             * back before spending the remaining retries. */
            if (pcm_retry_count == PCM_OPEN_RETRIES && !adev->voice_active) {
                adev_force_output_path(adev);
            }
            if (--pcm_retry_count == 0) {
                ALOGE("Failed to open pcm_out after %d tries", PCM_OPEN_RETRIES);
                return -ENODEV;
            }
            usleep(PCM_OPEN_WAIT_TIME_MS * 1000);
        }
    }
    out->unavailable = false;
    adev->active_output = out;
    return 0;
}

static uint32_t out_get_sample_rate(const struct audio_stream *stream)
{
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    return out->config.rate;
}

static int out_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    ALOGV("out_set_sample_rate: %d", 0);
    return -ENOSYS;
}

static size_t out_get_buffer_size(const struct audio_stream *stream)
{
    ALOGV("out_get_buffer_size: %d", 4096);

    /* return the closest majoring multiple of 16 frames, as
     * audioflinger expects audio buffers to be a multiple of 16 frames */
    size_t size = PLAYBACK_PERIOD_SIZE;
    size = ((size + 15) / 16) * 16;
    return size * audio_stream_out_frame_size((struct audio_stream_out *)stream);
}

static audio_channel_mask_t out_get_channels(const struct audio_stream *stream)
{
    ALOGV("out_get_channels");
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    return audio_channel_out_mask_from_count(out->config.channels);
}

static audio_format_t out_get_format(const struct audio_stream *stream)
{
    ALOGV("out_get_format");
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    return audio_format_from_pcm_format(out->config.format);
}

static int out_set_format(struct audio_stream *stream, audio_format_t format)
{
    ALOGV("out_set_format: %d",format);
    return -ENOSYS;
}

static int do_output_standby(struct alsa_stream_out *out)
{
    struct alsa_audio_device *adev = out->dev;

    fir_reset(out->speaker_eq);

    if (!out->standby) {
        pcm_close(out->pcm);
        out->pcm = NULL;
        adev->active_output = NULL;
        out->standby = 1;
        adev_ultrasound_resume(adev);
    }
    aec_set_spk_running(adev->aec, false);
    return 0;
}

static int out_standby(struct audio_stream *stream)
{
    ALOGV("out_standby");
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    int status;

    pthread_mutex_lock(&out->dev->lock);
    pthread_mutex_lock(&out->lock);
    status = do_output_standby(out);
    pthread_mutex_unlock(&out->lock);
    pthread_mutex_unlock(&out->dev->lock);
    return status;
}

static int out_dump(const struct audio_stream *stream, int fd)
{
    ALOGV("out_dump");
    return 0;
}

static int out_set_parameters(struct audio_stream *stream, const char *kvpairs)
{
    ALOGV("out_set_parameters");
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    struct alsa_audio_device *adev = out->dev;
    struct str_parms *parms;
    char value[32];
    int ret, val = 0;

    parms = str_parms_create_str(kvpairs);

    ret = str_parms_get_str(parms, AUDIO_PARAMETER_STREAM_ROUTING, value, sizeof(value));
    if (ret >= 0) {
        val = atoi(value);
        pthread_mutex_lock(&adev->lock);
        pthread_mutex_lock(&out->lock);
        if (((out->devices & AUDIO_DEVICE_OUT_ALL) != val) && (val != 0)) {
            out->devices &= ~AUDIO_DEVICE_OUT_ALL;
            out->devices |= val;
            if (adev->mode == AUDIO_MODE_IN_CALL) {
                adev_update_voice_device(adev, out->devices);
            } else if (!adev->voice_active) {
                /* Applying an earpiece/headset path rewrites the EAR chain
                 * the engine plays through, even with the stream in
                 * standby. */
                bool aif1 = output_uses_codec_aif1(out->devices);

                if (aif1) {
                    adev_ultrasound_yield(adev, "earpiece/headset playback");
                }
                adev_apply_output_path(adev, get_output_path(out->devices));
                if (!aif1) {
                    adev_ultrasound_resume(adev);
                }
            }
        }
        pthread_mutex_unlock(&out->lock);
        pthread_mutex_unlock(&adev->lock);
    }

    str_parms_destroy(parms);
    return 0;
}

static char * out_get_parameters(const struct audio_stream *stream, const char *keys)
{
    ALOGV("out_get_parameters");
    return strdup("");
}

static uint32_t out_get_latency(const struct audio_stream_out *stream)
{
    ALOGV("out_get_latency");
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    return (PLAYBACK_PERIOD_SIZE * PLAYBACK_PERIOD_COUNT * 1000) / out->config.rate;
}

static int out_set_volume(struct audio_stream_out *stream, float left,
        float right)
{
    ALOGV("out_set_volume: Left:%f Right:%f", left, right);
    return -ENOSYS;
}

static ssize_t out_write(struct audio_stream_out *stream, const void* buffer,
        size_t bytes)
{
    int ret;
    struct alsa_stream_out *out = (struct alsa_stream_out *)stream;
    struct alsa_audio_device *adev = out->dev;
    size_t frame_size = audio_stream_out_frame_size(stream);
    size_t out_frames = bytes / frame_size;

    ALOGV("%s: devices: %d, bytes %zu", __func__, out->devices, bytes);

    /* acquiring hw device mutex systematically is useful if a low priority thread is waiting
     * on the output stream mutex - e.g. executing select_mode() while holding the hw device
     * mutex
     */
    pthread_mutex_lock(&adev->lock);
    pthread_mutex_lock(&out->lock);
    if (out->standby) {
        ret = start_output_stream(out);
        if (ret != 0) {
            pthread_mutex_unlock(&adev->lock);
            ALOGE("%s: start_output_stream failed (%d), dropping %zu bytes",
                  __func__, ret, bytes);
            goto exit;
        }
        out->standby = 0;
        aec_set_spk_running(adev->aec, true);
    }

    pthread_mutex_unlock(&adev->lock);

    if (out->speaker_eq != NULL) {
        fir_process_interleaved(out->speaker_eq, (int16_t*)buffer, (int16_t*)buffer, out_frames);
    }

    ret = pcm_write(out->pcm, buffer, out_frames * frame_size);
    if (ret == 0) {
        out->frames_written += out_frames;

        struct aec_info info;
        get_pcm_timestamp(out->pcm, out->config.rate, &info, true /*isOutput*/);
        out->timestamp = info.timestamp;
        info.bytes = out_frames * frame_size;
        int aec_ret = write_to_reference_fifo(adev->aec, (void *)buffer, &info);
        if (aec_ret) {
            ALOGE("AEC: Write to speaker loopback FIFO failed!");
        }
    }

exit:
    pthread_mutex_unlock(&out->lock);

    if (ret != 0) {
        usleep((int64_t)bytes * 1000000 / audio_stream_out_frame_size(stream) /
                out_get_sample_rate(&stream->common));
        /* Propagate the failure instead of pretending the write succeeded.
         * AudioFlinger then puts the stream back into standby and retries
         * the open, so a failed route (e.g. the DSP could not start the
         * output port) becomes a logged, recoverable error instead of
         * silent playback. */
        return ret;
    }

    return bytes;
}

static int out_get_render_position(const struct audio_stream_out *stream,
        uint32_t *dsp_frames)
{
    ALOGV("out_get_render_position: dsp_frames: %p", dsp_frames);
    return -ENOSYS;
}

static int out_get_presentation_position(const struct audio_stream_out *stream,
                                   uint64_t *frames, struct timespec *timestamp)
{
    if (stream == NULL || frames == NULL || timestamp == NULL) {
        return -EINVAL;
    }
    struct alsa_stream_out* out = (struct alsa_stream_out*)stream;

    *frames = out->frames_written;
    *timestamp = out->timestamp;
    ALOGV("%s: frames: %" PRIu64 ", timestamp (nsec): %" PRIu64, __func__, *frames,
          audio_utils_ns_from_timespec(timestamp));

    return 0;
}


static int out_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    ALOGV("out_add_audio_effect: %p", effect);
    return 0;
}

static int out_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    ALOGV("out_remove_audio_effect: %p", effect);
    return 0;
}

static int out_get_next_write_timestamp(const struct audio_stream_out *stream,
        int64_t *timestamp)
{
    *timestamp = 0;
    ALOGV("out_get_next_write_timestamp: %ld", (long int)(*timestamp));
    return -ENOSYS;
}

/** audio_stream_in implementation **/

/* must be called with hw device and input stream mutexes locked */
static int start_input_stream(struct alsa_stream_in *in)
{
    struct alsa_audio_device *adev = in->dev;
    in->unavailable = true;
    unsigned int pcm_retry_count = PCM_OPEN_RETRIES;
    int in_card = get_audio_card(PCM_IN, PORT_MULTIMEDIA2);

    /* Built-in mic: TX macro DEC0 -> ADC1 -> WCD9385 AMIC1. */
    adev_apply_capture_path(adev);

    while (1) {
        in->pcm = pcm_open(in_card, PORT_MULTIMEDIA2, PCM_IN | PCM_MONOTONIC, &in->config);
        if ((in->pcm != NULL) && pcm_is_ready(in->pcm)) {
            break;
        } else {
            ALOGE("cannot open pcm_in driver: %s", pcm_get_error(in->pcm));
            if (in->pcm != NULL) {
                pcm_close(in->pcm);
                in->pcm = NULL;
            }
            if (pcm_retry_count == PCM_OPEN_RETRIES) {
                adev_force_capture_path(adev);
            }
            if (--pcm_retry_count == 0) {
                ALOGE("Failed to open pcm_in after %d tries", PCM_OPEN_RETRIES);
                /* The stream stays in standby: release the route reference. */
                adev_reset_capture_path(adev);
                return -ENODEV;
            }
            usleep(PCM_OPEN_WAIT_TIME_MS * 1000);
        }
    }
    in->unavailable = false;
    adev->active_input = in;
    return 0;
}

static void get_mic_characteristics(struct audio_microphone_characteristic_t* mic_data,
                                    size_t* mic_count) {
    *mic_count = 1;
    memset(mic_data, 0, sizeof(struct audio_microphone_characteristic_t));
    strlcpy(mic_data->device_id, "builtin_mic", AUDIO_MICROPHONE_ID_MAX_LEN - 1);
    strlcpy(mic_data->address, "top", AUDIO_DEVICE_MAX_ADDRESS_LEN - 1);
    memset(mic_data->channel_mapping, AUDIO_MICROPHONE_CHANNEL_MAPPING_UNUSED,
           sizeof(mic_data->channel_mapping));
    mic_data->device = AUDIO_DEVICE_IN_BUILTIN_MIC;
    mic_data->sensitivity = -37.0;
    mic_data->max_spl = AUDIO_MICROPHONE_SPL_UNKNOWN;
    mic_data->min_spl = AUDIO_MICROPHONE_SPL_UNKNOWN;
    mic_data->orientation.x = 0.0f;
    mic_data->orientation.y = 0.0f;
    mic_data->orientation.z = 0.0f;
    mic_data->geometric_location.x = AUDIO_MICROPHONE_COORDINATE_UNKNOWN;
    mic_data->geometric_location.y = AUDIO_MICROPHONE_COORDINATE_UNKNOWN;
    mic_data->geometric_location.z = AUDIO_MICROPHONE_COORDINATE_UNKNOWN;
}

static uint32_t in_get_sample_rate(const struct audio_stream *stream)
{
    struct alsa_stream_in *in = (struct alsa_stream_in *)stream;
    return in->config.rate;
}

static int in_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    ALOGV("in_set_sample_rate: %d", rate);
    return -ENOSYS;
}

static size_t get_input_buffer_size(size_t frames, audio_format_t format,
                                    audio_channel_mask_t channel_mask) {
    /* return the closest majoring multiple of 16 frames, as
     * audioflinger expects audio buffers to be a multiple of 16 frames */
    frames = ((frames + 15) / 16) * 16;
    size_t bytes_per_frame = audio_channel_count_from_in_mask(channel_mask) *
                            audio_bytes_per_sample(format);
    size_t buffer_size = frames * bytes_per_frame;
    return buffer_size;
}

static audio_channel_mask_t in_get_channels(const struct audio_stream *stream)
{
    struct alsa_stream_in *in = (struct alsa_stream_in *)stream;
    ALOGV("in_get_channels: %d", in->config.channels);
    return audio_channel_in_mask_from_count(in->config.channels);
}

static audio_format_t in_get_format(const struct audio_stream *stream)
{
    struct alsa_stream_in *in = (struct alsa_stream_in *)stream;
    ALOGV("in_get_format: %d", in->config.format);
    return audio_format_from_pcm_format(in->config.format);
}

static int in_set_format(struct audio_stream *stream, audio_format_t format)
{
    return -ENOSYS;
}

static size_t in_get_buffer_size(const struct audio_stream *stream)
{
    struct alsa_stream_in* in = (struct alsa_stream_in*)stream;
    size_t frames = CAPTURE_PERIOD_SIZE;
    if (in->source == AUDIO_SOURCE_ECHO_REFERENCE) {
        frames = CAPTURE_PERIOD_SIZE * PLAYBACK_CODEC_SAMPLING_RATE / CAPTURE_CODEC_SAMPLING_RATE;
    }

    size_t buffer_size =
            get_input_buffer_size(frames, stream->get_format(stream), stream->get_channels(stream));
    ALOGV("in_get_buffer_size: %zu", buffer_size);
    return buffer_size;
}

static int in_get_active_microphones(const struct audio_stream_in* stream,
                                     struct audio_microphone_characteristic_t* mic_array,
                                     size_t* mic_count) {
    ALOGV("in_get_active_microphones");
    if ((mic_array == NULL) || (mic_count == NULL)) {
        return -EINVAL;
    }
    struct alsa_stream_in* in = (struct alsa_stream_in*)stream;
    struct audio_hw_device* dev = (struct audio_hw_device*)in->dev;
    bool mic_muted = false;
    adev_get_mic_mute(dev, &mic_muted);
    if ((in->source == AUDIO_SOURCE_ECHO_REFERENCE) || mic_muted) {
        *mic_count = 0;
        return 0;
    }
    adev_get_microphones(dev, mic_array, mic_count);
    return 0;
}

static int do_input_standby(struct alsa_stream_in *in)
{
    struct alsa_audio_device *adev = in->dev;

    if (!in->standby) {
        pcm_close(in->pcm);
        in->pcm = NULL;
        adev->active_input = NULL;
        in->standby = true;
        /* Drop this stream's capture route reference exactly once, on the
         * active -> standby transition (pairs with start_input_stream()). */
        adev_reset_capture_path(adev);
    }
    return 0;
}

static int in_standby(struct audio_stream *stream)
{
    struct alsa_stream_in *in = (struct alsa_stream_in *)stream;
    int status;

    pthread_mutex_lock(&in->lock);
    pthread_mutex_lock(&in->dev->lock);
    status = do_input_standby(in);
    pthread_mutex_unlock(&in->dev->lock);
    pthread_mutex_unlock(&in->lock);
    return status;
}

static int in_dump(const struct audio_stream *stream, int fd)
{
    struct alsa_stream_in* in = (struct alsa_stream_in*)stream;
    if (in->source == AUDIO_SOURCE_ECHO_REFERENCE) {
        return 0;
    }

    struct audio_microphone_characteristic_t mic_array[AUDIO_MICROPHONE_MAX_COUNT];
    size_t mic_count;

    get_mic_characteristics(mic_array, &mic_count);

    dprintf(fd, "  Microphone count: %zd\n", mic_count);
    size_t idx;
    for (idx = 0; idx < mic_count; idx++) {
        dprintf(fd, "  Microphone: %zd\n", idx);
        dprintf(fd, "    Address: %s\n", mic_array[idx].address);
        dprintf(fd, "    Device: %d\n", mic_array[idx].device);
        dprintf(fd, "    Sensitivity (dB): %.2f\n", mic_array[idx].sensitivity);
    }

    return 0;
}

static int in_set_parameters(struct audio_stream *stream, const char *kvpairs)
{
    return 0;
}

static char * in_get_parameters(const struct audio_stream *stream,
        const char *keys)
{
    return strdup("");
}

static int in_set_gain(struct audio_stream_in *stream, float gain)
{
    return 0;
}

static ssize_t in_read(struct audio_stream_in *stream, void* buffer,
        size_t bytes)
{
    int ret;
    struct alsa_stream_in *in = (struct alsa_stream_in *)stream;
    struct alsa_audio_device *adev = in->dev;
    size_t frame_size = audio_stream_in_frame_size(stream);
    size_t in_frames = bytes / frame_size;

    ALOGV("in_read: stream: %d, bytes %zu", in->source, bytes);

    /* Special handling for Echo Reference: simply get the reference from FIFO.
     * The format and sample rate should be specified by arguments to adev_open_input_stream. */
    if (in->source == AUDIO_SOURCE_ECHO_REFERENCE) {
        struct aec_info info;
        info.bytes = bytes;

        const uint64_t time_increment_nsec = (uint64_t)bytes * NANOS_PER_SECOND /
                                             audio_stream_in_frame_size(stream) /
                                             in_get_sample_rate(&stream->common);
        if (!aec_get_spk_running(adev->aec)) {
            if (in->timestamp_nsec == 0) {
                struct timespec now;
                clock_gettime(CLOCK_MONOTONIC, &now);
                const uint64_t timestamp_nsec = audio_utils_ns_from_timespec(&now);
                in->timestamp_nsec = timestamp_nsec;
            } else {
                in->timestamp_nsec += time_increment_nsec;
            }
            memset(buffer, 0, bytes);
            const uint64_t time_increment_usec = time_increment_nsec / 1000;
            usleep(time_increment_usec);
        } else {
            int ref_ret = get_reference_samples(adev->aec, buffer, &info);
            if ((ref_ret) || (info.timestamp_usec == 0)) {
                memset(buffer, 0, bytes);
                in->timestamp_nsec += time_increment_nsec;
            } else {
                in->timestamp_nsec = 1000 * info.timestamp_usec;
            }
        }
        in->frames_read += in_frames;

#if DEBUG_AEC
        FILE* fp_ref = fopen("/data/local/traces/aec_ref.pcm", "a+");
        if (fp_ref) {
            fwrite((char*)buffer, 1, bytes, fp_ref);
            fclose(fp_ref);
        } else {
            ALOGE("AEC debug: Could not open file aec_ref.pcm!");
        }
        FILE* fp_ref_ts = fopen("/data/local/traces/aec_ref_timestamps.txt", "a+");
        if (fp_ref_ts) {
            fprintf(fp_ref_ts, "%" PRIu64 "\n", in->timestamp_nsec);
            fclose(fp_ref_ts);
        } else {
            ALOGE("AEC debug: Could not open file aec_ref_timestamps.txt!");
        }
#endif
        return info.bytes;
    }

    /* Microphone input stream read */

    /* acquiring hw device mutex systematically is useful if a low priority thread is waiting
     * on the input stream mutex - e.g. executing select_mode() while holding the hw device
     * mutex
     */
    pthread_mutex_lock(&in->lock);
    pthread_mutex_lock(&adev->lock);
    if (in->standby) {
        ret = start_input_stream(in);
        if (ret != 0) {
            pthread_mutex_unlock(&adev->lock);
            ALOGE("start_input_stream failed with code %d", ret);
            goto exit;
        }
        in->standby = false;
    }

    pthread_mutex_unlock(&adev->lock);

    ret = pcm_read(in->pcm, buffer, in_frames * frame_size);
    struct aec_info info;
    get_pcm_timestamp(in->pcm, in->config.rate, &info, false /*isOutput*/);
    if (ret == 0) {
        in->frames_read += in_frames;
        in->timestamp_nsec = audio_utils_ns_from_timespec(&info.timestamp);
    }
    else {
        ALOGE("pcm_read failed with code %d", ret);
    }

exit:
    pthread_mutex_unlock(&in->lock);

    bool mic_muted = false;
    adev_get_mic_mute((struct audio_hw_device*)adev, &mic_muted);
    if (mic_muted) {
        memset(buffer, 0, bytes);
    }

    if (ret != 0) {
        usleep((int64_t)bytes * 1000000 / audio_stream_in_frame_size(stream) /
                in_get_sample_rate(&stream->common));
    } else {
        /* Process AEC if available */
        /* TODO move to a separate thread */
        if (!mic_muted) {
            info.bytes = bytes;
            int aec_ret = process_aec(adev->aec, buffer, &info);
            if (aec_ret) {
                ALOGE("process_aec returned error code %d", aec_ret);
            }
        }
    }

#if DEBUG_AEC && !defined(AEC_HAL)
    FILE* fp_in = fopen("/data/local/traces/aec_in.pcm", "a+");
    if (fp_in) {
        fwrite((char*)buffer, 1, bytes, fp_in);
        fclose(fp_in);
    } else {
        ALOGE("AEC debug: Could not open file aec_in.pcm!");
    }
    FILE* fp_mic_ts = fopen("/data/local/traces/aec_in_timestamps.txt", "a+");
    if (fp_mic_ts) {
        fprintf(fp_mic_ts, "%" PRIu64 "\n", in->timestamp_nsec);
        fclose(fp_mic_ts);
    } else {
        ALOGE("AEC debug: Could not open file aec_in_timestamps.txt!");
    }
#endif

    return bytes;
}

static int in_get_capture_position(const struct audio_stream_in* stream, int64_t* frames,
                                   int64_t* time) {
    if (stream == NULL || frames == NULL || time == NULL) {
        return -EINVAL;
    }
    struct alsa_stream_in* in = (struct alsa_stream_in*)stream;

    *frames = in->frames_read;
    *time = in->timestamp_nsec;
    ALOGV("%s: source: %d, timestamp (nsec): %" PRIu64, __func__, in->source, *time);

    return 0;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in *stream)
{
    return 0;
}

static int in_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int in_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    return 0;
}

static int adev_open_output_stream(struct audio_hw_device *dev,
        audio_io_handle_t handle,
        audio_devices_t devices,
        audio_output_flags_t flags,
        struct audio_config *config,
        struct audio_stream_out **stream_out,
        const char *address __unused)
{
    ALOGV("adev_open_output_stream...");

    struct alsa_audio_device *ladev = (struct alsa_audio_device *)dev;
    int out_port = get_audio_output_port(devices);
    int out_card = get_audio_card(PCM_OUT, out_port);
    if (out_card < 0) {
        return -ENOSYS;
    }

    struct alsa_stream_out* out =
            (struct alsa_stream_out*)calloc(1, sizeof(struct alsa_stream_out));
    if (!out) {
        return -ENOMEM;
    }

    out->stream.common.get_sample_rate = out_get_sample_rate;
    out->stream.common.set_sample_rate = out_set_sample_rate;
    out->stream.common.get_buffer_size = out_get_buffer_size;
    out->stream.common.get_channels = out_get_channels;
    out->stream.common.get_format = out_get_format;
    out->stream.common.set_format = out_set_format;
    out->stream.common.standby = out_standby;
    out->stream.common.dump = out_dump;
    out->stream.common.set_parameters = out_set_parameters;
    out->stream.common.get_parameters = out_get_parameters;
    out->stream.common.add_audio_effect = out_add_audio_effect;
    out->stream.common.remove_audio_effect = out_remove_audio_effect;
    out->stream.get_latency = out_get_latency;
    out->stream.set_volume = out_set_volume;
    out->stream.write = out_write;
    out->stream.get_render_position = out_get_render_position;
    out->stream.get_next_write_timestamp = out_get_next_write_timestamp;
    out->stream.get_presentation_position = out_get_presentation_position;

    out->config.channels = CHANNEL_STEREO;
    out->config.rate = PLAYBACK_CODEC_SAMPLING_RATE;
    out->config.format = PCM_FORMAT_S16_LE;
    out->config.period_size = PLAYBACK_PERIOD_SIZE;
    out->config.period_count = PLAYBACK_PERIOD_COUNT;

    if (out->config.rate != config->sample_rate ||
           audio_channel_count_from_out_mask(config->channel_mask) != CHANNEL_STEREO ||
               out->config.format !=  pcm_format_from_audio_format(config->format) ) {
        config->sample_rate = out->config.rate;
        config->format = audio_format_from_pcm_format(out->config.format);
        config->channel_mask = audio_channel_out_mask_from_count(CHANNEL_STEREO);
        goto error_1;
    }

    ALOGI("adev_open_output_stream selects channels=%d rate=%d format=%d, devices=%d",
          out->config.channels, out->config.rate, out->config.format, devices);

    out->dev = ladev;
    out->standby = 1;
    out->unavailable = false;
    out->devices = devices;

    /* During a call the voice path follows the device of the newest stream. */
    if (ladev->mode == AUDIO_MODE_IN_CALL) {
        pthread_mutex_lock(&ladev->lock);
        adev_update_voice_device(ladev, devices);
        pthread_mutex_unlock(&ladev->lock);
    }

    config->format = out_get_format(&out->stream.common);
    config->channel_mask = out_get_channels(&out->stream.common);
    config->sample_rate = out_get_sample_rate(&out->stream.common);

    out->speaker_eq = NULL;
    if (out_port == PORT_INTERNAL_SPEAKER) {
        out_set_eq(out);
        if (out->speaker_eq == NULL) {
            ALOGE("%s: Failed to initialize speaker EQ", __func__);
        }
    }

    int aec_ret = init_aec_reference_config(ladev->aec, out);
    if (aec_ret) {
        ALOGE("AEC: Speaker config init failed!");
        goto error_2;
    }

    *stream_out = &out->stream;
    return 0;

error_2:
    fir_release(out->speaker_eq);
error_1:
    free(out);
    return -EINVAL;
}

static void adev_close_output_stream(struct audio_hw_device *dev,
        struct audio_stream_out *stream)
{
    ALOGV("adev_close_output_stream...");
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;
    destroy_aec_reference_config(adev->aec);
    struct alsa_stream_out* out = (struct alsa_stream_out*)stream;
    fir_release(out->speaker_eq);
    free(stream);
}

/* QCRIL sends "vsid=<decimal>;call_state=<n>;..." through setParameters()
 * when a call is set up.  The modem runs subscription 1 in the VoiceMMode1
 * session and subscription 2 in VoiceMMode2, so the VSID picks the front end.
 * When no VSID has been seen (a CS call that never sent one) the last VSID
 * stays in effect and an empty one falls back to VoiceMMode1. */
static int adev_set_parameters(struct audio_hw_device *dev, const char *kvpairs)
{
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;
    char vsid[sizeof(adev->mvm_vsid)];
    char *kv, *saveptr = NULL, *tok;

    ALOGV("adev_set_parameters: %s", kvpairs ? kvpairs : "(null)");
    if (kvpairs == NULL) {
        return 0;
    }

    vsid[0] = '\0';
    kv = strdup(kvpairs);
    if (kv == NULL) {
        return -ENOMEM;
    }
    for (tok = strtok_r(kv, ";", &saveptr); tok != NULL;
         tok = strtok_r(NULL, ";", &saveptr)) {
        char *value = strchr(tok, '=');

        if (value == NULL) {
            continue;
        }
        *value++ = '\0';
        if (strcmp(tok, "vsid") == 0) {
            strlcpy(vsid, value, sizeof(vsid));
        } else if (strcmp(tok, "call_state") == 0) {
            ALOGV("%s: call_state=%s", __func__, value);
        }
    }
    free(kv);

    if (vsid[0] == '\0') {
        return 0;
    }

    pthread_mutex_lock(&adev->lock);
    if (strcmp(vsid, adev->mvm_vsid) != 0) {
        ALOGI("%s: VSID \"%s\" -> \"%s\"", __func__, adev->mvm_vsid, vsid);
        if (adev->voice_active) {
            /* The running CVP session latched the old front end's ports;
             * restart it so the call moves to the right session.  Keep the
             * selected output device across the restart. */
            audio_devices_t devices = adev->voice_devices;
            stop_voice_session(adev);
            adev->voice_devices = devices;
            strlcpy(adev->mvm_vsid, vsid, sizeof(adev->mvm_vsid));
            start_voice_session(adev);
        } else {
            strlcpy(adev->mvm_vsid, vsid, sizeof(adev->mvm_vsid));
        }
    }
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static char * adev_get_parameters(const struct audio_hw_device *dev,
        const char *keys)
{
    ALOGV("adev_get_parameters");
    return strdup("");
}

static int adev_get_microphones(const struct audio_hw_device* dev,
                                struct audio_microphone_characteristic_t* mic_array,
                                size_t* mic_count) {
    ALOGV("adev_get_microphones");
    if ((mic_array == NULL) || (mic_count == NULL)) {
        return -EINVAL;
    }
    get_mic_characteristics(mic_array, mic_count);
    return 0;
}

static int adev_init_check(const struct audio_hw_device *dev)
{
    ALOGV("adev_init_check");
    return 0;
}

static int adev_set_voice_volume(struct audio_hw_device *dev, float volume)
{
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;
    int db;

    if (volume < 0.0f) {
        volume = 0.0f;
    } else if (volume > 1.0f) {
        volume = 1.0f;
    }
    /* Volume index 0..1 maps linearly onto the RX0 digital volume. */
    db = VOICE_VOLUME_MIN_DB + (int)(volume * (VOICE_VOLUME_MAX_DB - VOICE_VOLUME_MIN_DB));

    ALOGV("adev_set_voice_volume: %f -> %d dB", volume, db);
    pthread_mutex_lock(&adev->lock);
    set_mixer_int_by_name(adev->mixer, VOICE_VOLUME_CONTROL, db);
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static int adev_set_master_volume(struct audio_hw_device *dev, float volume)
{
    ALOGV("adev_set_master_volume: %f", volume);
    return -ENOSYS;
}

static int adev_get_master_volume(struct audio_hw_device *dev, float *volume)
{
    ALOGV("adev_get_master_volume: %f", *volume);
    return -ENOSYS;
}

static int adev_set_master_mute(struct audio_hw_device *dev, bool muted)
{
    ALOGV("adev_set_master_mute: %d", muted);
    return -ENOSYS;
}

static int adev_get_master_mute(struct audio_hw_device *dev, bool *muted)
{
    ALOGV("adev_get_master_mute: %d", *muted);
    return -ENOSYS;
}

static int adev_set_mode(struct audio_hw_device *dev, audio_mode_t mode)
{
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;

    ALOGI("adev_set_mode: %d", mode);
    pthread_mutex_lock(&adev->lock);
    adev->mode = mode;
    if (mode == AUDIO_MODE_IN_CALL) {
        /* Failures are logged by start_voice_session(); a kernel without the
         * q6voice frontend (see the voice HAL notes) only loses the call
         * path, set_mode itself must not fail. */
        start_voice_session(adev);
    } else {
        stop_voice_session(adev);
    }
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static int adev_set_mic_mute(struct audio_hw_device *dev, bool state)
{
    ALOGV("adev_set_mic_mute: %d",state);
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;
    pthread_mutex_lock(&adev->lock);
    adev->mic_mute = state;
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device *dev, bool *state)
{
    ALOGV("adev_get_mic_mute");
    struct alsa_audio_device *adev = (struct alsa_audio_device *)dev;
    pthread_mutex_lock(&adev->lock);
    *state = adev->mic_mute;
    pthread_mutex_unlock(&adev->lock);
    return 0;
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *dev,
        const struct audio_config *config)
{
    size_t buffer_size =
            get_input_buffer_size(CAPTURE_PERIOD_SIZE, config->format, config->channel_mask);
    ALOGV("adev_get_input_buffer_size: %zu", buffer_size);
    return buffer_size;
}

static int adev_open_input_stream(struct audio_hw_device* dev, audio_io_handle_t handle,
                                  audio_devices_t devices, struct audio_config* config,
                                  struct audio_stream_in** stream_in,
                                  audio_input_flags_t flags __unused, const char* address __unused,
                                  audio_source_t source) {
    ALOGV("adev_open_input_stream...");

    struct alsa_audio_device *ladev = (struct alsa_audio_device *)dev;

    int in_card = get_audio_card(PCM_IN, PORT_MULTIMEDIA2);
    if (in_card < 0) {
        return -ENOSYS;
    }

    struct alsa_stream_in* in = (struct alsa_stream_in*)calloc(1, sizeof(struct alsa_stream_in));
    if (!in) {
        return -ENOMEM;
    }

    in->stream.common.get_sample_rate = in_get_sample_rate;
    in->stream.common.set_sample_rate = in_set_sample_rate;
    in->stream.common.get_buffer_size = in_get_buffer_size;
    in->stream.common.get_channels = in_get_channels;
    in->stream.common.get_format = in_get_format;
    in->stream.common.set_format = in_set_format;
    in->stream.common.standby = in_standby;
    in->stream.common.dump = in_dump;
    in->stream.common.set_parameters = in_set_parameters;
    in->stream.common.get_parameters = in_get_parameters;
    in->stream.common.add_audio_effect = in_add_audio_effect;
    in->stream.common.remove_audio_effect = in_remove_audio_effect;
    in->stream.set_gain = in_set_gain;
    in->stream.read = in_read;
    in->stream.get_input_frames_lost = in_get_input_frames_lost;
    in->stream.get_capture_position = in_get_capture_position;
    in->stream.get_active_microphones = in_get_active_microphones;

    if (source == AUDIO_SOURCE_ECHO_REFERENCE) {
        in->config.channels = CHANNEL_STEREO;
        in->config.rate = PLAYBACK_CODEC_SAMPLING_RATE;
    } else {
        /* q6asm capture is 16-bit; the WCD9385 captures one mic stream. */
        in->config.channels = 1;
        in->config.rate = CAPTURE_CODEC_SAMPLING_RATE;
    }
    in->config.format = PCM_FORMAT_S16_LE;
    in->config.period_size = CAPTURE_PERIOD_SIZE;
    in->config.period_count = CAPTURE_PERIOD_COUNT;

    if (in->config.rate != config->sample_rate ||
           audio_channel_count_from_in_mask(config->channel_mask) != in->config.channels ||
               in->config.format !=  pcm_format_from_audio_format(config->format) ) {
        config->format = in_get_format(&in->stream.common);
        config->channel_mask = in_get_channels(&in->stream.common);
        config->sample_rate = in_get_sample_rate(&in->stream.common);
        goto error_1;
    }

    ALOGI("adev_open_input_stream selects channels=%d rate=%d format=%d source=%d",
          in->config.channels, in->config.rate, in->config.format, source);

    in->dev = ladev;
    in->standby = true;
    in->unavailable = false;
    in->source = source;
    in->devices = devices;

    if (is_aec_input(in)) {
        int aec_ret = init_aec_mic_config(ladev->aec, in);
        if (aec_ret) {
            ALOGE("AEC: Mic config init failed!");
            goto error_1;
        }
    }

#if DEBUG_AEC
    remove("/data/local/traces/aec_ref.pcm");
    remove("/data/local/traces/aec_in.pcm");
    remove("/data/local/traces/aec_ref_timestamps.txt");
    remove("/data/local/traces/aec_in_timestamps.txt");
#endif

    *stream_in = &in->stream;
    return 0;

error_1:
    free(in);
    return -EINVAL;
}

static void adev_close_input_stream(struct audio_hw_device *dev,
        struct audio_stream_in *stream)
{
    ALOGV("adev_close_input_stream...");
    struct alsa_stream_in* in = (struct alsa_stream_in*)stream;
    if (is_aec_input(in)) {
        destroy_aec_mic_config(in->dev->aec);
    }
    free(stream);
    return;
}

static int adev_dump(const audio_hw_device_t *device, int fd)
{
    ALOGV("adev_dump");
    return 0;
}

static int adev_close(hw_device_t *device)
{
    ALOGV("adev_close");

    struct alsa_audio_device *adev = (struct alsa_audio_device *)device;
    release_aec(adev->aec);
    /* Stop the sensor bridge before the routing objects it uses go away. */
    adev_ultrasound_server_stop(adev);
    pthread_mutex_lock(&adev->lock);
    stop_voice_session(adev);
    pthread_mutex_unlock(&adev->lock);
    if (adev->ar != NULL) {
        audio_route_free(adev->ar);
    }
    mixer_close(adev->mixer);
    free(device);
    return 0;
}

/* Elliptic ultrasound is opt-in (ADR-179): its first open breaks the ADSP AFE
 * service for the rest of the boot (port 0xb032 set_param -> EBADPARAM, then
 * every AFE command -> 0x12), which silences playback and calls.  Serve the
 * sensor HAL socket only when the property enables it and the driver is
 * actually loaded; otherwise the sensor HAL simply finds no server. */
static bool ultrasound_available(void) {
    char value[PROPERTY_VALUE_MAX];

    property_get("persist.vendor.vg.elliptic", value, "0");
    if (strcmp(value, "1") != 0) {
        ALOGI("%s: elliptic ultrasound off (persist.vendor.vg.elliptic=%s)", __func__,
              value);
        return false;
    }
    if (access("/dev/elliptic0", F_OK) != 0) {
        ALOGW("%s: elliptic ultrasound enabled but /dev/elliptic0 is missing, "
              "not serving the sensor HAL", __func__);
        return false;
    }
    return true;
}

static int adev_open(const hw_module_t* module, const char* name,
        hw_device_t** device)
{
    ALOGV("adev_open: %s", name);

    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0) {
        return -EINVAL;
    }

    struct alsa_audio_device* adev = calloc(1, sizeof(struct alsa_audio_device));
    if (!adev) {
        return -ENOMEM;
    }

    adev->hw_device.common.tag = HARDWARE_DEVICE_TAG;
    adev->hw_device.common.version = AUDIO_DEVICE_API_VERSION_2_0;
    adev->hw_device.common.module = (struct hw_module_t *) module;
    adev->hw_device.common.close = adev_close;
    adev->hw_device.init_check = adev_init_check;
    adev->hw_device.set_voice_volume = adev_set_voice_volume;
    adev->hw_device.set_master_volume = adev_set_master_volume;
    adev->hw_device.get_master_volume = adev_get_master_volume;
    adev->hw_device.set_master_mute = adev_set_master_mute;
    adev->hw_device.get_master_mute = adev_get_master_mute;
    adev->hw_device.set_mode = adev_set_mode;
    adev->hw_device.set_mic_mute = adev_set_mic_mute;
    adev->hw_device.get_mic_mute = adev_get_mic_mute;
    adev->hw_device.set_parameters = adev_set_parameters;
    adev->hw_device.get_parameters = adev_get_parameters;
    adev->hw_device.get_input_buffer_size = adev_get_input_buffer_size;
    adev->hw_device.open_output_stream = adev_open_output_stream;
    adev->hw_device.close_output_stream = adev_close_output_stream;
    adev->hw_device.open_input_stream = adev_open_input_stream;
    adev->hw_device.close_input_stream = adev_close_input_stream;
    adev->hw_device.dump = adev_dump;
    adev->hw_device.get_microphones = adev_get_microphones;

    *device = &adev->hw_device.common;

    int out_card = get_audio_card(PCM_OUT, PORT_MULTIMEDIA1);
    adev->card = out_card;
    adev->mode = AUDIO_MODE_NORMAL;
    adev->voice_devices = AUDIO_DEVICE_NONE;

    adev->mixer = mixer_open(out_card);
    if (!adev->mixer) {
        ALOGE("Unable to open the mixer, aborting.");
        goto error_1;
    }

    /* Routing comes from the device tree mixer XML; the paths themselves are
     * applied per output device when a stream starts. */
    adev->ar = audio_route_init(out_card, MIXER_XML_PATH);
    if (adev->ar == NULL) {
        /* Without the XML no path can be applied, but keep the HAL loaded so
         * the failure shows up in logcat instead of breaking audio service. */
        ALOGE("Unable to load %s, mixer routing will not work", MIXER_XML_PATH);
    }

    pthread_mutex_lock(&adev->lock);
    if (init_aec(CAPTURE_CODEC_SAMPLING_RATE, NUM_AEC_REFERENCE_CHANNELS,
                    CHANNEL_STEREO, &adev->aec)) {
        pthread_mutex_unlock(&adev->lock);
        goto error_2;
    }
    pthread_mutex_unlock(&adev->lock);

    /* The Elliptic sensor HAL connects to this socket.  A failure here only
     * disables the ultrasound proximity sensor; the HAL stays usable. */
    if (ultrasound_available()) {
        adev_ultrasound_server_start(adev);
    }

    return 0;

error_2:
    if (adev->ar != NULL) {
        audio_route_free(adev->ar);
    }
    mixer_close(adev->mixer);
error_1:
    free(adev);
    return -EINVAL;
}

static struct hw_module_methods_t hal_module_methods = {
    .open = adev_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
    .common = {
        .tag = HARDWARE_MODULE_TAG,
        .module_api_version = AUDIO_MODULE_API_VERSION_0_1,
        .hal_api_version = HARDWARE_HAL_API_VERSION,
        .id = AUDIO_HARDWARE_MODULE_ID,
        .name = "Vangogh audio HW HAL",
        .author = "The Android Open Source Project",
        .methods = &hal_module_methods,
    },
};
