# Development

[← Guide](README.md)

## Building from source

Windows, with [MSYS2](https://www.msys2.org) (UCRT64):

```
pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,qt6-static,qt6-base,qt6-svg,mpfr,gmp,libwebp}
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

For the single self-contained exe add `-DSTATIC_BUILD=ON -DCMAKE_PREFIX_PATH=/ucrt64/qt6-static`.

Linux: Qt 6.5 or newer, `libmpfr-dev`, `libgmp-dev`, `libwebp-dev`, then the same two cmake lines.

## Releases

Every merge into the default branch publishes a release with the next version number (see
`.github/workflows/build-apps.yml`).

## Code layout

- `src/core`: numbers with unlimited range and precision, the view, the reference orbit and its skip table, minibrot
  finding and zoom paths, palettes and color settings, location files (no window code).
- `src/render`: the OpenGL 4.3 engine (`shaders/iterate.comp` computes, `colorize.frag` colors, `display.frag` draws)
  and `RenderCore`, which decides what to render and when.
- `src/app`: the window, the picture widget with its mouse handling and autopilot, the Record Zoom dialog and the movie
  writers, and the language choice (`Language`).
- `src/app/i18n`: the translations. `es.json` holds every English text the app shows with its Spanish. Text in the code
  goes through `T("…")` (`src/core/Tr.h`); names kept in files (palettes, places, themes) stay English there and show
  translated. Text without an entry shows in English.
- `legacy/`: the original Python scripts and one of their 2000 × 2000 renders.

## Credits

Built with [Qt](https://www.qt.io), [MPFR](https://www.mpfr.org) and [GMP](https://gmplib.org), and
[libwebp](https://chromium.googlesource.com/webm/libwebp). The people behind the deep zoom methods:
[How the deep zoom works](deep-zoom.md#credits).

The editor themes are adjusted from their original schemes (Nord, Dracula, Solarized, Gruvbox, One Dark and Light, Tokyo
Night, Catppuccin, Rosé Pine, Everforest, Kanagawa, Ayu, Palenight, Night Owl, Cobalt2, Synthwave '84, Tomorrow, Monokai,
Zenburn).
