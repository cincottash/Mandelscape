// The frames of a computed zoom movie, cut from keyframes instead of computed one by one.
// Two keyframes are kept at a time: the outer one covers the whole frame, the inner one, half as large in the plane and
// so twice as fine, the middle of it. Once the zoom has shrunk the frame into the inner one, that becomes the outer one
// and the next inner one is computed. It takes over what the one before has already: every fourth of its pixels lies on
// one, and where the escape time is even the pixels between are averages. So each part of the plane is computed about
// once per halving of the view, and only as finely as the movie will show it.
// Every call needs the engine's OpenGL context current.
#pragma once

#include "GpuEngine.h"
#include "RenderCore.h"

#include <functional>
#include <vector>

namespace render {

class MovieFrames {
public:
    MovieFrames(GpuEngine& gpu, RenderCore& core) : m_gpu(gpu), m_core(core) {}

    // `path`: the view of every frame, in the order they are drawn. False when keyframes for frames of this size
    // wouldn't fit the graphics card: they have to be computed one by one then.
    bool begin(std::vector<core::View> path, int w, int h, int samplesPerSide);
    // Draws the path's next frame and starts fetching it from the card. At most kAhead may wait to be taken.
    // `progress` is called while a keyframe is computed (it returns false to cancel).
    bool draw(const core::ColorParams& colors, double seconds, QString* error, const std::function<bool(double)>& progress);
    static constexpr int kAhead = 3;
    int waiting() const { return m_waiting; }
    QImage take();            // the oldest frame waiting
    int keyframes() const { return m_keyframes; }
    double reusedShare() const { return m_pixels > 0 ? double(m_reused) / double(m_pixels) : 0.0; }   // of their pixels
    void release();

    // Which keyframe a frame may be cut from, and where the next one goes (also for tests).
    // Whether a keyframe with this view and shape (width over height) holds the whole of a frame of that shape.
    static bool covers(const core::View& key, double keyAspect, const core::View& frame, double frameAspect);

private:
    struct Key { RawFrame raw; core::View view; bool valid = false; };
    bool compute(Key& key, const core::View& v, const Reuse& reuse, QString* error, const std::function<bool(double)>& progress);
    bool prepare(QString* error, const std::function<bool(double)>& progress);
    // Moves `key` (its scale and angle stay) to where it holds frame `first` and as many of the next ones as it can.
    core::View placed(core::View key, size_t first) const;
    double aspect() const { return double(m_w) / m_h; }
    double keyAspect() const { return double(m_keyW) / m_keyH; }

    GpuEngine& m_gpu;
    RenderCore& m_core;
    std::vector<core::View> m_path;
    size_t m_next = 0;        // the path's next frame
    size_t m_noInnerTo = 0;   // no inner keyframe is worth it before this frame
    int m_w = 0, m_h = 0, m_ss = 1;
    int m_keyW = 0, m_keyH = 0;
    double m_wanted = 2;      // keyframe pixels per frame pixel that show everything the anti-aliasing can
    Key m_outer, m_inner;
    RawFrame m_frame;
    ColorTarget m_target;
    Readback m_reads[kAhead];
    int m_oldest = 0, m_waiting = 0;
    int m_keyframes = 0;
    qint64 m_pixels = 0, m_reused = 0;
};

}  // namespace render
