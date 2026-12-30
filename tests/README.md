# Offline playback checks

Run these from the repository root. All HTTP inputs are synthetic. The MP3 is a generated two-second 440 Hz tone. No QQ account, songs, console keys or Switch firmware are required.

## NRO on an emulated CPU

Build with devkitA64 and keep the matching unstripped ELF beside the NRO. With Python 3, Unicorn 2.1.4, pyelftools 0.33 and FFmpeg installed, run `python3 tests/nro_smoke.py`.

The test compares loadable ELF segments with the NRO after the header, applies RELR relocations, and executes the NRO's AArch64 functions in Unicorn. It covers selected API, playlist, player, stream, decoding, resampling and audio queue paths. The fixture uses the C++ object layout of these devkitA64 builds. Check offsets against ELF debug information if the compiler or object layout changes.

The harness supplies memory, simulated HTTP responses, simplified file operations, and an audio buffer sink. Workers run synchronously. It does not boot Horizon, launch hbmenu, display the UI, or produce physical sound.

## Host integration

Run `python3 tests/login.py` with g++, libcurl development headers, OpenSSL and FFmpeg. This compiles the C++ sources for Linux and routes libcurl requests to a local TLS fixture. This test includes real worker threads, a temporary cache, synthetic login, a primary 404 followed by a working alternate, a missing alternate, and direct streaming. It checks that no cookies reach the simulated media hosts and that diagnostic output omits private test values.

## For You and playback queue

The host HTTPS fixture verifies the personalized radio request, session requirements, track metadata, duplicate handling, missing or malformed results, service error codes and diagnostic redaction. The ARM64 checks exercise guest and signed-in navigation, continuous recommendations, manual refresh while playing, retries and skipping a pending track. Test data is synthetic. Actual personalization and account eligibility require a device and a valid session.

```sh
g++ -std=c++17 -Isrc tests/queue.cpp -o /tmp/qqm-queue-test
/tmp/qqm-queue-test
```

## Audio queue

```sh
g++ -std=c++17 -Itests/mock -Isrc tests/audio.cpp src/audio_out.cpp src/util.cpp -o /tmp/qqm-audio-test
/tmp/qqm-audio-test
```

## Sound controls and listening profiles

Run the profile test in a temporary directory because it creates local cache files.
The DSP test uses synthetic tones and impulses at 48 kHz. The NRO smoke test also
drives the sound and EQ menus using emulated controller input.

```sh
g++ -std=c++17 -O2 -Isrc tests/effects.cpp -o /tmp/qqm-effects
/tmp/qqm-effects
g++ -std=c++17 -Itests/mock -Isrc tests/listening.cpp src/cache.cpp src/util.cpp -o /tmp/qqm-listening
(cd "$(mktemp -d)" && /tmp/qqm-listening)
```

## Stream diagnostics

The first read must complete during a simulated 1490 ms cache write. The
second waits for the rest of that write and 90 ms of simulated network delay. No network access is used.

```sh
g++ -std=c++17 -pthread -Itests/mock -Isrc tests/stream_trace.cpp src/stream.cpp src/util.cpp -Wl,--wrap=fwrite -o /tmp/qqm-stream-trace
(cd "$(mktemp -d)" && timeout 10 /tmp/qqm-stream-trace)
```
