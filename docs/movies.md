# Movies and pictures

[← Guide](README.md)

<p align="center">
  <img src="loop.webp" width="640" alt="A seamless loop made with Mandelscape: a dive from the whole Mandelbrot set into a tiny copy of itself, repeating forever">
</p>

## Autopilot

**Autopilot** (bottom right) zooms in on its own, forever, steering toward the richest detail near the middle and backing out of
empty views. Drag to steer it. **Pause** (or Space) holds it where it is; **Stop** or Escape ends it. In the
Buddhabrot, which takes seconds per picture, it flies through the Mandelbrot set from the same spot.

To keep a flight as a movie, use [Live Screen](#record-the-screen-live).

## Zoom movies

<img align="right" width="380" src="record.png" alt="The Record Zoom window">

**Record Zoom** renders a dive from the whole set to any point:

1. Zoom to where the movie should end, right-click the point and choose **Record Zoom to Here**. (The **Record Zoom**
   button takes the middle of the picture.)
2. The point's **Coordinates** and zoom are filled in. Type or paste others to go somewhere else.
3. Click **Record**. A progress bar shows the time left.

**Straight In** moves above the point first and goes straight down to it. **Autopilot** steers past the richest detail
on the way and ends on the same point. MP4 plays everywhere; GIF and WebP loop by themselves in chats and browsers.
**Save To** shows where the movie goes, and **Browse** changes it. Frame rate, anti-aliasing and Full Quality wait under
**More Options**, ready as they are. Sizes go up to 4K (8K and more as PNG frames).

<br clear="right">

Movies are made from keyframes, one per halving of the view, each finer than a frame and each taking over what the one
before it already has. The frames between are cut from them, so a movie renders several times faster than frame by frame.
**Full Quality** computes every frame on its own instead, for the sharpest finest detail. The movie is encoded while the
next frames are computed, and the window stays responsive meanwhile.

## Seamless loops

**Seamless Loop** finds a mini Mandelbrot inside the view and zooms along the exact path into it. The mini copy looks
like the whole set, the colors are matched at both ends and the wrap is blended, so the movie repeats forever, like the
one at the top of this page.

## Record the screen, live

**Live Screen** records the window itself, from the moment you start until **Stop Recording** (the same
button, or Ctrl+M): with **Fly the Autopilot** on, the autopilot's whole flight; off, your own zooming and dragging.
Nothing is computed twice: the last pictures are written while you explore on ("● Saving the Movie"), and the movie has
the window's size or half of it and plays in real time.

## Pictures

**Save Picture** saves any size up to 32768 × 32768 pixels with up to 4 × 4 anti-aliasing. Large pictures are drawn in
pieces, so memory is never the limit.

Pictures and movies can also be made without the window: see [the command line](reference.md#command-line).
