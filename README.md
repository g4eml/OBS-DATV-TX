# DATV Tx for OBS Studio

Sends the OBS programme output (picture and sound) as H.265 or H.264, with AAC
sound, in DVB-S2 or DVB-S to an ADALM-Pluto, a HackRF One or a LimeSDR Mini. It can also send the
transport stream by UDP to another device that does the modulation. The defaults are DVB-S2, 333 kS/s,
QPSK 2/3, roll-off 0.20.

You need an amateur licence that covers the frequency you use.

This development branch also has a first version of support for the Muntjac SDR. **It has never been
used with a real Muntjac**, only with a simulated one.

## Install on Windows (OBS 33.x, 64-bit)

1. Close OBS.
2. Copy the `datv-tx` folder from the zip into
   `C:\ProgramData\obs-studio\plugins\` (create `plugins` if needed). You should
   end up with
   `C:\ProgramData\obs-studio\plugins\datv-tx\datv-tx.dll`.
3. Install the driver of your radio, if it needs one:

| Radio | Driver |
|---|---|
| ADALM-Pluto | The Pluto USB driver from Analog Devices: github.com/analogdevicesinc/plutosdr-m2k-drivers-win/releases |
| HackRF One | Windows installs it by itself |
| LimeSDR Mini | FTDI's D3XX driver. Windows usually installs it when you plug the Lime in. If not, get it from ftdichip.com |
| Muntjac | None. Windows shows it as a COM port |

The libraries for the first three are included. You do not need to install libiio, LimeSuite or Zadig. If
libiio is already installed for other programs, it can stay: the plugin uses its own copy. For the
Lime, the WinUSB and libusbK drivers that Zadig installs should work too.

**H.265** on Windows needs a graphics chip that can encode it: NVIDIA (NVENC), AMD
(AMF), or Intel and others through Windows Media Foundation. **H.264** works on any
PC, because OBS includes the x264 software encoder.

## Install on Linux

There is no ready-made Linux version, because a plugin has to match the OBS and
FFmpeg versions of the system it runs on. Build it on the computer that will use
it. **On Linux it has only been tested in OBS 30 on Ubuntu 24.04 with an emulated
Pluto**, so start with a dummy load.

For Ubuntu and Debian, with OBS installed by `apt`:

    sudo apt install git cmake g++ pkg-config libobs-dev libavcodec-dev libavutil-dev libsimde-dev libiio0 libiio-utils
    git clone https://github.com/g4eml/OBS-DATV-TX
    cd OBS-DATV-TX
    cmake -B build && cmake --build build
    mkdir -p ~/.config/obs-studio/plugins/datv-tx/bin/64bit
    cp build/datv-tx.so ~/.config/obs-studio/plugins/datv-tx/bin/64bit/

Restart OBS and open **Tools > DATV Tx**.

- Other distributions need the same packages under their own names.
- Build it again after an update to a new major version of OBS or FFmpeg.
- OBS from Flatpak or Snap is separated from the rest of the system. The plugin
  has not been tried there.
- If the Pluto is not found over USB, unplug it and plug it in again after
  installing `libiio-utils`: the rule that gives normal users access needs it. Or
  use the network: set the Pluto address to `ip:192.168.2.1`.
- For a HackRF, install the packages `libhackrf0` and `hackrf`, and plug it in again.
- For a LimeSDR Mini, install the packages `limesuite` and `limesuite-udev`, and plug it in again.
- x265, a software encoder, is used by default. If the PC is too slow for it, set
  Encoder effort to "Fast", choose a smaller picture, or use H.264.

If you report a problem, please give your distribution, the OBS version and how
OBS was installed, and the lines with `datv-tx` from the OBS log.

## Use

**Tools > DATV Tx**

1. Enter your callsign. It is sent as the service name. **Provider name** is the
   second text that receivers show, "Amateur TV" unless you change it.
2. Choose where to send:
   - **Pluto, standard firmware**: the plugin does the modulation itself. All settings are controlled from the OBS Plugin.
   - **Pluto, F5OEO PlutoDVB2 firmware**: the plugin sends a transport stream to UDP
     port 8282 and the Pluto modulates it. All settings are controlled from the OBS Plugin.
     See "F5OEO PlutoDVB2 firmware" below.
     Old versions of the F5OEO firmware that only accept RTMP do not work.
   - **HackRF One**: the plugin does the modulation itself. See "HackRF One" below.
   - **LimeSDR Mini**: the plugin does the modulation itself. See "LimeSDR Mini" below.
   - **Muntjac**: the plugin makes the DVB-S2 symbols and the Muntjac does the rest. See "Muntjac" below.
   - **UDP stream to another device**: the plugin sends a transport stream and controls
     nothing else. See "UDP stream to another device" below.
   - **Test: transport stream file**: no radio. Play the result in VLC.
3. Choose a channel, or "Other frequency". This is always the frequency **on the
   air**. The list has the QO-100 channels until you change it, see "Channel list" below.
   If you use an up-converter, choose where its LO is and enter the LO frequency.
   The radio is then tuned to the difference: with the LO below, on-air minus LO;
   with the LO above, LO minus on-air, and the spectrum is inverted to cancel the
   inversion in the converter. The window shows both frequencies. Example: 2409.25
   MHz with an LO of 1968 MHz puts the Pluto on 441.25 MHz. Enter the measured LO
   frequency if you know it, to 1 Hz.
4. Press **Start transmitting**.

The output level starts at -30 dB and can be changed while transmitting: less power
at once, more power when the value has not changed for a second. Start
low and raise it while you watch the spectrum. On QO-100, QPSK signals should
stay at least 1 dB below the beacon's power density.

The **DATV Tx** button in the OBS Controls panel starts and stops with the same
settings, without opening the window. It is red while on the air and amber while
connecting or stopping. If a start fails, the window opens and shows the reason.
There is no confirmation, so one click transmits. The small gear button beside it
opens the settings window.

**Channel list**: press **Edit channel list** to put your own channels in it, for example those of your
local repeaters, and to change its name. Then press **Save channel list**; the OK button of the window does not save it.
Each line is a channel: the on-air frequency in MHz, a space, and any name.

    Title: Repeater Channels
    1249.25 GB3XY input
    437 70 cm

- `Title:` is the name of the list in the window. Lines that start with `#` are ignored.
- Write the frequency with a point, not a comma. Each frequency can be in the list only once.
- "Other frequency" is always added at the end.
- The list is the file `channels.txt`, which you can also edit with Notepad and copy to other computers. On Windows it is in
  `%APPDATA%\obs-studio\plugin_config\datv-tx\`, on Linux in `~/.config/obs-studio/plugin_config/datv-tx/`.
  After that, open the settings window again. Lines that the plugin does not understand are left out,
  and the window says which.
- To get the QO-100 list back, delete the file.
- All OBS profiles use the same list, and each remembers its own frequency. If that is no longer in the list, it stays
  selected and is marked "not in the list".

**Standard**: DVB-S2 carries more video in the same bandwidth and works with weaker
signals. DVB-S is for receivers that cannot do DVB-S2. It always uses QPSK and
roll-off 0.35, with FEC 1/2, 2/3, 3/4, 5/6 or 7/8. Many receivers have to be set
to the standard in use.

For DVB-S2, **Modulation** is QPSK or 8PSK, and **FEC** is the share of the bits that carries
data: 1/4 to 9/10 with QPSK, 3/5 to 9/10 with 8PSK. 8PSK and higher FEC values
leave more room for video but need a stronger signal. If you change the
standard or modulation and it does not have the chosen FEC, the nearest lower one
is selected, or the lowest if there is none. 9/10 needs normal frames.

**Pluto, standard firmware**
- Leave the Pluto address at `auto` for a Pluto on USB.
- 1000 and 2000 kS/s are close to what USB can carry, and the plugin does not notice if the
  signal is interrupted, so check it on a receiver. For higher rates the F5OEO firmware works better.

**HackRF One**
- Leave the serial number empty unless you have more than one HackRF.
- The output level goes from -47 to 0 dB in steps of 1 dB. The RF amplifier adds
  about 11 dB and is off unless you tick it. Try without it first.
- It has no PTT output, so an external amplifier needs another way to be switched.
- All symbol rates work over USB, also 4000 kS/s.
- Use a short, good USB cable, plugged straight into the computer. With a thin cable
  the HackRF stopped now and then in our tests.
- Its frequency can be off by some kHz, more at higher frequencies. For narrow
  signals on 13 cm, measure it, or feed 10 MHz into CLKIN.

**LimeSDR Mini**
- Leave the serial number empty unless you have more than one.
- Starting takes about 5 seconds, because it calibrates itself. **Some of the calibration
  signal comes out of the antenna socket.** See "Transmitter safety".
- The output level goes from -52 to 0 dB, in steps of 1 dB down to -10 and 2 dB below that.
- "Drive GPIO0 high" gives a PTT signal on GPIO0. It goes high only after the calibration,
  when the signal is there. It is a low voltage logic signal and needs a transistor or optocoupler.
- The signal is very clean up to 1.3 GHz, good on 2.4 GHz, and poor above 3 GHz, because the
  Lime's oscillator is disturbed by its own signal. Use QPSK with a low FEC there.
- All symbol rates work over USB 3, also 4000 kS/s.

**Muntjac** (not yet tested on a real one)
- DVB-S2 only, at 125, 250, 333, 500 and 1000 kS/s, and 8PSK only up to 500 kS/s.
  What it cannot do is greyed out. For 8PSK, choose 500 kS/s or less first. The roll-off is
  always 0.35, so the signal is wider than with 0.20: 450 kHz at 333 kS/s.
- It transmits on 389.5 to 510, 779 to 1020 and 2400 to 2483.5 MHz.
- Leave the serial number empty unless you have more than one. You can also enter the port, for
  example `COM5`. Try it without a USB hub if it is not found.
- The output level goes from -20 to 0 dB in steps of 1 dB. According to the BATC wiki, 0 dB is about
  +5 dBm. This is power setting 20, the highest that Portsdown uses, because the signal is distorted
  above that. Below about -5 dB it is cleaner. -20 dB is still about -13 dBm, and it does not go lower.
- It has no PTT output, so an external amplifier needs another way to be switched.
- Each Muntjac has a file with values that suppress its carrier, for example `E46164855B312430.mjo`.
  They are in the Portsdown software, in `src/muntjac/cal_files` of github.com/davecrump/portsdown4.
  Copy the one with your serial number, which is in the OBS log, to
  `C:\ProgramData\obs-studio\plugins\datv-tx\data\muntjac\` (create the last folder). It works without
  the file too, with a stronger carrier. The log says whether it was found. The files cover 430 to
  450 MHz and 2.4 GHz.

**4000 kS/s** works with the HackRF One, the LimeSDR Mini and with a Pluto that has the F5OEO PlutoDVB2
firmware. With the standard Pluto firmware it is still experimental: it has not been
tested on a real radio. It is about 4.8 to 5.4 MHz wide, so check your band plan. USB is too slow for it with the
standard firmware. There are two ways to use it with a Pluto:
- **A Pluto on wired gigabit Ethernet**, such as a Pluto+, with firmware that
  behaves like a standard Pluto. Set the Pluto address to `ip:` and its network
  address, for example `ip:192.168.1.50`. The plugin refuses `auto`, `usb:` and
  `ip:192.168.2.1` (the network link over USB) at this rate. It needs about 260
  Mbit/s without interruption. Lost samples are not reported, so check the signal
  on a receiver or spectrum analyser. If the network fails while on the air, the
  plugin cannot switch the transmitter off.
- **F5OEO PlutoDVB2 firmware**. Its documentation gives 4000 kS/s as the highest
  DVB-S2 rate. USB is fast enough for it, because the Pluto does the modulation.

**F5OEO PlutoDVB2 firmware** is at github.com/F5OEO/plutosdr-fw, with versions for
the Pluto and Pluto+. The plugin controls it completely, by MQTT commands to the
Pluto: frequency, level, symbol rate, modulation, transmitter and PTT. Tested with
version 0.5.16.7 on a Pluto+. Start with a dummy load.
- Enter the Pluto's IP address, 192.168.2.1 over USB.
- The firmware sends the callsign that is stored in the Pluto, not the one in the
  plugin, so both must be the same. Press **Store callsign in the Pluto** once. The
  Pluto restarts. Only the first word of the callsign is used. The provider name is
  the firmware's own.
- GPO0 (PTT) always follows the transmitter.
- The DVB-S2 roll-off is always 0.20. An up-converter with its LO above the output
  cannot be used, because the firmware cannot invert the spectrum.
- Starting takes about 9 seconds. The plugin waits until the Pluto has confirmed
  every setting, and does not transmit if one is missing. The first DVB-S2 start
  after DVB-S can take 20 seconds, because the firmware's modulator then needs
  several attempts.
- At 4000 kS/s this firmware version leaves gaps in the signal with QPSK 5/6, and
  with QPSK 2/3 without pilots, both with normal frames. Receivers may not lock.
  The plugin shows a warning, but transmits.
- The **Tezuka firmware** (github.com/F5OEO/tezuka_fw) takes the same commands on boards where it
  supports DATV, such as the LibreSDR. Use this setting for it too. We have only tried it with a
  simulation; one user reported a broken picture at 4000 kS/s before version 1.5.1. Use Tezuka
  0.3.21 or newer: users of a LibreSDR reported interrupted signals or no picture with 0.3.17 to 0.3.20. It
  does not accept a callsign with "/". Before version 1.5.2, "Store callsign in the Pluto" did nothing on Tezuka. Tezuka
  renumbers the packets, so a receiver shows no errors if some are lost on the network.
- Do not control the Pluto with another program at the same time. If the mode or
  the transmitter is changed, the plugin stops.

**UDP stream to another device** is for a modulator or transmitter that takes an MPEG
transport stream by UDP.
- Enter the IP address and port of the device, and set the device to receive UDP on that
  port. The packets are plain UDP, without RTP, with 7 transport stream packets (1316
  bytes) in each.
- Set frequency, level, modulation and PTT on the device itself. The plugin cannot switch
  its transmitter on or off: check what the device does when the stream starts and stops.
- **Calculate the stream bitrate from the modulation**: choose the same standard, symbol
  rate, modulation, FEC, pilots and frame length as on the device. The stream then uses 90 %
  of that channel, and the device has to fill the rest with null packets, as most do.
- Without the tick you enter the **Stream bitrate** yourself. It is the constant rate of the
  whole stream, with sound and null packets. If it is more than the channel carries, the
  picture breaks up.
- UDP gives no answer, so the plugin cannot tell whether the device receives the stream.

**Video format**: H.265 gives the better picture at low symbol rates. H.264 needs
more bits for the same quality, but more receivers and encoders support it. For
H.264 at 333 kS/s, try a smaller picture such as 960x540 or 640x360.

**Audio bitrate**: 8, 12 and 16 kbit/s are for speech at narrow bandwidths, and are
always mono. The top audio frequency is roughly 2, 3 and 4 to 5 kHz.

Start and stop can also be hotkeys (OBS Settings > Hotkeys).

**Profiles**: each OBS profile (Profile menu) has its own settings, for example
333 kS/s on QO-100 in one and 1000 kS/s on 437 MHz in another. A profile that has
none yet starts with a copy of the current ones.
- Switching profile also changes the frequency and output level. Check them
  before you transmit. The window shows the profile's name, and closes when you
  switch.
- If you switch while on the air, the transmission goes on unchanged. The new
  profile's settings are used after you stop.
- If you switch while it is connecting, the start is cancelled.
- The hotkeys are the same for all profiles.
- OBS's own export and import of profiles leaves these settings out. They are in
  `datv-tx.json` in the profile's folder.

"Drive GPO0 high" gives a PTT signal on the Pluto's GPO0 pin. It is a low
voltage logic signal and needs a transistor or optocoupler.

## Transmitter safety

- The attenuator is at maximum while the Pluto tunes and calibrates, and opens
  only when valid signal is flowing. On stop it closes first, then PTT is
  released, then the local oscillator is switched off.
- If OBS crashes or the cable is pulled, none of that can happen. Do not
  leave a power amplifier unattended.
- If OBS crashes with a HackRF on the air, the picture signal stops at once, but a weak
  carrier stays (43 dB below the signal in our test at 437 MHz) until you unplug the
  HackRF. Windows also keeps it from being used again until then ("No HackRF
  found").
- **LimeSDR Mini: do not let an amplifier come on before the transmission has started.** While
  it starts, some of its calibration signal comes out. In our measurements it was 35 dB or
  more below full output on 437 and 2409 MHz, but only about 19 dB below on 3400 MHz, whatever output
  level is set. An amplifier switched by GPIO0 is safe, because GPIO0 goes high only after that.
  An amplifier that switches itself on when it senses a signal may not be.
- If OBS crashes with a LimeSDR Mini on the air, the picture signal stops at once, but a weak
  carrier (45 dB below the signal in our test at 437 MHz) stays, and **GPIO0 stays high**. Unplug
  it: with FTDI's driver 1.4 Windows also keeps it from being used again until then. With the libusbK
  driver a new start was enough.
- With the F5OEO PlutoDVB2 firmware the Pluto is asked to switch itself off in that
  case: at once if OBS crashes, after about 6 seconds if the connection is lost.
  The first was tested on a real Pluto+, the second only on a simulated one. Do not
  rely on it.
- The HackRF has no attenuator. It is tuned with its transmitter off, starts at its
  lowest gain with the amplifier off, and goes back to that before it is switched off.
- The LimeSDR Mini is set to its lowest output level before its transmitter is switched on, and
  again before it is switched off.
- The Muntjac starts at its lowest power setting, which is only 20 dB below full output, and goes back to
  that before it is switched off. According to its firmware it switches itself off within a second if OBS
  crashes. This was only simulated, so do not rely on it.
- The Pluto itself may radiate a little when it is powered up. Switch the
  amplifier on after it.
- The outputs of the Pluto, the HackRF, the LimeSDR Mini and the Muntjac are not filtered. Use a suitable band-pass filter before an
  amplifier.

## If something goes wrong

The top of the window shows the status, updated every 2 seconds, and the reason for
the last stop. More detail is in the
OBS log (Help > Log Files), on lines that contain `datv-tx`.

| Symptom | Try |
|---|---|
| Not in the Tools menu | The OBS version differs from the build. Windows needs OBS 33.x |
| No button in the Controls panel | A new OBS version may have changed the panel. Use the Tools menu or a hotkey |
| No working H.265 encoder | Update the graphics driver, choose the encoder by hand, or use H.264 |
| "Encoder skips" rises | Encoder effort "Fast", or a smaller picture |
| "Late pictures" rises | Longer delay budget, or a fixed, lower video bitrate |
| "The HackRF does not respond" | Unplug it and plug it in again. If it comes back, use another cable or USB port |
| "The signal was interrupted" | Close other programs, or move the radio to another USB port |
| "No LimeSDR Mini found", or "it has the wrong driver" | Look in the Windows Device Manager whether it has a driver. If not, install the D3XX driver from ftdichip.com. Close other programs that use the Lime. Unplug it and plug it in again |
| "The LimeSDR Mini rejected ..." | Unplug it and plug it in again |
| "No Muntjac found" | Look for a COM port in the Windows Device Manager. Connect it without a hub |
| "No answer on MQTT port 1883" | Wrong address, the standard firmware, or the Pluto is still starting |

## What has been tested

- On the air by a user: Windows, OBS 33.0.2, a real Pluto and libiio 0.x on
  437 MHz into a Ryde receiver, at 333, 500 and 1000 kS/s without dropouts.
  H.264 was also confirmed on the air.
- Version 0.6.0, by the same user: OBS 33, a Pluto with firmware 0.40, libiio 0.26
  and an Intel encoder, on 437 MHz into a dummy load and a Ryde receiver. All
  DVB-S2 and DVB-S modes, H.264 and H.265, audio from 8 kbit/s, PTT, start and
  stop, and a 2 hour run at 333 kS/s without a late or dropped picture.
- Symbol rates in that test: 125 to 1000 kS/s worked, except DVB-S at 125 kS/s,
  which the Ryde did not lock to. 1500 and 2000 kS/s did not work: more samples
  than USB could carry. Version 0.6.1 sends half as many, and the same user
  confirmed that both rates work, with no unwanted images on a spectrum analyser.
- All 17 QPSK and 8PSK modes with normal frames, and 14 modes with short frames,
  decoded without errors by an independent receiver (leandvb). Short-frame 2/5
  could not be checked that way because leandvb has an error in that table.
  Its table here matches a third implementation.
- DVB-S: all five FEC values decoded without errors by leandvb, and the complete
  chain on Linux to the emulated Pluto.
- The complete chain on Linux in OBS 30: OBS to an emulated Pluto (Analog
  Devices iio-emu), and the received samples demodulated without packet loss.
- Transport stream timing, audio to picture offset (15 ms), start and stop,
  missing radio, missing callsign.
- The Windows DLL loads into the OBS 33.0.3 libraries under Wine and its
  modulator output is identical to the Linux one.

- libiio 1.0.0 and 1.1.0 used directly, on Linux with the emulated Pluto, and
  1.0.0 in a Windows build under Wine over the network. The samples sent were
  identical to those sent through libiio 0.25.

- H.264: the Windows plugin with the OBS 33.0.3 libraries under Wine, using x264,
  and on Linux; both decoded by the independent receiver.
- Up-converter frequencies, with the LO below and above, on the emulated Pluto.
- Switching, creating and removing OBS profiles, off the air, connecting and on
  the air: in OBS 30 on Linux with the emulated Pluto. The same user confirmed
  that profiles work in Windows OBS with a real Pluto.
- The Controls panel button: in OBS 30 on Linux, and its code with the Windows Qt
  libraries of OBS 33.0.3 under Wine, but not in the complete Windows OBS.

- 4000 kS/s with the standard firmware: only with the emulated Pluto over a local network connection, and as a
  UDP stream to a test program.
- Version 0.8.0, by the same user on a real Pluto over USB: 333 and 2000 kS/s work.
- F5OEO PlutoDVB2 control: in OBS 30 on Linux, with a real MQTT broker and a
  simulation written after the firmware's source code. DVB-S2 and DVB-S up to 4000
  kS/s, level changes, a crash and a freeze of OBS, a broken connection, and firmware
  that does not respond as expected.
- F5OEO PlutoDVB2 0.5.16.7 on a real Pluto+ over USB, from OBS 30 on Linux on 437 MHz
  into a dummy load. The Pluto's own receiver recorded the signal and leandvb decoded
  it without packet errors: DVB-S2 QPSK 2/3 at 333 and 4000 kS/s (with pilots), and
  DVB-S 7/8 at 1000 kS/s once locked. These were short recordings of about a second.
  The Pluto switched off when OBS was killed.
- Version 0.9.1 in Windows OBS, by the same user, with the F5OEO firmware: 333 and
  4000 kS/s work. The FEC settings that the plugin warns about at 4000 kS/s did not
  decode.
- Version 1.0.0: works in Windows OBS, reported by the same user. In detail, the status
  that updates itself and level changes typed on the air were tested in OBS 30 on Linux
  with the emulated Pluto and the simulated F5OEO firmware.
- Version 1.1.0, HackRF One (firmware 2024.02.1): the Windows plugin in the OBS 33.0.3
  libraries on Windows, without the OBS window, through 40 dB into the receiver of a
  Pluto, decoded by leandvb without packet errors. DVB-S2 at 125, 333, 1000, 2000 and
  4000 kS/s and 8PSK at 500 and 1000 kS/s, DVB-S at 1000 kS/s, all on 437 MHz; 333 kS/s also on 1249,
  2409.25 and 3400 MHz. These were short recordings. 5 minutes at 1000 kS/s ran without
  an interruption. The modulation error ratio was 26 to 29 dB at 333 kS/s, also at
  full level with the amplifier on, and 23 dB at 4000 kS/s. Carrier leakage was 27 dB or
  more below the signal. The window was
  only checked in OBS 30 on Linux, with a simulated HackRF.
- The Pluto and F5OEO modes of 1.1.0: on the emulator and the simulator only.
- Version 1.2.0, UDP stream to another device: in OBS 30 on Linux to a test program on the
  same computer, with a calculated rate (396 kbit/s) and rates of 1500 and 8000 kbit/s set
  by hand. No packets were lost and the rate was right. The Windows
  plugin in the OBS 33.0.3 libraries, without the OBS window, did the same from Windows to
  Linux on the same computer at 396, 400 and 3000 kbit/s.
- Version 1.2.0, by the same user: the HackRF One and the UDP stream output both work with a
  Ryde receiver, and the Pluto was checked again and works.
  The same user has also tested 4000 kS/s with the HackRF One.
  A real up-converter with its LO below the on-air frequency was also tested and works.
- Version 1.2.1: the time between PCRs was reduced from 80 to at most 36 ms (up to 45 ms
  below about 113 kbit/s), because an analyser flagged it. Tested in OBS 30 on Linux only, as a UDP
  stream from 111 to 8000 kbit/s and with the emulated Pluto and simulated F5OEO firmware and HackRF.
  The Controls panel button with its gear: seen in OBS 30 on Linux, and clicked in a copy of the
  panel with the Windows Qt libraries and theme of OBS 33, but not in the complete Windows OBS.
- Version 1.2.1: works in Windows OBS, reported by the same user.
- Version 1.3.0, LimeSDR Mini (hardware 1.2, gateware 1.30, libusbK driver, USB 3): the Windows
  plugin in the OBS 33.0.3 libraries on Windows, without the OBS window, through 40 dB into the
  receiver of a Pluto+, decoded by leandvb without packet errors. On 437 MHz DVB-S2 at 125, 333,
  1000, 2000 and 4000 kS/s, 8PSK at 500 kS/s, and DVB-S at 1000 kS/s; 333 kS/s also on 146.5,
  1249, 2409.25 and 3400 MHz, and 8PSK at 1000 kS/s on 2409.25 MHz. The modulation
  error ratio at 333 kS/s was 35 dB on 146.5 and 437 MHz, 29 dB on 1249, 23 dB on 2409, and 10 dB
  on 3400 MHz. These were short recordings, and leandvb did not lock to all of them, also not
  to some of the cleanest. 5 minutes at 1000 kS/s
  and 1 minute at 4000 kS/s ran without an interruption.
  Start, stop and a crash on the air were watched on the receiver. In OBS 30 on Linux, with the
  window: a simulated LimeSDR Mini only.
- The Pluto, F5OEO and HackRF modes of 1.3.0: on the emulator and the simulators only.
- Version 1.3.1 works with FTDI's own driver. Tested in the same way as 1.3.0, on the same LimeSDR
  Mini with FTDI's driver 1.4.0.1: 24 starts one after the other, DVB-S2 at 333 kS/s on 437 and
  2409.25 MHz, at 1000, 2000 and 4000 kS/s and DVB-S at 1000 kS/s on 437 MHz, 5 minutes at 1000 and
  1 minute at 4000 kS/s without an interruption, choosing it by its serial number, and a crash on the air.
- Version 1.3.1 with the LimeSDR Mini and FTDI's driver 1.4: works on a second Windows computer,
  reported by the same user.
- Version 1.4.0 is 1.3.1 with only the version number changed.
- Version 1.5.0 has its own libiio 0.26 for Windows. Tested with a real Pluto+ with standard firmware
  over USB on 437 MHz into a dummy load: the Windows plugin in the OBS 33.0.3 libraries on Windows,
  without the OBS window. The Pluto's own receiver recorded the signal and leandvb decoded it without
  packet errors: DVB-S2 QPSK at 125, 333, 500, 1000, 1500 and 2000 kS/s, 8PSK at 333 and DVB-S at
  1000 kS/s, in short recordings. The addresses `auto`, `usb:`, `ip:192.168.2.1` and
  `ip:pluto.local` work. 5 minutes at 333 kS/s and 2 minutes each at 1000 and 2000 kS/s ran
  without an interruption. Before, 1000 and 2000 kS/s had short ones, also with the libiio from
  Analog Devices: the plugin now prepares the signal while it sends. The Pluto was silent after each stop.
  In one of about 80 starts it was not found on USB, so the plugin now tries again.
  The other modes of 1.5.0: on the emulator and the simulators only.
- Version 1.5.0 works in Windows OBS with its own libiio, reported by the same user.
- Version 1.5.1 keeps the modulator of the Tezuka firmware running before the transmitter goes on, so
  that no old signal is sent first. Tezuka: only simulated, in OBS 30 on Linux, not on a real LibreSDR.
  F5OEO PlutoDVB2 0.5.16.7 on a real Pluto+ over USB, on 437 MHz into a dummy load: the Windows plugin in
  the OBS 33.0.3 libraries on Windows, without the OBS window. The Pluto's own receiver recorded the
  signal and leandvb decoded it without packet errors: DVB-S2 QPSK 3/4 at 333, 1000 and 4000 kS/s,
  8PSK 2/3 at 1000 kS/s, DVB-S 7/8 at 1000 kS/s, and DVB-S2 straight after DVB-S. These were short
  recordings. The transmitter was off after each stop, and when the program was killed on the air.
- Version 1.5.2 can store the callsign in the Tezuka firmware. Only with simulated firmware.
- Muntjac (after 1.5.2, not released): **no real Muntjac**. In OBS 30 on Linux with a simulation written after the driver in
  Portsdown and the machine code of its firmware 1v0p. DVB-S2 QPSK at 125, 250, 333 and 1000 kS/s, 8PSK at 333
  and 500 kS/s, with short frames and pilots, decoded by leandvb without packet errors. Also level changes, a
  crash of OBS, a pulled cable, errors, interruptions and a wrong clock. The frame headers of all modes are the
  same as in the Portsdown encoder. The Windows plugin was built, but has only searched for a Muntjac that was not there.
- The channel list from a file (after 1.5.2, not released): editing in the window, errors, and a file edited by hand, in
  OBS 30 on Linux. The same user reported that it seems to work in Windows OBS.

Not tested: a real Muntjac, the Tezuka firmware on any real radio by us, a real LimeSDR Mini on Linux, a LimeSDR Mini 2, a LimeSDR
Mini with FTDI's driver 1.3 or older (a library for it is included), its GPIO0 with a meter or an amplifier, a real HackRF on Linux; 4000 kS/s with the standard firmware on a real radio, any Pluto over Ethernet,
a real up-converter with its LO above the on-air frequency, libiio 1.x with a real Pluto or over USB, long runs with the F5OEO
firmware, runs longer than 2 hours, macOS.

## Developing

On Ubuntu 24.04, or Windows with WSL 2 and Ubuntu 24.04:

    ./setup-dev.sh            # once
    ./test/run.sh             # end-to-end test with an emulated Pluto
    ./test/run-radio-sim.sh hackrf  # the same with a simulated HackRF
    ./test/run-radio-sim.sh lime    # and with a simulated LimeSDR Mini
    ./test/run-radio-sim.sh muntjac # and with a simulated Muntjac
    ./test/run-stream.sh      # the UDP stream to another device
    ./test/run-radio.sh pluto # a real Pluto on Windows, with a dummy load: THIS TRANSMITS
    ./package-windows.sh      # Windows zip in dist/

`CLAUDE.md` describes the design and the pitfalls.

## Licence

GPL-3.0-or-later. The Windows package contains libhackrf (BSD), LimeSuite (Apache 2.0),
libiio and libusb (LGPL), libxml2 (MIT) and FTDI's FTD3XX.dll, which is not free software and only for use with FTDI parts. See
`LICENCES.txt` beside them. LDPC tables from gr-dvbs2rx, (c) 2018 Ahmet Inan, Ron Economos. The Muntjac protocol is from the driver by Brian Jordan, G4EWJ, in Portsdown (GPL v3).
