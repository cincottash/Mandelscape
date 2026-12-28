// Whether this computer's graphics driver computes the fractals right: small pictures of a few very different views,
// compared pixel by pixel with exact arithmetic on the processor (--check-graphics).
#pragma once

#include <QString>

#include <functional>

namespace render {

class GpuEngine;

// Says a line about each view. True if every one is right. Needs the engine's OpenGL context current.
bool checkGraphics(GpuEngine& gpu, const std::function<void(const QString&)>& say);

}  // namespace render
