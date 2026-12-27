# DATV Tx: notes for Claude

OBS Studio plugin. Takes OBS programme video and sound, encodes H.265 or H.264 + AAC,
builds a transport stream, modulates DVB-S2 or DVB-S and transmits through an
ADALM-Pluto. The user is a radio amateur on Windows with OBS 33.0.x, a Pluto on
standard firmware (F5OEO Tezuka firmware also possible; old F5OEO
versions only take RTMP and are not supported) and libiio 0.26. More
transmitters may be added, hence the general name.

This software keys a real transmitter. Never weaken the order in "Transmitter
rules", and say plainly what was tested on hardware and what was only emulated.

## Commands (Ubuntu 24.04 or WSL 2, not native Windows)

    ./setup-dev.sh            # once: packages, and ./deps (about 1 GB)
    ./test/run.sh             # real OBS -> emulated Pluto -> independent receiver
    ./test/run.sh '{"modulation":"8PSK","fec":"2/3","pilots":true}'  # with other settings
    ./test/run.sh '{"symbol_rate_ks":1000}' 1000000 4      # rate, samples/symbol
    ./test/run.sh '{"standard":"DVB-S","fec":"3/4"}'       # DVB-S
    ./package-windows.sh      # dist/datv-tx-windows-obs33.zip

A pass: "CC errors 0", 0 memory leaks, OBS exits, first and last attenuator
write -89.75. Late or skipped pictures on a slow machine are only the software
encoder running out of CPU. Samples per symbol: smallest integer >= 4 that gives
at least 2.2 MS/s (333 kS/s -> 7, 500 -> 5, 1000 -> 4), but 2 for 1500, 2000 and
4000.

For a release, change the version in `src/output.h` and `CMakeLists.txt`,
and update "What has been tested" in the README honestly.

## Source map

| File | Role |
|---|---|
| `src/plugin.cpp` | Module entry, settings window, settings per OBS profile, hotkeys, button logic |
| `src/output.cpp` | The OBS output: threads, frame picking, rate and frequency planning, Pluto / UDP / file paths |
| `src/encoder.cpp` | H.265, H.264 and AAC through the FFmpeg that OBS ships |
| `src/tsmux.cpp` | Transport stream multiplexer, pulled by the modulator |
| `src/dvbs2.cpp` | DVB-S2 modulator and pulse shaping; `ldpc_tables.h` are standard tables |
| `src/dvbs.cpp` | DVB-S modulator; shares the pulse shaping in `dvbs2.cpp` |
| `src/pluto.cpp` | Pluto control; libiio 0.x or 1.x loaded at run time |
| `src/controls_button.cpp` | Button in the OBS Controls panel |

## Transmitter rules

- Set the attenuator to -89.75 dB before tuning: retuning runs calibrations that
  would be radiated. Open it only after valid signal reaches the DAC.
- On stop: attenuator first, then PTT off, then LO power-down, then disconnect.
- A callsign is required (sent as the service name). Default level is -30 dB.
- Channel and "Other frequency" always mean the on-air frequency. The Pluto
  frequency is derived in `plan_frequency()`.

## Things that were learned the hard way

- **Windows is built with MinGW.** OBS and FFmpeg have C interfaces, so that
  works, but Qt does not: `controls_button.cpp` looks up MSVC-mangled Qt names.
  Do not link Qt. The settings window is OBS's own properties dialog on a hidden
  private source for the same reason.
- FFmpeg structures are tied to the major version. OBS 33 has avcodec-62. A new
  OBS major version needs new versions in `setup-dev.sh`, `build-windows.sh` and
  probably a separate build.
- Windows OBS has no libx265. Encoders there: hevc_nvenc, hevc_amf, hevc_mf, and
  for H.264 libx264, h264_nvenc, h264_amf, h264_mf.
- Never pass C runtime objects between OBS and the plugin on Windows (`os_fopen`
  returns a FILE of another runtime; writing to it hung). Use `create_file()`.
- The Windows DLL can be tested under Wine without the OBS window: a small MinGW
  program that calls obs_startup, obs_reset_audio, obs_reset_video with
  libobs-opengl, opens the module, and starts `datv_tx_output` in tsfile mode
  with H.264. Run it from deps/obs-win/bin/64bit.
- `obs_output_force_stop()` on an idle output makes OBS hang on exit. Use
  `output_stop()`.
- OBS replaces its video when a profile with other video settings is chosen and
  updates only its own outputs. `transmit()` must call `obs_output_set_media()`
  before each start, or the next start crashes OBS. A profile change while
  connecting cancels the start.
- Settings belong to the OBS profile (`datv-tx.json` in its folder). Every profile
  gets its own hidden source, so a window left open cannot write into another
  profile. They are swapped only off the air. `obs_output_update()` only adds
  values: clear the output's settings first, or a frequency leaks between
  profiles. Do not take OBS's hotkey lock while holding `control_lock`.
- Property button callbacks must not trigger a rebuild of the window; that
  deletes the button being clicked. Change the properties and return true.
- libiio 1.0 for Windows installs a `libiio.dll` "compatibility layer" whose 0.x
  functions are not exported. `pluto.cpp` then uses `libiio1.dll` directly.
- OBS 33 loads plugins from
  `C:\ProgramData\obs-studio\plugins\datv-tx\datv-tx.dll`. The older
  `bin\64bit` layout is legacy there. OBS 30 (Ubuntu) still needs it.
- The multiplexer advances its clock with transmitted bits and follows the PC
  clock at most 100 ppm. Do not replace that with wall-clock PCR.
- FFmpeg's AAC encoder overshoots its target by up to 60 % at low rates; the
  "fast" coder stays closer. AAC frames are grouped by `plan_audio()` so that the
  padding to whole packets does not waste the channel.
- USB 2 does not carry 6 or 8 MS/s to the Pluto: the signal pulses and nothing in
  libiio reports it. Stay at or below 4 MS/s, which is proven. The emulator does
  not show this.
- 4000 kS/s needs 8 MS/s, so `start()` only accepts it for `ip:` addresses other
  than 192.168.2.1 (network over USB), and for the UDP and file modes. Modulating
  and sending in turn on one thread did not keep up on the emulator; above 2000
  the next block is made on a second thread while one is sent. Run only one such
  test at a time.
- leandvb fails on short-frame 2/5 because of an error in its own table.
- libiio's emulator accepts samples without a rate limit; `test/rate_proxy.py`
  provides one and logs the commands.
- `DATV_TX_AUTOSTART`, `DATV_TX_AUTOOPEN` and `DATV_TX_LIBIIO1` are environment
  variables for tests only.

## State at 0.8.0

Confirmed by the user on real hardware (versions 0.1.x): 437 MHz into a Ryde
receiver at 333, 500 and 1000 kS/s, and the Controls panel button.
H.264 also confirmed.

Version 0.6.0, by the user on 437 MHz into a Ryde (OBS 33, Pluto firmware 0.40,
libiio 0.26, Intel encoder, dummy load): start, stop and PTT, all 22 modes of
DVB-S2 and DVB-S, pilots, short frames, roll-offs, H.264 and H.265, audio from
8 kbit/s, and 2 hours at 333 kS/s DVB-S2 without a late or dropped picture.
Symbol rates 125 to 1000 kS/s work, except DVB-S at 125, which the Ryde did not
lock to (leandvb decodes it; cause not known). 1500 and 2000 failed in 0.6.0 at
6 and 8 MS/s. With 2 samples per symbol (0.6.1) both work on the Pluto, and the
user saw no images on a spectrum analyser.

Version 0.7.0: the user confirmed that settings per OBS profile work on the Pluto
in Windows OBS. Switching while connecting or on the air, and creating, removing
profiles were tested by us on the emulator only. Renaming a profile, and the
"save changes?" question of a window left open, were not tested at all.

Version 0.8.0 adds 4000 kS/s (experimental): emulator and local UDP only.

Not yet confirmed on hardware: 4000 kS/s, a Pluto over Ethernet, up-converter setting, F5OEO Tezuka UDP mode, libiio 1.x,
runs longer than 2 hours.

Up to 0.1.3 the plugin was called `pluto-datv`; settings are taken over.
