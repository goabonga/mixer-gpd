# mixer-gpd

[![ci](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml/badge.svg)](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/goabonga/mixer-gpd)](https://github.com/goabonga/mixer-gpd/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Audio mixer for the GPD Pocket (`chtrt5645` sound card): the `mixer` terminal
interface and command line, and `mixer-daemon`, a mixing daemon that gives each
application its own volume and mute. The interface is built on the components of
[ctui](https://github.com/goabonga/ctui).

## Build

Requires a C17 compiler, GNU make, pkg-config, `alsa-lib`, `ncurses` and
[ctui](https://github.com/goabonga/ctui), found through `ctui.pc` when installed,
else in `../ctui` (`CTUI_DIR=...` for another place; it is built on demand).
Python 3 runs the command line and interface tests.

```bash
make
./build/mixer --demo
```

`make` builds `build/mixer`, `build/mixer-daemon` and the ALSA plugin
`build/libasound_module_pcm_mixer.so`. `make install` honours `DESTDIR` and
`PREFIX` (default `/usr/local`); ALSA only loads plugins from its own directory,
so use `PREFIX=/usr` or `ALSA_PLUGIN_DIR`. `-Werror` is on by default; pass
`WERROR=` to build with warnings only (what a package build does).
`make uninstall` removes the files `make install` put there. Without `DESTDIR`, `make
install` also creates the user `mixer` (`systemd-sysusers`) and both reload systemd;
`make uninstall` keeps that user and `/var/lib/mixer`.

## The mixer

```bash
mixer                           # interface on hw:chtrt5645
mixer --card hw:1               # another card
mixer --demo                    # no hardware, nothing written
mixer --list                    # the controls
mixer --get Speaker             # "41 on"
mixer --set Speaker 5%+         # change a control, then print it like --get
mixer --version
```

Output lists Speaker, Ext Spk, Headphone and DAC1; Input lists ADC, Headset Mic,
Int Mic and Int Analog Mic. Controls the card does not expose, or that have
neither a volume nor a switch, are not shown. A card without capture controls
says so. Each control has a rounded frame titled by its name, with its gauge,
percentage and state (`ON`, `MUTED`); the frame of the selected control is lit.
`Ext Spk`, which only has a switch, is a checkbox on its own row in the frame of
`Speaker`. The IN and OUT levels are in a frame of their own, which cannot be
selected. The controls of the card stay in place; the applications of the daemon are
a list of their own under an *Applications* heading (after a blank row), and the only
one that scrolls (with a scrollbar). A terminal too short for both scrolls them as one
list.

| Key | Action |
| --- | --- |
| 1 / 2 / Tab | Output / Input / switch pages |
| Up / Down | choose a control |
| + / Right | volume up 5 % |
| - / Left | volume down 5 % |
| m | mute or unmute |
| Space | flip the *Ext Spk* checkbox of the `Speaker` frame |
| Ctrl-L | redraw |
| q | quit |

The header shows a speaker icon and the two pages. The status bar shows `mixer-gpd`
and its version on the left (yellow in the demo, red after a failure, followed by the
failure message) and the card on the right. Starting the interface changes no
setting. Percentages follow the raw ALSA range, not a perceptual curve. The
interface needs 44x12 characters and follows resizes. A Powerline or Nerd Font shows
the chevrons and the icon; in a non-UTF-8 locale they are ASCII (`[v]` for the icon).

`--get NAME` prints the percentage and `on` or `off` on one line, a dash for what
the control does not have, and fails if the control does not exist. `--set NAME
ACTION` takes the words of `amixer`: `toggle`, `N%` (that level), `N%+` and `N%-`
(a step), plus `mute` and `unmute`. The level is applied to both channels, which
evens out a balance difference. A percent step always moves a control by at least
one raw step: on `DAC1` (88 steps, 1.15 % each) `1%+` moves exactly one. With
`--card sysdefault:chtrt5645` the default ALSA layer adds to `Speaker` a switch the
card itself lacks. A control without a volume or without a switch refuses the
action that does not concern it.

## Signal meters

The IN and OUT bars show the RMS level in dBFS on a -60 to 0 scale, a peak-hold
marker and a clip indicator that stays lit for a second. Green is below -18 dBFS,
yellow up to -6, red above, from the `ctui` meter. They aggregate the channels:
they are not a meter per control. The samples are processed in memory and not
saved; `--demo` simulates the levels and says so.

IN captures from an ALSA PCM (48 kHz, 16-bit stereo, mono as a fallback): the
`mixer_input` route of the installed configuration, else `plughw:` of the card.
An existing capture can make the device busy; choose a shared PCM such as `dsnoop`
with `--input-device PCM`. OUT shows the level of the mix of the daemon when it
answers, else the ALSA capture PCM given with `--output-monitor PCM` (a playback
PCM alone cannot be monitored). Without either it says why OUT is unavailable.
`--no-meters` disables the capture and `--audio-info` prints the resolved sources
without opening any hardware.

## Tests

```bash
make test
```

The unit tests run with AddressSanitizer and UndefinedBehaviorSanitizer;
pass `SANITIZE=` to disable them on platforms that reject them.

## Code quality

```bash
make format-check   # clang-format
make lint           # clang-tidy
make format         # apply clang-format
```

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

[MIT](LICENSE)
