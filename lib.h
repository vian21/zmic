/*
 * lib.h - public interface for zmic ALSA utilities
 *
 * Copyright (c) 2025 Patrick Igiraneza
 */
#ifndef ZMIC_LIB_H
#define ZMIC_LIB_H

// Capture device metadata
typedef struct {
    int card;                // ALSA card number
    int device;              // ALSA device number
    char name[128];          // Display (PCM) name/id
    char card_name[128];     // Display card id/name
    unsigned int subdevices; // Number of capture subdevices
} CaptureDevice;

// Default and alternative sample rates (Hz)
#define DEFAULT_SAMPLE_RATE 48000
#define ALT_SAMPLE_RATE_16K 16000

// Enumerate capture devices, allocating an array of CaptureDevice.
// Returns count on success (>=0). On error returns negative ALSA error code.
// *list must be freed by caller with free() when count > 0.
int enumerate_capture_devices(CaptureDevice** list);

// Legacy printer: prints list (primarily for diagnostic use).
int list_capture_devices(void);

// Bridge the selected ALSA capture device into the running JACK server as a
// playback (output) client. Captures from hw:card,device using S16_LE and the
// JACK server's sample rate, converts to float, and feeds one or two JACK
// output ports (depending on ALSA channel availability – mono duplicated to
// both channels). Runs until interrupted (SIGINT). Returns 0 on clean exit,
// negative on error.
int bridge_to_jack(int card, int device);

#endif // ZMIC_LIB_H