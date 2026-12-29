// The camera's way through a zoom movie that ends at a chosen point: straight at it, or on autopilot.
#pragma once

#include "View.h"

#include <complex>
#include <functional>
#include <vector>

namespace core {

// The zoom shrinks evenly from start to end. What differs is where the middle of the view lies: every frame keeps its
// offset from the end point, in half heights of that frame's view, so the end is met exactly at any depth.
class Flight {
public:
    // Moves above the point first (in the first seconds), then goes straight down to it.
    static Flight straight(const View& from, const View& to, int frames, double fps);

    // The escape times of a small w x h picture of a view, row by row from the top; negative inside the set.
    using Look = std::function<std::vector<float>(const View& v, int w, int h)>;
    // Steers past the richest detail around the point, one sight after another, and settles on the point at the end.
    // The point stays in the picture (`aspect`: its width over its height). `look` returning nothing ends the search
    // for sights: the rest of the way is straight.
    static Flight autopilot(const View& from, const View& to, int frames, double fps, double aspect, const Look& look);

    int frames() const { return int(m_offset.size()); }
    View at(int frame) const;
    std::complex<double> offset(int frame) const { return m_offset[size_t(frame)]; }

private:
    Flight(const View& from, const View& to, int frames);
    double part(int frame) const { return double(frame) / double(frames() - 1); }   // 0..1 of the way
    View level(double part) const;   // the end point in the middle, at the zoom and turn of that part of the way

    View m_from, m_to;
    std::vector<std::complex<double>> m_offset;   // right and up in the plane, not turned with the view
};

}  // namespace core
