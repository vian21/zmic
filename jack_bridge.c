/*
 * jack_bridge.c - route ALSA capture device into JACK playback ports
 *
 * This provides a simple bridge: open ALSA capture pcm, register one or two
 * playback ports with JACK, and in the process callback read from ALSA and
 * write into JACK buffers. For simplicity we do blocking ALSA read in a helper
 * thread feeding a ring buffer consumed by the JACK process callback.
 *
 * Copyright (c) 2025 Patrick Igiraneza
 */
#include <alsa/asoundlib.h>
#include <errno.h>
#include <jack/jack.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lib.h"

#ifndef JACK_CLIENT_NAME
#define JACK_CLIENT_NAME "zmic_bridge"
#endif

// Simple lock-free ring buffer for 16-bit mono or stereo frames.
// Size must be power of two.
#define RB_POWER 15
#define RB_SIZE (1u << RB_POWER) // frames

typedef struct {
    int16_t* data;         // interleaved frames
    atomic_uint write_idx; // frame index
    atomic_uint read_idx;  // frame index
    unsigned int channels;
} ringbuf_t;

static ringbuf_t g_rb;
static int g_rb_inited = 0;
static atomic_int g_run = 1;
static snd_pcm_t* g_pcm = NULL;
static jack_client_t* g_client = NULL;
static jack_port_t* g_port_l = NULL;
static jack_port_t* g_port_r = NULL;
static unsigned int g_alsa_rate = 48000;
static unsigned int g_jack_rate = 48000;
static unsigned int g_channels = 1;

static void rb_init(ringbuf_t* rb, unsigned int channels) {
    rb->channels = channels;
    rb->data = (int16_t*)malloc(RB_SIZE * channels * sizeof(int16_t));
    atomic_store(&rb->write_idx, 0);
    atomic_store(&rb->read_idx, 0);
}

static void rb_free(ringbuf_t* rb) {
    free(rb->data);
}

static unsigned int rb_available(const ringbuf_t* rb) {
    unsigned int w = atomic_load(&rb->write_idx);
    unsigned int r = atomic_load(&rb->read_idx);
    return w - r; // relies on unsigned wrap
}

static unsigned int rb_space(const ringbuf_t* rb) {
    return RB_SIZE - rb_available(rb);
}

static unsigned int rb_push(ringbuf_t* rb, const int16_t* frames, unsigned int count) {
    unsigned int space = rb_space(rb);
    if (count > space)
        count = space;
    unsigned int w = atomic_load(&rb->write_idx);
    for (unsigned int i = 0; i < count; i++) {
        unsigned int idx = (w + i) & (RB_SIZE - 1);
        memcpy(&rb->data[idx * rb->channels],
               &frames[i * rb->channels],
               rb->channels * sizeof(int16_t));
    }
    atomic_store(&rb->write_idx, w + count);
    return count;
}

static unsigned int rb_pop(ringbuf_t* rb, int16_t* out, unsigned int count) {
    unsigned int avail = rb_available(rb);
    if (count > avail)
        count = avail;
    unsigned int r = atomic_load(&rb->read_idx);
    for (unsigned int i = 0; i < count; i++) {
        unsigned int idx = (r + i) & (RB_SIZE - 1);
        memcpy(
            &out[i * rb->channels], &rb->data[idx * rb->channels], rb->channels * sizeof(int16_t));
    }
    atomic_store(&rb->read_idx, r + count);
    return count;
}

static void handle_sigint(int sig) {
    (void)sig;
    atomic_store(&g_run, 0);
}

static void* capture_thread(void* arg) {
    (void)arg;
    size_t frame_bytes = g_channels * 2;
    size_t period_frames = 256; // small period for low latency
    size_t period_bytes = period_frames * frame_bytes;
    int16_t* buffer = (int16_t*)malloc(period_bytes);
    while (atomic_load(&g_run)) {
        snd_pcm_sframes_t got = snd_pcm_readi(g_pcm, buffer, period_frames);
        if (got == -EPIPE) {
            snd_pcm_prepare(g_pcm);
            continue;
        } else if (got < 0) {
            fprintf(stderr, "ALSA read error: %s\n", snd_strerror(got));
            break;
        }
        unsigned int frames = (unsigned int)got;
        unsigned int pushed = 0;
        while (pushed < frames && atomic_load(&g_run)) {
            pushed += rb_push(&g_rb, buffer + pushed * g_channels, frames - pushed);
            if (pushed < frames) {
                // ring full, sleep a tiny amount
                struct timespec ts = {0, 2 * 1000 * 1000};
                nanosleep(&ts, NULL);
            }
        }
    }
    free(buffer);
    atomic_store(&g_run, 0);
    return NULL;
}

static int process(jack_nframes_t nframes, void* arg) {
    (void)arg;
    float* out_l = (float*)jack_port_get_buffer(g_port_l, nframes);
    float* out_r = g_port_r ? (float*)jack_port_get_buffer(g_port_r, nframes) : NULL;
    // Zero output initially
    for (unsigned int i = 0; i < nframes; i++) {
        out_l[i] = 0.0f;
        if (out_r)
            out_r[i] = 0.0f;
    }

    if (g_alsa_rate == g_jack_rate) {
        // Simple 1:1 copy path
        static int16_t tmp[4096 * 2];
        if (nframes > 4096)
            nframes = 4096; // clamp
        unsigned int need = (unsigned int)nframes;
        unsigned int got = rb_pop(&g_rb, tmp, need);
        if (got) {
            if (g_channels == 1) {
                for (unsigned int i = 0; i < got; i++) {
                    float v = tmp[i] / 32768.0f;
                    out_l[i] = v;
                    if (out_r)
                        out_r[i] = v;
                }
            } else {
                for (unsigned int i = 0; i < got; i++) {
                    float vl = tmp[i * 2] / 32768.0f;
                    float vr = tmp[i * 2 + 1] / 32768.0f;
                    if (out_r) {
                        out_l[i] = vl;
                        out_r[i] = vr;
                    } else
                        out_l[i] = (vl + vr) * 0.5f;
                }
            }
        }
        return 0;
    }

    // Resampling path (linear). Ratio < 1.0 means ALSA slower (e.g., 16000)
    // than JACK (e.g., 48000) ratio_src_per_dst = g_alsa_rate / g_jack_rate.
    static int16_t src_buf[16384 * 2]; // up to 16k source frames buffered
    static unsigned int src_len = 0;   // frames currently in src_buf
    static double pos = 0.0;           // fractional source frame position
    const double ratio = (double)g_alsa_rate / (double)g_jack_rate;
    unsigned int produced = 0;

    // Ensure we have enough source frames for this callback
    unsigned int needed_src = (unsigned int)((double)nframes * ratio) + 4; // +4 margin
    if (needed_src > (unsigned int)(sizeof(src_buf) / (g_channels * sizeof(int16_t))))
        needed_src = (unsigned int)(sizeof(src_buf) / (g_channels * sizeof(int16_t)));

    while (src_len < needed_src) {
        unsigned int space_frames =
            (unsigned int)(sizeof(src_buf) / (g_channels * sizeof(int16_t))) - src_len;
        if (space_frames == 0)
            break; // full
        // temp read directly into tail
        unsigned int got = rb_pop(&g_rb, &src_buf[src_len * g_channels], space_frames);
        if (!got)
            break; // nothing available
        src_len += got;
    }

    // Generate output frames
    while (produced < nframes) {
        unsigned int base = (unsigned int)pos;
        double frac = pos - (double)base;
        if (base + 1 >= src_len) {
            // Not enough source to interpolate more; try to fetch again
            unsigned int got =
                rb_pop(&g_rb,
                       &src_buf[src_len * g_channels],
                       (unsigned int)(sizeof(src_buf) / (g_channels * sizeof(int16_t))) - src_len);
            if (got) {
                src_len += got;
            }
            if (base + 1 >= src_len)
                break; // still not enough -> leave zeros for remainder
        }
        if (g_channels == 1) {
            int16_t s0 = src_buf[base];
            int16_t s1 = src_buf[base + 1];
            float v = (float)(((1.0 - frac) * s0 + frac * s1) / 32768.0);
            out_l[produced] = v;
            if (out_r)
                out_r[produced] = v;
        } else {
            int16_t s0l = src_buf[base * 2];
            int16_t s0r = src_buf[base * 2 + 1];
            int16_t s1l = src_buf[(base + 1) * 2];
            int16_t s1r = src_buf[(base + 1) * 2 + 1];
            float vl = (float)(((1.0 - frac) * s0l + frac * s1l) / 32768.0);
            float vr = (float)(((1.0 - frac) * s0r + frac * s1r) / 32768.0);
            if (out_r) {
                out_l[produced] = vl;
                out_r[produced] = vr;
            } else
                out_l[produced] = (vl + vr) * 0.5f;
        }
        pos += ratio;
        produced++;
    }

    // Discard consumed whole source frames
    unsigned int consumed = (unsigned int)pos;
    if (consumed && consumed < src_len) {
        memmove(src_buf,
                &src_buf[consumed * g_channels],
                (src_len - consumed) * g_channels * sizeof(int16_t));
        src_len -= consumed;
        pos -= consumed;
    } else if (consumed >= src_len) {
        src_len = 0;
        pos = 0.0;
    }
    return 0;
}

static void jack_shutdown(void* arg) {
    (void)arg;
    fprintf(stderr, "JACK server shutdown\n");
    atomic_store(&g_run, 0);
}

int bridge_to_jack(int card, int device) {
    int err;
    // 1. Open JACK client
    g_client = jack_client_open(JACK_CLIENT_NAME, JackNoStartServer, NULL);
    if (!g_client) {
        fprintf(stderr, "Failed to connect to JACK server. Is jackd running?\n");
        return -1;
    }
    g_jack_rate = jack_get_sample_rate(g_client);

    // 2. Open ALSA capture with jack sample rate preference
    char hw_name[32];
    snprintf(hw_name, sizeof(hw_name), "hw:%d,%d", card, device);
    if ((err = snd_pcm_open(&g_pcm, hw_name, SND_PCM_STREAM_CAPTURE, 0)) < 0) {
        fprintf(stderr, "snd_pcm_open(%s) failed: %s\n", hw_name, snd_strerror(err));
        jack_client_close(g_client);
        g_client = NULL;
        return err;
    }
    snd_pcm_hw_params_t* p;
    snd_pcm_hw_params_alloca(&p);
    snd_pcm_hw_params_any(g_pcm, p);
    if ((err = snd_pcm_hw_params_set_access(g_pcm, p, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0)
        goto alsa_err;
    if ((err = snd_pcm_hw_params_set_format(g_pcm, p, SND_PCM_FORMAT_S16_LE)) < 0)
        goto alsa_err;
    unsigned int chans_try = 1;
    if ((err = snd_pcm_hw_params_set_channels(g_pcm, p, chans_try)) < 0) {
        chans_try = 2;
        if ((err = snd_pcm_hw_params_set_channels(g_pcm, p, chans_try)) < 0)
            goto alsa_err;
    }
    g_channels = chans_try;
    unsigned int rate = g_jack_rate;
    if ((err = snd_pcm_hw_params_set_rate_near(g_pcm, p, &rate, 0)) < 0)
        goto alsa_err;
    g_alsa_rate = rate;
    if ((err = snd_pcm_hw_params(g_pcm, p)) < 0)
        goto alsa_err;
    if (g_alsa_rate != g_jack_rate) {
        fprintf(stderr,
                "Warning: ALSA device rate %u != JACK rate %u (no resampling, "
                "may glitch)\n",
                g_alsa_rate,
                g_jack_rate);
    }

    // 3. Prepare ring buffer
    rb_init(&g_rb, g_channels);
    g_rb_inited = 1;

    // 4. Register JACK ports
    g_port_l = jack_port_register(g_client, "in_l", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    if (!g_port_l) {
        fprintf(stderr, "Failed to register JACK port L\n");
        goto cleanup;
    }
    if (g_channels > 1) {
        g_port_r =
            jack_port_register(g_client, "in_r", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
        if (!g_port_r) {
            fprintf(stderr, "Failed to register JACK port R\n");
            goto cleanup;
        }
    }

    jack_set_process_callback(g_client, process, NULL);
    jack_on_shutdown(g_client, jack_shutdown, NULL);

    if (jack_activate(g_client)) {
        fprintf(stderr, "Cannot activate JACK client\n");
        goto cleanup;
    }

    // Auto-connect to system playback if present
    const char** ports = jack_get_ports(g_client, NULL, NULL, JackPortIsInput);
    if (ports) {
        if (ports[0])
            jack_connect(g_client, jack_port_name(g_port_l), ports[0]);
        if (g_port_r && ports[1])
            jack_connect(g_client, jack_port_name(g_port_r), ports[1]);
        jack_free(ports);
    }

    // 5. Spawn capture thread
    pthread_t th;
    if (pthread_create(&th, NULL, capture_thread, NULL) != 0) {
        fprintf(stderr, "Failed to create capture thread\n");
        goto cleanup;
    }

    signal(SIGINT, handle_sigint);
    fprintf(stderr,
            "Bridging ALSA %s (%uch @ %u Hz) -> JACK (%u Hz). Ctrl-C to stop.\n",
            hw_name,
            g_channels,
            g_alsa_rate,
            g_jack_rate);

    while (atomic_load(&g_run)) {
        struct timespec ts = {0, 100 * 1000 * 1000};
        nanosleep(&ts, NULL);
    }

    pthread_join(th, NULL);

cleanup:
    if (g_client) {
        // Deactivate process callback first so no more callbacks touch ports
        jack_deactivate(g_client);
        // Unregister ports explicitly (some JACK implementations free lazily)
        if (g_port_l) {
            jack_port_unregister(g_client, g_port_l);
            g_port_l = NULL;
        }
        if (g_port_r) {
            jack_port_unregister(g_client, g_port_r);
            g_port_r = NULL;
        }
    }
    if (g_pcm) {
        snd_pcm_close(g_pcm);
        g_pcm = NULL;
    }
    if (g_client) {
        jack_client_close(g_client);
        g_client = NULL;
    }
    if (g_rb_inited) {
        rb_free(&g_rb);
        g_rb_inited = 0;
    }
    return 0;
alsa_err:
    fprintf(stderr, "ALSA setup error: %s\n", snd_strerror(err));
    if (g_pcm) {
        snd_pcm_close(g_pcm);
        g_pcm = NULL;
    }
    if (g_client) {
        if (g_port_l) {
            jack_port_unregister(g_client, g_port_l);
            g_port_l = NULL;
        }
        if (g_port_r) {
            jack_port_unregister(g_client, g_port_r);
            g_port_r = NULL;
        }
        jack_client_close(g_client);
        g_client = NULL;
    }
    return err;
}
