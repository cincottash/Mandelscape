#include "MovieFrames.h"

#include "core/Tr.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace render {

namespace {

// How much larger than a frame a keyframe is: room for the edges of its pixels.
constexpr double kRoom = 1.01;
// How much finer than the anti-aliasing needs. The picture's rim is cut from the outer keyframe alone, at down to half
// its fineness: with this much it looks as smooth as the middle (measured), for a tenth more time.
constexpr double kFiner = 1.15;

// A frame's outline in a keyframe's view units (right and up, 1 = half its height).
struct Box {
    double left = 0, right = 0, down = 0, up = 0;
    double width() const { return right - left; }
    double height() const { return up - down; }
    Box with(const Box& o) const
    {
        return {std::min(left, o.left), std::max(right, o.right), std::min(down, o.down), std::max(up, o.up)};
    }
};

Box outline(const core::View& key, const core::View& frame, double frameAspect)
{
    const core::FloatExp unit = core::FloatExp(1.0) / key.scale;
    const double s = (frame.scale * unit).toDouble();
    const std::complex<double> turn = std::polar(1.0, frame.angle - key.angle);
    const std::complex<double> middle =
        (frame.centerOffsetFrom(key.cx, key.cy) * unit).toComplex() * std::polar(1.0, -key.angle);
    const double u = s * (std::fabs(turn.real()) * frameAspect + std::fabs(turn.imag()));
    const double v = s * (std::fabs(turn.imag()) * frameAspect + std::fabs(turn.real()));
    return {middle.real() - u, middle.real() + u, middle.imag() - v, middle.imag() + v};
}

}  // namespace

bool MovieFrames::covers(const core::View& key, double keyAspect, const core::View& frame, double frameAspect)
{
    const Box b = outline(key, frame, frameAspect);
    if (!std::isfinite(b.width()) || !std::isfinite(b.height())) return false;
    constexpr double kFull = 0.998;
    return -b.left <= keyAspect * kFull && b.right <= keyAspect * kFull && -b.down <= kFull && b.up <= kFull;
}

bool MovieFrames::begin(std::vector<core::View> path, int w, int h, int samplesPerSide)
{
    release();
    m_path = std::move(path);
    m_w = std::max(1, w);
    m_h = std::max(1, h);
    m_ss = std::clamp(samplesPerSide, 1, 4);
    if (m_path.empty()) return false;
    m_wanted = std::max(2.0, double(m_ss));
    // Two keyframes and the frame's own samples, in half the card's memory (4 GB where the driver doesn't say). Finer
    // than that allows isn't possible; far coarser than the anti-aliasing isn't worth it.
    const double budget = std::max(1024.0, (m_gpu.memoryMB() > 0 ? m_gpu.memoryMB() : 4096) * 0.5) * 1024 * 1024;
    const double pixels = double(m_w) * m_h, bytes = m_core.colorsNeedExtras() ? 32 : 16;
    const double left = budget / bytes / pixels - double(m_ss) * m_ss;
    const double fits = std::min(left > 0 ? std::sqrt(left / 2) : 0.0, 16384.0 / std::max(m_w, m_h));
    const double fine = std::min(m_wanted * kFiner, fits);
    if (fine < 0.75 * m_wanted) return false;
    m_wanted = std::min(m_wanted, fine / 1.02);
    m_keyW = std::min(16384, int(std::ceil(m_w * fine)));
    m_keyH = std::min(16384, int(std::ceil(m_h * fine)));
    return true;
}

void MovieFrames::release()
{
    m_gpu.freeFrame(m_outer.raw);
    m_gpu.freeFrame(m_inner.raw);
    m_gpu.freeFrame(m_frame);
    m_gpu.freeTarget(m_target);
    for (Readback& r : m_reads) m_gpu.freeRead(r);
    m_outer = m_inner = Key();
    m_path.clear();
    m_next = m_noInnerTo = 0;
    m_oldest = m_waiting = m_keyframes = 0;
    m_pixels = m_reused = 0;
}

core::View MovieFrames::placed(core::View key, size_t first) const
{
    Box all = outline(key, m_path[first], aspect());
    for (size_t i = first + 1; i < m_path.size(); ++i) {
        if (m_path[i].scale * core::FloatExp(2.0 * kRoom) < key.scale) break;   // the next keyframe's
        const Box more = all.with(outline(key, m_path[i], aspect()));
        if (more.width() > 2.0 * keyAspect() / kRoom || more.height() > 2.0 / kRoom) break;
        all = more;
    }
    key.pan((all.left + all.right) / 2, (all.down + all.up) / 2);
    return key;
}

bool MovieFrames::compute(Key& key, const core::View& v, const Reuse& reuse, QString* error,
                          const std::function<bool(double)>& progress)
{
    key.valid = false;
    if (!m_core.renderRaw(v, m_keyW, m_keyH, 1, &key.raw, error, progress, reuse)) return false;
    key.view = v;
    key.valid = true;
    ++m_keyframes;
    m_pixels += qint64(m_keyW) * m_keyH;
    m_reused += key.raw.stats.reused;
    return true;
}

bool MovieFrames::prepare(QString* error, const std::function<bool(double)>& progress)
{
    const core::View& v = m_path[m_next];
    // A keyframe serves a frame it holds whole, up to four times as large (a loop's way starts again far out).
    auto serves = [&](const Key& k) {
        return k.valid && covers(k.view, keyAspect(), v, aspect()) && !(v.scale * core::FloatExp(4.0) < k.view.scale);
    };
    const bool inside = serves(m_inner);   // the frame has shrunk into the inner one
    if (inside || !serves(m_outer)) {
        if (inside) {
            std::swap(m_outer, m_inner);
        } else {
            // The movie's start, or a turn, a slide or a way out that left the keyframe behind: one that holds the
            // next frames too, up to 1.4 times as large as this one.
            core::View key = v;
            Box all = outline(key, v, aspect());
            auto size = [&](const Box& b) { return std::max(b.width() / keyAspect(), b.height()) / 2; };
            for (size_t i = m_next + 1; i < m_path.size(); ++i) {
                if (m_path[i].scale * core::FloatExp(2.0) < v.scale) break;
                const Box more = all.with(outline(key, m_path[i], aspect()));
                if (!(size(more) < 1.4)) break;
                all = more;
            }
            key.pan((all.left + all.right) / 2, (all.down + all.up) / 2);
            key.scale = v.scale * core::FloatExp(size(all) * kRoom);
            if (!compute(m_outer, key, {}, error, progress)) return false;
        }
        m_inner.valid = false;
        m_noInnerTo = 0;
    }
    // The inner keyframe is computed as soon as the outer one shows less than the anti-aliasing can: from then on
    // the middle of the picture always has all of it, and only what is about to leave the picture has less.
    const double perPixel = double(m_keyH) / m_h;   // keyframe pixels per frame pixel, at the keyframe's own scale
    auto density = [&](const core::View& f) { return perPixel * (f.scale / m_outer.view.scale).toDouble(); };
    if (m_inner.valid || m_next < m_noInnerTo || density(v) > 0.98 * m_wanted) return true;
    const core::FloatExp half = m_outer.view.scale * core::FloatExp(0.5);
    size_t next = m_next, deepest = m_next;
    bool reached = false;
    for (; next < m_path.size(); ++next) {
        const core::View& f = m_path[next];
        if (f.scale * core::FloatExp(kRoom) < half) { reached = true; break; }
        if (!covers(m_outer.view, keyAspect(), f, aspect())) break;
        if (f.scale < m_path[deepest].scale) deepest = next;
    }
    if (!reached && density(m_path[deepest]) > 0.7 * m_wanted) {
        m_noInnerTo = next;   // the frames up to there leave this keyframe before they need a finer one
        return true;
    }
    core::View key = m_path[reached ? next : deepest];
    key.scale = half;
    key = placed(key, reached ? next : deepest);
    Reuse reuse;
    if (std::fabs(std::remainder(key.angle - m_outer.view.angle, 2 * M_PI)) < 1e-12) {
        // Moved by less than half a pixel, so that its pixels fall on the outer one's or halfway between them.
        const core::View& o = m_outer.view;
        const std::complex<double> off =
            (key.centerOffsetFrom(o.cx, o.cy) * (core::FloatExp(1.0) / o.scale)).toComplex() * std::polar(1.0, -o.angle);
        const double unit = m_keyH / 2.0;   // the outer one's pixels per view unit
        auto snapped = [](double pixels, int size) { return int(std::lround(2.0 * (pixels - 0.25) + size / 2.0)); };
        reuse.dx = snapped(off.real() * unit, m_keyW);
        reuse.dy = snapped(-off.imag() * unit, m_keyH);
        reuse.from = &m_outer.raw;
        reuse.blend = true;
        const core::FloatExp scale = key.scale;
        key = o;
        key.pan((reuse.dx / 2.0 + 0.25 - m_keyW / 4.0) / unit, -(reuse.dy / 2.0 + 0.25 - m_keyH / 4.0) / unit);
        key.scale = scale;
    }
    return compute(m_inner, key, reuse, error, progress);
}

bool MovieFrames::draw(const core::ColorParams& colors, double seconds, QString* error,
                       const std::function<bool(double)>& progress)
{
    if (m_next >= m_path.size() || m_waiting >= kAhead) return false;
    if (!prepare(error, progress)) return false;
    if (!m_gpu.resample(m_outer.raw, m_inner.valid ? &m_inner.raw : nullptr, m_path[m_next], m_w, m_h, m_ss, m_frame)) {
        if (error) *error = T("The frame couldn't be taken from its keyframe.");
        return false;
    }
    m_gpu.colorize(m_frame, colors, seconds, m_target);
    m_gpu.startRead(m_target, m_reads[(m_oldest + m_waiting) % kAhead]);
    ++m_waiting;
    ++m_next;
    return true;
}

QImage MovieFrames::take()
{
    if (m_waiting < 1) return {};
    const QImage img = m_gpu.takeRead(m_reads[m_oldest]);
    m_oldest = (m_oldest + 1) % kAhead;
    --m_waiting;
    return img;
}

}  // namespace render
