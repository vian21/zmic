# zmic – The Microphone Bridge

Zmic is a tiny C utility that enumerates ALSA capture devices and bridges a selected microphone directly into a running JACK (or PipeWire JACK) graph as a playback (output) client.

Useful when you want a raw or lightly processed system mic to appear in JACK for routing to other apps, streaming, or monitoring e.g Zoom, OBS.

### Features

-   Interactive ALSA device selection (card / device).
-   Opens the capture device (S16_LE) and exposes one or two JACK output ports.
-   Mono inputs duplicated to stereo; stereo preserved.
-   Linear real‑time resampling when ALSA rate != JACK rate (basic, low CPU).
-   Auto‑connects to the first two JACK playback (input) ports (e.g. system playback) for quick monitoring.
-   Graceful shutdown on Ctrl‑C; cleans up ports.

### Build

Dependencies: ALSA dev headers, JACK (or PipeWire JACK shim), a C compiler.

On Debian/Ubuntu:

```sh
sudo apt install build-essential libasound2-dev libjack-jackd2-dev
```

Compile:

```sh
make            # optimized build -> build/zmic
make debug      # with AddressSanitizer/UBSan
```

### Usage

Start your JACK server (or ensure PipeWire JACK is active), then:

```sh
./build/zmic
```

-   You’ll see a numbered list of capture devices. Select a device by entering its index.
-   Zmic creates JACK ports `zmic_bridge:in_l` (and `in_r` if stereo) and auto‑connects them to the first available playback ports.

### Stopping

Press Ctrl‑C. The client deactivates, unregisters ports, and closes the ALSA device.

### Notes

-   Linear resampling is intentionally simple; audio quality is acceptable for speech, but music may benefit from a higher quality method (PRs welcome).
-   If you don’t see ports, confirm JACK is running (`jack_lsp`) and that no name collision occurs.
-   PipeWire’s JACK compatibility layer may report library allocations as leaks under ASan; these are typically persistent globals inside the shim, not true leaks in Zmic.
