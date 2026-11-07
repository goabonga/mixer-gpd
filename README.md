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
