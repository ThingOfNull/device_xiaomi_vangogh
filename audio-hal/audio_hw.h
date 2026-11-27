/*
 * Copyright (C) 2019 The Android Open Source Project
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
 */

#ifndef _YUKAWA_AUDIO_HW_H_
#define _YUKAWA_AUDIO_HW_H_

#include <hardware/audio.h>
#include <tinyalsa/asoundlib.h>

#include "fir_filter.h"

/*
 * Frontend PCM IDs on the upstream "ZoomVangogh" card (card 0):
 *   hw:0,0 = MultiMedia1, hw:0,1 = MultiMedia2, hw:0,2 = MultiMedia3.
 * Playback goes to MultiMedia1, which the q6routing mixer routes to the
 * selected output (SEC_MI2S_RX -> CS35L41 speakers, RX_CODEC_DMA_RX_0 ->
 * WCD9385 earpiece/headphones).  Capture uses MultiMedia2 fed from
 * TX_CODEC_DMA_TX_3 (WCD9385 AMIC1).
 */
#define PORT_MULTIMEDIA1 0
#define PORT_MULTIMEDIA2 1
#define PORT_MULTIMEDIA3 2
#define PORT_INTERNAL_SPEAKER 1

/* Minimum granularity - Arbitrary but small value */
#define CODEC_BASE_FRAME_COUNT 32

#define CHANNEL_STEREO 2

#ifdef AEC_HAL
#define NUM_AEC_REFERENCE_CHANNELS 1
#else
/* App AEC uses 2-channel reference */
#define NUM_AEC_REFERENCE_CHANNELS 2
#endif /* #ifdef AEC_HAL */

#define DEBUG_AEC 0

#define PCM_OPEN_RETRIES 100
#define PCM_OPEN_WAIT_TIME_MS 20

/* Capture codec parameters */
/* Set up a capture period of 32 ms:
 * CAPTURE_PERIOD = PERIOD_SIZE / SAMPLE_RATE, so (32e-3) = PERIOD_SIZE / (16e3)
 * => PERIOD_SIZE = 512 frames, where each "frame" consists of 1 sample of every channel (here, 2ch) */
#define CAPTURE_PERIOD_MULTIPLIER 16
#define CAPTURE_PERIOD_SIZE (CODEC_BASE_FRAME_COUNT * CAPTURE_PERIOD_MULTIPLIER)
#define CAPTURE_PERIOD_COUNT 4
#define CAPTURE_PERIOD_START_THRESHOLD 0
#define CAPTURE_CODEC_SAMPLING_RATE 16000

/* Playback codec parameters */
/* number of base blocks in a short period (low latency) */
#define PLAYBACK_PERIOD_MULTIPLIER 32  /* 21 ms */
/* number of frames per short period (low latency) */
#define PLAYBACK_PERIOD_SIZE (CODEC_BASE_FRAME_COUNT * PLAYBACK_PERIOD_MULTIPLIER)
/* number of pseudo periods for low latency playback */
#define PLAYBACK_PERIOD_COUNT 4
#define PLAYBACK_PERIOD_START_THRESHOLD 2
#define PLAYBACK_CODEC_SAMPLING_RATE 48000
#define MIN_WRITE_SLEEP_US      5000

/* Voice call (VoiceMMode1) PCM: 8 kHz mono S16_LE.  The q6voice frontend
 * expects 2048..4096 byte periods inside an 8192 byte buffer. */
#define VOICE_CODEC_SAMPLING_RATE 8000
#define VOICE_PERIOD_SIZE 1024
#define VOICE_PERIOD_COUNT 2

#define SPEAKER_EQ_FILE "/vendor/etc/speaker_eq.fir"
#define SPEAKER_MAX_EQ_LENGTH 512

/* Elliptic Labs ultrasound proximity engine.
 *
 * The vendor sensor HAL does not program the DSP itself: it connects to the
 * audio HAL socket declared by init and asks it to run the ultrasound
 * engine (see the bridge notes in audio_hw.c).  Both directions run at
 * 96 kHz mono S16_LE, like the vendor 4.19 HAL did. */
#define ULTRASOUND_SOCKET_NAME "audio_hw_socket"
#define ULTRASOUND_MSG_SIZE 264      /* fixed request size used by the sensor HAL */
#define ULTRASOUND_MAX_CLIENTS 3
#define ULTRASOUND_CODEC_SAMPLING_RATE 96000
#define ULTRASOUND_PERIOD_SIZE 1024
#define ULTRASOUND_PERIOD_COUNT 2

struct audio_route;

struct alsa_audio_device {
    struct audio_hw_device hw_device;

    pthread_mutex_t lock;   /* see notes in in_read/out_write on mutex acquisition order */
    struct alsa_stream_in *active_input;
    struct alsa_stream_out *active_output;
    struct mixer *mixer;
    bool mic_mute;
    struct aec_t *aec;

    int card;
    struct audio_route *ar;
    char current_path[32];      /* playback path currently applied, "" if none */
    int capture_refs;           /* # of active capture streams sharing the mic route */
    audio_mode_t mode;
    bool voice_active;
    audio_devices_t voice_devices;
    struct pcm *voice_pcm_out;
    struct pcm *voice_pcm_in;
    char mvm_vsid[16];          /* modem VSID for the current CS call, "" if unknown */

    /* Ultrasound bridge server (see the notes in audio_hw.c).  The thread
     * owns the client sockets; the engine state and PCMs are only touched
     * with 'lock' held. */
    pthread_t ultrasound_thread;
    bool ultrasound_thread_started;
    int ultrasound_listen_fd;
    int ultrasound_wakeup_fd[2];    /* pipe used to stop the poll() loop */
    bool ultrasound_enabled;    /* the engine is running */
    bool ultrasound_requested;  /* the sensor HAL wants it running */
    struct pcm *ultrasound_pcm_out;
    struct pcm *ultrasound_pcm_in;
};

struct alsa_stream_in {
    struct audio_stream_in stream;

    pthread_mutex_t lock;   /* see note in in_read() on mutex acquisition order */
    audio_devices_t devices;
    struct pcm_config config;
    struct pcm *pcm;
    bool unavailable;
    bool standby;
    struct alsa_audio_device *dev;
    int read_threshold;
    unsigned int frames_read;
    uint64_t timestamp_nsec;
    audio_source_t source;
};

struct alsa_stream_out {
    struct audio_stream_out stream;

    pthread_mutex_t lock;   /* see note in out_write() on mutex acquisition order */
    audio_devices_t devices;
    struct pcm_config config;
    struct pcm *pcm;
    bool unavailable;
    int standby;
    struct alsa_audio_device *dev;
    int write_threshold;
    unsigned int frames_written;
    struct timespec timestamp;
    fir_filter_t* speaker_eq;
};

/* 'bytes' are the number of bytes written to audio FIFO, for which 'timestamp' is valid.
 * 'available' is the number of frames available to read (for input) or yet to be played
 * (for output) frames in the PCM buffer.
 * timestamp and available are updated by pcm_get_htimestamp(), so they use the same
 * datatypes as the corresponding arguments to that function. */
struct aec_info {
    struct timespec timestamp;
    uint64_t timestamp_usec;
    unsigned int available;
    size_t bytes;
};

#endif /* #ifndef _YUKAWA_AUDIO_HW_H_ */
