#include "KnownInside.h"

#include <algorithm>
#include <cmath>

namespace core {

KnownInside::KnownInside(const View& view)
{
    // The values at the center are tiny beside their terms close to an outline: products of its coordinates need
    // the digits of the pixels twice over.
    const long bits = 2 * std::max(view.cx.precision(), view.neededPrecision()) + 64;
    auto wide = [bits](const BigFloat& a) { BigFloat r = a; r.setPrecision(bits); return r; };
    auto number = [bits](double v) { return BigFloat(v, bits); };
    const BigFloat bx = wide(view.cx) - number(0.25), by = wide(view.cy), bq = bx * bx + by * by, left = wide(view.cx) + number(1.0);
    auto perScale = [&](const BigFloat& a) {
        if (a.isZero()) return 0.0;
        const FloatExp r = a.toFloatExp() / view.scale;
        if (r.log2Abs() > 100.0) return std::copysign(std::exp2(100.0), r.m);   // far from the outline
        return r.toDouble();
    };
    cardioid = perScale(bq * (bq + bx) - by * by * number(0.25));
    disk = perScale(left * left + by * by - number(0.0625));
    x = bx.toDouble();
    y = by.toDouble();
    q = bq.toDouble();
    scale = view.scale.toDouble();   // (0 where it is too small for a double: the outlines are straight lines there)
    cardioidX = 2.0 * x * (2.0 * q + x) + q;
    cardioidY = 2.0 * y * (2.0 * q + x) - 0.5 * y;
    diskX = 2.0 * left.toDouble();
    diskY = 2.0 * y;
}

bool KnownInside::contains(double u, double v, double rounding) const
{
    const double s = scale, rr = u * u + v * v, l = 2.0 * (x * u + y * v);
    const double c1 = cardioidX * u + cardioidY * v, c2 = s * (l * l + 2.0 * q * rr + x * rr + u * l - 0.25 * v * v),
                 c3 = s * s * rr * (2.0 * l + u), c4 = s * s * s * rr * rr;
    const double c2Size = s * (l * l + 2.0 * q * rr + std::fabs(x) * rr + std::fabs(u * l) + 0.25 * v * v);
    if (cardioid + c1 + c2 + c3 + c4 < -rounding * (std::fabs(cardioid) + std::fabs(c1) + c2Size + std::fabs(c3) + c4)) return true;
    const double d1 = diskX * u + diskY * v, d2 = s * rr;
    return disk + d1 + d2 < -rounding * (std::fabs(disk) + std::fabs(d1) + d2);
}

}  // namespace core
