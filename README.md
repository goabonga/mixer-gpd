# mixer-gpd

[![ci](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml/badge.svg)](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/goabonga/mixer-gpd)](https://github.com/goabonga/mixer-gpd/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

Audio mixer for the GPD Pocket (`chtrt5645` sound card): the `mixer` terminal
interface and command line, and `mixer-daemon`, a mixing daemon that gives each
application its own volume, mute and output. The interface is built on the components of
[ctui](https://github.com/goabonga/ctui).

## Build

Requires a C17 compiler, a C++11 compiler, GNU make, pkg-config, `alsa-lib`,
`ncurses`, `json-c`, [toml11](https://github.com/ToruNiina/toml11) and
[ctui](https://github.com/goabonga/ctui), found through `ctui.pc` when installed,
else in `../ctui`. The C++ compiler, `json-c` and toml11 only serve the
[configuration file](#configuration) of `mixer`: `mixer-daemon` and the ALSA plugin
are C and need neither. `CXX` is `g++`, or `clang++` with `CC=clang`. `CTUI_DIR=path` always uses that checkout instead, even when
ctui is installed, to develop against a local ctui; it is built on demand.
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
`make uninstall` keeps that user, `/var/lib/mixer` and `/var/lib/mixer-daemon`.

## The mixer

```bash
mixer                           # interface on hw:chtrt5645
mixer --card hw:1               # another card
mixer --demo                    # no hardware, nothing written
mixer --list                    # the controls
mixer --get Speaker             # "41 on"
mixer --set Speaker 5%+         # change a control, then print it like --get
mixer --app mpv-1 --set-output card   # where one application plays
mixer --dump-config             # the default configuration file
mixer --check-config            # validate the configuration file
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
list. The frame of an application has a second row, a select box with its
[output](#an-output-per-application).

| Key | Action |
| --- | --- |
| 1 / 2 / Tab | Output / Input / switch pages |
| Up / Down | choose a control |
| + / Right | volume up 5 % |
| - / Left | volume down 5 % |
| m | mute or unmute |
| o | on the Output page, choose where the daemon plays: automatic, the card, each Bluetooth device; on the Input page, which microphone it records: the card or a Bluetooth device; with an application selected, open the select box of its output |
| Space | flip the *Ext Spk* checkbox of the `Speaker` frame |
| Ctrl-L | redraw |
| F1 / ? | show the keyboard shortcuts |
| q | quit |

These are the default keys; the [configuration](#configuration) changes them.
`F1` or `?` lists the shortcuts with the keys in use. The same keys, `Esc`, `Enter`,
`q` or a click on the close button of the list close it, and the arrows, `PageUp`,
`PageDown` and the mouse wheel scroll it; the other keys do nothing while it is
shown. A click on the select box of an application opens it. Since the interface
listens to the mouse, selecting text in the terminal
usually needs `Shift` held.

The header shows a speaker icon and the two pages. The status bar shows `mixer-gpd`
on the left (yellow in the demo, red after a failure, followed by the failure
message) and, on the right, the card then the version. Starting the interface changes no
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

## Configuration

The interface reads `$XDG_CONFIG_HOME/mixer-gpd/config.toml` (by default
`~/.config/mixer-gpd/config.toml`) when it exists. Values left out keep their
defaults; an invalid file stops the interface with a message. The commands
(`--list`, `--get`, `--set` and the others) do not read it.

```bash
mkdir -p ~/.config/mixer-gpd
mixer --dump-config > ~/.config/mixer-gpd/config.toml   # start from the defaults
mixer --check-config                                    # validate the file
```

`--check-config` prints the file it validated, or `defaults` when there is none,
and fails with the reason when the file is invalid.
[examples/config.toml](examples/config.toml) lists every setting with its default
value.

`[keybindings]` binds each action to a shortcut or to a list of up to four:

| Action | Default | What it does |
| --- | --- | --- |
| `help` | `F1`, `?` | show the keyboard shortcuts |
| `quit` | `q` | quit |
| `output_page` | `1` | show the Output page |
| `input_page` | `2` | show the Input page |
| `switch_page` | `Tab` | switch pages |
| `up` | `Up` | choose the previous control |
| `down` | `Down` | choose the next control |
| `volume_up` | `+`, `Right` | volume up 5 % |
| `volume_down` | `-`, `Left` | volume down 5 % |
| `mute` | `m` | mute or unmute |
| `device` | `o` | choose where the daemon plays, the microphone it records, or the output of the application selected |
| `checkbox` | `Space` | flip the *Ext Spk* checkbox |
| `redraw` | `Ctrl+L` | redraw |

A shortcut is a printable character (`q`, `+`), `Ctrl+A` to `Ctrl+Z`, `F1` to
`F24`, `Up`, `Down`, `Left`, `Right`, `Home`, `End`, `PageUp`, `PageDown`,
`Enter`, `Tab`, `Space`, `Backspace` or `Delete`. An empty list disables an
action, except `quit`; a key cannot be bound to two actions. The terminal keeps
`Ctrl+C` (which quits), `Ctrl+Z`, `Ctrl+S` and `Ctrl+Q` for itself. The keys of
`device` are the ones shown in brackets at the right of the title of a page, or
before the output of the application selected.

```toml
[keybindings]
quit = ["q", "x"]
volume_up = ["+", "Right", "k"]
checkbox = []
```

`[theme]` sets the colours (`foreground`, `background`, `bar`, `dark`, `soft`,
`inactive`, `text`, `green`, `red`, `yellow`, `info`, `green_bright`,
`yellow_bright`, `red_bright`, `accent`, `cyan`, `black`), each as an
xterm-256 index (`-1` is the terminal default), a colour name (`red`,
`bright_blue`, `default`) or `#RRGGBB`:

```toml
[theme]
background = 16
bar = 17
accent = "#ff8700"
```

## Bluetooth audio devices

When [bluetooth-gpd](https://github.com/goabonga/bluetooth-gpd) runs, the headsets
and speakers it has connected (up to four) appear on the Output page, after the
controls of the card. The mixer talks to its `bluetooth-daemon` through the text
protocol of its control socket `/run/bluetooth/bluetooth.sock`, which the users of
the group `bluetooth` can use (`mixer-daemon` belongs to it; so must you, to see the
devices in the interface), so it has no build dependency on it, and without the
daemon, without access to it or without a device nothing changes and nothing is
shown. `BLUETOOTH_RUNTIME_DIR` replaces `/run/bluetooth`, as for the daemon, and
`MIXER_BLUETOOTH_SOCKET` points the mixer to another socket.

- A device is a frame titled `Bluetooth <name>`, with its volume gauge and what it is
  doing in the state column: `CONNECT`, `READY`, `PLAYING`, or `MUTED`. The keys
  are those of the other controls.
- The volume lives in the daemon, which uses the hardware volume of the device when
  it has one and a gain of its own otherwise: the mixer does not need to know. `m`
  sends 0 and gives the previous volume back (half when there was none).
- When the daemon does not know the volume of a device the frame says so, and the
  device refuses changes.
- `--list`, `--get` and `--set` see the devices as the controls `Bluetooth <name>`
  (the address is added when two have the same name); `Bluetooth` alone is the
  first one. A short command waits at most 300 ms for the daemon to answer, and does
  not wait at all when it is not running.
- `--demo` simulates two devices, or talks to the socket of `MIXER_BLUETOOTH_SOCKET`
  when it is set.
- The `o` key chooses where `mixer-daemon` plays: automatic (the Bluetooth device
  while one is ready, else the card), the card even with a headset ready, or one
  device. The choice is shown at the right of the title of the Output page as
  `[o] Auto`, `[o] Card` or `[o] <device>`. `mixer --get-output` prints it and
  `mixer --set-output auto|card|DEVICE` sets it, a device by its name (with or
  without `Bluetooth `) or by its address; a device that is not there is refused.
  Nothing is shown when the daemon is not running.
- On the Input page `o` chooses the microphone the daemon records, for the
  applications and for the IN meter: the one of the card, or the one of a headset
  (`mixer --get-input`, `--set-input card|DEVICE`, a device by name or address).
  The daemon only opens it while something records, and a headset microphone starts
  the hands-free link: the voice is mono at 8 or 16 kHz and the music of that headset
  gets worse for as long as it is open, **including while the mixer is running**,
  because its IN meter records. Choose the card again to give the headset back.
  Whether a device has a microphone is not known: a speaker can be chosen, and then
  the card takes over.

## Signal meters

The IN and OUT bars show the RMS level in dBFS on a -60 to 0 scale, a peak-hold
marker and a clip indicator that stays lit for a second. Green is below -18 dBFS,
yellow up to -6, red above, from the `ctui` meter. They aggregate the channels:
they are not a meter per control. The samples are processed in memory and not
saved; `--demo` simulates the levels and says so.

IN captures from an ALSA PCM (48 kHz, 16-bit stereo, mono as a fallback): the
`mixer_input` route of the installed configuration, which goes through
`mixer-daemon` and so follows the microphone chosen, else `plughw:` of the card. An
existing capture can make the device busy; choose another PCM with
`--input-device PCM`. OUT shows the level of the mix of the daemon when it
answers (of the loudest output when it plays on several: they are heard apart, so
they are not added up), else the ALSA capture PCM given with `--output-monitor PCM` (a playback
PCM alone cannot be monitored). Without either it says why OUT is unavailable.
`--no-meters` disables the capture and `--audio-info` prints the resolved sources
without opening any hardware.

## Mixing per application

Applications playing on the ALSA `default` PCM go through `mixer-daemon`, which
opens the card, mixes their streams and applies a volume and a mute to each:

```
application -> default -> plug -> mixer plugin --(shared memory)--> mixer-daemon -> card
mixer <--socket--> mixer-daemon (list, volume, mute, outputs, OUT level)
```

- The `mixer` plugin connects each stream to the daemon when it is prepared;
  `plug` converts the rate, channels and format to 48 kHz, S16_LE, stereo.
- The daemon names each application after its process, `mpg123-1`, `mpg123-2` (the
  smallest free number). Volume, mute and output are kept by name: a stream coming
  back with the same name finds its settings again, even
  [after a restart](#what-is-kept).
- The volume is a gain from -50 dB at 1 % to 0 dB at 100 %, silence at 0, with a
  ramp against clicks. The daemon opens the card when something plays and releases
  it two seconds after the last stream: no other program may hold it while playing.
  If the card cannot be opened it drains the streams at the real rate and retries
  every second, so applications are never stuck.
- Speaker and Headphone remain one destination for the streams of the card: the codec has one
  audio path, chosen by the switches of the mixer. Whoever can open the socket may
  connect: mode `0660`, group `audio`. The daemon does not resample between
  applications: `plug` converts upstream; a stream opened on `hw:` bypasses it.

`mixer-daemon` is a system service, run by its own user `mixer` (created by
`sysusers.d`, member of the group `audio`, which gives it the sound card), so the
sound works before anybody logs in. The users of the group `audio` connect to its
socket `/run/mixer/daemon.sock`. Volume and mute belong to the daemon: every user
shares them. systemd starts it on the first connection:

```bash
systemctl daemon-reload
systemctl enable --now mixer-daemon.socket
```

Without systemd: `mixer-daemon [--device PCM] [--bluetooth-device PCM]
[--bluetooth-address-pcm NAME] [--input-device PCM]
[--bluetooth-input-address-pcm NAME] [--no-bluetooth] [--socket PATH]
[--period FRAMES] [--state FILE]`.

While [bluetooth-gpd](https://github.com/goabonga/bluetooth-gpd) reports an audio
device that is ready or playing, the daemon plays the mix on `--bluetooth-device`
(default `bluetooth_out`, which that project defines) instead of the card, and goes
back to the card when the device goes, without stopping the applications. A device
that is still connecting does not count. With several devices, it is the one that got
ready last (the first one listed when they were there before the daemon), opened by its
address, and it stays the same for as long as something plays there; a PCM given to
`--bluetooth-device` is always the one opened. The applications go on where they are
until the new output is open, which takes a headset a second or two. A Bluetooth PCM
that cannot be opened, or that takes no more audio for two seconds, leaves
the sound on the card for five seconds before it is tried again. `--no-bluetooth`
never looks at the devices. The volumes of the applications and the release of the
output two seconds after the last stream do not change. The daemon logs `Output: PCM`
each time the PCM it plays on changes.

A controller (the `o` key, `--set-output`) can choose the output. The choice is kept
by the daemon like the volumes of the applications, and starts as automatic. The card is played on whatever the devices do. One device is opened as
`NAME:"AA:BB:CC:DD:EE:FF"`, with `NAME` given by `--bluetooth-address-pcm` (default
`mixer_bluetooth`, which `99-mixer.conf` defines on top of the `bluetooth` plugin of
bluetooth-gpd); while that device is not ready, or its PCM cannot be opened, the
card takes over.

### An output per application

An application plays where the daemon does, its *default* output, or on an output of
its own: the card, or one Bluetooth device. Several outputs are then open at the same
time, each played by a thread of its own, so that a headset that is slow to open or that
stalls interrupts neither the others nor the applications they play.

- In the interface, select the application on the Input page and press `o`, or click on
  its select box. The box lists `Default`, `Card` and the devices connected: `Up`,
  `Down`, `Home` and `End` move, `Enter` or `Space` choose, `Esc` or a click elsewhere
  close it and change nothing.
- `mixer --app NAME --get-output` prints the output of an application, named as in
  `mixer --list`, and `mixer --app NAME --set-output default|card|DEVICE` sets it, a
  device as above.
- A device that is not ready, or whose PCM fails, leaves its applications on the card,
  shown as `<device> (on Card)`, and they go back to it by themselves when it is ready
  again. In the box, a device that is gone is marked `(absent)`.
- The applications sent to the same device share it, whether they name it or follow the
  default: a device is opened once, and `bluetooth-daemon` takes one stream for each.
- An application is heard on one output at a time. A Bluetooth device is heard later than
  the card, and two devices are not in step with each other.
- The choice is kept like the volume. The daemon logs
  `Output of NAME: PCM` when an application with an output of its own changes of PCM.
  With a daemon of an older version, there is no select box and the command fails.

### What is kept

With `--state FILE`, the daemon writes what the controllers choose and reads it back
when it starts: its output, its microphone, and the volume, the mute and the output of
the last 16 applications that were changed. The service keeps them in
`/var/lib/mixer-daemon/choices`, so they outlive a reboot; without the option they last
until the daemon stops.

- A change is written within two seconds, and when the daemon stops.
- A device that is not there yet after a reboot keeps its place: the card plays until it
  is ready.
- A file that cannot be written is reported in the log, and the choices last until the
  daemon stops. A file that cannot be read, or that is not one of the daemon, is reported
  and left alone.
- To forget everything, stop `mixer-daemon.socket` and `mixer-daemon.service`, then
  remove the file.

### The microphone

Applications that record through the `mixer` plugin (the default capture) get the
microphone from the daemon, which reads `--input-device` (default
`plughw:CARD=chtrt5645,DEV=0`) while any of them records, shares it between them, and
lets it go two seconds after the last one. A controller can choose the microphone of
a Bluetooth device instead; it is opened as `NAME:"AA:BB:CC:DD:EE:FF"` with `NAME`
from `--bluetooth-input-address-pcm` (default `mixer_bluetooth_in`, which
`99-mixer.conf` defines on top of the `bluetooth` plugin), and the card takes over
while that device is not there or its microphone cannot be opened. The daemon logs
`Input: PCM` when it changes. Opening a headset microphone waits for the hands-free
link, which takes seconds: the recording starts then, and the applications that play
through the daemon do not wait for it.
Nothing else may record from the codec while the daemon holds it.

`make test` exercises the daemon, the plugin loaded by ALSA, the client and the
units with a sound card replaced by the `null` PCM, and the switching to Bluetooth, the
choice of the output and of the microphone (files as microphones) against a fake
`bluetooth-daemon`; `tests/stub_pcm.c` stands for outputs and microphones that are slow
to open, stuck or failing, and records what they play, to check that each application is
heard on its output and only there; the routing, the sound on the Pocket itself and
real headsets are not covered by it.

## Card state

`mixer --store FILE` writes every writable control of the card (`hw:chtrt5645` by
default) as text, one per line: booleans, integers, enumerated items by name (by
number when ambiguous) and bytes in hexadecimal. `--restore FILE` puts them back
in the order of the file. A control that vanished or refuses the value is
reported and skipped; a missing file changes nothing and succeeds, so that the first
boot does not fail. Volatile and read-only controls are not written, and the file
is replaced atomically. The format is not that of `asound.state`.

`mixer-state.service` (a system unit) restores
`/var/lib/mixer/chtrt5645.state` when `sound.target` starts, before
`gpd-hotkeysd`, and saves it at shutdown:

```bash
sudo systemctl mask alsa-restore.service        # one unit manages the state
sudo systemctl enable --now mixer-state.service # creates /var/lib/mixer
sudo mixer --store /var/lib/mixer/chtrt5645.state
```

## ALSA configuration

`make install` puts `routing/99-mixer.conf` in
`$(SYSCONFDIR)/alsa/conf.d` (default `/etc`). It redefines `default`: playback
and capture go through the `mixer` plugin, so that the microphone can be switched.
`~/.asoundrc` or `/etc/asound.conf` can redefine it after. No kernel module,
`snd-aloop` or `dmix` is involved.

## Tests

```bash
make test
```

The unit tests run with AddressSanitizer and UndefinedBehaviorSanitizer;
pass `SANITIZE=` to disable them on platforms that reject them. `make clean test
SANITIZE=thread` runs them with ThreadSanitizer, which checks the threads of the
daemon.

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
