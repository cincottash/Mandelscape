# Reference

[← Guide](README.md)

## Menus

- **File:** Open Location…, Save Location…, Save Picture…, Save to Gallery…, Copy Location, Paste Location, Settings
  (Language: English or Español, the app restarts in it; Change App Data Folder…; Reset Settings to Defaults…), Quit
- **Explore:** Back, Forward, Reset View, Zoom In, Zoom Out, Turn Left, Turn Right, Straighten, Add to Places…, Gallery,
  Randomize Everything, Randomize Colors, Autopilot, Pause Animation, Autopilot Speed, Record Zoom…
- **Edit:** Undo, Redo, Reset Colors to Defaults, Reset Everything to Defaults, Edit Palette…, Delete This Palette
- **View:** Theme, Window Opacity, Julia Preview, Anti-Aliasing, Zoom Speed, Zooming, Lock Cards, Cards on Both Sides,
  Always on Top, Full Screen, Reset View Options
- **Help:** Mouse and Keys, Project Website, Open App Data Folder, Report a Problem, About

The mouse and the keys: [Exploring](exploring.md#mouse-and-keys).

## Command line

```
Mandelscape.exe [location.json]                         open a location
Mandelscape.exe --render location.json --out picture.png [--size 3840x2160] [--anti-aliasing 2]
Mandelscape.exe --record location.json --out zoom.mp4 [--size 1920x1080] [--seconds 20] [--fps 30]
                [--anti-aliasing 2] [--loop]            a zoom movie (.mp4, .webp, .gif, or a folder for PNG frames)
                [--full-quality]                        every frame computed on its own (slower)
Mandelscape.exe --screenshot window.png                 a picture of the window (no dialogs; for checks)
Mandelscape.exe --check-graphics                        does this graphics driver compute the fractals right?
Mandelscape.exe --data-folder FOLDER                    keep settings in FOLDER for this run
Mandelscape.exe --language es                           Spanish (es) or English (en) for this run only
```

Exit codes: 0 done, 2 bad arguments or file, 3 no OpenGL 4.3, 4 rendering failed (or computed wrong), 5 couldn't save.

## Location files

Plain JSON, readable on any computer (numbers are written as text, never in the system's number format):

```json
{
  "format": "mandelbrotSet location",
  "version": 1,
  "view": { "re": "-0.7436438870371587047521915", "im": "0.1318259042053119704931320",
            "scale": "3e-30", "angle_degrees": 0 },
  "fractal": { "type": "mandelbrot", "power": 2, "auto_iterations": true, "escape_radius": 256 },
  "colors": { "style": 0, "palette": "Seahorse", "density": 1.0 }
}
```

`scale` is half the view's height in the plane. The center keeps every digit the zoom needs. Missing color settings
keep their defaults. The `format` name dates from before the app was renamed, and stays.
