// Decides what to render and when: keeps a reference orbit that fits the view (computed on a worker thread),
// adjusts the iteration limit, and recolors without recomputing when only colors change. While the view moves,
// the pictures already made follow it on the screen (moved, zoomed, turned), and the next one is the sharpest
// that still arrives in time: a pan computes only the edges that come into view, a zoom gets full-resolution
// pictures a few times a second, and a coarse preview is drawn only when nothing on the screen shows the view.
#pragma once

#include "GpuEngine.h"

#include "core/ColorParams.h"
#include "core/Fractal.h"
#include "core/Reference.h"
#include "core/View.h"

#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace render {

struct CoreStatus {
    bool referenceBusy = false;     // a reference orbit is being computed
    int referenceProgress = 0;      // iterations done
    int referenceTarget = 0;
    bool waiting = false;           // nothing can be drawn until the reference is ready
    int maxIterations = 0;          // the limit in use
    bool wideRange = false;         // the extended-range math (deep zooms)
    double lastPassMs = 0;          // graphics-card time of the last full picture
    int lastPassW = 0, lastPassH = 0;
    bool refining = false;          // a pass is in progress
    bool ahead = false;             // a picture is being computed ahead (the view itself is finished)
    double screenBlur = 1.0;        // how blurred the screen shows the view now (1 = pixel-sharp)
    double progress = 1.0;          // of the pass in progress
    int previewDivisor = 1;         // 1 = full resolution
    quint32 glitchPixels = 0;
    int referenceLength = 0;
    bool referenceEscaped = false;
};

// How zooming is kept seamless. A new picture of the view is the same work wherever it is asked for; what differs is
// what is on the screen meanwhile. Each of these keeps something already computed, so the screen stays sharp while
// the next picture is made:
struct ZoomOptions {
    // The window's pictures keep every anti-aliasing sample as a pixel. Zoomed in up to the anti-aliasing factor
    // (2 x 2: twice), such a picture still shows one computed sample per screen pixel: no new math, no blur.
    bool keepSamples = true;
    // While the view rests, this many pictures are computed ahead, each twice as deep as the one before, around
    // the anchor (the pointer): zooming in there shows them at once. Each costs as much as the view's own picture.
    int aheadLevels = 2;
    // ...and one twice as wide, for zooming out.
    bool behind = true;
    // The pictures left behind are kept (a few): zooming back out along the way in shows them at once.
    bool history = true;
    // A new picture fades in over the ones that show the view already, instead of replacing them at once.
    bool fade = true;
    // A picture shown magnified (a zoom that ran ahead of everything computed) is sharpened meanwhile.
    bool sharpen = true;

    static ZoomOptions classic() { return {false, 0, false, false, false, false}; }
};

class RenderCore {
public:
    explicit RenderCore(GpuEngine& gpu);
    ~RenderCore();
    RenderCore(const RenderCore&) = delete;
    RenderCore& operator=(const RenderCore&) = delete;

    void setFractal(const core::FractalParams& f);
    void setColors(const core::ColorParams& c);
    void setView(const core::View& v);
    // The view on the screen, when it isn't the one set with setView() (that is where a motion is heading): the
    // pictures kept are the ones that show the screen best. setView() sets both.
    void setShownView(const core::View& v) { m_shownView = v; }
    void setZoomOptions(const ZoomOptions& o);
    const ZoomOptions& zoomOptions() const { return m_zoom; }
    // Where a zoom would be aimed (the pointer), in the view's units: the pictures computed ahead are around it.
    void setAnchor(double u, double v);
    // Draws the screen into the bound framebuffer: every kept picture that shows `shown`, the coarsest first and
    // each over the ones before, with the adjustments and effects that belong to the screen. True while a picture
    // is fading in (draw again soon).
    bool drawScreen(const core::View& shown, int w, int h, const QColor& background);
    // How blurred the kept pictures show a view at best (see blurOf).
    double bestBlur(const core::View* shown = nullptr) const;
    // The same for the whole of the view, its edges included: the best of the pictures that cover all of it (the
    // middle may be shown sharper, by a picture computed ahead that doesn't reach the edges).
    double wholeBlur(const core::View& shown) const;
    // Testing: the pictures kept beside picture() and under(), and the full-resolution pictures computed so far.
    int keptPictures() const;
    int picturesComputed() const { return m_picturesComputed; }
    void setOutputSize(int w, int h);
    void setSupersampling(int ss);
    int supersampling() const { return m_ss; }   // the one in use: see fitSamples()
    void setTime(double seconds) { m_time = seconds; }
    const core::View& view() const { return m_view; }

    // Interactive work for one screen refresh. `moving`: the view changes every frame, so previews are drawn.
    // Returns true while more work is waiting (call again on the next frame).
    bool step(double budgetMs, bool moving);
    // The newest finished colors (follow the current view with GpuEngine::display()).
    const ColorTarget& picture() const { return m_picture; }
    // The picture before it, kept for the parts of the screen the newest one doesn't reach (it may be invalid).
    const ColorTarget& under() const { return m_under; }
    // Below 1 while a new counted picture (the Buddhabrot's) fades in over the one before: each view's counts are
    // scaled to its own brightest pixels, so the new one may be brighter or darker, and a jump would flicker.
    // While it is, picture() is drawn last, over under(), with this opacity.
    double topOpacity() const;
    // How blurred picture `t` shows a view (`shown`, or the view being rendered): 1 = pixel for pixel, 4 = each of
    // its pixels 4 across, huge = it doesn't show the view at all. The screen draws the least blurred one last.
    double blurOf(const ColorTarget& t, const core::View* shown = nullptr) const;
    // Whether the vignette, the grain and the bloom are added as the screen is put together (GpuEngine::display,
    // beginScreen, endScreen): the window's pictures don't carry them then. False while a picture does (on a
    // ball, or the Buddhabrot's).
    bool screenEffects() const;
    // The newest picture with every effect in it, as a saved picture has them (thumbnails, tests). False if there
    // is none to make it from: picture() is the one to take then.
    bool pictureWithEffects(ColorTarget& into);
    // The newest finished raw frame (for the autopilot's look at the picture), or null.
    const RawFrame* frontFrame() const { return (m_front >= 0 && m_frames[m_front].complete) ? &m_frames[m_front] : nullptr; }
    CoreStatus status() const;

    // Renders a whole picture now (exports, tests): blocks, computing the reference on this thread if needed.
    // `progress` gets 0..1 and returns false to cancel. A null image on cancel or error.
    QImage renderImage(const core::View& v, int w, int h, int ss, QString* error,
                       const std::function<bool(double)>& progress = {});
    // The same, keeping the raw numbers on the graphics card instead of coloring them (movie keyframes). At most 16384
    // raw pixels a side; the caller sees to it that the card's memory holds them. What `out` holds already is used again
    // where it is large enough; the caller frees it with GpuEngine::freeFrame(). `reuse`: see GpuEngine::startPass().
    bool renderRaw(const core::View& v, int w, int h, int ss, RawFrame* out, QString* error,
                   const std::function<bool(double)>& progress = {}, const Reuse& reuse = {});
    // Whether the colors need a frame's second texture (RawFrame::extras).
    bool colorsNeedExtras() const;
    static constexpr int kMaxRawPixels = 16 * 1024 * 1024;   // of one piece of a picture
    const core::ColorParams& colors() const { return m_colors; }
    double time() const { return m_time; }

    // Computes a reference orbit for the deepest view of a movie now, so every frame of a zoom toward it reuses it.
    bool prepareReference(const core::View& deepest, int w, int h);
    // The iteration limit a finished render asks for (Auto iterations), or 0 when the limit is fine.
    int raisedIterations(const PassStats& s, int maxIt, quint64 pixels, const core::View& v) const;
    // Whether next to nothing escaped of what isn't known to be inside.
    static bool allBlack(const PassStats& s, quint64 pixels);

    // At rest: when the newest picture is less than half a pixel from `v` (the end of a pan), moves `v` onto it, so
    // the picture is shown pixel for pixel instead of computed again. True if `v` changed.
    bool snapToPicture(core::View* v) const;

    // The deepest the current formula can zoom (power 2: practically unlimited; the Buddhabrot kBuddhaMinScale).
    core::FloatExp minimumScale() const;
    static constexpr double kBuddhaMinScale = 5e-4;
    // The plane point of a picture pixel at the current view, at full precision.
    void planePoint(const core::View& v, int w, int h, double px, double py, core::BigFloat* x, core::BigFloat* y) const;
    // Testing: turn the iteration skipping off or on, and force a reference point.
    void setUseBla(bool on) { m_useBla = on; m_dirty = true; }
    void setBoxing(bool on) { m_boxing = on; m_dirty = true; }
    bool useBla() const { return m_useBla; }
    int autoIterations() const { return m_autoIter; }
    // Testing: the Buddhabrot's double precision for zoomed views, and its points drawn by importance.
    bool buddhaWide = true, buddhaImportance = true;
    double lastBuddhaHitsPerPixel = 0;   // of the last Buddhabrot renderImage()
    // The Buddhabrot's picture() has this many pixels of margin around the view on each side (0 for the others).
    int pictureMargin() const;
    // Testing: as if finished pictures had shown that a pixel costs this much.
    void setPixelCostForTests(double ms) { m_msPerPixelFull = ms; m_serialMs = 0; }
    // Testing: renderImage() keeps the raw numbers of its last piece here when this is on.
    bool captureRaw = false;
    std::vector<float> capturedRaw0, capturedRaw1;
    PassStats capturedStats;
    int capturedReferences = 0;   // reference orbits renderImage() computed (glitch retries included)

private:
    struct RefState {
        std::shared_ptr<core::RefOrbit> orbit;
        std::shared_ptr<core::BlaTable> bla;
        core::FractalParams fractal;
        long id = 0;
    };
    struct Job {
        core::OrbitRequest request;
        core::FloatExp dcMax;
        std::shared_ptr<core::RefOrbit> reuseOrbit;   // set: only rebuild the table for it
        core::FractalParams fractal;
    };

    int maxIterationsFor(const core::View& v) const;
    int baseIterations(const core::View& v) const;
    core::FloatExp dcMaxFor(const core::View& v, const core::BigFloat& rx, const core::BigFloat& ry, int w, int h) const;
    // Is the uploaded reference usable for this view (maybe not ideal)? Does it need replacing?
    bool referenceUsable(const core::View& v, int maxIt) const;
    bool referenceWanted(const core::View& v, int maxIt, int w, int h, bool* tableOnly) const;
    void requestReference(const core::View& v, int maxIt, int w, int h, bool tableOnly, const core::BigFloat* atX = nullptr,
                          const core::BigFloat* atY = nullptr);
    void startWorker(Job job);
    bool collectWorker();   // true if a new reference was uploaded
    void stopWorker();
    PassParams passParams(const core::View& v, int outW, int outH, int ss, int maxIt) const;
    // Raises the learned iteration limit when a finished frame asks for it (`pixels`: the ones it computed).
    bool raiseLimit(const RawFrame& f, quint64 pixels);
    // Of a frame that asked for more: whether what it cut off shows (`black`: next to nothing but black).
    bool roughPicture(const RawFrame& f, quint64 pixels, bool* black) const;
    bool afterFullPass(const RawFrame& f);   // true if it raised the limit
    void afterShiftedPass(const RawFrame& f);
    // No picture shows this view, not even a part of it: the view jumped to another place or fractal.
    bool nothingShows(const core::View& shown) const;
    void drawLastPlace(int w, int h, const QColor& background);   // the screen as it was before the jump
    // blurOf(), for pictures drawn down to `least` of their size.
    double blurWithin(const ColorTarget& t, const core::View& v, double least) const;
    void showFrame(const RawFrame& f);   // a finished frame's colors become the newest picture
    // Before a new picture (of view `incoming`, or null): which of the two kept goes (the new one takes its place)
    // and which stays underneath. The one that goes is kept with the others when it may be of use again.
    void makeRoomForPicture(const core::View* incoming = nullptr);
    double layerScore(const ColorTarget& t) const;   // how well it shows the screen's view: lower is better
    // The samples are kept while they take no more than about 40 % of the graphics card's memory: 107 bytes each, in the
    // two raw frames and the pictures kept. (24 million at least, the limit on a card of 6 GB or an unknown one; one of
    // 16 GB has room for 4 x 4 on a whole 2560 x 1440 screen.) Past that the pictures are plain ones, and a zoom is
    // soft until its next picture is there.
    double sampleLimit() const { return std::max(24.0e6, double(m_gpu.memoryMB()) * 1048576.0 * 0.4 / 107.0); }
    bool keepsSamples() const { return m_zoom.keepSamples && double(m_w) * m_h * m_ss * m_ss <= sampleLimit(); }
    // 4 x 4 and 3 x 3 step down, to 2 x 2 at the least, while the window is too large to keep that many samples: a
    // sharp zoom is worth more than the last bit of smoothness.
    void fitSamples();
    Coloring coloring() const { return keepsSamples() ? Coloring::PlainSamples : Coloring::Plain; }
    ScreenLook lookFor(const ColorTarget& t) const;  // what the screen adds to this picture
    // A picture's pixel against a screen pixel at view v: 1 = the same size, 0.5 = two of its pixels per screen pixel.
    double pixelSize(const ColorTarget& t, const core::View& v) const;
    bool showsWhole(const ColorTarget& t, const core::View& v) const;   // the whole of view v lies on it
    std::vector<ColorTarget*> layersFor(const core::View& shown);       // what drawScreen draws, in its order
    // The kept picture to overwrite: an unused one, or the one used longest ago. Null when every one serves a view
    // pictures are computed ahead for.
    ColorTarget* slotForKept();
    struct Ahead { core::View view; int ss = 1; };   // a picture to compute ahead: its view and anti-aliasing
    std::vector<Ahead> aheadViews() const;           // the likeliest first
    bool serves(const ColorTarget& t, const Ahead& target) const;
    void forgetKept();                   // the kept pictures no longer show the fractal or the colors set now
    // Whether a picture kept already shows the whole of `target` as finely as a picture made for it would.
    bool served(const Ahead& target) const;
    // The next picture to compute ahead, if any (false: everything asked for is there, or can't be made now).
    bool nextAhead(Ahead* target, int* maxIt);
    bool aheadStep(double budgetMs, const QElapsedTimer& timer);   // true while it has work
    void recolor(const RawFrame& f);     // the newest picture again, in the colors of now
    core::ColorParams pictureColors() const;   // the colors without the effects that belong to the screen
    bool coversView(const ColorTarget& t) const;   // the picture reaches (nearly) every corner of the view
    void retryGlitches(const RawFrame& f, quint64 pixels);
    // Whether frame f, moved by whole pixels, shows the pass `want` (it differs only in the place and they still
    // overlap), and by how much: new raw pixel (x, y) = f's (x + *dx, y + *dy).
    bool shiftFor(const RawFrame& f, const PassParams& want, int* dx, int* dy) const;
    // One frame's work on a shifted picture. False when the edges would be too slow to keep up (a preview instead).
    bool shiftStep(const RawFrame& front, const PassParams& want, int dx, int dy, double budgetMs, bool moving,
                   const QElapsedTimer& timer);
    QImage renderImpl(const core::View& v, int w, int h, int ss, QString* error,
                      const std::function<bool(double)>& progress, RawFrame* keep, const Reuse& reuse = {});
    // Buddhabrot: a counting renderer instead of the escape-time one.
    BuddhaParams buddhaParams(const core::View& v, int w, int h) const;
    static qint64 buddhaTarget(int w, int h) { return qint64(w) * h * 150; }
    // How far the counting is (1 = done): at least buddhaTarget() orbits, and then until the pixels hold
    // kBuddhaHitsPerPixel orbit points each on average (zoomed in, few orbits reach the view), or 12 times as many
    // orbits went by.
    static constexpr double kBuddhaHitsPerPixel = 1500.0;
    // (w, h: the counted picture; the orbits needed follow the pixels in view, `shownPixels`, or all of them when 0:
    // a margin around the view doesn't slow the pixels in view down, the same orbits reach them.)
    static double buddhaProgress(qint64 orbits, qint64 hits, int w, int h, qint64 shownPixels = 0)
    {
        const double t = shownPixels > 0 ? double(shownPixels) * 150.0 : double(buddhaTarget(w, h));
        const double byHits = double(hits) / (double(w) * double(h) * kBuddhaHitsPerPixel);
        return std::min(double(orbits) / t, std::max(byHits, double(orbits) / (12.0 * t)));
    }
    // The view the window counts for view v (a margin around it) and its size.
    core::View buddhaCountView(const core::View& v, int* w, int* h) const;
    bool buddhaStep(double budgetMs, bool moving);
    void buddhaPilotStep(const BuddhaParams& p, double budgetMs);   // m_buddhaPilot false when the table is set
    QImage renderBuddha(const core::View& v, int w, int h, QString* error, const std::function<bool(double)>& progress);
    BuddhaParams m_buddhaKey;       // what is being counted
    core::View m_buddhaKeyView;     // its view (with the margin)
    core::View m_buddhaAimView;     // the view it was counted for
    qint64 m_buddhaSamples = 0;
    bool m_buddhaActive = false;
    bool m_buddhaShown = false;     // the counts are the picture on the screen (else the one before still is)
    bool m_buddhaPilot = false;     // the pilot run is on
    qint64 m_buddhaPilotOrbits = 0;
    QElapsedTimer m_buddhaClock;    // since the counts started
    QElapsedTimer m_buddhaColorClock;   // since they were last colored
    QElapsedTimer m_topSince;       // since the newest picture went on top

    GpuEngine& m_gpu;
    core::FractalParams m_fractal;
    core::ColorParams m_colors;
    core::View m_view;
    core::View m_shownView;
    core::View m_lastPlace;         // the last view on the screen that a picture showed
    QElapsedTimer m_lostSince;      // since none does (invalid while one does)
    int m_w = 800, m_h = 600, m_ss = 1;
    int m_askedSs = 1;              // setSupersampling()'s
    double m_time = 0;
    bool m_useBla = true;
    bool m_boxing = true;
    bool m_dirty = true;            // the view or formula changed since the last pass started
    bool m_colorsDirty = true;
    QString m_paletteName;
    int m_paletteRevision = -1;

    RefState m_ref;                 // uploaded to the graphics card
    long m_nextRefId = 1;

    // Worker
    std::thread m_thread;
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_jobDone{false};
    std::atomic<int> m_jobProgress{0};
    int m_jobTarget = 0;
    bool m_jobRunning = false;
    Job m_job;
    std::shared_ptr<core::RefOrbit> m_jobOrbit;
    std::shared_ptr<core::BlaTable> m_jobBla;
    bool m_jobOk = false;

    // Frames
    RawFrame m_frames[2];
    int m_front = -1;               // index of the last complete frame, -1 none
    int m_back = 0;                 // the frame being computed
    bool m_passActive = false;
    PassParams m_activePass;
    int m_activeDivisor = 1;
    int m_activeSS = 1;
    bool m_activeShift = false;     // the pass in progress is a shifted one (startShiftedPass)
    long m_reuseFromRefId = 0;      // frames computed with an older reference can't be shifted (another fractal, glitches)
    bool m_activeCover = false;     // the pass in progress is a quick picture for an uncovered rim
    bool m_coverDone = false;       // the last finished pass was one: the next is a real picture
    bool m_stale = false;           // the pictures show another fractal than the one set now
    ColorTarget m_picture, m_under;
    // The other pictures kept: the ones left behind (history) and the ones computed ahead.
    static constexpr int kKept = 6;
    ColorTarget m_kept[kKept];
    ZoomOptions m_zoom;
    double m_anchorU = 0, m_anchorV = 0;
    quint64 m_useCount = 0;         // counts the uses of kept pictures (ColorTarget::usedAt: the newest use)
    bool m_activeAhead = false;     // the pass in progress is a picture computed ahead
    std::vector<core::View> m_aheadFailed;   // views a picture ahead couldn't be made for (not tried again)
    // The iteration limits pictures ahead asked for, each with its view, the newest last. (With only the last one
    // kept, two such views took turns forever: each time one was raised, the other had forgotten its limit.)
    struct AheadLimit { int iterations; core::View view; };
    std::vector<AheadLimit> m_aheadLimits;
    int m_picturesComputed = 0;
    double m_msPerPixelFull = -1;   // the measured cost of a full-resolution pixel, for preview sizing
    double m_serialMs = 0;          // ...and of a picture of next to no pixels: a picture takes both together
    static double pixelCost(const RawFrame& f);   // the first, as frame f shows it
    double m_recentCost[3] = {-1, -1, -1};   // of the last full pictures
    unsigned m_recentCostAt = 0;
    int m_autoIter = 1000;
    double m_autoIterScaleLog2 = 0; // log2 of the scale where m_autoIter was learned
    double m_lastFullMs = 0;
    int m_lastFullW = 0, m_lastFullH = 0;
    quint32 m_lastGlitches = 0;
    int m_glitchRetries = 0;
    bool m_waiting = false;
};

}  // namespace render
