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
// Exports (Save Picture, Record Zoom) work in slices this long between progress reports, so their dialog and the
// window stay responsive (the work per slice is the same, only the pauses to look at the events are more often).
constexpr double kExportSliceMs = 40.0;
constexpr double kShiftLagMs = 100.0;      // while moving, uncovered edges that take longer get a preview instead
constexpr double kSoftest = 3.0;           // a screen more blurred than this gets a quick picture at once
constexpr double kMovingFrameMs = 160.0;   // while the view moves, a new picture about six times a second...
constexpr double kMovingLongMs = 400.0;    // ...or a full-resolution one this late, when nothing less is sharper
constexpr double kRestDirectMs = 400.0;    // at rest, straight to the anti-aliased picture when it takes no longer
constexpr double kRestStepMs = 150.0;      // at rest, a half-size picture on the way when the whole one takes longer
constexpr int kJumpDivisor = 4;            // the first picture of another place: small, so it is there at once...
constexpr double kJumpMs = 80.0;           // ...and smaller still where it would take longer than this
constexpr double kHoldMs = 500.0;          // the last place stays on the screen this long until then, and fades after
constexpr double kRoughMs = 2500.0;        // a picture with too few iterations is shown only when there is none for this long
constexpr double kRoughBlur = 6.0;         // ...or when what the screen shows is this much more blurred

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
        && a.knownInside == b.knownInside;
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
// it and not too blurred. (`most`: how many times magnified it still helps; more when there is nothing else.)
bool headsFor(const core::View& p, const core::View& v, double most = 2.0)
{
    const double r = (p.scale / v.scale).toDouble();   // over 1: its picture will be magnified
    if (!(r > 0.6 && r < most) || std::fabs(p.angle - v.angle) > 0.4) return false;
    double x = 0, y = 0;
    middleIn(p, v, &x, &y);
    return std::fabs(x) < 0.9 && std::fabs(y) < 0.6;
}

// Whether view v (aspect va: width over height) lies wholly on a picture of view k (aspect ka).
bool viewInside(const core::View& v, double va, const core::View& k, double ka)
{
    const core::ComplexExp c = v.centerOffsetFrom(k.cx, k.cy);
    const core::FloatExp inv = core::FloatExp(1.0) / k.scale;
    const double ca = std::cos(-k.angle), sa = std::sin(-k.angle);
    for (const double x : {-va, va})
        for (const double y : {-1.0, 1.0}) {
            const std::complex<double> o = ((c + v.offsetOf(x, y)) * inv).toComplex();
            const double u = o.real() * ca - o.imag() * sa, w = o.real() * sa + o.imag() * ca;
            if (!(std::fabs(u) <= ka * 1.001 && std::fabs(w) <= 1.001)) return false;
        }
    return true;
}

// The Buddhabrot's points drawn by importance: from the pilot's tally of how many points each cell's orbits put into
// the view, an alias table (Vose) that picks cells in proportion to it, and each cell's weight in whole units (the
// smallest 4) that makes up for it. A share of the draws stays even, so cells the pilot found nothing in are still
// visited (rarely, with a large weight), and the busiest cells are capped, so no orbit counts hugely more than another.
std::vector<float> buddhaCells(const std::vector<quint32>& tally)
{
    const size_t n = tally.size();
    double total = 0;
    for (quint32 t : tally) total += t;
    if (n == 0 || total <= 0) return {};
    const double even = 0.4, cap = 64.0 * total / double(n);
    double capped = 0;
    for (quint32 t : tally) capped += std::min(double(t), cap);
    std::vector<double> q(n);
    double qMax = 0;
    for (size_t i = 0; i < n; ++i) {
        q[i] = (1.0 - even) * std::min(double(tally[i]), cap) / capped + even / double(n);
        qMax = std::max(qMax, q[i]);
    }
    std::vector<float> out(n * 4, 0.f);
    std::vector<double> scaled(n);
    std::vector<size_t> small, large;
    for (size_t i = 0; i < n; ++i) {
        scaled[i] = q[i] * double(n);
        (scaled[i] < 1.0 ? small : large).push_back(i);
        out[i * 4 + 1] = float(i);
        out[i * 4 + 2] = float(4.0 * qMax / q[i]);
    }
    while (!small.empty() && !large.empty()) {
        const size_t s = small.back(), l = large.back();
        small.pop_back();
        out[s * 4] = float(scaled[s]);
        out[s * 4 + 1] = float(l);
        scaled[l] -= 1.0 - scaled[s];
        if (scaled[l] < 1.0) {
            large.pop_back();
            small.push_back(l);
        }
    }
    for (size_t i : large) out[i * 4] = 1.f;
    for (size_t i : small) out[i * 4] = 1.f;
    return out;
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
    for (ColorTarget& t : m_kept) m_gpu.freeTarget(t);
}

void RenderCore::setZoomOptions(const ZoomOptions& o)
{
    const bool samples = o.keepSamples != m_zoom.keepSamples;
    m_zoom = o;
    m_zoom.aheadLevels = std::clamp(o.aheadLevels, 0, 3);
    if (samples) m_colorsDirty = true;   // the picture is colored again, at the other resolution
    fitSamples();
    if (!m_zoom.history && m_zoom.aheadLevels == 0 && !m_zoom.behind) forgetKept();
    if (m_activeAhead) m_passActive = m_activeAhead = false;
}

void RenderCore::setAnchor(double u, double v)
{
    if (!std::isfinite(u) || !std::isfinite(v)) return;
    m_anchorU = u;
    m_anchorV = v;
}

void RenderCore::forgetKept()
{
    for (ColorTarget& t : m_kept) t.valid = false;
    m_aheadFailed.clear();
}

int RenderCore::keptPictures() const
{
    int n = 0;
    for (const ColorTarget& t : m_kept) n += t.valid ? 1 : 0;
    return n;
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
        m_aheadLimits.clear();
    }
    if (formula || iters) {
        m_dirty = true;
        forgetKept();   // they show another fractal, or another iteration limit
    }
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
    m_shownView = v;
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
        fitSamples();
    }
}

void RenderCore::setSupersampling(int ss)
{
    m_askedSs = std::clamp(ss, 1, 4);
    fitSamples();
}

void RenderCore::fitSamples()
{
    m_ss = m_askedSs;
    if (!m_zoom.keepSamples) return;
    while (m_ss > 2 && !keepsSamples()) --m_ss;
}

core::FloatExp RenderCore::minimumScale() const
{
    // The Buddhabrot thins out as it is zoomed: below about 5e-4 so few orbits reach the view that a picture takes
    // minutes and still shows mostly black.
    if (m_fractal.buddhabrot()) return core::FloatExp(kBuddhaMinScale);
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
    // What the pictures computed ahead needed, for views about as deep as one and on it (the view arriving there uses
    // the same limit; a view elsewhere at that depth has nothing to do with it).
    for (const AheadLimit& a : m_aheadLimits) {
        if (std::fabs(v.scale.log2Abs() - a.view.scale.log2Abs()) >= 0.75) continue;
        double x = 0, y = 0;
        middleIn(a.view, v, &x, &y);
        if (std::fabs(x) < double(std::max(1, m_w)) / double(std::max(1, m_h)) && std::fabs(y) < 1.0) it = std::max(it, a.iterations);
    }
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
    if (double(m_ref.orbit->request.precision) < needBits) return false;
    // The pixels' distances from it are single-precision numbers: this many times the view away their steps are a
    // small part of a pixel still. From farther (a jump to another place) the picture would be blocks of wrong pixels.
    const core::FloatExp off = v.centerOffsetFrom(m_ref.orbit->request.x, m_ref.orbit->request.y).abs();
    return !(off > v.scale * core::FloatExp(2048.0));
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
        // Longer than this view needs: the limit grows with every step of a zoom, and when a picture asks for more, and
        // each time the orbit was too short for it, the picture in progress was lost with the old one. (An orbit's
        // steps cost more the more digits it has: about 5 ms of them.)
        const int spare = m_fractal.autoIterations ? std::min(maxIt * 3, 60000 / std::max(1, int(rq.precision + 63) / 64)) : 0;
        rq.maxIterations = maxIt + spare;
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
    p.knownInside = m_boxing && m_colors.interiorStyle != int(core::InteriorStyle::Depth) && m_fractal.classic();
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
    // A good part of all the pixels escaping late: the limit is far off (a view where even the fastest pixels take
    // thousands of iterations).
    if (double(s.nearMax) > 0.15 * double(pixels)) return std::min(maxIt * 4, cap);
    // Many pixels escaping late (over 1 % of the escaping ones in the limit's top half): the limit cuts off detail.
    // A zoomed-out view has a thin boundary of slow pixels that never needs more, hence the share of all pixels.
    if (s.escaped > 0 && double(s.nearMax) > 0.01 * double(s.escaped) && double(s.nearMax) > 0.0005 * double(pixels))
        return std::min(maxIt * 2, cap);
    // Nearly everything "inside": deep down that usually means nothing has escaped *yet* (a black picture where the
    // detail needs more iterations). Raise faster; the inside of a real minibrot stops at the cap.
    if (allBlack(s, pixels)) return std::min(maxIt * 4, cap);
    return 0;
}

bool RenderCore::allBlack(const PassStats& s, quint64 pixels)
{
    // The main cardioid and its disk are black with every limit: they say nothing.
    const double open = double(pixels) - double(s.known);
    return open > 0.002 * double(pixels) && double(s.inside) - double(s.known) > 0.995 * open;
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

bool RenderCore::raiseLimit(const RawFrame& f, quint64 pixels)
{
    if (!m_fractal.autoIterations) return false;
    const int raised = raisedIterations(f.stats, f.maxIterations, pixels, f.view);
    if (!raised) return false;
    m_autoIter = raised;
    m_autoIterScaleLog2 = f.view.scale.log2Abs();
    m_dirty = true;
    // The next picture costs more: the pixels that were still going will go on.
    const double going = pixels > 0 ? std::min(1.0, double(f.stats.inside - f.stats.known) / double(pixels)) : 0.0;
    const double dearer = 1.0 + going * (double(raised) / double(std::max(1, f.maxIterations)) - 1.0);
    if (m_msPerPixelFull > 0) m_msPerPixelFull *= dearer;
    for (double& c : m_recentCost)
        if (c > 0) c *= dearer;
    m_serialMs *= double(raised) / double(std::max(1, f.maxIterations));
    return true;
}

double RenderCore::pixelCost(const RawFrame& f)
{
    // The time that grows with the pixels. (A small picture of many iterations takes nearly as long as a large one:
    // each pixel's steps come one after the other. All its time put on its few pixels made the next pictures needlessly
    // coarse, and no faster.) Never nothing: the serial part is an estimate.
    const double pixels = std::max(1.0, double(f.rawW) * double(f.rawH));
    return std::max((f.gpuMs - f.serialMs) / pixels, 0.05 * f.gpuMs / std::max(pixels, 65536.0));
}

bool RenderCore::roughPicture(const RawFrame& f, quint64 pixels, bool* black) const
{
    // Of a picture that asked for more iterations: the pixels it cut off show as inside, black where the fractal has
    // its finest detail. About as many as escaped in the limit's top half, or nearly all of them.
    *black = allBlack(f.stats, pixels);
    return *black || double(f.stats.nearMax) > 0.02 * double(pixels);
}

bool RenderCore::afterFullPass(const RawFrame& f)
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
        m_recentCost[m_recentCostAt++ % 3] = pixelCost(f);
        m_serialMs = f.serialMs;
        double lowest = -1;
        for (double c : m_recentCost)
            if (c > 0 && (lowest < 0 || c < lowest)) lowest = c;
        m_msPerPixelFull = lowest;
    }
    const int maxIt = f.maxIterations;
    const bool raised = raiseLimit(f, pixels);
    if (m_fractal.autoIterations && !raised && s.maxEscN > 0 && int(s.maxEscN) * 3 < maxIt && maxIt > baseIterations(f.view)
        && double(s.inside) < 0.5 * double(pixels)) {
        // Far more than the slowest escaping pixel needs (and not a mostly-inside view): come back down.
        m_autoIter = std::max(baseIterations(f.view), int(s.maxEscN) * 2);
        m_autoIterScaleLog2 = f.view.scale.log2Abs();
    }
    retryGlitches(f, pixels);
    return raised;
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
        forgetKept();
    } else if (s.glitches == 0) {
        m_glitchRetries = 0;
    }
}

void RenderCore::afterShiftedPass(const RawFrame& f)
{
    // Only the uncovered edges were computed: their numbers decide alone when they are a fair share of the picture.
    const quint64 pixels = quint64(std::max<long long>(f.computedPixels, 0));
    if (pixels * 10 >= quint64(f.rawW) * quint64(f.rawH)) raiseLimit(f, pixels);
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
        m_activeAhead = false;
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
    if (m_fractal.buddhabrot()) {
        // The end of an animated zoom lands a hair beside the view the counts are for: move onto them.
        if (!m_buddhaActive || sameView(*v, m_buddhaAimView) || !nearlySame(m_buddhaAimView, *v, m_h)) return false;
        *v = m_buddhaAimView;
        return true;
    }
    const RawFrame* f = frontFrame();
    if (!f || m_passActive || sameView(*v, f->view)) return false;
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
    // Zoomed in: the orbits in double precision (single precision puts their points on a grid about 1e-7 apart, a
    // pattern of boxes once a pixel is that small), and the points drawn where their orbits reach the view.
    // (Double precision is many times slower: only once a pixel is smaller than about 16 steps of single precision.)
    p.wide = buddhaWide && 2.0 * v.scale.toDouble() / double(std::max(1, h)) < 2e-6;
    p.importance = buddhaImportance && v.scale.toDouble() < 0.5;
    return p;
}

core::View RenderCore::buddhaCountView(const core::View& v, int* w, int* h) const
{
    // A margin of the same pixels around the view: a picture moved a little (a pan) still fills the screen.
    const int m = int(std::lround(0.12 * m_h));
    *w = std::max(1, m_w) + 2 * m;
    *h = std::max(1, m_h) + 2 * m;
    core::View c = v;
    c.scale = v.scale * core::FloatExp(double(*h) / double(std::max(1, m_h)));
    return c;
}

void RenderCore::buddhaPilotStep(const BuddhaParams& p, double budgetMs)
{
    // About 8 orbits a cell; more where the view is so small that they found little.
    const qint64 round = qint64(GpuEngine::kBuddhaGrid) * GpuEngine::kBuddhaGrid * 8;
    m_buddhaPilotOrbits += m_gpu.buddhaAccumulate(p, budgetMs, true);
    if (m_buddhaPilotOrbits < round) return;
    const std::vector<quint32> tally = m_gpu.buddhaPilotTally();
    double total = 0;
    for (quint32 t : tally) total += t;
    if (total < 4000 && m_buddhaPilotOrbits < 4 * round) return;
    m_gpu.buddhaSetCells(buddhaCells(tally));   // nothing found at all: evenly
    m_buddhaPilot = false;
}

bool RenderCore::buddhaStep(double budgetMs, bool moving)
{
    if (m_colors.palette != m_paletteName || core::paletteRevision() != m_paletteRevision) {
        m_gpu.setPalette(core::paletteByName(m_colors.palette).sample(1024));
        m_paletteName = m_colors.palette;
        m_paletteRevision = core::paletteRevision();
        m_colorsDirty = true;
    }
    if (m_colorsDirty) forgetKept();   // the kept pictures have the colors they were made in
    m_activeAhead = false;
    int cw = 0, ch = 0;
    const core::View cv = buddhaCountView(m_view, &cw, &ch);
    const BuddhaParams want = buddhaParams(cv, cw, ch);
    const double aspect = double(std::max(1, m_w)) / double(std::max(1, m_h));
    // The counts go on while they still show the view: while it moves, as long as the view is on their picture and
    // not zoomed far past it (a picture is never thrown away for a slightly different one); at rest, when the view
    // is theirs to the last bits. Counting afresh at every move would show nothing but the first few orbits.
    bool restart = !m_buddhaActive || !want.sameButView(m_buddhaKey);
    if (!restart && !(want == m_buddhaKey)) {
        if (moving) {
            const double r = (m_buddhaAimView.scale / m_view.scale).toDouble();
            restart = !(r > 0.6 && r < 2.0) || want.wide != m_buddhaKey.wide
                      || !viewInside(m_view, aspect, m_buddhaKeyView, double(cw) / double(ch));
        } else {
            restart = !nearlySame(m_buddhaAimView, m_view, m_h);
        }
    }
    if (restart) {
        m_gpu.buddhaReset(want.w, want.h);
        m_buddhaKey = want;
        m_buddhaKeyView = cv;
        m_buddhaAimView = m_view;
        m_buddhaSamples = 0;
        m_buddhaActive = true;
        m_buddhaShown = false;
        m_buddhaPilot = want.importance;
        m_buddhaPilotOrbits = 0;
        m_buddhaClock.start();
    }
    auto done = [&] {
        return buddhaProgress(m_buddhaSamples, m_gpu.buddhaHits(), m_buddhaKey.w, m_buddhaKey.h, qint64(m_w) * m_h) >= 1.0;
    };
    bool counted = false;
    if (m_buddhaPilot) {
        buddhaPilotStep(m_buddhaKey, budgetMs * 0.85);
    } else if (!done()) {
        m_buddhaSamples += m_gpu.buddhaAccumulate(m_buddhaKey, budgetMs * 0.85);
        counted = true;
    }
    // New counts replace the picture on the screen once they are worth looking at: at once when that picture doesn't
    // show the view (another fractal, or the view moved off it), else after a short while. Until then the old one
    // stays, moved onto the view; then it stays underneath, for the parts the new one doesn't reach.
    if (!m_buddhaShown && !m_buddhaPilot && m_buddhaSamples > 0) {
        const bool oldShows = std::min(layerScore(m_picture), layerScore(m_under)) < 1e10;   // one covers the screen
        // Worth looking at: about 60 orbit points a pixel (fewer show as grain, and darker, since the brightest few
        // pixels are mostly chance then).
        const double hitsPerPixel = double(m_gpu.buddhaHits()) / (double(m_buddhaKey.w) * double(m_buddhaKey.h));
        if (!oldShows || hitsPerPixel >= 60.0 || m_buddhaClock.elapsed() >= 2500 || done()) {
            makeRoomForPicture();
            m_buddhaShown = true;
            m_colorsDirty = true;
        }
    }
    // The counts shown again a few times a second while they grow (each time is a pass over every pixel), at once
    // for new colors, and once more when they are done.
    if (m_buddhaShown && (m_colorsDirty || (counted && (!m_buddhaColorClock.isValid() || m_buddhaColorClock.elapsed() >= 90 || done())))) {
        m_gpu.buddhaColorize(m_buddhaKey, pictureColors(), m_picture);
        m_picture.view = m_buddhaKeyView;
        m_picture.divisor = 1;
        m_picture.mips = false;
        m_colorsDirty = false;
        m_stale = false;
        m_buddhaColorClock.start();
    }
    m_passActive = m_buddhaPilot || !done() || !m_buddhaShown;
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
    auto cancelled = [&] {
        if (error) *error = T("Cancelled.");
        m_colorsDirty = true;
        return QImage();
    };
    // The pilot first (the first few percent of the progress), then the counting.
    m_buddhaPilot = p.importance;
    m_buddhaPilotOrbits = 0;
    while (m_buddhaPilot) {
        buddhaPilotStep(p, kExportSliceMs);
        if (progress && !progress(0.0)) return cancelled();
    }
    qint64 done = 0;
    for (;;) {
        const double part = buddhaProgress(done, m_gpu.buddhaHits(), w, h);
        if (progress && !progress(std::min(1.0, part))) return cancelled();
        if (part >= 1.0) break;
        done += m_gpu.buddhaAccumulate(p, kExportSliceMs);
    }
    lastBuddhaHitsPerPixel = double(m_gpu.buddhaHits()) / (double(w) * h);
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
    if (m_fractal.buddhabrot()) return buddhaStep(budgetMs, moving);
    m_buddhaActive = false;
    QElapsedTimer timer;
    timer.start();
    // Nothing on the screen shows the view (a jump to another place or fractal): something right as soon as possible,
    // and more time for it, since there is nothing that moves smoothly meanwhile.
    const bool lost = nothingShows(m_shownView);
    if (lost) budgetMs = std::max(budgetMs, 28.0);
    const int maxIt = maxIterationsFor(m_view);
    // A new reference orbit takes the place of the old one on the graphics card, and the picture in progress is lost
    // with it. One that is still wanted is finished first: in a fast zoom none would ever be ready otherwise.
    // (It is still wanted while the view is near where it was aimed, or far past that but it will look better than what
    // the screen has: where pictures are slow, a fast zoom would otherwise start one after the other and end none.)
    auto passHelps = [&] {
        const double r = (m_activePass.view.scale / m_view.scale).toDouble();
        const bool better = lost || r * double(m_activeDivisor) * 1.25 < bestBlur();
        return headsFor(m_activePass.view, m_view, better ? 24.0 : m_activeCover ? 6.0 : 2.0);
    };
    const bool finishFirst = m_jobDone && m_passActive && !m_activeAhead && m_frames[m_back].refId == m_ref.id
        && m_ref.id >= m_reuseFromRefId && referenceUsable(m_view, maxIt) && passHelps()
        && m_activePass.maxIterations * 3 >= maxIt * 2 && m_frames[m_back].gpuMs < kMovingLongMs;
    if (!finishFirst) collectWorker();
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
    // The kept pictures have the colors they were made in: new colors, or colors that cycle, leave only the newest
    // (it is colored again from its numbers).
    if (m_colorsDirty || m_colors.cycleSpeed != 0.0) forgetKept();

    // The pass in progress costs far more than it was thought to (the cost was learned on another view): what a pixel
    // costs is at least this, and a coarser picture that arrives in time takes its place.
    bool overdue = false;
    if (m_passActive && !m_activeAhead && !m_activeShift) {
        const RawFrame& now = m_frames[m_back];
        const double pixels = std::max(1.0, double(now.rawW) * double(now.rawH));
        m_serialMs = std::max(m_serialMs, now.serialMs);
        if (now.gpuMs > 1.5 * kMovingFrameMs && now.gpuMs - now.serialMs > 1.5 * m_msPerPixelFull * pixels) {
            m_msPerPixelFull = pixelCost(now) / std::clamp(m_gpu.passProgress(), 0.5, 1.0);
            overdue = moving && !lost;
        }
    }
    // How long a whole picture takes at 1/d of the resolution, and the sharpest one that fits a time (or that is hardly
    // slower than the coarsest: fewer than about 40,000 pixels are no faster on any card).
    const double perPx = m_msPerPixelFull > 0 ? m_msPerPixelFull : 2e-5;
    auto pixelsMs = [&](int d, int ss) {
        return double(std::max(1, m_w / d)) * double(std::max(1, m_h / d)) * double(ss * ss) * perPx;
    };
    auto estMs = [&](int d, int ss) { return m_serialMs + pixelsMs(d, ss); };
    auto divisorWithin = [&](double ms) {
        for (int d : {1, 2, 3, 4, 6, 8, 12, 16, 24})
            if (estMs(d, 1) <= ms || pixelsMs(d, 1) <= 0.3 * m_serialMs || double(m_w) * m_h / (d * d) < 60000.0) return d;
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
    // How well the pictures show where the view is heading, and the screen now: a quick coarse picture is only worth
    // it when the screen has nothing decent (a big zoom at once still shows the picture it started from, sharp).
    const double shown = frontCurrent ? double(frontDiv) : bestBlur();
    const double onScreen = bestBlur(&m_shownView);
    // Pixel-sharp all over already, from the pictures kept (zoomed into a picture's own samples, or onto one computed
    // ahead)? Then nothing hurries: the next picture is the final, anti-aliased one, however long it takes.
    auto sharpWhole = [&](const core::View& v) {
        auto ok = [&](const ColorTarget& t) { return showsWhole(t, v) && blurOf(t, &v) <= 1.02; };
        if (ok(m_picture) || ok(m_under)) return true;
        for (const ColorTarget& t : m_kept)
            if (ok(t)) return true;
        return false;
    };
    const bool sharpAlready = m_zoom.keepSamples && !frontCurrent && sharpWhole(m_view) && sharpWhole(m_shownView);
    int wantDiv = 0, wantSS = 1;
    bool cover = false;
    if (lost && !frontCurrent) {
        // The cost learned at the last place says nothing here: a small picture, which teaches it, and the limit. How
        // small: so that this card has it soon even if every pixel takes all the iterations.
        wantDiv = kJumpDivisor;
        for (int d : {4, 6, 8, 12, 16, 24}) {
            wantDiv = d;
            const double px = double(m_w) * m_h / (d * d);
            if (px < 60000.0 || px * double(maxIt) * m_gpu.msPerPixelStep() < kJumpMs) break;
        }
    } else if (moving) {
        if (!(frontCurrent && frontDiv == 1)) {
            if (sharpAlready) {
                wantDiv = 1;
                wantSS = m_ss;
            } else if (shown > kSoftest && onScreen > kSoftest && quick * 1.5 <= shown) {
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
                bool covered = coversView(m_picture) || coversView(m_under);
                for (const ColorTarget& t : m_kept) covered = covered || coversView(t);
                if (!frontCurrent && !covered) {
                    if (wantDiv == 0) wantDiv = steady;
                    if (estMs(wantDiv, wantSS) > 40.0) {
                        wantDiv = std::max(wantDiv, quick);
                        wantSS = 1;
                        cover = true;
                    }
                }
                // Nothing tried, the screen is blurred: the cost of a pixel, learned from finished pictures, says that
                // none would arrive in time. It may be wrong by now (measured while another program had the card, or
                // on another view), and without a picture it would never be measured again. So it fades until one is
                // tried: a few tenths of a second later.
                if (wantDiv == 0 && shown > 1.02) m_msPerPixelFull *= 0.93;
            }
        }
    } else if (!frontCurrent) {
        if (shown > kSoftest && quick >= 3 && quick < shown) {
            wantDiv = quick;   // nothing decent yet and the full picture takes a while: a quick one first
        } else if (shown > kSoftest && estMs(1, 1) > kRestStepMs) {
            wantDiv = 2;
        } else {
            wantDiv = 1;
            if ((shown <= 1.25 && estMs(1, m_ss) <= kRestDirectMs) || sharpAlready) wantSS = m_ss;   // straight to the final picture
        }
    } else if (frontDiv > 1) {
        wantDiv = frontDiv > 2 && estMs(1, 1) > kRestStepMs ? 2 : 1;
    } else if (front->ss < m_ss) {
        wantDiv = 1;
        wantSS = m_ss;
    }

    bool more = m_jobRunning || m_colors.cycleSpeed != 0.0;
    if (wantDiv > 0) {
        const int ow = std::max(1, m_w / wantDiv), oh = std::max(1, m_h / wantDiv);
        // A covering picture shows three times the view: the wheel spun out goes on past where it was heading a
        // moment ago, and the rim must not fall off the picture again at the next notch.
        core::View passView = m_view;
        if (cover) passView.zoomAt(0, 0, 1.0 / 3.0);
        const PassParams p = passParams(passView, ow, oh, wantSS, maxIt);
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
                keep = sameFormula(p, m_activePass) && cover == m_activeCover && passHelps();
            if (overdue && wantDiv > m_activeDivisor) keep = false;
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
        m_activeAhead = false;   // (a picture being computed ahead that is kept on is the view's own from here)
        const double left = std::max(2.0, budgetMs - double(timer.nsecsElapsed()) / 1e6);
        if (m_gpu.continuePass(m_frames[m_back], left)) {
            m_passActive = false;
            const RawFrame& f = m_frames[m_back];
            if (f.divisor == 1) ++m_picturesComputed;
            if (f.divisor > 1 && f.gpuMs > 0) {
                // Previews also teach the cost per pixel (scaled: a preview pixel covers several full ones).
                const double cost = pixelCost(f);
                m_serialMs = f.serialMs;
                if (m_msPerPixelFull < 0 || lost) m_msPerPixelFull = cost;
                else m_msPerPixelFull = 0.7 * m_msPerPixelFull + 0.3 * cost;
                if (lost) std::fill(std::begin(m_recentCost), std::end(m_recentCost), -1.0);   // the last place's
            }
            // (A preview of a few hundred pixels says too little about the limit.)
            const quint64 pixels = quint64(f.rawW) * quint64(f.rawH);
            bool black = false;
            const bool cutOff = roughPicture(f, pixels, &black);
            const bool raised = f.divisor == 1 ? afterFullPass(f) : (pixels >= 8192 || cutOff) && raiseLimit(f, pixels);
            m_coverDone = m_activeCover;
            m_activeCover = false;
            // Too few iterations: black where the detail is (often a fat round shape, like another Mandelbrot set), and
            // the next one, with more, is on its way. It isn't shown while there is something better to look at: the
            // pictures of the view made before, or for a while the last place's.
            // (Not when the limit is as good as at its cap: the next one won't look different.)
            const bool rough = raised && cutOff && m_autoIter >= f.maxIterations / 2 * 3;
            const bool better = lost ? !m_lostSince.isValid() || m_lostSince.elapsed() < kRoughMs
                                     : !m_picture.fixed && wholeBlur(m_shownView) <= (black ? 1e8 : kRoughBlur * f.divisor);
            if (!(rough && better)) {
                m_front = m_back;
                showFrame(f);
                m_picture.rough = rough;
            }
        } else if (!lost && (m_colorsDirty || m_colors.cycleSpeed != 0.0) && front && front->complete) {
            recolor(*front);   // the colors don't wait for a long pass
        }
        more = true;
    } else {
        if (!m_activeAhead) m_passActive = false;
        if (!lost && (m_colorsDirty || m_colors.cycleSpeed != 0.0) && front && front->complete) recolor(*front);
        // The view has its final picture and rests: the time goes into pictures computed ahead, so the next zoom
        // finds its picture made.
        const bool idle = !moving && frontCurrent && frontDiv == 1 && front->ss >= m_ss && !m_jobRunning
                          && m_colors.cycleSpeed == 0.0 && !m_picture.fixed;
        if (idle && aheadStep(budgetMs, timer)) {
            more = true;
        } else {
            if (m_activeAhead) m_passActive = m_activeAhead = false;
            // Everything is made: room for the next picture is reserved now, where the card has it to spare.
            if (idle && m_zoom.aheadLevels > 0 && m_gpu.memoryMB() >= 6000 && m_picture.valid) m_gpu.keepSpare(m_picture.w, m_picture.h);
        }
    }
    m_dirty = false;
    return more || m_passActive;
}

bool RenderCore::showsWhole(const ColorTarget& t, const core::View& v) const
{
    if (!t.valid || t.h < 1) return false;
    return viewInside(v, double(std::max(1, m_w)) / double(std::max(1, m_h)), t.view, double(t.w) / double(t.h));
}

double RenderCore::pixelSize(const ColorTarget& t, const core::View& v) const
{
    return (t.view.scale / v.scale).toDouble() * double(std::max(1, m_h)) / double(std::max(1, t.h));
}

double RenderCore::bestBlur(const core::View* shown) const
{
    double best = std::min(blurOf(m_picture, shown), blurOf(m_under, shown));
    for (const ColorTarget& t : m_kept) best = std::min(best, blurOf(t, shown));
    return best;
}

double RenderCore::wholeBlur(const core::View& shown) const
{
    double best = 1e9;
    auto look = [&](const ColorTarget& t) {
        if (showsWhole(t, shown)) best = std::min(best, blurOf(t, &shown));
    };
    look(m_picture);
    look(m_under);
    for (const ColorTarget& t : m_kept) look(t);
    return best;
}

bool RenderCore::served(const Ahead& target) const
{
    if (serves(m_picture, target) || serves(m_under, target)) return true;
    for (const ColorTarget& t : m_kept)
        if (serves(t, target)) return true;
    return false;
}

std::vector<RenderCore::Ahead> RenderCore::aheadViews() const
{
    std::vector<Ahead> out;
    auto add = [&](double factor, int ss) {
        core::View v = m_view;
        v.zoomAt(m_anchorU, m_anchorV, factor);
        if (sameView(v, m_view)) return;                                // at a limit of the view
        if (factor > 1.0 && v.scale < minimumScale()) return;           // deeper than the formula goes
        if (factor < 1.0 && v.scale > core::FloatExp(3.0)) return;      // wider than anyone zooms out
        out.push_back({v, ss});
    };
    // Twice as deep first (the likeliest move), then twice as wide, then deeper still. Last a picture of eight
    // times the view without anti-aliasing, a quarter of the work: it is under everything when the wheel is spun
    // out faster than pictures can be made, coarse for a moment where a bare background would show otherwise.
    if (m_zoom.aheadLevels >= 1) add(2.0, m_ss);
    if (m_zoom.behind) add(0.5, m_ss);
    for (int k = 2; k <= m_zoom.aheadLevels; ++k) add(std::exp2(double(k)), m_ss);
    if (m_zoom.behind) add(0.125, 1);
    return out;
}

bool RenderCore::serves(const ColorTarget& t, const Ahead& target) const
{
    // As fine as the picture asked for: with the samples kept, `ss` of its pixels to a pixel of the target view.
    const double fine = (keepsSamples() ? 1.0 / double(target.ss) : 1.0) * 1.02;
    return t.valid && !t.fixed && t.divisor == 1 && showsWhole(t, target.view) && pixelSize(t, target.view) <= fine;
}

bool RenderCore::nextAhead(Ahead* target, int* maxIt)
{
    if (m_stale) return false;
    for (const Ahead& a : aheadViews()) {
        if (served(a)) continue;
        bool failed = false;
        for (const core::View& f : m_aheadFailed) failed = failed || nearlySame(f, a.view, m_h);
        if (failed) continue;
        // Only with the reference orbit in use: a picture ahead is no reason to compute another one.
        const int it = maxIterationsFor(a.view);
        bool tableOnly = false;
        if (!referenceUsable(a.view, it)) continue;
        // (A view too wide for the skipping table alone is computed without it, when that is still quick.)
        if (referenceWanted(a.view, it, m_w, m_h, &tableOnly) && !(tableOnly && it <= 20000)) continue;
        if (!slotForKept()) return false;   // no room without pushing out a picture that is wanted as much
        *target = a;
        *maxIt = it;
        return true;
    }
    return false;
}

bool RenderCore::aheadStep(double budgetMs, const QElapsedTimer& timer)
{
    Ahead ahead;
    int maxIt = 0;
    if (!nextAhead(&ahead, &maxIt)) return false;
    const core::View& target = ahead.view;
    const PassParams p = passParams(target, m_w, m_h, ahead.ss, maxIt);
    if (!(m_passActive && m_activeAhead && m_frames[m_back].refId == m_ref.id && samePassContent(p, m_activePass))) {
        m_back = (m_front == 0) ? 1 : 0;
        m_gpu.startPass(m_frames[m_back], p);
        m_frames[m_back].refId = m_ref.id;
        m_frames[m_back].divisor = 1;
        m_passActive = m_activeAhead = true;
        m_activePass = p;
        m_activeDivisor = 1;
        m_activeSS = ahead.ss;
        m_activeCover = false;
    }
    const double left = std::max(2.0, budgetMs - double(timer.nsecsElapsed()) / 1e6);
    if (!m_gpu.continuePass(m_frames[m_back], left)) return true;
    m_passActive = m_activeAhead = false;
    const RawFrame& f = m_frames[m_back];
    ++m_picturesComputed;
    const quint64 pixels = quint64(f.rawW) * quint64(f.rawH);
    if (f.stats.glitches > std::max<quint64>(16, pixels / 2000)) {
        // It needs a reference orbit of its own: left for when the view gets there.
        if (m_aheadFailed.size() >= 8) m_aheadFailed.erase(m_aheadFailed.begin());
        m_aheadFailed.push_back(target);
        return true;
    }
    if (m_fractal.autoIterations) {
        if (const int raised = raisedIterations(f.stats, maxIt, pixels, f.view)) {
            // Again, with the limit that view needs (the view arriving there uses it too).
            std::erase_if(m_aheadLimits, [&](const AheadLimit& a) { return nearlySame(a.view, f.view, m_h); });
            if (m_aheadLimits.size() >= 8) m_aheadLimits.erase(m_aheadLimits.begin());
            m_aheadLimits.push_back({raised, f.view});
            return true;
        }
    }
    if (ColorTarget* slot = slotForKept()) {
        m_gpu.colorize(f, pictureColors(), m_time, *slot, {}, {}, coloring());
        slot->rough = false;
        slot->usedAt = ++m_useCount;
    }
    return true;
}

ColorTarget* RenderCore::slotForKept()
{
    // As many as fit an eighth of the graphics card's memory, or half a gigabyte (a picture with its samples and its
    // smaller copies takes 8 bytes a pixel and a third more), two at least.
    const double side = keepsSamples() ? double(m_ss) : 1.0;
    const double bytes = double(m_w) * side * double(m_h) * side * 8.0 * 1.34;
    const double room = std::max(512.0e6, double(m_gpu.memoryMB()) * 1048576.0 / 8.0);
    const int usable = std::clamp(int(room / std::max(bytes, 1.0)), 2, kKept);
    for (int i = usable; i < kKept; ++i)
        if (m_kept[i].fbo) m_gpu.freeTarget(m_kept[i]);
    // An unused one, else the one used longest ago; never one that serves a view pictures are computed ahead for
    // now (pushing those out for each other would compute them over and over).
    const std::vector<Ahead> wanted = aheadViews();
    ColorTarget* oldest = nullptr;
    for (int i = 0; i < usable; ++i) {
        ColorTarget& t = m_kept[i];
        if (!t.valid) return &t;
        bool needed = false;
        for (const Ahead& a : wanted) needed = needed || serves(t, a);
        if (!needed && (!oldest || t.usedAt < oldest->usedAt)) oldest = &t;
    }
    return oldest;
}

void RenderCore::showFrame(const RawFrame& f)
{
    makeRoomForPicture(&f.view);
    m_gpu.colorize(f, pictureColors(), m_time, m_picture, {}, {}, coloring());
    m_picture.rough = false;
    m_colorsDirty = false;
    m_stale = false;
}

double RenderCore::layerScore(const ColorTarget& t) const
{
    if (!t.valid || t.fixed || m_stale || t.h < 1) return 1e12;
    // A picture that covers the whole screen beats one that doesn't, whatever their sharpness: the screen shows the
    // background where neither reaches.
    const double aspect = double(std::max(1, m_w)) / double(std::max(1, m_h));
    const bool covers = viewInside(m_shownView, aspect, t.view, double(t.w) / double(t.h));
    return (covers ? 0.0 : 1e10) + std::min(blurOf(t, &m_shownView) * (t.rough ? kRoughBlur : 1.0), 1e9);
}

void RenderCore::makeRoomForPicture(const core::View* incoming)
{
    // The new picture goes on top. Of the two kept, the one that shows the screen better stays underneath, in its
    // slightly older colors if they cycle or just changed: where the new one doesn't reach (it was aimed ahead of a
    // zoom, or the view turned) the rim then shows the fractal, not a dark frame. Two pictures aimed ahead of a fast
    // zoom one after the other must not push out the one that still covers the screen. Another fractal's is no use.
    if (!(m_under.valid && layerScore(m_under) < layerScore(m_picture))) std::swap(m_picture, m_under);
    if (m_stale) m_under.valid = false;
    // The one that goes (m_picture now) is kept with the others when it may show a view again: a full-resolution
    // picture in the colors of now, of another view than the new one, that no other picture kept shows as finely.
    // (Not one with too few iterations: zoomed in there again, its black spots would lie over better pictures.)
    if (m_zoom.history && m_picture.valid && !m_picture.fixed && !m_picture.rough && !m_stale && m_picture.divisor == 1 && !m_colorsDirty
        && m_colors.cycleSpeed == 0.0 && !(incoming && nearlySame(m_picture.view, *incoming, m_h))) {
        // (Much the same view: less than a third of a view away and within a factor of 1.4 in size. A drag or a
        // flight leaves a picture behind many times a second; one per such step is kept.)
        auto muchTheSame = [&](const core::View& v) {
            if (std::fabs(v.scale.log2Abs() - m_picture.view.scale.log2Abs()) >= 0.5) return false;
            double x = 0, y = 0;
            middleIn(m_picture.view, v, &x, &y);
            return std::fabs(x) < 0.35 && std::fabs(y) < 0.35;
        };
        auto same = [&](const ColorTarget& t) { return t.valid && t.divisor == 1 && t.h >= m_picture.h && muchTheSame(t.view); };
        bool have = same(m_under) || (incoming && muchTheSame(*incoming));
        for (const ColorTarget& t : m_kept) have = have || same(t);
        if (!have) {
            if (ColorTarget* slot = slotForKept()) {
                std::swap(m_picture, *slot);   // (its place is taken by the one the slot held: that is overwritten)
                slot->usedAt = ++m_useCount;
            }
        }
    }
    // The new one fades in over the others, unless they have other colors than it (new colors show at once).
    if (m_colorsDirty || m_colors.cycleSpeed != 0.0) m_topSince.invalidate();
    else m_topSince.start();
}

double RenderCore::topOpacity() const
{
    // A counted picture (the Buddhabrot's) is scaled to its own brightest pixels, so a new one may be brighter or
    // darker: it always fades in. The others fade when asked to (ZoomOptions::fade), shorter.
    if (!m_picture.valid || !m_topSince.isValid()) return 1.0;
    const double ms = m_fractal.buddhabrot() ? 300.0 : (m_zoom.fade ? 160.0 : 0.0);
    if (ms <= 0.0) return 1.0;
    return std::min(1.0, double(m_topSince.elapsed()) / ms);
}

void RenderCore::recolor(const RawFrame& f)
{
    m_gpu.colorize(f, pictureColors(), m_time, m_picture, {}, {}, coloring());
    if (m_stale) m_under.valid = false;
    m_colorsDirty = false;
}

ScreenLook RenderCore::lookFor(const ColorTarget& t) const
{
    ScreenLook l;
    if (t.fixed || m_colors.sphereSize > 0) return l;   // a ball carries everything itself
    l.sharpen = m_zoom.sharpen && t.divisor == 1 && !m_fractal.buddhabrot();   // (not coarse previews or counted noise)
    l.vignette = m_colors.vignette;
    l.grain = m_colors.grain;
    if (t.plain) {
        l.hue = m_colors.hue;
        l.saturation = m_colors.saturation;
        l.brightness = m_colors.brightness;
        l.contrast = m_colors.contrast;
        l.gamma = m_colors.gamma;
    }
    return l;
}

std::vector<ColorTarget*> RenderCore::layersFor(const core::View& shown)
{
    std::vector<ColorTarget*> out;
    const double fade = topOpacity();
    const bool exact = m_picture.valid && !m_picture.fixed && !m_stale && m_picture.divisor == 1
                       && nearlySame(m_picture.view, shown, m_h);
    // A ball, another fractal's picture, or the view's own picture come to rest: that picture alone.
    if (!m_picture.valid || m_picture.fixed || m_stale || (exact && fade >= 1.0)) {
        out.push_back(&m_picture);
        return out;
    }
    auto add = [&](ColorTarget& t) {
        if (t.valid && !t.fixed && blurOf(t, &shown) < 1e8) out.push_back(&t);
    };
    add(m_under);
    for (ColorTarget& t : m_kept) add(t);
    add(m_picture);
    if (out.empty()) {
        out.push_back(&m_picture);   // nothing shows the view: the newest, wherever it is
        return out;
    }
    // The coarsest first, each drawn over the ones before; the view's own picture last of all, and the newest after
    // an equally fine older one.
    // (One with too few iterations counts as coarser than it is.)
    auto coarseness = [&](const ColorTarget* t) {   // in steps of about 1 %, so nearly equal ones count as equal
        return std::lround(std::log2(std::max(pixelSize(*t, shown), 1e-9) * (t->rough ? kRoughBlur : 1.0)) * 64.0);
    };
    std::stable_sort(out.begin(), out.end(), [&](const ColorTarget* a, const ColorTarget* b) {
        if (exact && (a == &m_picture) != (b == &m_picture)) return b == &m_picture;
        return coarseness(a) > coarseness(b);
    });
    // Everything before the last picture that covers the whole screen is hidden by it (a picture still fading in
    // doesn't hide what is under it).
    size_t first = 0;
    for (size_t i = 0; i < out.size(); ++i)
        if (showsWhole(*out[i], shown) && !(out[i] == &m_picture && fade < 1.0)) first = i;
    out.erase(out.begin(), out.begin() + ptrdiff_t(first));
    if (out.size() > 6) out.erase(out.begin(), out.end() - 6);
    ++m_useCount;
    for (ColorTarget* t : out) t->usedAt = m_useCount;
    return out;
}

bool RenderCore::nothingShows(const core::View& shown) const
{
    if (!m_picture.valid) return false;   // nothing at all yet
    if (m_stale) return true;
    if (m_picture.fixed) return false;
    // (Zoomed out past what a picture is drawn for, it still lies in the middle of the screen: that is a zoom, not a
    // jump.)
    if (blurWithin(m_picture, shown, 1.0 / 64.0) < 1e8 || blurWithin(m_under, shown, 1.0 / 64.0) < 1e8) return false;
    for (const ColorTarget& t : m_kept)
        if (blurWithin(t, shown, 1.0 / 64.0) < 1e8) return false;
    return true;
}

void RenderCore::drawLastPlace(int w, int h, const QColor& background)
{
    if (!m_lostSince.isValid()) m_lostSince.start();
    const double late = double(m_lostSince.elapsed()) - kHoldMs;
    const double light = 1.0 - 0.75 * std::clamp(late / 600.0, 0.0, 1.0);
    const bool bloom = screenEffects() && m_colors.bloom > 0;
    if (bloom) m_gpu.beginScreen(w, h);
    m_gpu.display(ColorTarget(), m_lastPlace, w, h, background);
    if (m_under.valid && !m_under.fixed && !showsWhole(m_picture, m_lastPlace))
        m_gpu.display(m_under, m_lastPlace, w, h, background, true, lookFor(m_under), light);
    m_gpu.display(m_picture, m_lastPlace, w, h, background, true, lookFor(m_picture), light);
    if (bloom) m_gpu.endScreen(m_colors);
}

bool RenderCore::drawScreen(const core::View& shown, int w, int h, const QColor& background)
{
    // A jump to another place or fractal: the last one stays as it was until the first picture of the new one is
    // there (a few hundredths of a second). Moved onto the new view it would be an empty screen, or a flash of a few
    // of its pixels enlarged to nothing one knows.
    if (nothingShows(shown)) {
        drawLastPlace(w, h, background);
        return true;
    }
    m_lastPlace = shown;
    m_lostSince.invalidate();
    const std::vector<ColorTarget*> layers = layersFor(shown);
    // The bloom spans the whole screen: the pictures are put together first, in a picture of the screen's own.
    const bool bloom = screenEffects() && m_picture.valid && m_colors.bloom > 0;
    if (bloom) m_gpu.beginScreen(w, h);
    const double fade = topOpacity();
    bool fading = false, covered = false;
    for (size_t i = 0; i < layers.size(); ++i) {
        const ColorTarget& t = *layers[i];
        // A new picture fades in only over pictures that cover the screen: over the background it would be a
        // dark frame brightening.
        double opacity = 1.0;
        if (&t == &m_picture && fade < 1.0 && i > 0 && covered) {
            opacity = fade;
            fading = true;
        }
        // Its edge fades into the pictures under it, the wider the coarser they are: a sharp picture on a blurred one
        // would stand there like a box.
        double rim = 0.04;
        if (i > 0) {
            const double coarser = std::max(1.0, pixelSize(*layers[i - 1], shown)) / std::max(1.0, pixelSize(t, shown));
            rim = std::clamp(0.04 * coarser, 0.04, 0.4);
        }
        m_gpu.display(t, shown, w, h, background, i > 0, lookFor(t), opacity, rim);
        covered = covered || showsWhole(t, shown);
    }
    if (bloom) m_gpu.endScreen(m_colors);
    return fading;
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
    return !m_picture.fixed && m_colors.sphereSize <= 0;
}

bool RenderCore::pictureWithEffects(ColorTarget& into)
{
    if (m_fractal.buddhabrot()) {
        if (!m_buddhaActive || !m_buddhaShown) return false;
        m_gpu.buddhaColorize(m_buddhaKey, m_colors, into);
        into.view = m_buddhaKeyView;
        return true;
    }
    const RawFrame* f = frontFrame();
    if (!f) return false;
    m_gpu.colorize(*f, m_colors, m_time, into);
    return true;
}

int RenderCore::pictureMargin() const
{
    if (!m_fractal.buddhabrot() || !m_picture.valid) return 0;
    return std::max(0, (m_picture.h - m_h) / 2);
}

double RenderCore::blurOf(const ColorTarget& t, const core::View* shownView) const
{
    return blurWithin(t, shownView ? *shownView : m_view, 0.25);
}

double RenderCore::blurWithin(const ColorTarget& t, const core::View& v, double least) const
{
    if (!t.valid || t.fixed || m_stale || t.h < 1) return 1e9;
    // Over 1: the picture is magnified, against the view it was made for. (A full-resolution picture may have more
    // rows than that view's pixels: the Buddhabrot's margin, or every anti-aliasing sample kept as a pixel.)
    const double r = (t.view.scale / v.scale).toDouble()
                     * (t.divisor == 1 ? double(std::max(1, m_h)) * double(t.samples) / double(t.h) : 1.0);
    if (!(r > least && r < 64.0)) return 1e9;
    // The middle of the view must lie on the picture.
    const core::ComplexExp d = v.centerOffsetFrom(t.view.cx, t.view.cy) * (core::FloatExp(1.0) / t.view.scale);
    const std::complex<double> o = d.toComplex();
    const double aspect = double(t.w) / double(t.h);
    if (!(std::abs(o) < 1.0 + aspect)) return 1e9;
    const double ca = std::cos(-t.view.angle), sa = std::sin(-t.view.angle);
    if (std::fabs(o.real() * ca - o.imag() * sa) > aspect || std::fabs(o.real() * sa + o.imag() * ca) > 1.0) return 1e9;
    // Shrunk pictures are sharp, but a picture made for this very view is better: the nearer 1, the better. A
    // picture that keeps its samples stays pixel-sharp until it is magnified past them.
    return r >= 1.0 ? std::max(1.0, r / double(t.samples)) * t.divisor : t.divisor * (1.0 + 0.25 * (1.0 / r - 1.0));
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
    // (A picture computed ahead isn't the view's: the view is finished while it is made.)
    s.refining = m_passActive && !m_activeAhead;
    s.ahead = m_passActive && m_activeAhead;
    s.screenBlur = m_fractal.buddhabrot() ? 1.0 : std::min(bestBlur(&m_shownView), 64.0);
    s.progress = s.refining ? m_gpu.passProgress() : 1.0;
    if (m_fractal.buddhabrot()) {
        s.progress = m_buddhaActive ? std::min(1.0, buddhaProgress(m_buddhaSamples, m_gpu.buddhaHits(), m_buddhaKey.w,
                                                                   m_buddhaKey.h, qint64(m_w) * m_h)) : 0.0;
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
                           const std::function<bool(double)>& progress, const Reuse& reuse)
{
    if (std::max(w, h) * ss > 16384) {
        if (error) *error = T("The frame is too large to keep whole.");
        return false;
    }
    return !renderImpl(v, w, h, ss, error, progress, out, reuse).isNull();
}

bool RenderCore::colorsNeedExtras() const
{
    switch (core::ColorStyle(m_colors.style)) {
    case core::ColorStyle::Gradient:
    case core::ColorStyle::SineWaves:
    case core::ColorStyle::Distance: return m_colors.interiorStyle == int(core::InteriorStyle::Depth);
    default: return true;
    }
}

QImage RenderCore::renderImpl(const core::View& v0, int w, int h, int ss, QString* error,
                              const std::function<bool(double)>& progress, RawFrame* keep, const Reuse& reuse)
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
    m_passActive = m_activeShift = m_activeAhead = false;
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
    if (keep) std::swap(frame, *keep);
    // A picture is colored like the window's; of a kept frame only what its colors need is kept.
    auto params = [&](const core::View& pv, int pw, int ph, int pss) {
        PassParams p = passParams(pv, pw, ph, pss, maxIt);
        p.extras = !keep || colorsNeedExtras();
        return p;
    };

    // With Auto iterations, a small whole-view probe first settles the limit, so every piece uses the same one.
    if (m_fractal.autoIterations) {
        const int pw = std::max(16, std::min(w, 320)), ph = std::max(16, int(std::lround(double(h) * pw / w)));
        for (int raise = 0; raise < 6; ++raise) {
            m_gpu.startPass(frame, params(v, pw, ph, 1));
            while (!m_gpu.continuePass(frame, kExportSliceMs)) {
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
                m_gpu.freeFrame(frame);
                if (error) *error = T("The reference orbit couldn't be computed.");
                return {};
            }
        }
    }

    // Large pictures are drawn in pieces, so the graphics card's memory is never the limit. A kept raw frame is one
    // piece (renderRaw checked its size).
    // A pixel of the fine detail looks a few pixels around itself, so the pieces overlap by that much: no seams.
    int piece = keep ? std::max(w, h) : std::max(64, int(std::sqrt(double(kMaxRawPixels)) / ss));
    const bool overlap = !keep && (w > piece || h > piece) && m_colors.followsEscapeTime()
        && m_colors.fineDetail != int(core::FineDetail::Averaged);
    const int overlapPx = overlap ? GpuEngine::bandReach(h) : 0;
    piece = std::max(64, piece - 2 * overlapPx);
    QImage out(keep ? 1 : w, keep ? 1 : h, QImage::Format_RGB32);
    out.fill(Qt::black);
    QPainter painter(&out);
    ColorTarget target;
    const long long totalPixels = qint64(w) * h;
    long long donePixels = 0;
    bool cancelled = false;
    const double fullHalfH = h / 2.0;
    for (int yPiece = 0; yPiece < h && !cancelled; yPiece += piece) {
        for (int xPiece = 0; xPiece < w && !cancelled; xPiece += piece) {
            const QRect mine = QRect(xPiece, yPiece, piece, piece) & QRect(0, 0, w, h);
            const QRect drawn = mine.adjusted(-overlapPx, -overlapPx, overlapPx, overlapPx) & QRect(0, 0, w, h);
            const int x0 = drawn.x(), y0 = drawn.y(), pw = drawn.width(), ph = drawn.height();
            // This piece's own view: the same pixel size, centered on the piece.
            core::View pv = v;
            const double cxPx = x0 + pw / 2.0, cyPx = y0 + ph / 2.0;
            v.pointAt((cxPx - w / 2.0) / fullHalfH, -(cyPx - fullHalfH) / fullHalfH, &pv.cx, &pv.cy);
            pv.scale = v.scale * core::FloatExp(double(ph) / double(h));
            for (int attempt = 0; attempt < 3; ++attempt) {
                m_gpu.startPass(frame, params(pv, pw, ph, ss), reuse);
                while (!m_gpu.continuePass(frame, kExportSliceMs)) {
                    const double done = (double(donePixels) + m_gpu.passProgress() * mine.width() * mine.height()) / double(totalPixels);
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
                *keep = frame;
                frame = RawFrame();
                donePixels += qint64(pw) * ph;
                continue;
            }
            m_gpu.colorize(frame, m_colors, m_time, target, QSize(w, h), QPoint(x0, y0));
            painter.drawImage(mine.topLeft(), m_gpu.readTarget(target), mine.translated(-drawn.topLeft()));
            donePixels += qint64(mine.width()) * mine.height();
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
