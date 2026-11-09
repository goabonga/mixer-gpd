# mixer-gpd

[![ci](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml/badge.svg)](https://github.com/goabonga/mixer-gpd/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/goabonga/mixer-gpd)](https://github.com/goabonga/mixer-gpd/releases)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

`mixer`: audio mixer of the GPD Pocket.

## Build

```bash
make
./build/mixer --version
```

`make install` installs the binary under `$(PREFIX)/bin` (default
`/usr/local`), honouring `DESTDIR`. `-Werror` is on by default; pass
`WERROR=` to build with warnings only (what a package build does).
`make uninstall` removes the files `make install` put there. Without `DESTDIR`, `make
install` also creates the user `mixer` (`systemd-sysusers`) and both reload systemd;
`make uninstall` keeps that user and `/var/lib/mixer`.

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
