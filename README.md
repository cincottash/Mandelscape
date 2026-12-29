<p align="center">
  <img src=".github/readme/banner.webp" alt="The Mandelbrot set as a round navy creature with big eyes and a smile, sitting on a hill among spiral plants under a pale blue sky" width="100%">
</p>

<h1 align="center">Mandelscape</h1>

<p align="center">
  <b>Keep zooming. There's always more.</b><br>
  Explore the Mandelbrot set and its relatives on your graphics card, as deep as you like.
</p>

<p align="center">
  <a href="https://github.com/cincottash/Mandelscape/releases/latest/download/Mandelscape.exe"><img src="https://img.shields.io/badge/Download_for_Windows-3B82F6?style=for-the-badge" alt="Download for Windows" height="40"></a>
</p>

<p align="center">
  <a href="docs/README.md"><b>Guide</b></a> ·
  <a href="docs/getting-started.md"><b>Getting started</b></a> ·
  <a href="#linux-experimental"><b>Linux</b></a>
</p>

<p align="center">
  <img src=".github/readme/film.webp" alt="The pointer scrolls from the whole Mandelbrot set into a spiral of Seahorse Valley, about 1,000 times in. A click in the Gallery opens Elephant Valley, and the autopilot flies on into it by itself" width="100%">
</p>

## How it works

1. **Scroll.** Point at anything and scroll: the picture zooms in right there. Drag to move.
2. **Color.** Pick a look, or press <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>R</kbd> for random colors until one is right.
3. **Keep it.** Save it to the Gallery, as a picture of up to 32768 × 32768 pixels, or as a zoom movie.

## One day on the edge of the Mandelbrot set

<p>
  <picture>
    <source media="(max-width: 600px)" srcset=".github/readme/phone-sharp.webp">
    <img src=".github/readme/row-sharp.webp" alt="Zoom in. It stays sharp. Scroll toward anything. The next levels are worked out before you reach them, down to 10¹⁰⁰⁰ and beyond." width="100%">
  </picture>
</p>

<p>
  <picture>
    <source media="(max-width: 600px)" srcset=".github/readme/phone-gallery.webp">
    <img src=".github/readme/row-gallery.webp" alt="18 famous fractals. Valleys, spirals, Julia sets and the glowing Nebulabrot, one click away. Your own finds go in beside them." width="100%">
  </picture>
</p>

<p>
  <picture>
    <source media="(max-width: 600px)" srcset=".github/readme/phone-colors.webp">
    <img src=".github/readme/row-colors.webp" alt="Every color is yours. Ten looks, 20 palettes and a slider for everything. The picture follows at once, and Undo brings it all back." width="100%">
  </picture>
</p>

<p>
  <picture>
    <source media="(max-width: 600px)" srcset=".github/readme/phone-flight.webp">
    <img src=".github/readme/row-flight.webp" alt="It flies by itself. Press Autopilot and lean back: it heads for the richest detail, for as long as you like. Record it as a movie." width="100%">
  </picture>
</p>

**Also in the box:** [seamless loops](docs/movies.md) that repeat forever · Randomize for a new fractal at every press ·
Burning Ship, Tricorn and Buddhabrot · a live Julia preview · a palette editor · MP4, GIF and WebP movies up to 4K ·
English and Spanish

## Download

**[Mandelscape.exe](https://github.com/cincottash/Mandelscape/releases/latest/download/Mandelscape.exe)** for Windows 10
and 11. One file, nothing to install. It needs a graphics card with OpenGL 4.3: any card from about 2012 on.

> [!NOTE]
> Windows may warn about an unknown publisher, because the app isn't code-signed. Choose **More info → Run anyway**.

### Linux (experimental)

**[Mandelscape-x86_64.AppImage](https://github.com/cincottash/Mandelscape/releases/latest/download/Mandelscape-x86_64.AppImage)**
is tested on GNOME, Xfce and Sway in a virtual computer, but not yet on a real one with a graphics card.

- Make the file executable, then start it.
- Movies are WebP, GIF or PNG frames there; MP4 is Windows only.

What is tested, and what to do if it doesn't start: **[Mandelscape on Linux](docs/linux.md)**.

## Guide

**[Getting started](docs/getting-started.md)** · **[Exploring](docs/exploring.md)** · **[Colors](docs/colors.md)** ·
**[Movies and pictures](docs/movies.md)** · **[Reference](docs/reference.md)** ·
**[How the deep zoom works](docs/deep-zoom.md)** · **[Building from source](docs/development.md)**

Found a bug or have an idea? [Open an issue](https://github.com/cincottash/Mandelscape/issues).

## License

Copyright © 2026 cincottash. [GNU General Public License v3.0](LICENSE). Built with [Qt](https://www.qt.io),
[MPFR](https://www.mpfr.org), [GMP](https://gmplib.org) and [libwebp](https://chromium.googlesource.com/webm/libwebp).
