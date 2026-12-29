// The graphics-card side: uploads the reference orbit, runs the iteration shader tile by tile within a time
// budget, colors the raw results and draws them. Every call needs the OpenGL 4.3 context current.
#pragma once

#include "core/ColorParams.h"
#include "core/FloatExp.h"
#include "core/KnownInside.h"
#include "core/Reference.h"
#include "core/View.h"

#include <QElapsedTimer>
#include <QImage>
#include <QOpenGLFunctions_4_3_Core>
#include <QString>
#include <QVector3D>

#include <vector>

namespace render {

struct PassStats {
    quint32 maxN = 0, maxIdx = 0, glitches = 0, nearMax = 0, escaped = 0, maxEscN = 0, inside = 0, unfinished = 0;
    quint32 reused = 0;           // pixels taken over from another frame (Reuse)
    quint32 known = 0;            // of the inside ones: in the main cardioid or its disk, where no limit is too low
};

struct PassParams {
    core::View view;
    core::ComplexExp offset;      // view center - reference point
    int outW = 0, outH = 0;
    int ss = 1;
    int maxIterations = 1000;
    double escapeRadius = 256;
    bool julia = false;
    int power = 2;
    int formula = 0;              // core::Formula
    bool stripes = false;
    double stripeDensity = 5;
    int trap = -1;                // orbit trap shape (core::TrapShape), -1 off
    double trapX = 0, trapY = 0, trapSize = 1;
    bool wideRange = false;       // the extended-range shader (deep zooms)
    bool useBla = true;
    bool boxing = true;           // fill blocks enclosed by inside pixels without iterating them
    bool knownInside = true;      // the main cardioid and the disk to its left are filled without iterating them
    bool extras = true;           // the second texture is wanted (false saves half the memory: see RawFrame::extras)
};

// One render's raw numbers (two float textures) and what it was rendered for.
struct RawFrame {
    unsigned tex0 = 0, tex1 = 0;
    int allocW = 0, allocH = 0;   // texture size (may be larger than the pass)
    bool extras = true;           // false: tex1 is a single pixel, for colors that need only the escape time, the
                                  // distance and the normal
    int rawW = 0, rawH = 0;       // the pass's raw size = out size * ss
    int outW = 0, outH = 0;
    int ss = 1;
    core::View view;
    PassParams pass;              // everything it was computed with
    bool complete = false;
    PassStats stats;
    double gpuMs = 0;             // time spent computing it
    double serialMs = 0;          // the part of it that even a picture of a few pixels would have taken (about)
    int maxIterations = 0;
    long refId = 0;               // which reference orbit it was computed with (set by the caller)
    int divisor = 1;              // 1 = full resolution, 4 = a quarter-size preview (set by the caller)
    bool shifted = false;         // another frame moved by whole pixels: only the uncovered edges were computed
    long long computedPixels = 0; // raw pixels the pass computed (the rest were copied)
    int rounds = 0;               // rounds of dispatches it took, and the longest one (how well the slices fit)
    double worstRoundMs = 0;
};

// A frame at half another's scale (and the same angle) whose pixels lie on that one's pixels or halfway between them:
// pixel p is the other's pixel (p + d) / 2. Where that is whole its numbers are taken over; `blend`: so are averages of
// the pixels around, where they are far from the set and nearly the same.
struct Reuse {
    const RawFrame* from = nullptr;
    int dx = 0, dy = 0;
    bool blend = false;
};

// A picture on its way from the graphics card to the program, fetched without waiting for either.
struct Readback {
    unsigned tex = 0, fbo = 0, buffer = 0;
    int w = 0, h = 0;
    bool pending = false;         // a picture is on its way
};

// Buddhabrot: what is counted, and where.
struct BuddhaParams {
    double cx = -0.5, cy = 0, scale = 1.25, angle = 0;   // the view (single precision is enough: shallow views)
    int w = 0, h = 0;
    int limits[3] = {5000, 500, 50};                     // red, green, blue
    int minIter = 0;
    int formula = 0, power = 2;
    double boxX = -2.2, boxY = -1.6, boxW = 3.2, boxH = 3.2;   // where the random points c are drawn from
    bool wide = false;            // orbits in double precision (zoomed views: single precision lands on a grid)
    bool importance = false;      // points drawn where their orbits reach the view (a pilot run first)
    // The same counts but for the view (another place or zoom).
    bool sameButView(const BuddhaParams& o) const
    {
        return w == o.w && h == o.h && limits[0] == o.limits[0] && limits[1] == o.limits[1] && limits[2] == o.limits[2]
            && minIter == o.minIter && formula == o.formula && power == o.power && boxX == o.boxX && boxY == o.boxY
            && boxW == o.boxW && boxH == o.boxH;
    }
    bool operator==(const BuddhaParams& o) const
    {
        return cx == o.cx && cy == o.cy && scale == o.scale && angle == o.angle && sameButView(o) && wide == o.wide
            && importance == o.importance;
    }
};

// A picture of colors on the graphics card.
struct ColorTarget {
    unsigned fbo = 0, tex = 0;
    int w = 0, h = 0;
    core::View view;              // the view the picture shows
    bool valid = false;
    bool fixed = false;           // drawn as it is while the view moves (the picture is on a ball)
    int divisor = 1;              // the raw frame's: 1 = full resolution (set by the caller)
    bool mips = false;            // smaller copies exist, for drawing it shrunk without shimmer
    int samples = 1;              // its pixels per pixel of the picture it was made for, per side: over 1 when it
                                  // keeps every anti-aliasing sample (zoomed in that far it is still pixel-sharp)
    bool plain = false;           // without the color adjustments and effects: the screen adds them (ScreenLook)
    int ss = 1;                   // the anti-aliasing it was computed with (samples per pixel side)
    bool rough = false;           // made with too few iterations, with one that has more to follow (set by the caller)
    quint64 usedAt = 0;           // when it was last drawn (RenderCore's count of screens), for the kept pictures
};

// What the screen adds to the window's pictures as it draws them: the adjustments and effects that belong to the
// finished picture, not to its samples. The values are ColorParams'; the defaults change nothing.
struct ScreenLook {
    double hue = 0, saturation = 1, brightness = 0, contrast = 1, gamma = 1;
    double vignette = 0, grain = 0;
    bool sharpen = false;         // a magnified picture is sharpened (no halos), the more the more it is magnified
};

// How colorize() leaves a picture.
enum class Coloring {
    Finished,       // everything in it, as a saved picture
    Plain,          // without the adjustments and effects (the screen adds them)
    PlainSamples,   // the same, and every sample kept as a pixel of its own
};

class GpuEngine : protected QOpenGLFunctions_4_3_Core {
public:
    GpuEngine() = default;
    ~GpuEngine();
    GpuEngine(const GpuEngine&) = delete;
    GpuEngine& operator=(const GpuEngine&) = delete;

    // Compiles the shaders. False (with a reason) if the graphics driver lacks OpenGL 4.3.
    bool init(QString* error);
    bool ready() const { return m_ready; }
    void release();
    QString rendererName() const { return m_renderer; }
    // The graphics card's memory, 0 where the driver doesn't say.
    int memoryMB() const { return m_memoryMB; }
    void setMemoryMBForTests(int mb) { m_memoryMB = mb; }

    void uploadReference(const core::RefOrbit& orbit, const core::BlaTable& bla);
    bool hasReference() const { return m_refLen > 0; }
    int referenceLength() const { return m_refLen; }

    // Starts computing `frame` for these parameters; continuePass() does the work in slices. `reuse`: the frame whose
    // numbers are taken over where they fit; it must stay until the pass is done.
    void startPass(RawFrame& frame, const PassParams& p, const Reuse& reuse = {});
    // The same for a view that is `from`'s moved by whole raw pixels: raw pixel (x, y) of the new frame is pixel
    // (x + dx, y + dy) of `from`. The pixels both cover are copied; only the uncovered edges are computed. `from`
    // must be complete and the same size, and `p` the same as its pass but for the place.
    void startShiftedPass(RawFrame& frame, const PassParams& p, const RawFrame& from, int dx, int dy);
    // Works until the budget is spent. True when the whole frame is done.
    bool continuePass(RawFrame& frame, double budgetMs);
    bool passPending() const { return !m_tiles.empty(); }
    double passProgress() const;

    // Buddhabrot: start counting afresh (evenly drawn points, the pilot's tally zeroed), count more random orbits for
    // about budgetMs (returns how many were drawn), and color the counts into a picture.
    void buddhaReset(int w, int h);
    // `pilot`: the orbits only add to their cell's tally (buddhaPilotTally) of points that land in the view.
    qint64 buddhaAccumulate(const BuddhaParams& p, double budgetMs, bool pilot = false);
    void buddhaColorize(const BuddhaParams& p, const core::ColorParams& c, ColorTarget& target);
    // The grid of cells over the box the points are drawn from (kBuddhaGrid on a side), for importance sampling.
    static constexpr int kBuddhaGrid = 256;
    bool buddhaDoubleReady() const { return m_progBuddhaD != 0; }
    // Orbit points counted in the view since buddhaReset() (the counts' sum, before weights).
    qint64 buddhaHits() const { return m_buddhaHits; }
    std::vector<quint32> buddhaPilotTally();
    // From now on draw points by this table (4 floats per cell: keep chance, alias cell, weight units, unused);
    // empty: evenly. buddhaReset() goes back to evenly.
    void buddhaSetCells(const std::vector<float>& cells);

    // Movie keyframes: a frame's raw numbers taken from a larger, finer keyframe instead of computed again. `fine`: a
    // second keyframe of a smaller part of the plane, used where it reaches (it takes over gradually from its edge on).
    bool resample(const RawFrame& key, const RawFrame* fine, const core::View& frameView, int outW, int outH, int ss,
                  RawFrame& out);

    void setPalette(const QVector<quint32>& rgba);
    // Testing: colors averaged over each pixel's width of the palette (on), or one sample per pixel (off).
    void setPaletteFilter(bool on) { m_paletteFilter = on; }
    void ensureTarget(ColorTarget& t, int w, int h);
    void freeTarget(ColorTarget& t);
    // Keeps one unused target of this size in reserve (0 x 0: none). Reserving the memory of a large picture can take
    // a tenth of a second: made while the view rests, and swapped when a target changes between this size and a small
    // one, instead of freeing and reserving it in the middle of a zoom.
    void keepSpare(int w, int h);
    void freeFrame(RawFrame& f);
    // A picture with more lines than this has its fine detail's bands as wide as at this size: a 4K or 8K picture looks
    // like the window's.
    static constexpr double kBandLines = 1440.0;
    static int bandStride(int lines) { return std::clamp(int(lines / kBandLines + 0.5), 1, 8); }
    // How many pixels around itself a pixel's fine detail depends on (for pieces of a picture with so many lines).
    static int bandReach(int lines) { return 4 * bandStride(lines) + 2 + int(std::max(1.0, lines / kBandLines)); }
    // Colors the raw frame into the target (sized to the frame's out size). `whole` and `origin` place it in a
    // larger picture drawn in pieces (an export), so patterns tied to pixel positions line up; empty = the frame.
    void colorize(const RawFrame& raw, const core::ColorParams& c, double timeSeconds, ColorTarget& target,
                  QSize whole = {}, QPoint origin = {}, Coloring how = Coloring::Finished);
    // Draws the picture into the currently bound framebuffer, following the current view. `over`: on top of what
    // was drawn before (nothing outside the picture) instead of filling the rest with the background.
    // The effects that span the whole picture (vignette, grain, bloom) belong to the screen, not to the pictures
    // the window keeps: those are shown moved and zoomed while the view moves, and would carry their darkened
    // corners and their glow along. With bloom, the screen is put together in a picture of its own: after
    // beginScreen() the display() calls draw into it, and endScreen() adds the bloom and copies it to the
    // framebuffer that was bound before. The steps and their order are colorize()'s, so a picture at rest shows
    // exactly what Save Picture writes.
    void beginScreen(int w, int h);
    void endScreen(const core::ColorParams& c);
    // `vignette` and `grain` are the screen's (ColorParams' values): pictures made for the window don't carry them.
    // `opacity`: drawn over, how much of the picture shows (1 = all of it). `look`: what the screen adds to it. `rim`:
    // drawn over without covering the screen, how wide its edge fades out (a share of its height).
    void display(const ColorTarget& picture, const core::View& current, int screenW, int screenH, const QColor& bg,
                 bool over = false, const ScreenLook& look = {}, double opacity = 1.0, double rim = 0.04);
    QImage readTarget(const ColorTarget& t);
    // The same in two steps, so several pictures can be on their way while the card goes on: startRead() has the card
    // turn the picture into 8-bit colors and copy it; takeRead() waits for it and hands it over (null if none is).
    void startRead(const ColorTarget& t, Readback& r);
    QImage takeRead(Readback& r);
    void freeRead(Readback& r);
    // The raw numbers of a frame (4 floats per raw pixel, row 0 at the top): which = 0 or 1. For tests.
    std::vector<float> readRaw(const RawFrame& f, int which);
    // A small copy of the first raw texture (nearest pixels, at most maxW wide), for a quick look at the picture.
    std::vector<float> readRawSmall(const RawFrame& f, int maxW, int* w, int* h);
    // Fill the bound framebuffer with one color.
    void clear(int w, int h, const QColor& c);

private:
    unsigned compile(const QString& name, const QByteArray& source, unsigned type, QString* error);
    unsigned link(std::initializer_list<unsigned> shaders, QString* error);
    void ensureFrameTextures(RawFrame& f, int w, int h, bool extras);
    // What a sampler of the second texture gets: a frame without one has its first bound there instead (its numbers
    // aren't used then, but reading past the end of a texture is undefined).
    static unsigned secondTexture(const RawFrame& f) { return f.extras ? f.tex1 : f.tex0; }
    void ensurePassBuffers();                                // the lists and the boxing flags
    static qint64 phasePixels(const QRect& tile, int phase); // how many of the tile's pixels the phase starts
    void beginFrame(RawFrame& frame, const PassParams& p);   // the frame's fields and textures, the stats zeroed
    void queueTiles(const QList<QRect>& areas);              // the pass's work: these raw areas, in tiles
    static bool knownInside(const PassParams& p) { return p.knownInside && !p.julia && p.power == 2 && p.formula == 0; }
    void bindPassUniforms();
    void bloom(ColorTarget& target, const core::ColorParams& c);   // the glow, on the finished colors
    void sphere(ColorTarget& target, const core::ColorParams& c);  // the picture wrapped onto a ball

    unsigned m_progBloom = 0, m_progSphere = 0, m_progResample = 0, m_progBuddha = 0, m_progBuddhaColor = 0;
    unsigned m_progBuddhaD = 0;   // the same in double precision (0 if the driver can't: single precision then)
    unsigned m_buddhaHist = 0, m_buddhaMax = 0, m_buddhaCells = 0, m_buddhaTally = 0;
    int m_buddhaW = 0, m_buddhaH = 0;
    quint32 m_buddhaSeed = 1;
    quint32 m_buddhaPilotBase = 0;
    bool m_buddhaUseCells = false;
    double m_buddhaMsPerOrbit[2] = {-1, -1};   // lately, in single and in double precision
    qint64 m_buddhaHits = 0;
    static constexpr int kBuddhaStatsWords = 8 + 768;   // see buddha.comp's HistMax
    QVector3D buddhaNorms(const BuddhaParams& p);       // the count each channel shows at full brightness
    ColorTarget m_scratch;
    ColorTarget m_screen;         // the screen put together (beginScreen), before its bloom
    unsigned m_screenPrevFbo = 0;
    unsigned m_bloomTex[2] = {0, 0}, m_bloomFbo[2] = {0, 0};
    int m_bloomW = 0, m_bloomH = 0;
    void ensureWidthMap(int w, int h);   // colorize()'s map of the bands' widths, at least this large
    void freeWidthMap();
    unsigned m_widthTex[2] = {0, 0}, m_widthFbo[2] = {0, 0};
    int m_widthW = 0, m_widthH = 0;

    bool m_ready = false;
    bool m_paletteFilter = true;
    QString m_renderer;
    int m_memoryMB = 0;
    ColorTarget m_spare;          // keepSpare()'s, of the size below; without an fbo while a picture uses it
    int m_spareW = 0, m_spareH = 0;
    unsigned m_progF = 0, m_progX = 0, m_progColor = 0, m_progDisplay = 0;
    unsigned m_vao = 0;
    unsigned m_mipSampler = 0;    // trilinear, for a picture drawn smaller than it is
    unsigned m_refF = 0, m_refX = 0, m_blaF = 0, m_blaX = 0, m_stats = 0;
    unsigned m_paletteTex = 0;
    int m_refLen = 0;
    bool m_refEscaped = false;
    std::vector<int32_t> m_blaOffset, m_blaCount;
    int m_blaLevels = 0;

    // The pass in progress.
    PassParams m_pass;
    core::KnownInside m_known;    // of its view
    struct { unsigned tex0 = 0, tex1 = 0; int w = 0, h = 0, dx = 0, dy = 0; bool blend = false; } m_reuse;   // tex0 0: none
    std::vector<QRect> m_tiles;   // empty: no pass in progress
    long long m_totalPixels = 0, m_startedPixels = 0;
    unsigned m_passProg = 0;
    // The work goes in rounds of dispatches that each do at most kWorkCap steps at worst (a step: one iteration of one
    // pixel, or one skip ahead over many), so none runs long enough for the graphics driver to reset. A round either
    // starts the pixels of some more tiles or goes on with the unfinished ones, which are kept in a list on the
    // graphics card (two buffers: a round reads one and fills the other). New tiles are started as long as their
    // pixels fit on the list; so the pixels that need many iterations gather there, and the last of them, from the
    // whole picture, run together.
    unsigned m_list[2] = {0, 0}, m_blocks = 0, m_progBoxes = 0;
    int m_listAt = 0;             // the buffer that holds the list
    quint32 m_listCount = 0;      // unfinished pixels on it
    int m_listRounds = 0;         // rounds that went on with them since the last new tiles
    qint64 m_blocksBytes = 0;
    int m_phase = 0;              // 0 every pixel; boxing: 1 big blocks' borders, 2 small ones', 3 the rest, 4 (after 1) all the rest
    size_t m_nextTile = 0;        // the phase's next tile to start (or to mark the blocks of)
    bool m_littleInside = false;  // the last whole picture had next to no inside pixels: no boxing for the next one
    bool m_marking = false;       // between boxing's phases: marking the blocks whose border is all inside
    // The places of the shader's uniforms that change from one dispatch to the next.
    struct { int origin = -1, tileSize = -1, budget = -1, list = -1, listCount = -1, pixelSet = -1, blockBase = -1; } m_loc;

public:
    // Most steps one round may need at worst. Measured on the RTX 4080: 1e10 to 2e11 a second, so a round takes
    // 0.02 to 0.4 s at worst, far under Windows' 2 s driver limit.
    static constexpr double kWorkCap = 4.0e9;
    // Most raw pixels that one dispatch or draw resamples or colors: a larger frame is done in strips.
    static constexpr int kStripPixels = 16 * 1024 * 1024;
    static constexpr int kMaxTile = 128;
    // How many tiles' pixels the list has room for (80 bytes each: two buffers of 42 MB), and how many one round
    // starts at most.
    static constexpr int kListTiles = 32;
    int m_groupTiles = kListTiles;
    void setGroupTilesForTests(int n) { m_groupTiles = std::clamp(n, 1, int(kListTiles)); }
    // Boxing flags per tile: 4 big blocks (64 pixels) and 64 small ones (16 pixels), as the shaders expect.
    static constexpr int kBlocksPerTile = 4 + 64;
    void setChunkForTests(int iterations) { m_chunkOverride = iterations; }   // 0 = normal
    // What one iteration of one pixel costs on this card (ms), of many pixels at once.
    double msPerPixelStep() const { return msPerStep(); }

private:
    int m_chunkOverride = 0;
    int roundSteps(double pixels, double wanted, double sliceMs) const;
    // Until this card's speed is known, a middling card's (m_roundShare corrects it).
    double msPerStep() const { return m_msPerWork > 0 ? m_msPerWork : 1e-7; }
    // The slowest a pixel's step was seen to take lately (ms), fading: sizes each round of dispatches so it takes
    // about the time the caller has, and the screen keeps its 60 pictures a second while a slow picture is computed.
    double m_msPerWork = -1;
    // What a round takes beyond its work (ms): asking the card and waiting for the answer. A tenth of a millisecond on
    // an idle card, several when another program uses it too. Then fewer, longer rounds.
    double m_roundTripMs = 0.1;
    // How long one step of a single pixel takes (ms), measured in rounds of few pixels.
    double m_msPerSerialStep = 1e-3;
    // How much of the estimated work a round gets (1 = all): cut when a round ran longer than the time it was given
    // (the estimate was too low for those pixels), raised again as rounds leave time over.
    double m_roundShare = 1.0;
};

}  // namespace render
