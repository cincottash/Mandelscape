# Mandelscape on Linux

[← Guide](README.md)

1. Get `Mandelscape-x86_64.AppImage` from the
   [latest release](https://github.com/cincottash/Mandelscape/releases/latest).
2. Make the file executable (`chmod +x Mandelscape-x86_64.AppImage`) and start it.

It needs a graphics card and driver with OpenGL 4.3. `./Mandelscape-x86_64.AppImage --check-graphics` tells whether
yours computes the fractals right.

- **If it can't find `fusermount`**, install FUSE (`sudo apt install fuse3`).
- **Movies** are WebP, GIF or PNG frames. MP4 is Windows only.

## What is tested

Ubuntu 24.04 in a virtual computer: GNOME and Xfce on X11, Sway on Wayland. It is not tested yet on a real computer with
a graphics card. If something looks wrong on yours, please
[open an issue](https://github.com/cincottash/Mandelscape/issues).
