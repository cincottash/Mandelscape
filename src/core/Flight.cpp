#include "Flight.h"

#include <algorithm>
#include <cmath>

namespace core {

namespace {

double smooth(double t)   // 0..1, at rest at both ends
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * t * (t * (t * 6 - 15) + 10);
}

// The richest spot around the middle of a small picture, as an offset in its half heights: where the escape time jumps
// between neighbors, or inside meets outside. Spots near `ring` are preferred (closer ones are left at once, farther
// ones leave the picture soon), and ones about a quarter turn on from `last`, so the flight curves around the point
// and doesn't swing back and forth. False if nothing is there.
bool richest(const std::vector<float>& mu, int w, int h, double ring, std::complex<double> last, std::complex<double>* spot)
{
    if (mu.size() < size_t(w) * size_t(h)) return false;
    const int cell = std::max(4, h / 14);
    const double hh = h / 2.0;
    double best = 0.004;
    bool found = false;
    for (int y0 = 0; y0 + cell <= h; y0 += cell / 2) {
        for (int x0 = 0; x0 + cell <= w; x0 += cell / 2) {
            int pairs = 0, edges = 0, inside = 0;
            for (int y = y0; y < y0 + cell - 1; ++y)
                for (int x = x0; x < x0 + cell - 1; ++x) {
                    const float a = mu[size_t(y) * w + x];
                    if (a < 0) ++inside;
                    for (const float n : {mu[size_t(y) * w + x + 1], mu[size_t(y + 1) * w + x]}) {
                        ++pairs;
                        if ((a < 0) != (n < 0) || (a >= 0 && std::fabs(a - n) > 0.6f)) ++edges;
                    }
                }
            const double edge = double(edges) / pairs;
            if (edge < 0.03 || inside * 2 > pairs * 0.97) continue;   // smooth outside, solid inside
            const std::complex<double> q((x0 + cell / 2.0 - w / 2.0) / hh, -(y0 + cell / 2.0 - hh) / hh);
            const double off = (std::abs(q) - ring) / (0.5 * ring);
            double score = std::min(edge, 0.6) * std::exp(-0.5 * off * off);
            if (std::abs(last) > 0 && std::abs(q) > 0) {
                const double turn = (std::fabs(std::arg(q * std::conj(last))) - 1.7) / 0.6;
                score *= 0.25 + 0.75 * std::exp(-0.5 * turn * turn);
            }
            if (score > best) {
                best = score;
                *spot = q;
                found = true;
            }
        }
    }
    return found;
}

}  // namespace

Flight::Flight(const View& from, const View& to, int frames)
    : m_from(from), m_to(to), m_offset(size_t(std::max(frames, 2)))
{
}

View Flight::level(double part) const
{
    View v = m_to;
    const double shrink = (m_to.scale.log2Abs() - m_from.scale.log2Abs()) * part, whole = std::floor(shrink);
    v.scale = m_from.scale * FloatExp(std::exp2(shrink - whole), int64_t(whole));
    v.angle = std::remainder(m_from.angle + std::remainder(m_to.angle - m_from.angle, 2 * M_PI) * part, 2 * M_PI);
    return v;
}

View Flight::at(int frame) const
{
    if (frame <= 0) return m_from;
    if (frame >= frames() - 1) return m_to;
    View v = level(part(frame));
    const std::complex<double> o = m_offset[size_t(frame)];
    if (o == std::complex<double>()) return v;
    const ComplexExp off = ComplexExp(o) * v.scale;
    const long bits = std::max(m_to.cx.precision(), v.neededPrecision() + 32);
    BigFloat x(bits), y(bits);
    x.set(off.re());
    y.set(off.im());
    v.cx = m_to.cx + x;
    v.cy = m_to.cy + y;
    return v;
}

Flight Flight::straight(const View& from, const View& to, int frames, double fps)
{
    Flight f(from, to, frames);
    const int n = f.frames();
    const std::complex<double> start = (from.centerOffsetFrom(to.cx, to.cy) * (FloatExp(1.0) / from.scale)).toComplex();
    const double settle = std::min(3.0 * fps, 0.4 * (n - 1));   // frames until the point is in the middle
    for (int i = 0; i < n; ++i) f.m_offset[size_t(i)] = start * (1.0 - smooth(i / settle));
    return f;
}

Flight Flight::autopilot(const View& from, const View& to, int frames, double fps, double aspect, const Look& look)
{
    Flight f(from, to, frames);
    const int n = f.frames();
    const std::complex<double> start = (from.centerOffsetFrom(to.cx, to.cy) * (FloatExp(1.0) / from.scale)).toComplex();
    const double dt = 1.0 / fps;
    const double grow = std::exp2((from.scale.log2Abs() - to.scale.log2Abs()) / (n - 1));   // per frame
    // How far the middle may be from the point, so that the point stays inside the picture.
    const double side = std::clamp(aspect, 0.5, 1.8);
    auto reach = [&](std::complex<double> o) { return std::hypot(o.real() / side, o.imag()) / 0.8; };
    const double ring = 0.24;       // a new sight's distance from the point; it grows with the zoom
    const double closer = 2.5;      // looked for in a view this much closer: what will be in sight a little later
    const double pull = 1.7;       // the camera's spring (critically damped), per second
    // A sight drifts outward as the view closes in; aiming ahead by this much makes up for the spring's lag.
    const double drift = std::clamp(std::log(grow) * fps, 0.0, 1.2), ahead = std::pow((pull + drift) / pull, 2);
    const int home = std::max(1, int(std::min(4.0 * fps, 0.35 * (n - 1))));   // frames of settling on the point
    std::complex<double> pos = start, speed, sight, last;
    bool has = false, search = bool(look);
    int next = int(0.6 * fps);      // the frame of the next look: the start is left to be seen for a moment
    for (int i = 0; i < n; ++i) {
        if (has) {
            sight *= grow;
            if (reach(sight) > 1.0) has = false;
        }
        if (!has && search && i >= next && i < n - home) {
            next = i + std::max(1, int(0.5 * fps));
            View v = f.level(f.part(i));
            v.scale = v.scale * FloatExp(1.0 / closer);
            const int h = 136, w = std::clamp(int(std::lround(h * aspect)), 64, 320) & ~1;
            const std::vector<float> mu = look(v, w, h);
            const std::complex<double> turn = std::polar(1.0, v.angle);
            std::complex<double> q;
            if (mu.empty()) {
                search = false;
            } else if (richest(mu, w, h, ring * closer, last * std::conj(turn), &q)) {
                sight = q * turn / closer;
                last = sight;
                has = true;
            }
        }
        const std::complex<double> goal = i < int(0.6 * fps) ? start : has ? sight * ahead : std::complex<double>();
        // The spring, in steps short enough to stay exact at any frame rate
        const int steps = std::max(1, int(std::ceil(dt * 60)));
        for (int k = 0; k < steps; ++k) {
            const double d = dt / steps;
            speed += (pull * pull * (goal - pos) - 2.0 * pull * speed) * d;
            pos += speed * d;
        }
        f.m_offset[size_t(i)] = pos * (1.0 - smooth(double(i - (n - 1 - home)) / home));
    }
    return f;
}

}  // namespace core
