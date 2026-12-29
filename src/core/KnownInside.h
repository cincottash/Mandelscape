// The two largest parts of the Mandelbrot set, the main cardioid and the disk to its left, have short formulas for their
// outlines. A pixel in them never escapes, so it is black without iterating it to the limit. The formulas are worked
// out around a view's center in the center's full precision; the rest is exact to a small part of a pixel in single
// precision, however deep the view is.
#pragma once

#include "View.h"

namespace core {

struct KnownInside {
    // The cardioid is where q (q + x) - y^2 / 4 < 0, with x = cx - 1/4, y = cy and q = x^2 + y^2; the disk is where
    // (cx + 1)^2 + cy^2 - 1/16 < 0. Each one's value and slope at the view's center, over the view's scale:
    double cardioid = 0, cardioidX = 0, cardioidY = 0;
    double disk = 0, diskX = 0, diskY = 0;
    double x = 0, y = 0, q = 0, scale = 1;   // x, y and q at the center, and the view's scale

    explicit KnownInside(const View& v);
    KnownInside() = default;
    // Whether the point (u, v) of the view (right and up in the plane, 1 = half its height) is in one of them for sure.
    // The iteration shader has the same formula in single precision.
    bool contains(double u, double v, double rounding = 1e-12) const;
};

}  // namespace core
