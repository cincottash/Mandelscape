#include "GraphicsCheck.h"

#include "GpuEngine.h"
#include "RenderCore.h"
#include "core/Fractal.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>

namespace render {
namespace {

constexpr int kW = 72, kH = 48;

struct Case {
    const char* name;
    const char *re, *im, *scale;
    int maxIterations;
    bool julia = false;
    int power = 2;
    core::Formula formula = core::Formula::Classic;
};

// Each goes another way through the shaders.
const Case kCases[] = {
    {"The whole set", "-0.6", "0", "1.25", 500},
    {"A mini Mandelbrot (black areas filled in)", "-1.7548776662466927", "0", "0.02", 5000},
    {"Seahorse Valley, a million times in", "-0.743643887037158704752191506114774", "0.131825904205311970493132056385139", "1e-6", 3000},
    {"Seahorse Valley, 1e+30 times in", "-0.743643887037158704752191506114774", "0.131825904205311970493132056385139", "1e-30", 12000},
    {"A Julia set", "0.35", "0.25", "0.3", 1000, true},
    {"Power 3", "0", "0", "1.3", 500, false, 3},
    {"The Burning Ship", "-1.762", "0.034", "0.045", 2000, false, 2, core::Formula::BurningShip},
    {"The Tricorn", "-0.2", "0", "1.25", 500, false, 2, core::Formula::Tricorn},
};

// The pixel's iteration number (with its fraction, as the shader writes it), -1 inside the set.
double exactly(const core::View& view, int px, int py, const core::FractalParams& f)
{
    const long prec = view.neededPrecision() + 64;
    core::BigFloat x(prec), y(prec);
    const double half = kH / 2.0;
    view.pointAt((px + 0.5 - kW / 2.0) / half, -(py + 0.5 - half) / half, &x, &y);
    x.setPrecision(prec);
    y.setPrecision(prec);
    mpfr_t zx, zy, cx, cy, wx, wy, a, b, c;
    for (mpfr_ptr p : {zx, zy, cx, cy, wx, wy, a, b, c}) mpfr_init2(p, prec);
    if (f.julia()) {
        const core::BigFloat sx = f.seedX(prec), sy = f.seedY(prec);
        mpfr_set(zx, x.raw(), MPFR_RNDN);
        mpfr_set(zy, y.raw(), MPFR_RNDN);
        mpfr_set(cx, sx.raw(), MPFR_RNDN);
        mpfr_set(cy, sy.raw(), MPFR_RNDN);
    } else {
        mpfr_set_zero(zx, 1);
        mpfr_set_zero(zy, 1);
        mpfr_set(cx, x.raw(), MPFR_RNDN);
        mpfr_set(cy, y.raw(), MPFR_RNDN);
    }
    double mu = -1;
    for (int n = 0; n <= f.maxIterations; ++n) {
        const double re = mpfr_get_d(zx, MPFR_RNDN), im = mpfr_get_d(zy, MPFR_RNDN);
        const double r2 = re * re + im * im;
        if (r2 > f.escapeRadius * f.escapeRadius) {
            mu = n - std::log2(std::max(0.5 * std::log(r2) / std::log(f.escapeRadius), 1e-6)) / std::log2(double(f.power));
            break;
        }
        if (n == f.maxIterations) break;
        if (f.formula == core::Formula::BurningShip) {   // x' = x^2 - y^2 + cx, y' = 2|xy| - cy
            mpfr_mul(c, zx, zy, MPFR_RNDN);
            mpfr_abs(c, c, MPFR_RNDN);
            mpfr_sqr(a, zx, MPFR_RNDN);
            mpfr_sqr(b, zy, MPFR_RNDN);
            mpfr_sub(zx, a, b, MPFR_RNDN);
            mpfr_add(zx, zx, cx, MPFR_RNDN);
            mpfr_mul_2ui(zy, c, 1, MPFR_RNDN);
            mpfr_sub(zy, zy, cy, MPFR_RNDN);
            continue;
        }
        mpfr_set(wx, zx, MPFR_RNDN);
        mpfr_set(wy, zy, MPFR_RNDN);
        for (int k = 1; k < f.power; ++k) {
            mpfr_mul(a, wx, zx, MPFR_RNDN);
            mpfr_mul(b, wy, zy, MPFR_RNDN);
            mpfr_mul(c, wx, zy, MPFR_RNDN);
            mpfr_mul(wy, wy, zx, MPFR_RNDN);
            mpfr_add(wy, wy, c, MPFR_RNDN);
            mpfr_sub(wx, a, b, MPFR_RNDN);
        }
        if (f.formula == core::Formula::Tricorn) mpfr_neg(wy, wy, MPFR_RNDN);
        mpfr_add(zx, wx, cx, MPFR_RNDN);
        mpfr_add(zy, wy, cy, MPFR_RNDN);
    }
    for (mpfr_ptr p : {zx, zy, cx, cy, wx, wy, a, b, c}) mpfr_clear(p);
    return mu;
}

std::vector<double> exactly(const core::View& view, const core::FractalParams& f)
{
    std::vector<double> out(size_t(kW) * kH);
    std::atomic<int> next{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < std::max(2u, std::thread::hardware_concurrency()); ++t)
        pool.emplace_back([&] {
            for (int i = next++; i < kW * kH; i = next++) out[size_t(i)] = exactly(view, i % kW, i / kW, f);
        });
    for (std::thread& t : pool) t.join();
    return out;
}

}  // namespace

bool checkGraphics(GpuEngine& gpu, const std::function<void(const QString&)>& say)
{
    bool allRight = true;
    for (const Case& c : kCases) {
        core::View view;
        view.cx.parse(c.re);
        view.cy.parse(c.im);
        core::parseFloatExp(QString::fromLatin1(c.scale), &view.scale);
        view.fitPrecision();
        core::FractalParams f;
        f.type = c.julia ? core::FractalType::Julia : core::FractalType::Mandelbrot;
        f.power = c.power;
        f.formula = c.formula;
        f.autoIterations = false;
        f.maxIterations = c.maxIterations;
        RenderCore core(gpu);
        core.setFractal(f);
        core.captureRaw = true;
        QString err;
        const QString name = QString::fromLatin1(c.name);
        if (core.renderImage(view, kW, kH, 1, &err).isNull() || core.capturedRaw0.size() < size_t(kW) * kH * 4) {
            say(QStringLiteral("WRONG  %1: no picture (%2)").arg(name, err));
            allRight = false;
            continue;
        }
        const std::vector<double> right = exactly(view, f);
        // Where neighboring pixels differ wildly already, the last digits of any arithmetic decide: only pixels in
        // smooth places count.
        auto smooth = [&](int x, int y) {
            const double here = right[size_t(y * kW + x)];
            for (int j = std::max(0, y - 1); j <= std::min(kH - 1, y + 1); ++j)
                for (int i = std::max(0, x - 1); i <= std::min(kW - 1, x + 1); ++i) {
                    const double there = right[size_t(j * kW + i)];
                    if ((there < 0) != (here < 0) || std::fabs(there - here) > 1.0) return false;
                }
            return true;
        };
        int compared = 0, wrong = 0;
        for (int i = 0; i < kW * kH; ++i) {
            if (!smooth(i % kW, i / kW)) continue;
            const double mu = core.capturedRaw0[size_t(i) * 4], truth = right[size_t(i)];
            ++compared;
            wrong += (mu < 0) != (truth < 0) || (truth >= 0 && !(std::fabs(mu - truth) <= 0.05));
        }
        const bool ok = compared > 0 && wrong * 100 < compared;
        allRight &= ok;
        say(QStringLiteral("%1  %2: %3 pixels compared, %4 wrong").arg(ok ? QStringLiteral("right") : QStringLiteral("WRONG"), name).arg(compared).arg(wrong));
    }
    return allRight;
}

}  // namespace render
