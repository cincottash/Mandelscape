# How the deep zoom works

[← Guide](README.md)

- One **reference point** is iterated with arbitrary precision (MPFR) on the processor.
- Every pixel is computed on the graphics card as a small offset from it (**perturbation**), in fast single-precision
  math, with each reference value stored as two floats so nothing is lost where pixels pass close to zero. Pixels
  **rebase** onto the reference's start when they get closer to zero than to the reference, which keeps them exact even
  after the reference escapes.
- A **bilinear approximation** table lets pixels skip thousands of iterations at once while their offset is small.
- Past about 10⁻²⁴ an **extended-range** shader keeps a power-of-two exponent beside each small number, and drops back
  to plain floats whenever a pixel's offset is large enough.
- Pixels run in short rounds. The ones that aren't done go on a list, and the next round runs that list: the few pixels
  that need tens of thousands of iterations, wherever in the picture they are, run side by side instead of holding up
  their neighbors, and the window never waits for the graphics card.
- The raw results (escape time, distance, surface direction, angle, stripes) are colored in a separate pass, so color
  changes never recompute the fractal.
- While the view moves, the last picture follows every movement at once and quick low-resolution previews replace it;
  when the view rests the full picture and then anti-aliasing follow.
- The local tests compare the graphics card's pixels with brute-force arbitrary-precision iteration at zooms from 1 to
  10⁻¹⁵⁰⁰. `--check-graphics` does a small version of that on any computer, and every build on GitHub runs it with
  Mesa's software renderer.

## Credits

The deep zoom methods (perturbation, rebasing and bilinear approximation) follow the work shared by Zhuoran, Claude
Heiland-Allen and the fractalforums.org community.
