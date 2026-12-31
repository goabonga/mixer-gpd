# Changelog

All notable changes to this project are documented in this file.
The format is based on [Keep a Changelog](https://keepachangelog.com/).

## [0.2.0] - 2026-12-31

### Added

- read the theme of the interface from config.toml (`ec94f47`)
- add --dump-config and --check-config (`112e526`)
- bind the keys of the interface in config.toml (`67ba7b3`)
- show the keyboard shortcuts on F1 and ? in a closable dialog (`fc27193`)
- leave the key hints of the header to the shortcuts dialog (`e75c947`)
- show the version at the right end of the status bar (`b866a2a`)

## [0.1.0] - 2026-12-30

### Added

- add the mixer command with --version and --help (`53d7ee9`)
- add the shared-memory frame ring (`d82b41e`)
- add the stream mixing engine with gains, saturation and levels (`423c633`)
- add the daemon socket protocol (`88ccc97`)
- add the mixing daemon core (`be87712`)
- add the mixer-daemon program (`f9aca5d`)
- add the mixer ALSA PCM plugin (`358123d`)
- add the mixer's daemon client (`0e999d1`)
- add the raw DAC route switches (`39d027a`)
- add the mixer backend with the card controls, the players and a demo (`b24a152`)
- add the text form and the storage of the card controls (`690f500`)
- add the live signal meters (`f7ef45b`)
- add the mixer commands and the terminal interface on ctui (`3b0eca7`)
- route the default ALSA PCM through the daemon and install the units (`443eebf`)
- add the bluetooth-daemon control client (`437dc8c`)
- choose the bluetooth-daemon socket with MIXER_BLUETOOTH_SOCKET (`36f1478`)
- tell when the bluetooth client is in sync and note a sent volume (`9347723`)
- add the bluetooth audio devices to the mixer controls (`3cffd0b`)
- show the bluetooth devices in the output page (`84e6282`)
- read and set the bluetooth volume from the command line (`0185946`)
- play on the bluetooth PCM while a device is ready (`e456704`)
- let a controller choose the output of the daemon (`5306a18`)
- play on the output a controller chose (`ea6aab1`)
- choose the output of the daemon from the command line (`fca978b`)
- choose the output of the daemon with the o key (`01fd823`)
- let applications record through the daemon and choose the microphone (`08350ea`)
- record through the mixer ALSA plugin (`5c92659`)
- record the microphone of the card or of a headset (`a0bc2b4`)
- record through the mixer daemon by default (`e972ec6`)
- choose the microphone of the daemon from the command line (`154650c`)
- choose the microphone with the o key (`0f7ba0f`)

### Fixed

- look for the bluetooth-daemon socket in /run/bluetooth (`c619318`)
- build the ALSA plugin with clang (`621ef89`)
