#include "RenderCore.h"

#include "core/Bloom.h"
#include "core/Palette.h"
#include "core/Sphere.h"
#include "core/Tr.h"

#include <QElapsedTimer>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace render {

namespace {

constexpr double kWideBelowLog2 = -80.0;   // scales below 2^-80 need the extended-range shader
constexpr double kShiftLagMs = 100.0;      // while moving, uncovered edges that take longer get a preview instead
constexpr double kSoftest = 3.0;           // a screen more blurred than this gets a quick picture at once
constexpr double kMovingFrameMs = 160.0;   // while the view moves, a new picture about six times a second...
constexpr double kMovingLongMs = 400.0;    // ...or a full-resolution one this late, when nothing less is sharper
constexpr double kRestDirectMs = 400.0;    // at rest, straight to the anti-aliased picture when it takes no longer

bool sameView(const core::View& a, const core::View& b)
{
    return a.scale.m == b.scale.m && a.scale.e == b.scale.e && a.angle == b.angle
        && mpfr_equal_p(a.cx.raw(), b.cx.raw()) && mpfr_equal_p(a.cy.raw(), b.cy.raw());
}

// The same fractal and the same things gathered per pixel (whatever the view and the iteration limit).
bool sameFormula(const PassParams& a, const PassParams& b)
{
    return a.escapeRadius == b.escapeRadius && a.julia == b.julia && a.power == b.power && a.formula == b.formula
        && a.stripes == b.stripes && a.stripeDensity == b.stripeDensity && a.trap == b.trap && a.trapX == b.trapX
        && a.trapY == b.trapY && a.trapSize == b.trapSize;
}

// Everything but the view: the same numbers come out for the same point of the plane.
bool sameWork(const PassParams& a, const PassParams& b)
{
    return sameFormula(a, b) && a.maxIterations == b.maxIterations && a.wideRange == b.wideRange && a.boxing == b.boxing
        && a.shallowCheck == b.shallowCheck;
}

// Everything but the place.
bool sameButPlace(const PassParams& a, const PassParams& b)
{
    return a.view.scale.m == b.view.scale.m && a.view.scale.e == b.view.scale.e && a.view.angle == b.view.angle
        && sameWork(a, b);
}

// Where view b's middle lies in view a, in a's units (u to the right, v up, 1 = half the height).
void middleIn(const core::View& a, const core::View& b, double* u, double* v)
{
    const std::complex<double> t = (b.centerOffsetFrom(a.cx, a.cy) * (core::FloatExp(1.0) / a.scale)).toComplex();
    const double ca = std::cos(-a.angle), sa = std::sin(-a.angle);
    *u = t.real() * ca - t.imag() * sa;
    *v = t.real() * sa + t.imag() * ca;
}

// The same view but for the last bits: nowhere on a picture `heightPx` high do the two differ by half a pixel.
bool nearlySame(const core::View& a, const core::View& b, int heightPx)
{
    const double r = (a.scale / b.scale).toDouble();
    if (!(std::fabs(r - 1.0) < 1e-5) || std::fabs(a.angle - b.angle) > 1e-6) return false;
    double u = 0, v = 0;
    middleIn(a, b, &u, &v);
    const double hh = std::max(heightPx, 1) / 2.0;
    return std::fabs(u) * hh < 0.5 && std::fabs(v) * hh < 0.5;
}

// A pass aimed at view p is still worth finishing while the view is at v: its picture, moved onto v, shows most of
// it and not too blurred.
bool headsFor(const core::View& p, const core::View& v)
{
    const double r = (p.scale / v.scale).toDouble();   // over 1: its picture will be magnified
    if (!(r > 0.6 && r < 2.0) || std::fabs(p.angle - v.angle) > 0.4) return false;
    double x = 0, y = 0;
    middleIn(p, v, &x, &y);
    return std::fabs(x) < 0.9 && std::fabs(y) < 0.6;
}

bool samePassContent(const PassParams& a, const PassParams& b)
{
    return sameView(a.view, b.view) && sameButPlace(a, b) && a.useBla == b.useBla
        && a.offset.x == b.offset.x && a.offset.y == b.offset.y && a.offset.e == b.offset.e;
}

// How far `want`'s view is from `from`'s, in `from`'s output pixels (x to the right, y down), when the two differ
// only in the place (the same zoom, turn, size and everything else). False otherwise.
bool placeOffset(const PassParams& from, const PassParams& want, double* px, double* py)
{
    if (!sameButPlace(from, want) || from.outW != want.outW || from.outH != want.outH || from.ss != want.ss) return false;
    const core::ComplexExp d = want.view.centerOffsetFrom(from.view.cx, from.view.cy) * (core::FloatExp(1.0) / from.view.scale);
    const std::complex<double> t = d.toComplex();
    const double ca = std::cos(-from.view.angle), sa = std::sin(-from.view.angle);
    const double u = t.real() * ca - t.imag() * sa, v = t.real() * sa + t.imag() * ca;   // view units
    const double hh = std::max(1, from.outH) / 2.0;
    *px = u * hh;
    *py = -v * hh;
    return std::isfinite(*px) && std::isfinite(*py);
}

}  // namespace

RenderCore::RenderCore(GpuEngine& gpu) : m_gpu(gpu) { m_view = core::View::home(false); }

RenderCore::~RenderCore()
{
    stopWorker();
    m_gpu.freeFrame(m_frames[0]);
    m_gpu.freeFrame(m_frames[1]);
    m_gpu.freeTarget(m_picture);
    m_gpu.freeTarget(m_under);
}

void RenderCore::setFractal(const core::FractalParams& f)
{
    const bool formula = !f.sameFormula(m_fractal);
    const bool iters = f.autoIterations != m_fractal.autoIterations || f.maxIterations != m_fractal.maxIterations;
    m_fractal = f;
    if (formula) {
        // A different formula: the old reference and the learned iteration limit no longer apply.
        stopWorker();
        m_ref = RefState();
        m_autoIter = 0;
        m_glitchRetries = 0;
        m_reuseFromRefId = m_nextRefId;   // the old pictures show another fractal (a Julia seed isn't in the pass)
        m_stale = true;
    }
    if (formula || iters) m_dirty = true;
}

void RenderCore::setColors(const core::ColorParams& c)
{
    // Stripes and orbit traps are gathered while iterating: changing them renders again.
    auto trapKey = [](const core::ColorParams& p) {
        return p.style == int(core::ColorStyle::OrbitTrap)
            ? QStringLiteral("%1 %2 %3 %4").arg(p.trapShape).arg(p.trapX).arg(p.trapY).arg(p.trapSize) : QString();
    };
    const bool stripes = (c.style == int(core::ColorStyle::Stripes)) != (m_colors.style == int(core::ColorStyle::Stripes))
        || c.stripeDensity != m_colors.stripeDensity || trapKey(c) != trapKey(m_colors);
    m_colors = c;
    m_colorsDirty = true;
    if (stripes) m_dirty = true;
}

void RenderCore::setView(const core::View& v)
{
    if (!sameView(v, m_view)) {
        m_view = v;
        m_dirty = true;
    }
}

void RenderCore::setOutputSize(int w, int h)
{
    w = std::max(w, 1);
    h = std::max(h, 1);
    if (w != m_w || h != m_h) {
        m_w = w;
        m_h = h;
        m_dirty = true;
    }
}

core::FloatExp RenderCore::minimumScale() const
{
    if (!m_fractal.deepCapable()) return core::FloatExp(1.0, int64_t(kWideBelowLog2) + 1);
    return core::FloatExp(1.0, -1'999'000);
}

int RenderCore::baseIterations(const core::View& v) const
{
    const double depth = std::max(0.0, -v.scale.log2Abs());   // halvings of the view below the plane's unit
    return int(std::clamp(600.0 + 110.0 * depth, 600.0, double(core::FractalParams::kMaxIterations)));
}

int RenderCore::maxIterationsFor(const core::View& v) const
{
    if (!m_fractal.autoIterations) return m_fractal.maxIterations;
    int it = baseIterations(v);
    // What the last pictures needed, while the view stays about as deep (zooming far out forgets it).
    if (m_autoIter > 0 && v.scale.log2Abs() < m_autoIterScaleLog2 + 3.0) it = std::max(it, m_autoIter);
    return std::clamp(it, core::FractalParams::kMinIterations, core::FractalParams::kMaxIterations);
}

core::FloatExp RenderCore::dcMaxFor(const core::View& v, const core::BigFloat& rx, const core::BigFloat& ry, int w,
                                    int h) const
{
    const double aspect = double(std::max(w, 1)) / double(std::max(h, 1));
    const core::FloatExp radius = v.scale * core::FloatExp(std::sqrt(aspect * aspect + 1.0));
    const core::FloatExp off = v.centerOffsetFrom(rx, ry).abs();
    return off + radius;
}

bool RenderCore::referenceUsable(const core::View& v, int) const
{
    if (!m_ref.orbit || !m_gpu.hasReference()) return false;
    if (!m_ref.fractal.sameFormula(m_fractal)) return false;
    const double needBits = -v.scale.log2Abs() + 40.0;
    return double(m_ref.orbit->request.precision) >= needBits;
}

bool RenderCore::referenceWanted(const core::View& v, int maxIt, int w, int h, bool* tableOnly) const
{
    *tableOnly = false;
    if (!referenceUsable(v, maxIt)) return true;
    const core::RefOrbit& o = *m_ref.orbit;
    if (double(o.request.precision) < -v.scale.log2Abs() + 64.0) return true;
    if (!o.escaped && o.length < maxIt) return true;
    // Far from the reference: the pixel offsets lose precision, so start again from the view's center.
    const core::FloatExp off = v.centerOffsetFrom(o.request.x, o.request.y).abs();
    if (off > v.scale * core::FloatExp(64.0)) return true;
    if (m_fractal.deepCapable() && m_useBla) {
        const core::FloatExp need = dcMaxFor(v, o.request.x, o.request.y, w, h);
        if (!m_ref.bla || need > m_ref.bla->dcMax || m_ref.bla->dcMax > need * core::FloatExp(1024.0)) {
            *tableOnly = true;
            return true;
        }
    }
    return false;
}

void RenderCore::requestReference(const core::View& v, int maxIt, int w, int h, bool tableOnly, const core::BigFloat* atX,
                                  const core::BigFloat* atY)
{
    Job job;
    job.fractal = m_fractal;
    if (tableOnly && m_ref.orbit) {
        job.reuseOrbit = m_ref.orbit;
        job.request = m_ref.orbit->request;
    } else {
        core::OrbitRequest& rq = job.request;
        rq.precision = v.neededPrecision();
        rq.x = core::BigFloat(rq.precision);
        rq.y = core::BigFloat(rq.precision);
        if (atX && atY) {
            mpfr_set(rq.x.raw(), atX->raw(), MPFR_RNDN);
            mpfr_set(rq.y.raw(), atY->raw(), MPFR_RNDN);
        } else {
            mpfr_set(rq.x.raw(), v.cx.raw(), MPFR_RNDN);
            mpfr_set(rq.y.raw(), v.cy.raw(), MPFR_RNDN);
        }
        rq.julia = m_fractal.julia();
        rq.seedX = m_fractal.seedX(rq.precision);
        rq.seedY = m_fractal.seedY(rq.precision);
        rq.power = m_fractal.power;
        rq.formula = int(m_fractal.formula);
        rq.maxIterations = maxIt;
        rq.escapeRadius = m_fractal.escapeRadius;
    }
    // Room to zoom out and pan a little before the table must be built again.
    job.dcMax = dcMaxFor(v, job.request.x, job.request.y, w, h) * core::FloatExp(4.0);
    startWorker(std::move(job));
}

void RenderCore::startWorker(Job job)
{
    stopWorker();
    m_cancel = false;
    m_jobDone = false;
    m_jobProgress = 0;
    m_jobTarget = job.reuseOrbit ? 0 : job.request.maxIterations;
    m_jobRunning = true;
    m_job = job;
    m_jobOrbit.reset();
    m_jobBla.reset();
    m_jobOk = false;
    m_thread = std::thread([this, job = std::move(job)]() mutable {
        std::shared_ptr<core::RefOrbit> orbit = job.reuseOrbit;
        bool ok = true;
        if (!orbit) {
            auto o = std::make_shared<core::RefOrbit>();
            ok = core::computeOrbit(job.request, o.get(), &m_cancel, &m_jobProgress);
            orbit = o;
        }
        auto bla = std::make_shared<core::BlaTable>();
        if (ok && job.request.power == 2 && job.request.formula == 0) ok = core::buildBla(*orbit, job.dcMax, std::ldexp(1.0, -24), bla.get(), false, &m_cancel);
        if (ok) {
            m_jobOrbit = orbit;
            m_jobBla = bla;
        }
        m_jobOk = ok;
        m_jobDone = true;
    });
}

void RenderCore::stopWorker()
{
    if (m_thread.joinable()) {
        m_cancel = true;
        m_thread.join();
    }
    m_jobRunning = false;
    m_jobDone = false;
}

bool RenderCore::collectWorker()
{
    if (!m_jobRunning || !m_jobDone) return false;
    if (m_thread.joinable()) m_thread.join();
    m_jobRunning = false;
    if (!m_jobOk || !m_jobOrbit) return false;
    if (!m_job.fractal.sameFormula(m_fractal)) return false;   // the formula changed while it ran
    m_gpu.uploadReference(*m_jobOrbit, *m_jobBla);
    m_ref.orbit = m_jobOrbit;
    m_ref.bla = m_jobBla;
    m_ref.fractal = m_job.fractal;
    m_ref.id = m_nextRefId++;
    m_jobOrbit.reset();
    m_jobBla.reset();
    m_dirty = true;
    return true;
}

PassParams RenderCore::passParams(const core::View& v, int outW, int outH, int ss, int maxIt) const
{
    PassParams p;
    p.view = v;
    p.outW = outW;
    p.outH = outH;
    p.ss = ss;
    p.maxIterations = maxIt;
    p.escapeRadius = m_fractal.escapeRadius;
    p.julia = m_fractal.julia();
    p.power = m_fractal.power;
    p.formula = int(m_fractal.formula);
    p.stripes = m_colors.style == int(core::ColorStyle::Stripes);
    p.stripeDensity = m_colors.stripeDensity;
    if (m_colors.style == int(core::ColorStyle::OrbitTrap)) {
        p.trap = m_colors.trapShape;
        p.trapX = m_colors.trapX;
        p.trapY = m_colors.trapY;
        p.trapSize = m_colors.trapSize;
    }
    if (m_ref.orbit) p.offset = v.centerOffsetFrom(m_ref.orbit->request.x, m_ref.orbit->request.y);
    p.wideRange = m_fractal.deepCapable() && v.scale.log2Abs() < kWideBelowLog2;
    p.useBla = m_useBla && m_ref.bla && m_ref.bla->valid() && m_fractal.deepCapable();
    // Boxing fills enclosed inside pixels without their "Depth" value, so it is off for the colorings that show it.
    // Cheap views (few iterations) don't gain from boxing's extra passes. The Burning Ship and the Tricorn aren't
    // polynomials of c, so their inside can have holes: no boxing there.
    p.boxing = m_boxing && m_colors.interiorStyle != int(core::InteriorStyle::Depth) && maxIt >= 4096 && m_fractal.classic();
    p.shallowCheck = m_boxing && m_colors.interiorStyle != int(core::InteriorStyle::Depth) && m_fractal.classic();
    if (p.useBla && m_ref.orbit) {
        const core::FloatExp need = dcMaxFor(v, m_ref.orbit->request.x, m_ref.orbit->request.y, outW, outH);
        if (need > m_ref.bla->dcMax) p.useBla = false;   // the table would give wrong results this far out
    }
    return p;
}

int RenderCore::raisedIterations(const PassStats& s, int maxIt, quint64 pixels, const core::View& v) const
{
    // Both rules stop at a cap that grows with the depth: 16 times the depth's base. (The seahorse spiral at 3e-30
    // looked black at 11,388 and showed all its detail at 46,000.) Without it, the edge of a minibrot, where some
    // pixels always escape late, pushed the limit to 5,000,000 and frames to seconds.
    const int cap = int(std::min<double>(core::FractalParams::kMaxIterations, std::max(baseIterations(v) * 16.0, 20000.0)));
    if (maxIt >= cap || pixels == 0) return 0;
    // Many pixels escaping late (over 1 % of the escaping ones in the limit's top half): the limit cuts off detail.
    // A zoomed-out view has a thin boundary of slow pixels that never needs more, hence the share of all pixels.
    if (s.escaped > 0 && double(s.nearMax) > 0.01 * double(s.escaped) && double(s.nearMax) > 0.0005 * double(pixels))
        return std::min(maxIt * 2, cap);
    // Nearly everything "inside": deep down that usually means nothing has escaped *yet* (a black picture where the
    // detail needs more iterations). Raise faster; the inside of a real cardioid or bulb stops at the cap.
    if (double(s.inside) > 0.995 * double(pixels)) return std::min(maxIt * 4, cap);
    return 0;
}

bool RenderCore::prepareReference(const core::View& deepest, int w, int h)
{
    if (!m_gpu.ready()) return false;
    core::View v = deepest;
    v.fitPrecision();
    stopWorker();
    requestReference(v, maxIterationsFor(v), w, h, false);
    if (m_thread.joinable()) m_thread.join();
    m_jobDone = true;
    return collectWorker();
}

void RenderCore::afterFullPass(const RawFrame& f)
{
    const PassStats& s = f.stats;
    const quint64 pixels = quint64(f.rawW) * quint64(f.rawH);
    m_lastFullMs = f.gpuMs;
    m_lastFullW = f.outW;
    m_lastFullH = f.outH;
    m_lastGlitches = s.glitches;
    if (pixels > 0 && f.gpuMs > 0) {
        // The lowest of the last three: another program taking the processors or the card makes one picture look
        // far costlier than it is, and the next ones would then be made needlessly coarse.
        m_recentCost[m_recentCostAt++ % 3] = f.gpuMs / double(pixels);
        double lowest = -1;
        for (double c : m_recentCost)
            if (c > 0 && (lowest < 0 || c < lowest)) lowest = c;
        m_msPerPixelFull = lowest;
    }
    const int maxIt = f.maxIterations;
    if (m_fractal.autoIterations) {
        // Many pixels escaping late: the limit cuts off detail, so raise it and render again.
        if (const int raised = raisedIterations(s, maxIt, pixels, f.view)) {
            m_autoIter = raised;
            m_autoIterScaleLog2 = f.view.scale.log2Abs();
            m_dirty = true;
        } else if (s.maxEscN > 0 && int(s.maxEscN) * 3 < maxIt && maxIt > baseIterations(f.view)
                   && double(s.inside) < 0.5 * double(pixels)) {
            // Far more than the slowest escaping pixel needs (and not a mostly-inside view): come back down.
            m_autoIter = std::max(baseIterations(f.view), int(s.maxEscN) * 2);
            m_autoIterScaleLog2 = f.view.scale.log2Abs();
        }
    }
    retryGlitches(f, pixels);
}

void RenderCore::retryGlitches(const RawFrame& f, quint64 pixels)
{
    // Pixels that outlived an escaping reference lose precision: start a reference at the deepest pixel instead.
    const PassStats& s = f.stats;
    if (s.glitches > std::max<quint64>(16, pixels / 2000) && m_glitchRetries < 3 && !m_jobRunning) {
        ++m_glitchRetries;
        const int x = int(s.maxIdx % quint32(f.rawW)), y = int(s.maxIdx / quint32(f.rawW));
        core::BigFloat px(f.view.cx.precision()), py(f.view.cy.precision());
        planePoint(f.view, f.rawW, f.rawH, x + 0.5, y + 0.5, &px, &py);
        requestReference(f.view, maxIterationsFor(f.view), f.outW, f.outH, false, &px, &py);
        m_reuseFromRefId = m_nextRefId;   // the pictures made so far hold the glitches: compute them again
    } else if (s.glitches == 0) {
        m_glitchRetries = 0;
    }
}

void RenderCore::afterShiftedPass(const RawFrame& f)
{
    // Only the uncovered edges were computed: their numbers decide alone when they are a fair share of the picture.
    const quint64 pixels = quint64(std::max<long long>(f.computedPixels, 0));
    if (m_fractal.autoIterations && pixels * 10 >= quint64(f.rawW) * quint64(f.rawH)) {
        if (const int raised = raisedIterations(f.stats, f.maxIterations, pixels, f.view)) {
            m_autoIter = raised;
            m_autoIterScaleLog2 = f.view.scale.log2Abs();
            m_dirty = true;
        }
    }
    if (pixels > 0) retryGlitches(f, pixels);
}

bool RenderCore::shiftFor(const RawFrame& f, const PassParams& want, int* dx, int* dy) const
{
    if (!f.complete || f.divisor != 1 || f.refId < m_reuseFromRefId || f.outW != m_w || f.outH != m_h) return false;
    double px = 0, py = 0;
    if (!placeOffset(f.pass, want, &px, &py)) return false;
    if (std::fabs(px) >= f.outW || std::fabs(py) >= f.outH) return false;   // nothing of it is left on the screen
    *dx = int(std::lround(px)) * f.ss;
    *dy = int(std::lround(py)) * f.ss;
    return true;
}

bool RenderCore::shiftStep(const RawFrame& front, const PassParams& want, int dx, int dy, double budgetMs, bool moving,
                           const QElapsedTimer& timer)
{
    // A shift in progress goes on while its view is still near the wanted one, though the view moved on meanwhile:
    // each finished shift is the base of the next, so a long drag never starts over.
    double ax = 0, ay = 0;
    const bool goOn = m_passActive && m_activeShift && placeOffset(m_activePass, want, &ax, &ay)
        && std::fabs(ax) < want.outW / 2.0 && std::fabs(ay) < want.outH / 2.0;
    if (!goOn) {
        if (moving && m_msPerPixelFull > 0) {
            // Edges this slow would trail far behind the hand: a quick blurred preview of the whole view instead.
            const double keptW = front.rawW - std::abs(dx), keptH = front.rawH - std::abs(dy);
            const double uncovered = double(front.rawW) * double(front.rawH) - keptW * keptH;
            if (uncovered * m_msPerPixelFull > kShiftLagMs) return false;
        }
        core::View tv = front.view;
        const double hh = front.outH / 2.0;
        tv.pan(double(dx / front.ss) / hh, -double(dy / front.ss) / hh);
        const PassParams p = passParams(tv, front.outW, front.outH, front.ss, want.maxIterations);
        m_back = (m_front == 0) ? 1 : 0;
        m_gpu.startShiftedPass(m_frames[m_back], p, front, dx, dy);
        m_frames[m_back].refId = m_ref.id;
        m_frames[m_back].divisor = 1;
        m_passActive = m_activeShift = true;
        m_activePass = p;
        m_activeDivisor = 1;
        m_activeSS = front.ss;
    }
    const double left = std::max(2.0, budgetMs - double(timer.nsecsElapsed()) / 1e6);
    if (m_gpu.continuePass(m_frames[m_back], left)) {
        m_passActive = m_activeShift = false;
        m_front = m_back;
        RawFrame& f = m_frames[m_front];
        afterShiftedPass(f);
        showFrame(f);
    } else if (m_colorsDirty || m_colors.cycleSpeed != 0.0) {
        recolor(front);
    }
    return true;
}

bool RenderCore::snapToPicture(core::View* v) const
{
    const RawFrame* f = frontFrame();
    if (!f || m_passActive || m_fractal.buddhabrot() || sameView(*v, f->view)) return false;
    if (f->refId < m_reuseFromRefId || f->outW != std::max(1, m_w / f->divisor) || f->outH != std::max(1, m_h / f->divisor))
        return false;
    if (!sameWork(f->pass, passParams(*v, f->outW, f->outH, f->ss, maxIterationsFor(*v))) || !nearlySame(f->view, *v, m_h))
        return false;
    *v = f->view;
    return true;
}

void RenderCore::planePoint(const core::View& v, int w, int h, double px, double py, core::BigFloat* x,
                            core::BigFloat* y) const
{
    const double hh = std::max(h, 1) / 2.0;
    v.pointAt((px - w / 2.0) / hh, -(py - hh) / hh, x, y);
}

BuddhaParams RenderCore::buddhaParams(const core::View& v, int w, int h) const
{
    BuddhaParams p;
    p.cx = v.cx.toDouble();
    p.cy = v.cy.toDouble();
    p.scale = v.scale.toDouble();
    p.angle = v.angle;
    p.w = std::max(1, w);
    p.h = std::max(1, h);
    p.limits[0] = m_fractal.buddhaRed;
    p.limits[1] = m_fractal.buddhaGreen;
    p.limits[2] = m_fractal.buddhaBlue;
    p.minIter = m_fractal.buddhaMin;
    p.formula = int(m_fractal.formula);
    p.power = m_fractal.power;
    if (m_fractal.classic() && m_fractal.power == 2) {
        p.boxX = -2.05; p.boxY = -1.2; p.boxW = 2.6; p.boxH = 2.4;   // the whole set, a little wider
    } else {
        core::FractalParams f = m_fractal;
        f.type = core::FractalType::Mandelbrot;
        const core::View h0 = f.home();
        p.boxX = h0.cx.toDouble() - 2.2; p.boxY = h0.cy.toDouble() - 2.2; p.boxW = 4.4; p.boxH = 4.4;
    }
    return p;
}

bool RenderCore::buddhaStep(double budgetMs)
{
    if (m_colors.palette != m_paletteName || core::paletteRevision() != m_paletteRevision) {
        m_gpu.setPalette(core::paletteByName(m_colors.palette).sample(1024));
        m_paletteName = m_colors.palette;
        m_paletteRevision = core::paletteRevision();
        m_colorsDirty = true;
    }
    const BuddhaParams p = buddhaParams(m_view, m_w, m_h);
    if (!m_buddhaActive || !(p == m_buddhaKey)) {
        // A new view or new limits: count afresh.
        m_gpu.buddhaReset(p.w, p.h);
        m_buddhaKey = p;
        m_buddhaSamples = 0;
        m_buddhaActive = true;
    }
    const bool more = m_buddhaSamples < buddhaTarget(p.w, p.h);
    if (more) {
        m_buddhaSamples += m_gpu.buddhaAccumulate(p, budgetMs * 0.85);
        m_colorsDirty = true;
    }
    if (m_colorsDirty) {
        m_gpu.buddhaColorize(p, m_colors, m_picture);
        m_picture.view = m_view;
        m_picture.divisor = 1;
        m_picture.mips = false;
        m_under.valid = false;
        m_colorsDirty = false;
        m_stale = false;
    }
    m_passActive = m_buddhaSamples < buddhaTarget(p.w, p.h);
    m_dirty = false;
    return m_passActive;
}

QImage RenderCore::renderBuddha(const core::View& v, int w, int h, QString* error, const std::function<bool(double)>& progress)
{
    if (w > 8192 || h > 8192) {
        if (error) *error = T("Buddhabrot pictures can be at most 8192 pixels on a side.");
        return {};
    }
    m_gpu.setPalette(core::paletteByName(m_colors.palette).sample(1024));
    m_paletteName = m_colors.palette;
    m_paletteRevision = core::paletteRevision();
    const BuddhaParams p = buddhaParams(v, w, h);
    m_gpu.buddhaReset(w, h);
    m_buddhaActive = false;   // the counts now belong to this picture: the window starts again afterwards
    const qint64 target = buddhaTarget(w, h);
    qint64 done = 0;
    while (done < target) {
        done += m_gpu.buddhaAccumulate(p, 120.0);
        if (progress && !progress(std::min(1.0, double(done) / double(target)))) {
            if (error) *error = T("Cancelled.");
            m_colorsDirty = true;
            return {};
        }
    }
    ColorTarget t;
    m_gpu.buddhaColorize(p, m_colors, t);
    QImage img = m_gpu.readTarget(t);
    m_gpu.freeTarget(t);
    m_colorsDirty = true;
    m_dirty = true;
    return img;
}

bool RenderCore::step(double budgetMs, bool moving)
{
    if (!m_gpu.ready()) return false;
    if (m_fractal.buddhabrot()) return buddhaStep(budgetMs);
    m_buddhaActive = false;
    QElapsedTimer timer;
    timer.start();
    collectWorker();
    const int maxIt = maxIterationsFor(m_view);
    bool tableOnly = false;
    if (!m_jobRunning && referenceWanted(m_view, maxIt, m_w, m_h, &tableOnly))
        requestReference(m_view, maxIt, m_w, m_h, tableOnly);
    if (!referenceUsable(m_view, maxIt)) {
        m_waiting = true;
        return true;
    }
    m_waiting = false;
    if (m_colors.palette != m_paletteName || core::paletteRevision() != m_paletteRevision) {
        m_gpu.setPalette(core::paletteByName(m_colors.palette).sample(1024));
        m_paletteName = m_colors.palette;
        m_paletteRevision = core::paletteRevision();
        m_colorsDirty = true;
    }

    // How long a whole picture takes at 1/d of the resolution, and the sharpest one that fits a time.
    const double perPx = m_msPerPixelFull > 0 ? m_msPerPixelFull : 2e-5;
    auto estMs = [&](int d, int ss) {
        return double(std::max(1, m_w / d)) * double(std::max(1, m_h / d)) * double(ss * ss) * perPx;
    };
    auto divisorWithin = [&](double ms) {
        for (int d : {1, 2, 3, 4, 6, 8, 12, 16, 24})
            if (estMs(d, 1) <= ms) return d;
        return 32;
    };
    const RawFrame* front = m_front >= 0 ? &m_frames[m_front] : nullptr;
    bool frontCurrent = front && front->complete && front->refId == m_ref.id && front->maxIterations == maxIt
        && front->outW == std::max(1, m_w / front->divisor) && front->outH == std::max(1, m_h / front->divisor)
        && samePassContent(passParams(m_view, front->outW, front->outH, 1, maxIt), front->pass);
    // The same picture but for the last bits of the numbers (the end of an animated zoom lands a hair beside the view
    // it was aimed at): FractalView moves the view onto the picture at rest.
    if (!frontCurrent && front && front->complete && front->refId >= m_reuseFromRefId
        && front->outW == std::max(1, m_w / front->divisor) && front->outH == std::max(1, m_h / front->divisor)
        && sameWork(front->pass, passParams(m_view, front->outW, front->outH, front->ss, maxIt))
        && nearlySame(front->view, m_view, m_h))
        frontCurrent = true;

    // Panning: the view is the sharp picture's moved, so its pixels are kept and only the edges that come into view
    // are computed, at full resolution, instead of the whole view again.
    if (!frontCurrent && front) {
        const PassParams want = passParams(m_view, front->outW, front->outH, front->ss, maxIt);
        int dx = 0, dy = 0;
        if (shiftFor(*front, want, &dx, &dy)) {
            if (dx == 0 && dy == 0) {
                frontCurrent = true;   // less than half a pixel away
            } else if (shiftStep(*front, want, dx, dy, budgetMs, moving, timer)) {
                m_dirty = false;
                return true;
            }
        }
    }
    if (m_activeShift) m_passActive = m_activeShift = false;   // a shift no longer wanted
    const int frontDiv = frontCurrent ? front->divisor : 0;

    // What to compute next. The pictures on the screen follow the view by themselves (moved, zoomed, turned), so
    // while the view moves the screen is never replaced by something blurrier than it shows already: the next
    // picture is the sharpest one that still arrives in time, and it stays in work while the view moves on.
    const int quick = divisorWithin(budgetMs * 0.7);   // done within this screen refresh
    const double shown = frontCurrent ? double(frontDiv) : std::min(blurOf(m_picture), blurOf(m_under));
    int wantDiv = 0, wantSS = 1;
    bool cover = false;
    if (moving) {
        if (!(frontCurrent && frontDiv == 1)) {
            if (shown > kSoftest && quick * 1.5 <= shown) {
                wantDiv = quick;   // nothing decent on the screen (a jump): something at once
            } else {
                const int steady = divisorWithin(kMovingFrameMs);
                if (steady == 1) {
                    wantDiv = 1;
                    if (estMs(1, m_ss) <= kMovingFrameMs) wantSS = m_ss;   // anti-aliased already while moving
                } else if (steady * 1.25 <= shown) {
                    wantDiv = steady;
                } else if (shown > 1.02 && estMs(1, 1) <= kMovingLongMs) {
                    wantDiv = 1;
                }
                // (else: nothing that arrives in time would look better than what is shown)
                // Zooming out or turning uncovers the rim: a quick picture under the sharp middle until the
                // real one is there.
                if (!frontCurrent && !coversView(m_picture) && !coversView(m_under)) {
                    if (wantDiv == 0) {
                        wantDiv = steady;
                    } else if (!m_coverDone && quick > wantDiv && estMs(wantDiv, wantSS) > 40.0) {
                        wantDiv = quick;
                        wantSS = 1;
                        cover = true;
                    }
                }
            }
        }
    } else if (!frontCurrent) {
        if (shown > kSoftest && quick >= 3) {
            wantDiv = quick;   // nothing decent yet and the full picture takes a while: a quick one first
        } else {
            wantDiv = 1;
            if (shown <= 1.25 && estMs(1, m_ss) <= kRestDirectMs) wantSS = m_ss;   // straight to the final picture
        }
    } else if (frontDiv > 1) {
        wantDiv = 1;
    } else if (front->ss < m_ss) {
        wantDiv = 1;
        wantSS = m_ss;
    }

    bool more = m_jobRunning || m_colors.cycleSpeed != 0.0;
    if (wantDiv > 0) {
        const int ow = std::max(1, m_w / wantDiv), oh = std::max(1, m_h / wantDiv);
        const PassParams p = passParams(m_view, ow, oh, wantSS, maxIt);
        // The pass in progress goes on when it is for this view (at least as fine as wanted), or, while the view
        // moves, when it was aimed near where the view is now: its picture is shown moved onto the view, and
        // starting over at every move would never finish one.
        bool keep = false;
        if (m_passActive && m_frames[m_back].refId == m_ref.id) {
            const bool sameSize = m_activeDivisor == wantDiv && m_activeSS == wantSS;
            if (samePassContent(p, m_activePass))
                keep = sameSize || m_activeDivisor < wantDiv || (m_activeDivisor == 1 && wantDiv == 1);
            else if (!moving)
                keep = m_activeDivisor == 1 && wantDiv == 1 && sameWork(p, m_activePass) && nearlySame(m_activePass.view, m_view, m_h);
            else
                keep = sameFormula(p, m_activePass) && headsFor(m_activePass.view, m_view);
        }
        if (!keep) {
            m_back = (m_front == 0) ? 1 : 0;
            m_gpu.startPass(m_frames[m_back], p);
            m_frames[m_back].refId = m_ref.id;
            m_frames[m_back].divisor = wantDiv;
            m_passActive = true;
            m_activePass = p;
            m_activeDivisor = wantDiv;
            m_activeSS = wantSS;
            m_activeCover = cover;
        }
        const double left = std::max(2.0, budgetMs - double(timer.nsecsElapsed()) / 1e6);
        if (m_gpu.continuePass(m_frames[m_back], left)) {
            m_passActive = false;
            m_front = m_back;
            RawFrame& f = m_frames[m_front];
            if (f.divisor > 1 && f.gpuMs > 0) {
                // Previews also teach the cost per pixel (scaled: a preview pixel covers several full ones).
                const double cost = f.gpuMs / (double(f.rawW) * double(f.rawH));
                if (m_msPerPixelFull < 0) m_msPerPixelFull = cost;
                else m_msPerPixelFull = 0.7 * m_msPerPixelFull + 0.3 * cost;
            }
            if (f.divisor == 1) afterFullPass(f);
            m_coverDone = m_activeCover;
            m_activeCover = false;
            showFrame(f);
        } else if ((m_colorsDirty || m_colors.cycleSpeed != 0.0) && front && front->complete) {
            recolor(*front);   // the colors don't wait for a long pass
        }
        more = true;
    } else {
        m_passActive = false;
        if ((m_colorsDirty || m_colors.cycleSpeed != 0.0) && front && front->complete) recolor(*front);
    }
    m_dirty = false;
    return more || m_passActive;
}

void RenderCore::showFrame(const RawFrame& f)
{
    // The picture before stays underneath: where the new one doesn't reach (it was aimed ahead of a zoom, or the
    // view turned), the old one still shows. Old colors are no use there.
    std::swap(m_picture, m_under);
    if (m_colorsDirty || m_colors.cycleSpeed != 0.0 || m_stale) m_under.valid = false;
    m_gpu.colorize(f, pictureColors(), m_time, m_picture);
    m_colorsDirty = false;
    m_stale = false;
}

void RenderCore::recolor(const RawFrame& f)
{
    m_gpu.colorize(f, pictureColors(), m_time, m_picture);
    m_under.valid = false;
    m_colorsDirty = false;
}

core::ColorParams RenderCore::pictureColors() const
{
    // The vignette, the grain and the bloom are the screen's: a picture is shown moved and zoomed while the view
    // moves, and would carry its darkened corners and its glow along. (A ball stays where it is and keeps them.)
    core::ColorParams c = m_colors;
    if (c.sphereSize <= 0) {
        c.vignette = 0.0;
        c.grain = 0.0;
        c.bloom = 0.0;
    }
    return c;
}

bool RenderCore::screenEffects() const
{
    return !m_fractal.buddhabrot() && !m_picture.fixed && m_colors.sphereSize <= 0;
}

bool RenderCore::pictureWithEffects(ColorTarget& into)
{
    const RawFrame* f = frontFrame();
    if (!f || m_fractal.buddhabrot()) return false;
    m_gpu.colorize(*f, m_colors, m_time, into);
    return true;
}

double RenderCore::blurOf(const ColorTarget& t, const core::View* shownView) const
{
    const core::View& v = shownView ? *shownView : m_view;
    if (!t.valid || t.fixed || m_stale || t.h < 1) return 1e9;
    const double r = (t.view.scale / v.scale).toDouble();   // over 1: the picture is magnified
    if (!(r > 0.25 && r < 64.0)) return 1e9;
    // The middle of the view must lie on the picture.
    const core::ComplexExp d = v.centerOffsetFrom(t.view.cx, t.view.cy) * (core::FloatExp(1.0) / t.view.scale);
    const std::complex<double> o = d.toComplex();
    const double aspect = double(t.w) / double(t.h);
    if (!(std::abs(o) < 1.0 + aspect)) return 1e9;
    const double ca = std::cos(-t.view.angle), sa = std::sin(-t.view.angle);
    if (std::fabs(o.real() * ca - o.imag() * sa) > aspect || std::fabs(o.real() * sa + o.imag() * ca) > 1.0) return 1e9;
    // Shrunk pictures are sharp, but a picture made for this very view is better: the nearer 1, the better.
    return r >= 1.0 ? r * t.divisor : t.divisor * (1.0 + 0.25 * (1.0 / r - 1.0));
}

bool RenderCore::coversView(const ColorTarget& t) const
{
    if (!t.valid || t.fixed || m_stale || t.h < 1) return false;
    const double r = (t.view.scale / m_view.scale).toDouble();
    if (!(r >= 0.97 && r < 64.0) || std::fabs(t.view.angle - m_view.angle) > 0.002 * r) return false;
    const core::ComplexExp d = m_view.centerOffsetFrom(t.view.cx, t.view.cy) * (core::FloatExp(1.0) / m_view.scale);
    const std::complex<double> o = d.toComplex();
    const double ca = std::cos(-m_view.angle), sa = std::sin(-m_view.angle);
    const double u = o.real() * ca - o.imag() * sa, v = o.real() * sa + o.imag() * ca;   // in the view's units
    const double aspect = double(m_w) / double(std::max(m_h, 1));
    return std::fabs(u) <= (r - 0.97) * aspect + 0.01 && std::fabs(v) <= (r - 0.97) + 0.01;
}

CoreStatus RenderCore::status() const
{
    CoreStatus s;
    s.referenceBusy = m_jobRunning;
    s.referenceProgress = m_jobProgress.load();
    s.referenceTarget = m_jobTarget;
    s.waiting = m_waiting;
    s.maxIterations = maxIterationsFor(m_view);
    s.wideRange = m_fractal.deepCapable() && m_view.scale.log2Abs() < kWideBelowLog2;
    s.lastPassMs = m_lastFullMs;
    s.lastPassW = m_lastFullW;
    s.lastPassH = m_lastFullH;
    s.refining = m_passActive;
    s.progress = m_passActive ? m_gpu.passProgress() : 1.0;
    if (m_fractal.buddhabrot()) {
        s.progress = std::min(1.0, double(m_buddhaSamples) / double(std::max<qint64>(1, buddhaTarget(m_w, m_h))));
        s.waiting = false;
        s.wideRange = false;
    }
    s.previewDivisor = m_passActive ? m_activeDivisor : 1;
    s.glitchPixels = m_lastGlitches;
    if (m_ref.orbit) {
        s.referenceLength = m_ref.orbit->length;
        s.referenceEscaped = m_ref.orbit->escaped;
    }
    return s;
}

QImage RenderCore::renderImage(const core::View& v, int w, int h, int ss, QString* error,
                               const std::function<bool(double)>& progress)
{
    return renderImpl(v, w, h, ss, error, progress, nullptr);
}

bool RenderCore::renderRaw(const core::View& v, int w, int h, int ss, RawFrame* out, QString* error,
                           const std::function<bool(double)>& progress)
{
    if (qint64(w) * h * ss * ss > kMaxRawPixels) {
        if (error) *error = T("The frame is too large to keep whole.");
        return false;
    }
    return !renderImpl(v, w, h, ss, error, progress, out).isNull();
}

QImage RenderCore::renderImpl(const core::View& v0, int w, int h, int ss, QString* error,
                              const std::function<bool(double)>& progress, RawFrame* keep)
{
    if (!m_gpu.ready()) {
        if (error) *error = T("The graphics card renderer isn't available.");
        return {};
    }
    if (m_fractal.buddhabrot()) {
        if (keep) {
            if (error) *error = T("Buddhabrot frames are counted, not kept.");
            return {};
        }
        return renderBuddha(v0, w, h, error, progress);
    }
    if (w < 1 || h < 1 || w > 32768 || h > 32768) {
        if (error) *error = T("The picture size must be between 1 and 32768 pixels on each side.");
        return {};
    }
    ss = std::clamp(ss, 1, 4);
    // The graphics card's pass state now belongs to this picture: the window's pass in progress starts again after.
    m_passActive = m_activeShift = false;
    core::View v = v0;
    v.fitPrecision();
    m_gpu.setPalette(core::paletteByName(m_colors.palette).sample(1024));
    m_paletteName = m_colors.palette;
    m_paletteRevision = core::paletteRevision();
    int maxIt = maxIterationsFor(v);

    // A reference that fits this view, computed here and now.
    capturedReferences = 0;
    auto syncReference = [&](const core::BigFloat* atX, const core::BigFloat* atY, bool tableOnly = false) {
        if (!tableOnly) ++capturedReferences;
        stopWorker();
        requestReference(v, maxIt, w, h, tableOnly && m_ref.orbit, atX, atY);
        if (m_thread.joinable()) m_thread.join();
        m_jobDone = true;
        return collectWorker();
    };
    auto ensureReference = [&]() {
        bool tableOnly = false;
        const bool usable = referenceUsable(v, maxIt);
        if (!usable || referenceWanted(v, maxIt, w, h, &tableOnly)) return syncReference(nullptr, nullptr, tableOnly && usable);
        return true;
    };
    if (!ensureReference()) {
        if (error) *error = T("The reference orbit couldn't be computed.");
        return {};
    }
    RawFrame frame;

    // With Auto iterations, a small whole-view probe first settles the limit, so every piece uses the same one.
    if (m_fractal.autoIterations) {
        const int pw = std::max(16, std::min(w, 320)), ph = std::max(16, int(std::lround(double(h) * pw / w)));
        for (int raise = 0; raise < 6; ++raise) {
            m_gpu.startPass(frame, passParams(v, pw, ph, 1, maxIt));
            while (!m_gpu.continuePass(frame, 150.0)) {
                if (progress && !progress(0.0)) {
                    m_gpu.freeFrame(frame);
                    if (error) *error = T("Cancelled.");
                    return {};
                }
            }
            const int raised = raisedIterations(frame.stats, maxIt, quint64(pw) * quint64(ph), v);
            if (!raised) break;
            maxIt = raised;
            m_autoIter = maxIt;
            m_autoIterScaleLog2 = v.scale.log2Abs();
            if (!ensureReference()) {
                if (error) *error = T("The reference orbit couldn't be computed.");
                return {};
            }
        }
    }

    // Large pictures are drawn in pieces, so the graphics card's memory is never the limit. A kept raw frame is one
    // piece (renderRaw checked its size).
    const int piece = keep ? std::max(w, h) : std::max(64, int(std::sqrt(double(kMaxRawPixels)) / ss));
    QImage out(keep ? 1 : w, keep ? 1 : h, QImage::Format_RGB32);
    out.fill(Qt::black);
    QPainter painter(&out);
    ColorTarget target;
    const long long totalPixels = qint64(w) * h;
    long long donePixels = 0;
    bool cancelled = false;
    const double fullHalfH = h / 2.0;
    for (int y0 = 0; y0 < h && !cancelled; y0 += piece) {
        for (int x0 = 0; x0 < w && !cancelled; x0 += piece) {
            const int pw = std::min(piece, w - x0), ph = std::min(piece, h - y0);
            // This piece's own view: the same pixel size, centered on the piece.
            core::View pv = v;
            const double cxPx = x0 + pw / 2.0, cyPx = y0 + ph / 2.0;
            v.pointAt((cxPx - w / 2.0) / fullHalfH, -(cyPx - fullHalfH) / fullHalfH, &pv.cx, &pv.cy);
            pv.scale = v.scale * core::FloatExp(double(ph) / double(h));
            for (int attempt = 0; attempt < 3; ++attempt) {
                const PassParams p = passParams(pv, pw, ph, ss, maxIt);
                m_gpu.startPass(frame, p);
                while (!m_gpu.continuePass(frame, 150.0)) {
                    const double done = (double(donePixels) + m_gpu.passProgress() * pw * ph) / double(totalPixels);
                    if (progress && !progress(done)) {
                        cancelled = true;
                        break;
                    }
                }
                if (cancelled) break;
                const quint64 px = quint64(frame.rawW) * quint64(frame.rawH);
                if (frame.stats.glitches > std::max<quint64>(16, px / 2000) && attempt < 2) {
                    const int gx = int(frame.stats.maxIdx % quint32(frame.rawW)), gy = int(frame.stats.maxIdx / quint32(frame.rawW));
                    core::BigFloat rx(pv.cx.precision()), ry(pv.cy.precision());
                    planePoint(pv, frame.rawW, frame.rawH, gx + 0.5, gy + 0.5, &rx, &ry);
                    if (syncReference(&rx, &ry)) continue;
                }
                break;
            }
            if (cancelled) break;
            if (captureRaw) {
                capturedRaw0 = m_gpu.readRaw(frame, 0);
                capturedRaw1 = m_gpu.readRaw(frame, 1);
                capturedStats = frame.stats;
            }
            if (keep) {
                // The raw numbers stay on the graphics card for the caller; nothing is colored.
                frame.view = pv;
                frame.maxIterations = maxIt;
                m_gpu.freeFrame(*keep);
                *keep = frame;
                frame = RawFrame();
                donePixels += qint64(pw) * ph;
                continue;
            }
            m_gpu.colorize(frame, m_colors, m_time, target, QSize(w, h), QPoint(x0, y0));
            painter.drawImage(x0, y0, m_gpu.readTarget(target));
            donePixels += qint64(pw) * ph;
            if (progress && !progress(double(donePixels) / double(totalPixels))) cancelled = true;
        }
    }
    painter.end();
    m_gpu.freeFrame(frame);
    m_gpu.freeTarget(target);
    m_dirty = true;
    m_colorsDirty = true;
    if (cancelled) {
        if (error) *error = T("Cancelled.");
        return {};
    }
    if (keep) return out;
    // The ball and the glow span the pieces, so they are added once the picture is whole.
    if (m_colors.sphereSize > 0) {
        core::SphereLook s;
        s.size = m_colors.sphereSize;
        s.shade = m_colors.sphereShade;
        s.shine = m_colors.sphereShine;
        s.background = m_colors.sphereBackground;
        const double a = m_colors.lightAngle * M_PI / 180.0, hh = m_colors.lightHeight * M_PI / 180.0;
        s.lightX = std::cos(a) * std::cos(hh);
        s.lightY = std::sin(a) * std::cos(hh);
        s.lightZ = std::sin(hh);
        out = core::applySphere(out, s);
    }
    core::applyBloom(out, m_colors.bloom, m_colors.bloomSize, m_colors.bloomThreshold);
    return out;
}

}  // namespace render
