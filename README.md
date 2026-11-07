# mixer-gpd

`mixer`: audio mixer of the GPD Pocket.

## Build

```bash
make
./build/mixer --version
```

`make install` installs the binary under `$(PREFIX)/bin` (default
`/usr/local`), honouring `DESTDIR`. `-Werror` is on by default; pass
`WERROR=` to build with warnings only (what a package build does).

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
