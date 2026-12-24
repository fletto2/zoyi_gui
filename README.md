# ZOYI ZT702S / ZT703S / ZT706S and Hantek 2xx2 desktop app

A desktop front end for the ZOYI ZT703S and ZT706S scopemeters running
[OpenOSC](https://github.com/bve/OpenOSC) firmware, and for the ZT702S running its
[OpenOSC port](https://github.com/bve/OpenOSC-ZT702S). It talks to the meter over
USB using OpenOSC's SCPI commands and gives you a big, live oscilloscope view
on your computer, plus panels for the multimeter and the signal generator.

It also works, as an experimental feature, with the Hantek 2C42, 2C72, 2D42 and
2D72 (2xx2 for short) running the open firmware
[hantek2xx2-fw](https://github.com/anarsoul/hantek2xx2-fw), which speaks the same
SCPI dialect. See [Hantek 2xx2](#hantek-2xx2).

It runs on Windows, macOS and Linux.

The speed comes from the firmware: OpenOSC adds SCPI extensions made for a
desktop app. One `WAV:FRAM?` query returns both channels of the same
acquisition, each with its scaling, in a single binary block, `WAV:ENV?` sends a
min/max envelope of the full record for the overview strip, `WAV:MEAS?` has
the meter compute the measurements itself, and peak decimation
(`WAV:POIN:MODE PEAK`) keeps short glitches visible in a zoomed-out view. With
plain per-setting queries and raw sample dumps the same view would take many
round trips per frame.

![The app on a MacBook Air next to a ZT703S and a ZT706S](docs/screenshot.jpg)

## What it does

- Live waveforms from both channels, drawn with sin(x)/x interpolation or as
  plain lines, with optional persistence (0.1 s, 1 s, 5 s or infinite: right-click
  the plot, **Intensity fade**) and an XY mode.
- An overview strip under the plot showing the whole capture buffer, with a box
  marking what is on screen. Drag or scroll to move around in the record.
- Timebase, V/div, offset and trigger controls that change the meter directly,
  plus Run/Stop, Single, Force and Auto.
- Roll mode at slow timebases.
- A measurement bar (frequency, period, Vpp, RMS and so on) and time/voltage
  cursors.
- Multimeter and signal generator pages that switch in when the meter is in
  DMM or GEN mode. The multimeter page graphs the reading over a chosen
  **Trend window** (1 min to 24 h; readings are kept while the page is open).
- Screenshots of the meter's own display (Ctrl+P), saved and copied to the
  clipboard.
- CSV export of the frame on screen (Ctrl+S) or of the whole record.
- A "clean view" (F11) that shows just the plot, handy for screen recording.
- An FFT and Bode panel (**... → FFT and Bode**) on firmware that lists `SPEC` or `BODE` in
  `SYST:CAP?` (the fletto2 test builds; not in upstream OpenOSC yet). The FFT tab shows the
  meter's own spectrum while the meter shows its FFT view (Analyze → Display → FFT), in dBV
  with its Pk marker; the Bode tab follows a sweep run on the meter (gain and phase over a
  log axis, invalid points as gaps).
- A scope calibration guide (**... → Scope calibration guide**). OpenOSC runs its calibrations
  from the meter's own menu (Settings → Device → Scope calibration); the guide walks through
  them and checks each one before and after with its own captures: zero error per range and
  position, gain against a known DC voltage, CH2/CH1 amplitude on the 1 kHz output, and the
  CH1 interleave step (ZT703S). It puts the scope settings back when it closes. On firmware that
  lists `CAL` in `SYST:CAP?` (the fletto2 test builds) it can also start the zero, gain and
  interleave procedures itself.

Keyboard: Space starts or stops, A arms a single capture, C centres the
trigger point.

## Requirements

- A ZOYI ZT703S or ZT706S with OpenOSC firmware, version 0.21.9 or later
  (the first release with the desktop SCPI extensions above).
- Or a ZOYI ZT702S (also sold as XE-702S) with the OpenOSC ZT702S port, 0.23.19-702s or later.
  It has one input and a square-wave generator at a fixed logic level. The app keeps one layout
  for every model: what the ZT702S lacks (the CH2 controls, XY, Bode, the other generator shapes,
  two-line decoders) stays on screen greyed out, and its tooltip says why.
- Or, experimentally, a Hantek 2C42, 2C72, 2D42 or 2D72 with the open firmware
  [hantek2xx2-fw](https://github.com/anarsoul/hantek2xx2-fw), a version that has `SYST:CAP?`.
  See [Hantek 2xx2](#hantek-2xx2) below.
- On the ZOYI meters, USB data needs the meter's high-speed clock profile. If the app connects but
  sees no data, check the clock setting on the meter.

## Download

Ready-made builds for Windows, macOS and Linux are on the
[Releases](../../releases) page.

- **Windows:** unzip and run `zoyi_gui.exe`. It is a single static executable,
  nothing to install. It needs Windows 10 or later.
- **Windows 7 and 8.1:** `zoyi_gui-windows7.zip`, a build against Qt 5.15.
  Unzip it and run `zoyi_gui-win7.exe` from the unzipped folder: the DLLs next
  to it are part of the app.
- **macOS:** macOS 12 or later. Download `zoyi_gui-macos-arm64.dmg` for Apple
  Silicon or `zoyi_gui-macos-x86_64.dmg` for Intel. Open it and drag
  `ZoyiGUI.app` to Applications. The app is not signed with a
  paid Apple developer ID, so the first time you have to right-click it, choose
  Open, and confirm.
- **Linux:** an AppImage for x86-64 distributions from about 2022 on (Ubuntu
  22.04, Debian 12, Fedora 36 or newer). Make it executable
  (`chmod +x zoyi_gui-linux-x86_64.AppImage`) and run it. To open the meter's
  port your user needs to be in the `dialout` group (`uucp` on Arch):
  `sudo usermod -aG dialout $USER`, then log in again. If it says FUSE is
  missing, install `libfuse2` (`libfuse2t64` on Ubuntu 24.04), or run it with
  `--appimage-extract-and-run`.
- **Linux ARM64:** `zoyi_gui-linux-aarch64.AppImage` for 64-bit ARM systems,
  including Raspberry Pi 4 and 5 with a 64-bit desktop OS. This build uses
  Ubuntu 24.04's Qt and needs glibc 2.39 or later (Ubuntu 24.04, Debian 13 /
  Raspberry Pi OS Trixie, or newer). It does not run on 32-bit Raspberry Pi OS
  or Debian 12 / Bookworm. The permissions and FUSE instructions above also apply.
- **Android:** an experimental native port by neilthomas147, kept in its own fork, for a
  phone or tablet connected to the meter over USB-C. There are no ready-made builds here:
  see its [source and build instructions](https://github.com/neilthomas147/zoyi_gui/tree/android/android),
  and report Android problems in [that fork's issues](https://github.com/neilthomas147/zoyi_gui/issues).

## Using it

On the meter, turn on **Settings → Files & USB → USB Remote** first (hold MENU
to leave it later); the app talks to the meter through it.

Plug the meter in over USB, start the app and pick the meter's serial port
from the toolbar (it shows up as a COM port on Windows, `/dev/cu.usbmodem...`
on macOS and `/dev/ttyACM...` on Linux). With Auto-reconnect on, the app finds
the meter again after a mode change or an unplug.

The port list shows only ZOYI meters and Hantek 2xx2 scopes with hantek2xx2-fw
(not on Windows, see below). To pick another port (an unusual adapter or a meter
the app doesn't recognise), turn on **... → Show all serial ports**. With
Auto-reconnect on, the app connects by itself when exactly one such meter is
plugged in (at startup or later); with several, pick one. It
never opens another device's serial port on its own, only a port named on
the command line.

You can also pass the port or wireless target on the command line to connect straight away:

    zoyi_gui COM5
    zoyi_gui -v /dev/ttyACM0                  (-v also prints the SCPI traffic)
    zoyi_gui --timing /dev/ttyACM0            (link and GUI timing on stderr every 2 s)
    zoyi_gui ws://openosc.local:5026/scpi     (Wi-Fi WebSocket, low-latency STA)
    zoyi_gui tcp://192.168.4.1:5025           (Wi-Fi raw TCP or BLE bridge)
    zoyi_gui ble://OpenOSC-1A2B3C             (Bluetooth LE direct, by name or address)

### Hantek 2xx2

Support for the Hantek 2C42, 2C72, 2D42 and 2D72 is experimental: it is new, has seen less
testing than the ZOYI meters, and may change along with the firmware. Please report problems in
the [hantek2xx2-fw issues](https://github.com/anarsoul/hantek2xx2-fw/issues).

The app recognizes [hantek2xx2-fw](https://github.com/anarsoul/hantek2xx2-fw) by its USB
manufacturer string and connects by itself, as to a ZOYI meter. On Windows that string is not
available: turn on **... → Show all serial ports** and pick the port once. Nothing has to be
turned on at the scope, and a mode change keeps the USB link.

In scope mode the app turns on the meter's remote mode (`SYST:REM`): the meter then shows
"Remote control is active." in place of the traces and locks its keys, and gives more frames a
second. **... → Remote** turns that off; the choice is remembered. Disconnecting ends it.

The time bases go from 5 ns/div to 500 s/div, and GND coupling, the 20 MHz bandwidth limit of each
channel and the trigger on both edges are there. What the firmware does not have is greyed out: the
other trigger types, noise rejection, the calibration guide, FFT and Bode, and the manual ranges and
the temperature of the multimeter. The generator page shows the test signal of a 2C42 or 2C72
(frequency and duty cycle) or the generator of a 2D42 or 2D72.

### Wireless Module (Wi-Fi and Bluetooth LE)

The app supports OpenOSC's optional [ESP32-C3 Wireless Module](https://github.com/bve/OpenOSC/blob/main/src/esp32c3/README.md).
Turn on **Settings → Wireless Module → Power** and **Wi-Fi SCPI** or **Bluetooth LE** on the meter,
then pick **Wireless...** from the port dropdown (or **... → Connect wireless...**):

- **WebSocket (port 5026, default):** connects to `ws://<host>:5026/scpi` (for example
  `openosc.local` or `192.168.4.1` in AP mode). Recommended for Wi-Fi, as it enables the
  ESP32-C3's low-latency Wi-Fi mode in Station mode.
- **Raw TCP (port 5025):** connects to `tcp://<host>:5025`. Works with both Wi-Fi SCPI
  and OpenOSC's Bluetooth LE bridge (`python src/esp32c3/ble_scpi.py OpenOSC-xxxxxx`,
  then connect to `127.0.0.1:5025`).
- **Bluetooth LE (direct, Nordic UART):** scans for nearby OpenOSC modules and connects
  directly over BLE without a Python bridge (Windows 10+, macOS 12+, Linux with BlueZ;
  not available on the Windows 7 build). The first time, pair with the 6-digit **BLE PIN**
  shown on the meter: macOS asks for it when connecting; on Windows pair the meter
  first in **Settings → Bluetooth & devices** (the dialog's **Bluetooth Settings...** button
  opens it). Tested with a real module on Windows, macOS (it asks once for Bluetooth
  access: allow it) and Linux. On Linux, pair the meter first: GNOME's Bluetooth settings
  can't enter the PIN, so use `blueman-manager` or `bluetoothctl`:

      agent KeyboardDisplay
      default-agent
      scan on
      pair <MAC>
      trust <MAC>
      connect <MAC>

Recent wireless targets are saved in the port dropdown for one-click reconnect. On a
wireless link, switching between Scope, DMM and Generator keeps the session open without
reconnecting. Live wireless frames are capped at 400 points per channel (using `WAV:VIEW?`
when supported) and background polling is throttled to keep the update rate responsive.

## MCP server

The app can also act as an MCP (Model Context Protocol) server, so an AI
assistant or a script on the same computer can use the meter through the app
while you watch it. Turn on **... → MCP server**, or start the app with
`--mcp` (or `--mcp=PORT`). It listens on `http://127.0.0.1:8765/mcp`
(Streamable HTTP), on this computer only, and is off by default.

Tools: `get_status`, `set_mode` (scope, dmm, generator), `dmm_read`,
`dmm_set_function`, `dmm_log` (readings over up to 45 s with min/max/mean),
`scope_measurements` (the readouts of the bottom bar), `screenshot` (PNG), and
`scpi_query` / `scpi_command` for any other OpenOSC SCPI command. Firmware
install and Recovery are refused, and so are the settings the app owns:
`SYST:MODE` (use `set_mode`), `SYST:PAR` and the waveform transfer settings
(`WAV:SOUR`, `STAR`, `STOP`, `POIN`, `MODE`, `FORM`). Commands go through the
app's own queue and show in its console after an `MCP` line.

[MCPGUIDE.md](MCPGUIDE.md) is a short guide for the model: paste it into the
assistant's instructions or project notes.

Client configuration, for clients that take a URL:

    { "mcpServers": { "zoyi": { "type": "http", "url": "http://127.0.0.1:8765/mcp" } } }

Clients that only start local programs can reach it through a bridge such as
`npx mcp-remote http://127.0.0.1:8765/mcp`.

Connect the meter in the app first. Without **Keep the link on mode changes**
(OpenOSC 0.22.10 or later), a mode change restarts the meter's USB link and
needs Auto-reconnect on.

## Other apps worth a look

zoyi_gui talks to a live meter. Nikonist has written five apps that work with
OpenOSC files instead, without the meter attached:

- [OpenOSC RAW Viewer](https://github.com/Nikonist/OpenOSC_RAW_Viewer): opens
  the `.RAW` captures the meter saves, with zoom, cursors, measurements and CSV
  or PNG export. Handy for going through captures on the PC later.
- [OpenOSC Wave Sketch](https://github.com/Nikonist/OpenOSC_Wave_Sketch): draw
  a waveform with the mouse or type a formula, and save it as a CSV for the
  generator's arbitrary waveform (AWG) mode. It also works out which sample rate
  to set for the frequency you want.
- [OpenOSC Theme Maker](https://github.com/Nikonist/OpenOSC-Theme-Maker):
  design your own colours and layout for the meter's screens, with a live
  preview of the scope, DMM and generator, and save them as the `theme.json`
  the firmware reads.
- [OpenOSC Theme Studio](https://github.com/Nikonist/OpenOSC-Theme-Studio):
  the 34 themes of the OpenOSC Theme Pack to apply with one click, fine-tuned
  with the same live preview, exported as `theme.json`.
- [OpenOSC Image Converter](https://github.com/Nikonist/OpenOSC-Image-Converter):
  turns any picture (a resistor colour code, a pinout, a formula sheet) into a
  320x240 PNG the meter's screenshot viewer opens, to keep reminders on the
  meter.

All five are free and run on Windows.

On a phone or tablet, neilthomas147's [experimental Android port](https://github.com/neilthomas147/zoyi_gui/tree/android/android)
of zoyi_gui shows the live scope over USB-C (tested on a ZT703S). Its bugs go to
[its own issues](https://github.com/neilthomas147/zoyi_gui/issues).
smokkelaar's [OpenOSC Android](https://github.com/smokkelaar/openosc-android)
is a separate native app (scope, DMM, generator and Bode) that connects over
USB-C, or over Wi-Fi or Bluetooth LE with the Wireless Module. It is
experimental too; report its problems in
[its issues](https://github.com/smokkelaar/openosc-android/issues).

## Building

The app is plain C++17 and Qt 6 (Widgets and SerialPort), built with make.
It also builds with Qt 5.15.

**Windows** (MSYS2, static build): install [MSYS2](https://www.msys2.org/),
run `setup_msys2.sh` once from a UCRT64 shell, then `make`. The result is
`build/win/zoyi_gui.exe`. `build.sh` does the same when called from PowerShell.

**Windows 7 build** (Qt 5.15.2 MinGW 8.1 from the Qt installer): from Git Bash,
`QT_DIR=<Qt>/5.15.2/mingw81_64 PATH=<Qt>/Tools/mingw810_64/bin:$PATH ./build_win7.sh`.
The result is the folder `build/win7/zoyi_gui-win7/`.

**macOS** (Homebrew):

    brew install qt
    make -f Makefile.mac zip
    make -f Makefile.mac dmg

The build is for this Mac's architecture. Homebrew's Qt can build only that
one; with the official Qt (`QT_DIR`) you can also build for the other (run
`make -f Makefile.mac clean` before changing architecture):

    make -f Makefile.mac dmg QT_DIR=<Qt>/6.8.3/macos ARCHS=arm64
    make -f Makefile.mac dmg QT_DIR=<Qt>/6.8.3/macos ARCHS=x86_64

To build both DMGs (with `QT_DIR` set to the official Qt) into the folder named
by `ZOYI_OUTPUT`:

    export ZOYI_OUTPUT=<folder>
    for a in arm64 x86_64; do
      B="${ZOYI_OUTPUT:?}/build-$a"
      make -f Makefile.mac dmg BUILD="$B" ARCHS=$a || break
      cp "$B"/ZoyiGUI-*-$a.dmg "$ZOYI_OUTPUT"/
    done

**Linux** (Debian/Ubuntu package names; `qt6-connectivity-dev` is optional for direct BLE):

    sudo apt install qt6-base-dev libqt6serialport6-dev qt6-connectivity-dev
    make -f Makefile.linux

The same command builds natively on x86-64 and ARM64, including 64-bit
Raspberry Pi OS. It uses the installed distribution's Qt and does not have
the prebuilt ARM64 AppImage's glibc requirement.

To package a native build, put `linuxdeploy-<arch>.AppImage` and
`linuxdeploy-plugin-qt-<arch>.AppImage` on PATH, then run:

    make -f Makefile.linux appimage

`<arch>` is `x86_64` or `aarch64` (`uname -m`). The result is
`build/linux/zoyi_gui-<arch>.AppImage`. `LINUXDEPLOY` can name an absolute
path instead. `ARCH` overrides packaging names and tool selection; it does
not turn the native build into a cross-compiler.

## Credits

Made by a few friends who wanted a bigger screen for their scopemeter.
OpenOSC, the firmware that makes all of this possible, is by
[bve](https://github.com/bve/OpenOSC).

## License

MIT, see [LICENSE](LICENSE).

The app bundles the IBM Plex Sans and IBM Plex Mono fonts (Copyright 2017 IBM Corp.,
SIL Open Font License 1.1, see [fonts/IBM-Plex-OFL.txt](fonts/IBM-Plex-OFL.txt)).
