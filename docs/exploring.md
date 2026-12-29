# Exploring

[← Guide](README.md)

## Mouse and keys

| | |
|---|---|
| **Scroll** | zoom in or out at the pointer, smoothly |
| **Drag** | move |
| **Right-drag** | turn |
| **Double-click** | zoom in 4× |
| **Right-click** | zoom or center here, the Julia set of this point, copy the point |
| **J** | a live preview of the Julia set under the pointer |
| **P** | autopilot |
| **Space** | pause or resume the autopilot and color cycling |
| **Ctrl+R** | Randomize: a random fractal, spot and colors |
| **Ctrl+Shift+R** | Randomize Colors: new colors and effects for the same spot |
| **Ctrl+G** | Save to Gallery |
| **Ctrl+M** | Record Zoom, and Stop Recording |
| **Ctrl+Z, Ctrl+Y** | undo and redo changes to the colors and the formula |

The status line shows the center, the zoom, the iteration limit and how long the picture took. Back and Forward step
through the views you visited.

## Zooming stays sharp

A picture of a view costs what it costs, so the app keeps what it has computed and computes more before it is asked:

- The picture keeps every anti-aliasing sample (3 × 3: nine per pixel). Zoomed in up to three times, it still shows a
  computed sample for every screen pixel, with no new work. A window too large for the graphics card's memory uses
  2 × 2 instead.
- While the picture rests, deeper pictures are computed around the pointer (each twice as deep as the one before) and
  wider ones for zooming out. Scrolling in there, or out, shows a finished picture at once.
- The pictures left behind are kept, so the way back out is instant too.
- The screen is put together from all of them, the finest on top, and a new picture fades in.

**View > Zooming** chooses how far ahead it looks (1 to 3 levels; more uses the graphics card longer while the picture
rests), **Keep Detail Only** (nothing computed ahead) or **Classic** (as before: the picture is stretched and refined
afterwards), and turns the fade and the sharpening of stretched pictures on or off.

What happens behind it: [How the deep zoom works](deep-zoom.md).

## Fractals

**Type** chooses the Mandelbrot set, a Julia set (right-click any point for its Julia set) or the **Buddhabrot**: the
Mandelbrot set drawn by where its escaping orbits travel, counted on the graphics card and filling in over a few
seconds, as the three-color **Nebulabrot** or through a palette. Zoomed in, it draws its orbits where they reach the
view and follows them in double precision, so a view a thousand times in fills in within seconds, without a pattern of
boxes; it zooms to about 5 × 10⁻⁴.

**Formula** chooses the classic z² + c, the **Burning Ship** or the **Tricorn**; Power raises the exponent. The classic
formula at power 2 zooms without limit: past 10⁻³⁰⁰, 10⁻¹⁰⁰⁰ and beyond. The others go to about 10⁻²⁴.

## Randomize

**Randomize** (bottom left) picks a random fractal (Mandelbrot, Julia, a higher power, the Burning Ship or the
Tricorn), dives to a random spot with visible detail and colors it at random. **Randomize Colors** keeps the spot and
changes only the colors and effects: the style, palette, lighting, edges and inside, and sometimes bloom, a vignette,
film grain or a sphere. Keep pressing either for new ones; Undo and Back return to earlier ones.

## Gallery and Places

The **Gallery** (also Explore > Gallery) holds whole pictures: a spot together with its own colors and effects. It
comes with 18 famous fractals in calm, glowing colors: the Nebulabrot and the Buddhabrot, Seahorse, Elephant and
Scepter Valley, the Triple Spiral, the Burning Ship, the Tricorn, the Douady Rabbit and other Julia sets, and spirals a
trillion and 10³⁰ times in. **Save to Gallery** (Ctrl+G) keeps the picture on screen there, first in the list;
right-click it to rename or remove it.

**Places** holds just spots to explore: opening one keeps the colors you're using. **Add** saves the spot on screen.

## Arranging the cards

- **Drag a card by its title** to another place, in its column or the other one. A see-through copy follows the pointer,
  the card shows faint where it will land, and the others slide aside.
- **Padlocks:** each card's padlock keeps that card in its place while the others move around it. **Lock Cards** (at the
  top of the window, and in the View menu) keeps them all where they are.
- **Height:** the Gallery, Places and Activity grow to fill the spare height of their column.
- **Width:** drag a column's inner edge, beside the picture, to make it wider or narrower; double-click the edge for its
  usual width.

Next: [Colors](colors.md)
