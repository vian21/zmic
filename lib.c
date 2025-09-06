/*
 * lib.c - ALSA capture device enumeration implementation

 * This file provides functions for enumerating and listing ALSA audio capture devices. It uses the
 * ALSA library to detect available sound cards with capture capabilities and retrieve their
 * information (name, ID, number of subdevices, etc.).
 *
 * Copyright (c) 2025 Patrick Igiraneza
 */
#include "lib.h"
#include <alsa/asoundlib.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>

static int do_enumeration(CaptureDevice** out_list) {
    CaptureDevice* acc = NULL;
    size_t cap = 0, len = 0;
    int card = -1;
    int err = snd_card_next(&card);
    if (err < 0) {
        fprintf(stderr, "snd_card_next error: %s\n", snd_strerror(err));
        return err;
    }
    if (card < 0) {
        *out_list = NULL;
        return 0;
    }

    while (card >= 0) {
        char ctl_name[32];
        snprintf(ctl_name, sizeof(ctl_name), "hw:%d", card);
        snd_ctl_t* ctl = NULL;
        if ((err = snd_ctl_open(&ctl, ctl_name, 0)) < 0) {
            fprintf(stderr, "Cannot open control %s: %s\n", ctl_name, snd_strerror(err));
            goto next_card; // continue with next card
        }

        snd_ctl_card_info_t* cinfo;
        snd_ctl_card_info_alloca(&cinfo);
        if ((err = snd_ctl_card_info(ctl, cinfo)) < 0) {
            fprintf(stderr, "snd_ctl_card_info failed for %s: %s\n", ctl_name, snd_strerror(err));
            snd_ctl_close(ctl);
            goto next_card;
        }
        const char* card_long = snd_ctl_card_info_get_longname(cinfo);
        if (!card_long || !*card_long) {
            card_long = snd_ctl_card_info_get_name(cinfo);
        }

        int device = -1;
        while (1) {
            if ((err = snd_ctl_pcm_next_device(ctl, &device)) < 0) {
                fprintf(stderr, "snd_ctl_pcm_next_device error: %s\n", snd_strerror(err));
                break;
            }
            if (device < 0)
                break; // no more devices

            snd_pcm_info_t* pcminfo;
            snd_pcm_info_alloca(&pcminfo);
            snd_pcm_info_set_device(pcminfo, device);
            snd_pcm_info_set_subdevice(pcminfo, 0);
            snd_pcm_info_set_stream(pcminfo, SND_PCM_STREAM_CAPTURE);
            if ((err = snd_ctl_pcm_info(ctl, pcminfo)) < 0) {
                // Device doesn't support capture.
                continue;
            }

            const char* pcm_id = snd_pcm_info_get_id(pcminfo); // Short identifier
            const char* pcm_name =
                snd_pcm_info_get_name(pcminfo); // Descriptive name (may be empty)
            const char* card_id = snd_ctl_card_info_get_id(cinfo); // Card short id

            const char* display_pcm = NULL;
            if (pcm_id && *pcm_id)
                display_pcm = pcm_id;
            else if (pcm_name && *pcm_name)
                display_pcm = pcm_name;
            else
                display_pcm = "Unknown";

            const char* display_card = NULL;
            if (card_id && *card_id)
                display_card = card_id;
            else if (card_long && *card_long)
                display_card = card_long;
            else
                display_card = "?";

            unsigned int subdevices_count = snd_pcm_info_get_subdevices_count(pcminfo);
            if (len == cap) {
                cap = cap ? cap * 2 : 8;
                CaptureDevice* tmp = (CaptureDevice*)realloc(acc, cap * sizeof(CaptureDevice));
                if (!tmp) {
                    fprintf(stderr, "Allocation failed during enumeration\n");
                    free(acc);
                    snd_ctl_close(ctl);
                    return -1;
                }
                acc = tmp;
            }
            CaptureDevice* entry = &acc[len++];
            entry->card = card;
            entry->device = device;
            entry->subdevices = subdevices_count;
            snprintf(entry->name, sizeof(entry->name), "%s", display_pcm);
            snprintf(entry->card_name, sizeof(entry->card_name), "%s", display_card);
        }

        snd_ctl_close(ctl);

    next_card:
        if ((err = snd_card_next(&card)) < 0) {
            fprintf(stderr, "snd_card_next error: %s\n", snd_strerror(err));
            break;
        }
    }
    *out_list = acc;
    return (int)len;
}

int enumerate_capture_devices(CaptureDevice** list) {
    return do_enumeration(list);
}

int list_capture_devices(void) {
    CaptureDevice* list = NULL;
    int count = enumerate_capture_devices(&list);
    if (count < 0)
        return count;
    if (count == 0) {
        printf("No sound cards found.\n");
        return 0;
    }
    for (int i = 0; i < count; ++i) {
        printf("Card %d, Device %d: %s (%s)%s\n",
               list[i].card,
               list[i].device,
               list[i].name,
               list[i].card_name,
               list[i].subdevices > 1 ? " (multi-sub)" : "");
    }
    free(list);
    return 0;
}
