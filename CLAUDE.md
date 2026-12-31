# DATV Tx: notes for Claude

OBS Studio plugin. Takes OBS programme video and sound, encodes H.265 or H.264 + AAC,
builds a transport stream, modulates DVB-S2 or DVB-S and transmits through an
ADALM-Pluto, a HackRF One, a LimeSDR Mini or (branch `Muntjack`, no hardware yet) a Muntjac, or sends the stream by UDP to another device. The user is a radio amateur on Windows with OBS 33.0.x, a Pluto on
standard firmware (F5OEO PlutoDVB2 firmware also possible; old F5OEO
versions only take RTMP and are not supported) and libiio 0.26. More
transmitters will be added one at a time, hence the general name: see `src/radio.h`.

This software keys a real transmitter. Never weaken the order in "Transmitter
rules", and say plainly what was tested on hardware and what was only emulated.

## Commands (Ubuntu 24.04 or WSL 2, not native Windows)

    ./setup-dev.sh            # once: packages, and ./deps (about 1 GB)
    ./test/run.sh             # real OBS -> emulated Pluto -> independent receiver
    ./test/run.sh '{"modulation":"8PSK","fec":"2/3","pilots":true}'  # with other settings
    ./test/run.sh '{"symbol_rate_ks":1000}' 1000000 4      # rate, samples/symbol
    ./test/run.sh '{"standard":"DVB-S","fec":"3/4"}'       # DVB-S
    ./test/run-f5oeo.sh       # F5OEO mode: real MQTT broker, simulated firmware
    ./test/run-f5oeo.sh '{}' '' kill   # OBS crashes on the air; see the script
    ./test/run-f5oeo.sh '{}' --fw=tezuka  # simulated Tezuka firmware instead
    ./test/run-stream.sh      # "stream" mode: plain UDP to a test receiver
    ./test/run-radio-sim.sh hackrf|lime|muntjac  # simulated radio; 5th argument: a fault, see fake_*.*; KILL=1, TAG=
    ./test/run-radio.sh hackrf|lime      # REAL radio, TRANSMITS: 40 dB into a Pluto's RX. See the script
    ./test/run-radio.sh pluto # REAL Pluto, TRANSMITS: dummy load on TX. It records its own leakage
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
| `src/channels.cpp` | The channel list: `channels.txt` in the plugin's configuration folder, with the QO-100 channels as the default |
| `src/output.cpp` | The OBS output: threads, frame picking, rate and frequency planning, Pluto / UDP / file paths |
| `src/encoder.cpp` | H.265, H.264 and AAC through the FFmpeg that OBS ships |
| `src/tsmux.cpp` | Transport stream multiplexer, pulled by the modulator |
| `src/dvbs2.cpp` | DVB-S2 modulator and pulse shaping; `ldpc_tables.h` are standard tables |
| `src/dvbs.cpp` | DVB-S modulator; shares the pulse shaping in `dvbs2.cpp` |
| `src/radio.cpp` | Table of radios (range, levels) and the `RadioTx` interface for those that take samples |
| `src/dynlib.cpp` | Loading libraries at run time |
| `src/hackrf.cpp` | HackRF One control; libhackrf loaded at run time |
| `src/lime.cpp` | LimeSDR Mini control; LimeSuite loaded at run time |
| `src/muntjac.cpp` | Muntjac control: serial port, packing of symbols, its messages |
| `src/pluto.cpp` | Pluto control; libiio 0.x or 1.x loaded at run time |
| `src/f5oeo.cpp` | F5OEO PlutoDVB2 firmware: small MQTT client, settings, transmitter on and off |
| `src/controls_button.cpp` | Button in the OBS Controls panel, and the gear beside it that opens the settings |
| `src/status_label.cpp` | Updates the status text in an open settings window |

## Transmitter rules

- Set the attenuator to -89.75 dB before tuning: retuning runs calibrations that
  would be radiated. Open it only after valid signal reaches the DAC.
- HackRF: no attenuator and no PTT. Tune with the transmit path off, start with gain 0,
  amplifier off and silence, raise the gain only when signal has reached USB
  (`signal_present()`). On stop: gain 0, amplifier off, transmit off.
- LimeSDR Mini: most pad loss (register 0x0101), read back, before the transmitter goes on.
  Its calibration needs the transmitter on and radiates, so it starts at the most loss and gives
  way only as far as needed. PTT (GPIO0) goes on only after the calibration and real signal: the user
  says that people rely on that for their amplifiers. On stop: loss, PTT, transmitter off, stream.
- Muntjac: no PTT, and power 0 is only 20 dB below our maximum. Power 0 until it says TX_STARTING, also
  when it restarts itself after an underflow. On stop: power 0, settings with the transmitter off, wait for NORMAL_STOP.
- F5OEO mode: the same order by MQTT, each step confirmed by the firmware. Its
  `tx/mute` is LO power-down, and PTT follows it, so both change together. The last
  will on the connection mutes the Pluto if we vanish: never connect without it.
- On stop: attenuator first, then PTT off, then LO power-down, then disconnect.
- A callsign is required (sent as the service name). Default level is -30 dB.
- Typing "-25" passes through -2 dB: `level()` lets a rise wait until the value has
  been still for a second. A reduction is immediate. Never bypass it.
- Channel and "Other frequency" always mean the on-air frequency. The Pluto
  frequency is derived in `plan_frequency()`.

## Things that were learned the hard way

- **Windows is built with MinGW.** OBS and FFmpeg have C interfaces, so that
  works, but Qt does not: `controls_button.cpp` and `status_label.cpp` look up
  MSVC-mangled Qt names.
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
- A list whose saved value is not among its items makes OBS choose the first item and save it: for the channel that
  would change the frequency unasked. So `fill_channels()` always adds the chosen frequency.
- `channel_text` exists in the settings only while the channel list is edited, which is also what shows the editor. It is
  taken out before settings are saved.
- `obs_source_update_properties()` rebuilds the window, which interrupts typing and
  closes open lists: never call it on a timer. `status_label.cpp` changes only the
  text, and knows our window by its "Audio bitrate (AAC)" label,
  which must stay visible in every mode. The status must stay the
  first label. Its Windows code can be run from WSL as a small MinGW program placed
  next to the Qt DLLs in deps/obs-win/bin/64bit.
- libiio 1.0 for Windows installs a `libiio.dll` "compatibility layer" whose 0.x
  functions are not exported. `pluto.cpp` then uses `libiio1.dll` directly.
- Since 1.5.0 the Windows package has its own `libiio.dll` (`build-libiio-dll.sh`: 0.26 with libusb and
  libxml2 inside, USB and network only). It is tried before an installed one. The script takes out
  libiio's `setlocale()` for MinGW, which changes the locale of the whole process for a moment.
- `usb:` is a scan, and once in about 80 starts with our build (never in 46 with Analog Devices')
  it found nothing while the Pluto was there, hence the two retries in `PlutoTx::open()`. Opening
  and closing alone, 200 times each with our and with Analog Devices' build, never failed.
- At 4 MS/s to the Pluto (1000 and 2000 kS/s), making a block and then sending it on one thread left gaps:
  75 of 180 seconds on `usb:`, every second on `ip:192.168.2.1`, with Analog Devices' libiio too. Since
  1.5.0 the next block is made on a second thread there as well (`parallel` in `run_modulator()`): none in
  240 seconds on `usb:`, none in 15 on `ip:`. `test/pluto_gaps.c` sees gaps in the DAC's underflow flag;
  recordings and short tests mostly do not.
- The Pluto shares its sample rate between receiver and transmitter: `pluto_rx.c` leaves a right one alone.
- OBS 33 loads plugins from
  `C:\ProgramData\obs-studio\plugins\datv-tx\datv-tx.dll`. The older
  `bin\64bit` layout is legacy there. OBS 30 (Ubuntu) still needs it.
- The multiplexer advances its clock with transmitted bits and follows the PC
  clock at most 100 ppm. Do not replace that with wall-clock PCR.
- PCR interval: 80 ms until 2026-12-29, when a user's analyser flagged it. `pcr_slots()` now
  keeps it at or below 36 ms. Below about 113 kbit/s it is 3 packets, so 40 to 45 ms: more
  often would take room from audio and tables, because a PCR packet carries only video.
- FFmpeg's AAC encoder overshoots its target by up to 60 % at low rates; the
  "fast" coder stays closer. AAC frames are grouped by `plan_audio()` so that the
  padding to whole packets does not waste the channel.
- USB 2 does not carry 6 or 8 MS/s to the Pluto: the signal pulses and nothing in
  libiio reports it. Stay at or below 4 MS/s, which is proven. The emulator does
  not show this.
- 4000 kS/s needs 8 MS/s, so `start()` only accepts it for `ip:` addresses other
  than 192.168.2.1 (network over USB), and for the UDP and file modes. Modulating
  and sending in turn on one thread did not keep up on the emulator; above 2000 (Pluto: at 4 MS/s)
  the next block is made on a second thread while one is sent. Run only one such
  test at a time.
- F5OEO PlutoDVB2 firmware (github.com/F5OEO/plutosdr-fw and pluto-ori-ps, read at
  release 0.5.16.7): topics are `cmd/pluto/CALL/...` and `dt/pluto/CALL/...`, status
  once a second. It listens on 230.10.0.1:1234 until `tssourceaddress` is set, and
  leaks a socket each time, so set it only if different. An empty payload crashes it.
  DVB-S 7/8 must be sent as 8/9. Frequencies go through a float (up to 256 Hz off).
  `digitalgain` while the modulator is off hangs the Pluto until its watchdog
  restarts it (seen on a Pluto+). It replaces our SDT with its stored callsign. `cmd/pluto/call` writes flash and
  reboots. The user reports that the newer F5OEO firmware project does not run on the
  Pluto or Pluto+, so do not refer to it.
- PlutoDVB2 0.5.16.7, measured on the Pluto+: after DVB-S the DVB-S2 modulator stalls
  the first few starts and falls back to "pass" within 2 s, so `open()` watches it
  muted and retries. At 4000 kS/s QPSK 5/6 and 2/3 (2/3 without pilots only), normal
  frames, have extra symbols in every frame. The user wants a warning for that, not a
  refusal: other firmware versions may be better.
- Tezuka firmware (github.com/F5OEO/tezuka_fw, DATV only on Zynq 7020 boards; pluto-ori-ps branch `tezukadvb`,
  read at d76565f, never run by us): same topics, and it also reports "PlutoDVB2-...(F5OEO)". `tx/mute 1`
  also pauses the modulator while its queue (100 frames) fills, and leaving "pass" mutes by itself. So
  `open()` sends `tx/stream/run 1` after the mute, before it watches the modulator. For DVB-S2 it no longer
  corrects the PCR for its padding, and it rewrites continuity counters, which hides lost UDP packets.
  The callsign: nothing listens to `cmd/pluto/call`; it is `cmd/operator/callsign` (since 2026-07-31, no "/"), then
  `cmd/system/reboot`. `state/operator/callsign` is an echo at first, then every 2 s what is really stored. `store_callsign()` tries
  that first. Its issues 419 and 431: DVB-S2 broken in its FPGA from 0.3.17 to 0.3.20, on the LibreSDR too, fixed in 0.3.21.
- The simulator only knows what we have read or seen. Try new commands on a real
  Pluto one by one, muted.
- HackRF: a thin USB cable made its transmit input jam (transfers accepted by libhackrf,
  `m4_count` stays 0) or all commands fail. It survives closing and opening. `hackrf_reset()`
  clears the first, only a port reset or replugging the second. `open()` checks that
  samples flow and resets once. On the air a jam stops with an error.
- `hackrf_stop_tx()` does nothing in a process that did not start it; closing does send
  "off". That is why `connect()` opens, silences, closes and opens again.
- HackRF needs at least 8 MS/s: its narrowest filter is 1.75 MHz.
- The HackRF test runs natively on Windows, started from WSL: `winhost.cpp` loads the
  Windows DLL in the OBS libraries without the OBS window, from a copy in %TEMP%.
  leandvb often does not lock on short recordings; `measure.py` gives the MER.
- Lime: `LMS_Close` leaves it transmitting, and opening does not stop what a crash left; `LMS_Init` does.
  After `LMS_Init` the pad loss is 0, but the transmitter is off.
- Lime: do not use LimeSuite's gain functions. Their automatic baseband gain (CG_IAMP) came out as
  2 or 63 on the same radio. Gain 7 with the 5 MHz filter was best, 12 with 10 MHz.
- Lime: above 2 GHz LimeSuite can leave the RF switch on the low band, 20 dB down. So `set_path()`.
- Lime above 2 GHz: the second harmonic of the signal pulls the VCO. MER at 2409 MHz: 16 dB; 19 with the
  highest PLL pump current; 23 with the second, stronger calibration as well. The first loss at which
  calibration succeeds gives a poor DC correction. Tuning 1 MHz beside the signal with the NCO gave 35 dB
  (3400 MHz: 33 instead of 10), but the carrier is then at -30 dBc (3400 MHz: -13) and the
  image at -33 on other people's frequencies. Not done for that reason.
- Lime: registers from 0x0100 exist per channel, chosen by 0x0020. 0x0121 also holds the VCO's
  capacitor code: overwriting it unlocks the PLL.
- Lime on Windows: users have FTDI's driver, and a library sees only the driver it was made for. Two
  builds of LimeSuite (`build-lime-dll.sh`), tried in this order: `LimeSuite-ftdi.dll` with FTDI's FTD3XX.dll
  1.2 from the LimeSuite source, for driver 1.3 and older (never tested on a real one); `LimeSuite.dll` with
  libusb, for driver 1.4, which is WinUSB, and for libusbK. Do not ship FTDI's 1.4 library: its licence
  allows that only to device makers, and it failed to read from the Lime.
- Lime with WinUSB: libusb's reset of the pipes seems to jam the FT601 until it is unplugged, so it is left out. About one
  start in ten has a command that times out with nothing sent, and LimeSuite then goes on without it: it
  is repeated. Leftover answers are read away at opening. After a process was killed on the air,
  Windows keeps it and the Lime until it is unplugged; usbipd cannot free it either.
- With FTDI's library ", index=0" follows the serial number in LimeSuite's device list.
- "transfer HANDLE is NULL" on stderr seems harmless: libusb looks at the transfer after it has finished.
- Lime: the FPGA does not report gaps. `gaps_` is an estimate from the time between writes.
- Muntjac, all from reading G4EWJ's `muntjacsdr_dvb.c` 1v0u and disassembling firmware 1v0p, nothing measured:
  - It takes symbol numbers (the ETSI labels, PL scrambling and header included) and shapes them itself, roll-off
    0.35 whatever the settings record says (fitted from its QPSK filter; 8PSK assumed). `samples_per_symbol()` 1 means that.
  - "333" is 1e6/3. USB id 2e8a:000a is that of any Pico, so it is known by its answer. Never open the
    port at 1200 baud: that starts its boot loader. DTR on is assumed to be needed.
  - Settings at least once a second with a new sequence number, or it switches off. A change in the first 40 bytes of the
    record restarts it. After a fault it ignores everything until USB has been silent for 0.5 s.
  - It starts with 512 ms in its buffer (must come within 2 s) and makes USB wait when 15/16 of 160 KiB are full.
    `write()` keeps the pace by the PC clock and sends one frame early at each BUFFER_LOW.
  - Power 0 to 31; we stop at 20 like Portsdown, plus 2 for 8PSK. Carrier values: `data/muntjac/<serial>.mjo`, not shipped.
- The Pluto as test receiver: its DC and I/Q tracking spoils a signal within a few kHz of its centre,
  so `run-radio.sh` tunes beside it. It cannot record at 2 MS/s or less.
- Do not run `run-radio-sim.sh` beside several other tests: the simulated signal is interrupted
  and leandvb can then decode for many minutes.
- leandvb fails on short-frame 2/5 because of an error in its own table.
- libiio's emulator accepts samples without a rate limit; `test/rate_proxy.py`
  provides one and logs the commands.
- `DATV_TX_AUTOSTART`, `DATV_TX_AUTOOPEN` and `DATV_TX_LIBIIO1` are environment
  variables for tests only.

## State at 1.0.0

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

Version 0.8.0 adds 4000 kS/s (experimental): emulator and local UDP only. The user
confirmed 333 and 2000 kS/s over USB, and that the 4000 menu entry and its warning
display properly in Windows OBS.

Version 0.9.x controls the F5OEO PlutoDVB2 firmware by MQTT. 0.9.0 crashed the
user's Pluto+ (`digitalgain`). 0.9.1, tested by us on that Pluto+ (0.5.16.7, USB,
dummy load, Linux OBS), recorded with its own receiver and decoded by leandvb: DVB-S2
333 and 4000 kS/s, DVB-S 1000 kS/s, and OBS killed on the air. The user confirmed
storing the callsign, and 333 and 4000 kS/s with 0.9.1 in Windows OBS. The FEC
settings with a warning at 4000 failed to decode there too; they stay selectable.

Version 0.9.2: the status updates itself, "Stop automatically" and "Refresh status"
are gone. Emulator only so far; the label code also ran with the Windows Qt of OBS 33.

Version 0.9.3: typed level fixed (`level()`), and the F5OEO stream rate is fixed at 90 %
of the channel (`UDP_SHARE`), no longer a setting. Emulator and simulator only.

Version 1.0.0 is 0.9.3 with the Pluto address and UDP port directly below "Send to".
The user reports 1.0.0 "tested working OK on Windows OBS", without saying which firmware,
rates or functions.

Version 1.1.0 adds the HackRF One and puts the Pluto behind `RadioTx`. Tested by us with a
HackRF One through 40 dB into a Pluto, natively on Windows but without the OBS window; see
the README. After the process was killed on the air, the modulation stopped, a carrier 43 dB
down stayed, and Windows kept the dead process and the HackRF until it was unplugged (seen
both times it was tried). Pluto modes: emulator only since the change.

Version 1.2.0 adds "UDP stream to another device", mode `stream`: `run_ts()` without the
F5OEO control. The mode called `udp` is the F5OEO firmware, kept for old settings. The rate is
90 % of the chosen modulation's channel, or entered by hand; then the modulation settings
are hidden and may be invalid. Tested by us from Linux OBS,
and from Windows with `winhost.cpp` into WSL, to test receivers only. Measure rates in WSL with
CLOCK_MONOTONIC_RAW: its normal clock was 2 % off while it was being corrected.
On 2026-12-29 the user reported the HackRF and UDP outputs of 1.2.0 "tested with a Ryde Rx.
Working as expected", without saying which rates, or which device modulated the UDP stream.
The Pluto was "also checked OK" with it, without saying which firmware.
The up-converter setting "has been tested OK" with the LO below.
On the same day the user said 4000 kS/s "has been tested on the F5OEO firmware and the HackRF",
so its menu entry is no longer marked experimental. The note for the standard firmware still
says so, because that is untested on a real Pluto.

Version 1.2.1: shorter PCR interval, no "experimental" at 4000 kS/s, and the gear beside the
Controls panel button. The gear has the object name of the virtual camera's one, so that OBS
themes size it. Emulator and simulators only, and the button also in a small program with the
Windows Qt of OBS 33. The user then reported it "tested OK on Windows OBS", without saying which
radio, rates or functions.

Version 1.3.0 adds the LimeSDR Mini. Tested by us with the user's Mini 1.2 (libusbK driver) through
40 dB into a Pluto+, natively on Windows but without the OBS window; see the README. Pluto, F5OEO,
UDP and HackRF: emulator and simulators only since the change.

Version 1.3.1: works with FTDI's driver, because the user reported that 1.3.0 did not find the Lime on
another computer. Tested by us in the same way with driver 1.4.0.1. The FTDI 1.3 driver is untested.
The user then reported "Tested OK. Using Driver V1.4" from the other computer, without saying which
rates, frequencies or functions.

Version 1.4.0, the first release with the LimeSDR Mini, is 1.3.1 with only the number changed.

Version 1.5.0 puts libiio 0.26 into the Windows package. Tested by us with the user's Pluto+ (standard
firmware, dummy load), natively on Windows but without the OBS window; see the README. The other modes:
emulator and simulators only since the change. The user then reported it "tested OK on Windows OBS,
libiio shows its own version is in use", without saying which rates or functions.

Version 1.5.1: a user with a LibreSDR and Tezuka reported that 4000 kS/s in F5OEO mode almost worked, with a
broken and freezing picture (Tezuka version, FEC and receiver not known). The queue described above is fixed, but
whether it was the cause is not known. Tezuka: simulator only. PlutoDVB2 0.5.16.7 tested by us on the user's
Pluto+ (dummy load, Windows DLL without the OBS window), see the README; the stall after DVB-S happened twice and was
retried while muted. To record the F5OEO mode with the Pluto's own receiver: leave the sample rate alone (it was
32, 32 and 4 times the symbol rate at 333, 1000 and 4000 kS/s), receiver gain 71 and level -10 dB; at -30 dB too little leaks.

Version 1.5.2: "Store callsign" also works with Tezuka. Simulators only.

Branch `Muntjack` (started 2026-12-30, version number not changed): Muntjac, simulator only. The user does not have one yet.
To check first when it comes, into a dummy load: found on Windows (DTR, COM port search); the messages in the log; power 0 at the
start and a live level change; no output after stop and after OBS is killed; width (roll-off 0.35) and shoulders; a decode of
QPSK and 8PSK; an hour without BUFFER_LOW trouble; the carrier with and without the .mjo file.

Same branch: the channel list can be edited, in the window or as a file. Tested by us in OBS 30 on Linux. On
2026-12-31 the user reported "Seems to work OK on Windows", without saying which functions or radio.

Not yet confirmed on hardware: Muntjac, Tezuka, the Lime on Linux, with FTDI's 1.3 driver, and the Mini 2, 4000 kS/s with standard firmware, a Pluto over Ethernet, an up-converter with its LO above (inverted spectrum), long runs in F5OEO mode, libiio 1.x,
runs longer than 2 hours.

Up to 0.1.3 the plugin was called `pluto-datv`; settings are taken over.
