#include "GpuEngine.h"

#include "core/Bloom.h"
#include "core/Tr.h"

#include <QFile>
#include <QOpenGLContext>
#include <QRect>
#include <QSurfaceFormat>
#include <QVector3D>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>

namespace render {

namespace {

constexpr int kZeroE = -1000000000;

QByteArray loadShader(const QString& name)
{
    QFile f(QStringLiteral(":/shaders/") + name);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

int clampExp(int64_t e) { return int(std::clamp<int64_t>(e, -(1 << 29), 1 << 29)); }

}  // namespace

GpuEngine::~GpuEngine() = default;

unsigned GpuEngine::compile(const QString& name, const QByteArray& source, unsigned type, QString* error)
{
    const unsigned s = glCreateShader(type);
    const char* src = source.constData();
    const GLint len = GLint(source.size());
    glShaderSource(s, 1, &src, &len);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        GLint logLen = 0;
        glGetShaderiv(s, GL_INFO_LOG_LENGTH, &logLen);
        QByteArray log(std::max(logLen, 1), '\0');
        glGetShaderInfoLog(s, logLen, nullptr, log.data());
        if (error) *error = T("The shader %1 didn't compile: %2").arg(name, QString::fromUtf8(log).trimmed());
        glDeleteShader(s);
        return 0;
    }
    return s;
}

unsigned GpuEngine::link(std::initializer_list<unsigned> shaders, QString* error)
{
    const unsigned p = glCreateProgram();
    for (unsigned s : shaders) glAttachShader(p, s);
    glLinkProgram(p);
    for (unsigned s : shaders) {
        glDetachShader(p, s);
        glDeleteShader(s);
    }
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        GLint logLen = 0;
        glGetProgramiv(p, GL_INFO_LOG_LENGTH, &logLen);
        QByteArray log(std::max(logLen, 1), '\0');
        glGetProgramInfoLog(p, logLen, nullptr, log.data());
        if (error) *error = T("The shaders didn't link: %1").arg(QString::fromUtf8(log).trimmed());
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

bool GpuEngine::init(QString* error)
{
    if (m_ready) return true;
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx) {
        if (error) *error = T("No OpenGL context is available.");
        return false;
    }
    const QSurfaceFormat f = ctx->format();
    if (ctx->isOpenGLES() || f.version() < qMakePair(4, 3) || !initializeOpenGLFunctions()) {
        if (error)
            *error = T("The graphics driver offers OpenGL %1.%2; the renderer needs OpenGL 4.3 or newer. "
                       "Updating the graphics driver usually fixes this.")
                         .arg(f.majorVersion()).arg(f.minorVersion());
        return false;
    }
    m_renderer = QString::fromLatin1(reinterpret_cast<const char*>(glGetString(GL_RENDERER)));
    GLint kb[4] = {0, 0, 0, 0};
    if (ctx->hasExtension("GL_NVX_gpu_memory_info")) glGetIntegerv(0x9047, kb);   // the card's own memory
    else if (ctx->hasExtension("GL_ATI_meminfo")) glGetIntegerv(0x87FC, kb);      // what is free for textures now
    glGetError();
    m_memoryMB = std::max(0, kb[0] / 1024);
    const QByteArray head = "#version 430 core\n";
    const QByteArray iter = loadShader(QStringLiteral("iterate.comp"));
    const QByteArray vert = loadShader(QStringLiteral("fullscreen.vert"));
    const QByteArray color = loadShader(QStringLiteral("colorize.frag"));
    const QByteArray disp = loadShader(QStringLiteral("display.frag"));
    const QByteArray bloomSrc = loadShader(QStringLiteral("bloom.frag"));
    const QByteArray sphereSrc = loadShader(QStringLiteral("sphere.frag"));
    if (iter.isEmpty() || vert.isEmpty() || color.isEmpty() || disp.isEmpty() || bloomSrc.isEmpty() || sphereSrc.isEmpty()) {
        if (error) *error = T("The shader files are missing from the program.");
        return false;
    }
    QString err;
    unsigned s = compile(QStringLiteral("iterate (single)"), head + iter, GL_COMPUTE_SHADER, &err);
    m_progF = s ? link({s}, &err) : 0;
    s = m_progF ? compile(QStringLiteral("iterate (wide)"), head + "#define TIER_X\n" + iter, GL_COMPUTE_SHADER, &err) : 0;
    m_progX = s ? link({s}, &err) : 0;
    if (m_progX) {
        const QByteArray boxes = loadShader(QStringLiteral("boxes.comp"));
        s = boxes.isEmpty() ? 0 : compile(QStringLiteral("boxes"), head + boxes, GL_COMPUTE_SHADER, &err);
        m_progBoxes = s ? link({s}, &err) : 0;
        if (!m_progBoxes) m_progX = 0;   // reports the error below
    }
    if (m_progX) {
        const unsigned v = compile(QStringLiteral("fullscreen"), head + vert, GL_VERTEX_SHADER, &err);
        const unsigned c = v ? compile(QStringLiteral("colorize"), head + color, GL_FRAGMENT_SHADER, &err) : 0;
        m_progColor = c ? link({v, c}, &err) : 0;
    }
    if (m_progColor) {
        const unsigned v = compile(QStringLiteral("fullscreen"), head + vert, GL_VERTEX_SHADER, &err);
        const unsigned d = v ? compile(QStringLiteral("display"), head + disp, GL_FRAGMENT_SHADER, &err) : 0;
        m_progDisplay = d ? link({v, d}, &err) : 0;
    }
    if (m_progDisplay) {
        const unsigned v = compile(QStringLiteral("fullscreen"), head + vert, GL_VERTEX_SHADER, &err);
        const unsigned b = v ? compile(QStringLiteral("bloom"), head + bloomSrc, GL_FRAGMENT_SHADER, &err) : 0;
        m_progBloom = b ? link({v, b}, &err) : 0;
        if (m_progBloom) {
            const unsigned v2 = compile(QStringLiteral("fullscreen"), head + vert, GL_VERTEX_SHADER, &err);
            const unsigned sp = v2 ? compile(QStringLiteral("sphere"), head + sphereSrc, GL_FRAGMENT_SHADER, &err) : 0;
            m_progSphere = sp ? link({v2, sp}, &err) : 0;
        }
        if (m_progSphere) {
            const unsigned rs = compile(QStringLiteral("resample"), head + loadShader(QStringLiteral("resample.comp")),
                                        GL_COMPUTE_SHADER, &err);
            m_progResample = rs ? link({rs}, &err) : 0;
        }
        if (m_progResample) {
            const unsigned bc = compile(QStringLiteral("buddha"), head + loadShader(QStringLiteral("buddha.comp")),
                                        GL_COMPUTE_SHADER, &err);
            m_progBuddha = bc ? link({bc}, &err) : 0;
            if (m_progBuddha) {
                // Double precision for zoomed views; without it (an unusual driver) single precision is used.
                QString dErr;
                const unsigned bd = compile(QStringLiteral("buddha (double)"),
                                            head + "#define BUDDHA_DOUBLE\n" + loadShader(QStringLiteral("buddha.comp")),
                                            GL_COMPUTE_SHADER, &dErr);
                m_progBuddhaD = bd ? link({bd}, &dErr) : 0;
            }
        }
        if (m_progBuddha) {
            const unsigned v3 = compile(QStringLiteral("fullscreen"), head + vert, GL_VERTEX_SHADER, &err);
            const unsigned bf = v3 ? compile(QStringLiteral("buddha colors"), head + loadShader(QStringLiteral("buddha.frag")),
                                             GL_FRAGMENT_SHADER, &err) : 0;
            m_progBuddhaColor = bf ? link({v3, bf}, &err) : 0;
        }
        if (!m_progBloom || !m_progSphere || !m_progResample || !m_progBuddha || !m_progBuddhaColor) {
            glDeleteProgram(m_progDisplay);
            m_progDisplay = 0;
        }
    }
    if (!m_progDisplay) {
        if (error) *error = err;
        release();
        return false;
    }
    glGenVertexArrays(1, &m_vao);
    unsigned bufs[5];
    glGenBuffers(5, bufs);
    m_refF = bufs[0];
    m_refX = bufs[1];
    m_blaF = bufs[2];
    m_blaX = bufs[3];
    m_stats = bufs[4];
    // Empty buffers still need storage to be bound.
    const float zero[8] = {};
    for (unsigned b : bufs) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), zero, GL_DYNAMIC_DRAW);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glGenTextures(1, &m_paletteTex);
    glBindTexture(GL_TEXTURE_2D, m_paletteTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    const quint32 gray[2] = {0xFF000000u, 0xFFFFFFFFu};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, gray);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_ready = true;
    return true;
}

void GpuEngine::release()
{
    if (!QOpenGLContext::currentContext()) return;
    for (unsigned* p : {&m_progF, &m_progX, &m_progColor, &m_progDisplay, &m_progBloom, &m_progSphere, &m_progResample,
                        &m_progBuddha, &m_progBuddhaD, &m_progBuddhaColor})
        if (*p) { glDeleteProgram(*p); *p = 0; }
    for (unsigned* b : {&m_buddhaHist, &m_buddhaMax, &m_buddhaCells, &m_buddhaTally})
        if (*b) { glDeleteBuffers(1, b); *b = 0; }
    m_buddhaW = m_buddhaH = 0;
    m_buddhaUseCells = false;
    if (m_mipSampler) { glDeleteSamplers(1, &m_mipSampler); m_mipSampler = 0; }
    freeTarget(m_scratch);
    freeTarget(m_screen);
    keepSpare(0, 0);
    for (int i = 0; i < 2; ++i) {
        if (m_bloomFbo[i]) { glDeleteFramebuffers(1, &m_bloomFbo[i]); m_bloomFbo[i] = 0; }
        if (m_bloomTex[i]) { glDeleteTextures(1, &m_bloomTex[i]); m_bloomTex[i] = 0; }
    }
    m_bloomW = m_bloomH = 0;
    freeWidthMap();
    m_widthW = m_widthH = 0;
    if (m_progBoxes) { glDeleteProgram(m_progBoxes); m_progBoxes = 0; }
    for (unsigned* b : {&m_refF, &m_refX, &m_blaF, &m_blaX, &m_stats, &m_list[0], &m_list[1], &m_blocks})
        if (*b) { glDeleteBuffers(1, b); *b = 0; }
    m_blocksBytes = 0;
    m_tiles.clear();
    if (m_vao) { glDeleteVertexArrays(1, &m_vao); m_vao = 0; }
    if (m_paletteTex) { glDeleteTextures(1, &m_paletteTex); m_paletteTex = 0; }
    m_ready = false;
    m_refLen = 0;
}

void GpuEngine::uploadReference(const core::RefOrbit& orbit, const core::BlaTable& bla)
{
    auto upload = [this](unsigned buf, const void* data, size_t bytes) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buf);
        if (bytes == 0) {
            const float zero[8] = {};
            glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), zero, GL_STATIC_DRAW);
        } else {
            glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(bytes), data, GL_STATIC_DRAW);
        }
    };
    upload(m_refF, orbit.gpuF.data(), orbit.gpuF.size() * sizeof(core::GpuRefF));
    upload(m_refX, orbit.gpuX.data(), orbit.gpuX.size() * sizeof(core::GpuRefX));
    upload(m_blaF, bla.gpuF.data(), bla.gpuF.size() * sizeof(core::GpuBlaF));
    upload(m_blaX, bla.gpuX.data(), bla.gpuX.size() * sizeof(core::GpuBlaX));
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    m_refLen = orbit.length;
    m_refEscaped = orbit.escaped;
    m_blaOffset = bla.offset;
    m_blaCount = bla.count;
    m_blaLevels = std::min(bla.levels, 32);
}

void GpuEngine::ensureFrameTextures(RawFrame& f, int w, int h, bool extras)
{
    if (f.tex0 && f.allocW >= w && f.allocH >= h && (f.extras || !extras)) return;
    freeFrame(f);
    const int aw = std::max(w, 1), ah = std::max(h, 1);
    unsigned t[2];
    glGenTextures(2, t);
    for (unsigned tex : t) {
        const bool whole = tex == t[0] || extras;   // (what a shader stores outside a texture is dropped)
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, whole ? aw : 1, whole ? ah : 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    f.tex0 = t[0];
    f.tex1 = t[1];
    f.allocW = aw;
    f.allocH = ah;
    f.extras = extras;
}

bool GpuEngine::resample(const RawFrame& key, const RawFrame* fine, const core::View& frameView, int outW, int outH, int ss,
                         RawFrame& out)
{
    if (!m_ready || !key.tex0 || key.rawW < 2 || key.rawH < 2) return false;
    if (fine && (!fine->tex0 || fine->rawW < 2 || fine->rawH < 2)) fine = nullptr;
    ss = std::max(1, ss);
    const int rw = std::max(1, outW) * ss, rh = std::max(1, outH) * ss;
    // Frame view units to a keyframe's view units: w = s R(a) q + T.
    struct Map { double s = 1, a = 0; std::complex<double> d; };
    auto mapTo = [&](const RawFrame& k) {
        Map m;
        m.s = (frameView.scale / k.view.scale).toDouble();
        m.a = frameView.angle - k.view.angle;
        const core::ComplexExp off = frameView.centerOffsetFrom(k.view.cx, k.view.cy) * (core::FloatExp(1.0) / k.view.scale);
        m.d = off.toComplex() * std::polar(1.0, -k.view.angle);
        return m;
    };
    auto usable = [](const Map& m) { return std::isfinite(m.s) && std::isfinite(m.d.real()) && std::isfinite(m.d.imag()); };
    const Map whole = mapTo(key), inner = fine ? mapTo(*fine) : Map();
    if (!usable(whole)) return false;
    if (fine && !usable(inner)) fine = nullptr;
    ensureFrameTextures(out, rw, rh, key.extras);
    out.view = frameView;
    out.pass = key.pass;
    out.pass.view = frameView;
    out.pass.outW = outW;
    out.pass.outH = outH;
    out.pass.ss = ss;
    out.ss = ss;
    out.outW = outW;
    out.outH = outH;
    out.rawW = rw;
    out.rawH = rh;
    out.maxIterations = key.maxIterations;
    out.stats = key.stats;
    out.complete = true;
    glUseProgram(m_progResample);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progResample, n); };
    glBindImageTexture(0, out.tex0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, out.tex1, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glUniform2i(loc("uSize"), rw, rh);
    glUniform1i(loc("uFine"), fine ? 1 : 0);
    // The finer keyframe takes over within an eighth of its height from its edge: a line there would show.
    glUniform1f(loc("uBand"), fine ? float(fine->rawH) / 8.0f : 1.0f);
    for (int i = 0; i < 2; ++i) {
        const RawFrame& k = i && fine ? *fine : key;
        const Map& m = i && fine ? inner : whole;
        auto at = [&](const char* n) { return loc((QByteArray(n) + (i ? "[1]" : "[0]")).constData()); };
        glActiveTexture(GLenum(GL_TEXTURE0 + 2 * i));
        glBindTexture(GL_TEXTURE_2D, k.tex0);
        glActiveTexture(GLenum(GL_TEXTURE1 + 2 * i));
        glBindTexture(GL_TEXTURE_2D, secondTexture(k));
        glUniform1i(loc(i ? "uFine0" : "uKey0"), 2 * i);
        glUniform1i(loc(i ? "uFine1" : "uKey1"), 2 * i + 1);
        glUniform2i(at("uKeySize"), k.rawW, k.rawH);
        glUniform2f(at("uM"), float(m.s * std::cos(m.a)), float(m.s * std::sin(m.a)));
        glUniform2f(at("uT"), float(m.d.real()), float(m.d.imag()));
        glUniform1f(at("uDeScale"), float(m.s * double(k.rawH) / double(rh)));
        glUniform2f(at("uNormalRot"), float(std::cos(-m.a)), float(std::sin(-m.a)));
    }
    // A very large frame in strips, so that no dispatch comes near the driver's time limit on a slow card.
    const int strip = std::max(8, int(kStripPixels / rw) / 8 * 8);
    for (int y = 0; y < rh; y += strip) {
        glUniform1i(loc("uTop"), y);
        glDispatchCompute(GLuint((rw + 7) / 8), GLuint((std::min(strip, rh - y) + 7) / 8), 1);
    }
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    for (int unit : {3, 2, 1, 0}) {
        glActiveTexture(GLenum(GL_TEXTURE0 + unit));
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glUseProgram(0);
    return true;
}

void GpuEngine::buddhaReset(int w, int h)
{
    w = std::max(w, 1);
    h = std::max(h, 1);
    if (!m_buddhaHist) glGenBuffers(1, &m_buddhaHist);
    if (!m_buddhaMax) glGenBuffers(1, &m_buddhaMax);
    const quint32 zero = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaHist);
    if (w != m_buddhaW || h != m_buddhaH) {
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(w) * h * 3 * 4, nullptr, GL_DYNAMIC_COPY);
        m_buddhaW = w;
        m_buddhaH = h;
    }
    glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaMax);
    const std::vector<quint32> zeros(kBuddhaStatsWords, 0);
    glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(zeros.size()) * 4, zeros.data(), GL_DYNAMIC_COPY);
    m_buddhaHits = 0;
    // The pilot's tally, zeroed; points are drawn evenly until buddhaSetCells() gives a table.
    const int cells = kBuddhaGrid * kBuddhaGrid;
    if (!m_buddhaTally) {
        glGenBuffers(1, &m_buddhaTally);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaTally);
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(cells) * 4, nullptr, GL_DYNAMIC_COPY);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaTally);
    glClearBufferData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    if (!m_buddhaCells) {
        glGenBuffers(1, &m_buddhaCells);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaCells);
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(cells) * 16, nullptr, GL_DYNAMIC_DRAW);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    m_buddhaUseCells = false;
    m_buddhaPilotBase = 0;
}

std::vector<quint32> GpuEngine::buddhaPilotTally()
{
    std::vector<quint32> out(size_t(kBuddhaGrid) * kBuddhaGrid, 0);
    if (!m_ready || !m_buddhaTally) return out;
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaTally);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(out.size()) * 4, out.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    return out;
}

void GpuEngine::buddhaSetCells(const std::vector<float>& cells)
{
    if (!m_ready || !m_buddhaCells) return;
    m_buddhaUseCells = cells.size() == size_t(kBuddhaGrid) * kBuddhaGrid * 4;
    if (!m_buddhaUseCells) return;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaCells);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, GLsizeiptr(cells.size()) * 4, cells.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

qint64 GpuEngine::buddhaAccumulate(const BuddhaParams& p, double budgetMs, bool pilot)
{
    if (!m_ready || !m_buddhaHist || p.w != m_buddhaW || p.h != m_buddhaH) return 0;
    const bool wide = p.wide && m_progBuddhaD;
    const unsigned prog = wide ? m_progBuddhaD : m_progBuddha;
    const int maxLimit = std::max({p.limits[0], p.limits[1], p.limits[2], 1});
    // At worst every orbit runs the limit twice: keep one dispatch under the same work cap as the main renderer
    // (an iteration in double precision costs many in single precision)...
    const qint64 capByWork = std::clamp<qint64>(qint64(kWorkCap / 4.0 / (2.0 * maxLimit) / (wide ? 48.0 : 1.0)) / 64 * 64,
                                                1024, 1 << 22);
    // ...and no bigger than fits the time the caller has, from what an orbit took lately (orbits drawn where they
    // reach a zoomed view are long ones, and double precision is slower: the time is measured, not guessed).
    double& msPerOrbit = m_buddhaMsPerOrbit[wide ? 1 : 0];
    auto dispatchSize = [&](double ms) {
        const double n = msPerOrbit > 0 ? ms / msPerOrbit : 4096.0;
        return std::clamp<qint64>(qint64(n) / 64 * 64, 1024, capByWork);
    };
    glUseProgram(prog);
    auto loc = [&](const char* n) { return glGetUniformLocation(prog, n); };
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_buddhaHist);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, m_buddhaMax);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, m_buddhaCells);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, m_buddhaTally);
    glUniform2i(loc("uSize"), p.w, p.h);
    if (wide) {
        glUniform2d(loc("uCenter"), p.cx, p.cy);
        glUniform1d(loc("uInvScale"), 1.0 / p.scale);
    } else {
        glUniform2f(loc("uCenter"), float(p.cx), float(p.cy));
        glUniform1f(loc("uInvScale"), float(1.0 / p.scale));
    }
    const int mode = pilot ? 2 : (m_buddhaUseCells ? 1 : 0);
    glUniform1i(loc("uMode"), mode);
    glUniform2i(loc("uGrid"), kBuddhaGrid, kBuddhaGrid);
    glUniform2f(loc("uRot"), float(std::cos(-p.angle)), float(std::sin(-p.angle)));
    glUniform3i(loc("uLimits"), p.limits[0], p.limits[1], p.limits[2]);
    glUniform1i(loc("uMaxLimit"), maxLimit);
    glUniform1i(loc("uMinIter"), p.minIter);
    glUniform1i(loc("uFormula"), p.formula);
    glUniform1i(loc("uPower"), p.power);
    glUniform2f(loc("uBoxMin"), float(p.boxX), float(p.boxY));
    glUniform2f(loc("uBoxSize"), float(p.boxW), float(p.boxH));
    glUniform1i(loc("uSkipBulbs"), p.formula == 0 && p.power == 2 ? 1 : 0);
    QElapsedTimer t;
    t.start();
    qint64 done = 0;
    do {
        const double left = std::max(1.0, budgetMs * 0.8 - double(t.nsecsElapsed()) / 1e6);
        const qint64 n = dispatchSize(left);
        glUniform1ui(loc("uSeed"), m_buddhaSeed++ * 0x9E3779B9u);
        glUniform1ui(loc("uPilotBase"), m_buddhaPilotBase);
        QElapsedTimer d;
        d.start();
        glDispatchCompute(GLuint(n / 64), 1, 1);
        glFinish();
        const double ms = double(d.nsecsElapsed()) / 1e6;
        const double per = ms / double(n);
        msPerOrbit = msPerOrbit < 0 ? per : 0.6 * msPerOrbit + 0.4 * per;
        if (pilot) m_buddhaPilotBase += quint32(n);
        done += n;
    } while (t.nsecsElapsed() / 1e6 < budgetMs * 0.8);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    glUseProgram(0);
    // The orbit points that landed in the view: read and zeroed every call, so the 32-bit counter never overflows.
    if (!pilot) {
        quint32 hits = 0;
        const quint32 zero = 0;
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaMax);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 3 * 4, 4, &hits);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 3 * 4, 4, &zero);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        m_buddhaHits += hits;
    }
    return done;
}

QVector3D GpuEngine::buddhaNorms(const BuddhaParams& p)
{
    // A histogram of the counts on the graphics card (bins of an eighth of a doubling), then the count that only
    // kTopShare of the lit pixels exceed, per channel. The brightest pixel alone would be a poor scale: a rare
    // orbit with a large weight can set it, and the brightness would jump whenever one does.
    constexpr double kTopShare = 0.0005;
    const quint32 zero = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaMax);
    glClearBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_R32UI, 8 * 4, 768 * 4, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    glUseProgram(m_progBuddha);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progBuddha, n); };
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_buddhaHist);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, m_buddhaMax);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, m_buddhaCells);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, m_buddhaTally);
    glUniform2i(loc("uSize"), p.w, p.h);
    glUniform1i(loc("uMode"), 3);
    glDispatchCompute(GLuint((qint64(p.w) * p.h + 63) / 64), 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glUseProgram(0);
    std::vector<quint32> bins(768);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_buddhaMax);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 8 * 4, 768 * 4, bins.data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    float norm[3] = {1, 1, 1};
    for (int ch = 0; ch < 3; ++ch) {
        qint64 lit = 0;
        for (int b = 0; b < 256; ++b) lit += bins[size_t(ch * 256 + b)];
        const double above = std::max(1.0, double(lit) * kTopShare);
        double seen = 0;
        for (int b = 255; b >= 0; --b) {
            seen += bins[size_t(ch * 256 + b)];
            if (seen >= above) {
                // The top of the bin, twice over: about where the brightest pixel used to set it, so the pictures
                // keep their look (a few of the brightest pixels are as bright as can be).
                norm[ch] = float(2.0 * std::exp2((b + 1) / 8.0));
                break;
            }
        }
    }
    return QVector3D(norm[0], norm[1], norm[2]);
}

void GpuEngine::buddhaColorize(const BuddhaParams& p, const core::ColorParams& c, ColorTarget& target)
{
    if (!m_ready || !m_buddhaHist || p.w != m_buddhaW || p.h != m_buddhaH) return;
    const QVector3D norms = buddhaNorms(p);
    ensureTarget(target, p.w, p.h);
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glViewport(0, 0, target.w, target.h);
    glDisable(GL_BLEND);
    glUseProgram(m_progBuddhaColor);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progBuddhaColor, n); };
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_buddhaHist);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, m_buddhaMax);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_paletteTex);
    glUniform1i(loc("uPalette"), 0);
    glUniform2i(loc("uSize"), p.w, p.h);
    glUniform1i(loc("uNebula"), c.buddhaNebula ? 1 : 0);
    glUniform1f(loc("uExposure"), float(c.buddhaExposure));
    glUniform1f(loc("uGamma"), float(c.buddhaGamma));
    glUniform1f(loc("uDensity"), float(c.density));
    glUniform1f(loc("uOffset"), float(c.offset));
    glUniform3f(loc("uBg"), float(c.interiorColor.redF()), float(c.interiorColor.greenF()), float(c.interiorColor.blueF()));
    glUniform1f(loc("uVignette"), float(c.vignette));
    glUniform1f(loc("uGrain"), float(c.grain));
    glUniform3f(loc("uNorm"), norms.x(), norms.y(), norms.z());
    glBindVertexArray(m_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    if (c.sphereSize > 0) sphere(target, c);
    if (c.bloom > 0) bloom(target, c);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    target.valid = true;
    target.fixed = c.sphereSize > 0;
    target.samples = 1;
    target.plain = false;
    target.ss = 1;
}

void GpuEngine::freeFrame(RawFrame& f)
{
    if (f.tex0 && QOpenGLContext::currentContext()) {
        unsigned t[2] = {f.tex0, f.tex1};
        glDeleteTextures(2, t);
    }
    f.tex0 = f.tex1 = 0;
    f.allocW = f.allocH = 0;
    f.complete = false;
}

void GpuEngine::beginFrame(RawFrame& frame, const PassParams& p)
{
    m_pass = p;
    frame.view = p.view;
    frame.pass = p;
    frame.ss = std::max(1, p.ss);
    frame.outW = std::max(1, p.outW);
    frame.outH = std::max(1, p.outH);
    frame.rawW = frame.outW * frame.ss;
    frame.rawH = frame.outH * frame.ss;
    frame.complete = false;
    frame.stats = PassStats();
    frame.gpuMs = frame.serialMs = 0;
    frame.maxIterations = p.maxIterations;
    frame.shifted = false;
    frame.computedPixels = 0;
    frame.rounds = 0;
    frame.worstRoundMs = 0;
    ensureFrameTextures(frame, frame.rawW, frame.rawH, p.extras);
    m_reuse = {};
    if (knownInside(p)) m_known = core::KnownInside(p.view);

    const PassStats zero;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_stats);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), &zero, GL_DYNAMIC_READ);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    m_passProg = p.wideRange ? m_progX : m_progF;
}

void GpuEngine::queueTiles(const QList<QRect>& areas)
{
    // Tiles of at most kMaxTile on a side, row by row: neighbors need about as many iterations and run together.
    m_tiles.clear();
    m_totalPixels = 0;
    for (const QRect& a : areas) {
        if (a.isEmpty()) continue;
        m_totalPixels += qint64(a.width()) * a.height();
        for (int y = a.top(); y <= a.bottom(); y += kMaxTile)
            for (int x = a.left(); x <= a.right(); x += kMaxTile)
                m_tiles.push_back(QRect(x, y, std::min(kMaxTile, a.right() + 1 - x), std::min(kMaxTile, a.bottom() + 1 - y)));
    }
    m_startedPixels = 0;
    m_nextTile = 0;
    m_listCount = 0;
    m_listRounds = 0;
    m_marking = false;
    m_phase = m_pass.boxing && !m_littleInside ? 1 : 0;
}

void GpuEngine::ensurePassBuffers()
{
    if (!m_list[0]) {
        glGenBuffers(2, m_list);
        for (unsigned b : m_list) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
            glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(kListTiles) * kMaxTile * kMaxTile * 5 * 16, nullptr, GL_DYNAMIC_COPY);
        }
        glGenBuffers(1, &m_blocks);
    }
    const qint64 bytes = qint64(m_pass.boxing ? std::max<size_t>(m_tiles.size(), 1) : 1) * kBlocksPerTile * 4;
    if (bytes > m_blocksBytes) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_blocks);
        glBufferData(GL_SHADER_STORAGE_BUFFER, GLsizeiptr(bytes), nullptr, GL_DYNAMIC_COPY);
        m_blocksBytes = bytes;
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
}

qint64 GpuEngine::phasePixels(const QRect& tile, int phase)
{
    const qint64 all = qint64(tile.width()) * tile.height();
    if (phase == 0) return all;
    // The pixels on the borders of the tile's blocks of this size (iterate.comp's onBlockBorder).
    auto borders = [&](int size) {
        auto lines = [size](int length) {
            const int rest = length % size;
            return length / size * 2 + std::min(rest, 2);
        };
        return all - qint64(tile.width() - lines(tile.width())) * (tile.height() - lines(tile.height()));
    };
    switch (phase) {
    case 1: return borders(64);
    case 2: return borders(16) - borders(64);
    case 3: return all - borders(16);
    default: return all - borders(64);
    }
}

void GpuEngine::startPass(RawFrame& frame, const PassParams& p, const Reuse& reuse)
{
    beginFrame(frame, p);
    if (reuse.from && reuse.from->complete && reuse.from->tex0 && (reuse.from->extras || !p.extras)) {
        const RawFrame& f = *reuse.from;
        m_reuse = {f.tex0, secondTexture(f), f.rawW, f.rawH, reuse.dx, reuse.dy, reuse.blend && !p.extras};
    }
    queueTiles({QRect(0, 0, frame.rawW, frame.rawH)});
    frame.computedPixels = m_totalPixels;
}

void GpuEngine::startShiftedPass(RawFrame& frame, const PassParams& p, const RawFrame& from, int dx, int dy)
{
    beginFrame(frame, p);
    const QRect whole(0, 0, frame.rawW, frame.rawH);
    // Where the old pixels land in the new frame.
    const QRect kept = whole & whole.translated(-dx, -dy);
    if (!from.complete || !from.tex0 || from.rawW != frame.rawW || from.rawH != frame.rawH || kept.isEmpty()) {
        queueTiles({whole});
        frame.computedPixels = m_totalPixels;
        return;
    }
    for (unsigned i = 0; i < (from.extras && frame.extras ? 2u : 1u); ++i)
        glCopyImageSubData(i == 0 ? from.tex0 : from.tex1, GL_TEXTURE_2D, 0, kept.x() + dx, kept.y() + dy, 0,
                           i == 0 ? frame.tex0 : frame.tex1, GL_TEXTURE_2D, 0, kept.x(), kept.y(), 0, kept.width(),
                           kept.height(), 1);
    // The uncovered rest: whole rows above or below the kept part, then the columns beside it.
    QList<QRect> rest;
    rest << QRect(0, 0, frame.rawW, kept.top())
         << QRect(0, kept.bottom() + 1, frame.rawW, frame.rawH - 1 - kept.bottom())
         << QRect(0, kept.top(), kept.left(), kept.height())
         << QRect(kept.right() + 1, kept.top(), frame.rawW - 1 - kept.right(), kept.height());
    queueTiles(rest);
    frame.shifted = true;
    frame.computedPixels = m_totalPixels;
}

double GpuEngine::passProgress() const
{
    if (m_totalPixels <= 0 || m_tiles.empty()) return 1.0;
    return double(m_startedPixels - qint64(m_listCount)) / double(m_totalPixels);
}

void GpuEngine::bindPassUniforms()
{
    const unsigned prog = m_passProg;
    auto loc = [&](const char* n) { return glGetUniformLocation(prog, n); };
    const PassParams& p = m_pass;
    const int rawW = p.outW * std::max(1, p.ss), rawH = p.outH * std::max(1, p.ss);
    glUniform2i(loc("uSize"), rawW, rawH);
    glUniform1f(loc("uInvHalfH"), float(2.0 / rawH));
    glUniform1f(loc("uHalfH"), float(rawH / 2.0));
    glUniform2f(loc("uRot"), float(std::cos(p.view.angle)), float(std::sin(p.view.angle)));
    glUniform2f(loc("uJitter"), 0.f, 0.f);
    glUniform1f(loc("uScaleM"), float(p.view.scale.m));
    glUniform1i(loc("uScaleE"), clampExp(p.view.scale.e));
    if (p.offset.isZero()) {
        glUniform2f(loc("uOffM"), 0.f, 0.f);
        glUniform1i(loc("uOffE"), kZeroE);
    } else {
        glUniform2f(loc("uOffM"), float(p.offset.x), float(p.offset.y));
        glUniform1i(loc("uOffE"), clampExp(p.offset.e));
    }
    glUniform1i(loc("uMaxIter"), p.maxIterations);
    glUniform1f(loc("uBailout2"), float(p.escapeRadius * p.escapeRadius));
    glUniform1f(loc("uLogBailout"), float(std::log(p.escapeRadius)));
    glUniform1i(loc("uRefLen"), m_refLen);
    glUniform1i(loc("uRefEscaped"), m_refEscaped ? 1 : 0);
    glUniform1i(loc("uPower"), p.power);
    glUniform1i(loc("uFormula"), p.formula);
    glUniform1i(loc("uJulia"), p.julia ? 1 : 0);
    const int levels = (p.useBla && p.power == 2 && p.formula == 0) ? m_blaLevels : 0;
    glUniform1i(loc("uBlaLevels"), levels);
    if (levels > 0) {
        glUniform1iv(loc("uBlaOffset"), levels, m_blaOffset.data());
        glUniform1iv(loc("uBlaCount"), levels, m_blaCount.data());
    }
    glUniform1i(loc("uStripe"), p.stripes ? 1 : 0);
    glUniform1f(loc("uStripeDensity"), float(p.stripeDensity));
    glUniform1i(loc("uTrap"), p.trap);
    glUniform2f(loc("uTrapC"), float(p.trapX), float(p.trapY));
    glUniform1f(loc("uTrapR"), float(p.trapSize));
    const core::KnownInside& k = m_known;
    glUniform1i(loc("uKnown"), knownInside(p) ? 1 : 0);
    glUniform3f(loc("uKnownCardioid"), float(k.cardioid), float(k.cardioidX), float(k.cardioidY));
    glUniform3f(loc("uKnownDisk"), float(k.disk), float(k.diskX), float(k.diskY));
    glUniform4f(loc("uKnownAt"), float(k.x), float(k.y), float(k.q), float(k.scale));
    glUniform1i(loc("uReuse"), !m_reuse.tex0 ? 0 : m_reuse.blend ? 2 : 1);
    glUniform1i(loc("uFrom0"), 0);
    glUniform1i(loc("uFrom1"), 1);
    glUniform2i(loc("uFromSize"), m_reuse.w, m_reuse.h);
    glUniform2i(loc("uFromD"), m_reuse.dx, m_reuse.dy);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, m_reuse.tex1);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_reuse.tex0);
    m_loc.origin = loc("uOrigin");
    m_loc.tileSize = loc("uTileSize");
    m_loc.budget = loc("uStepBudget");
    m_loc.list = loc("uList");
    m_loc.listCount = loc("uListCount");
    m_loc.pixelSet = loc("uPixelSet");
    m_loc.blockBase = loc("uBlockBase");
}

int GpuEngine::roundSteps(double pixels, double wanted, double sliceMs) const
{
    if (m_chunkOverride > 0) return m_chunkOverride;
    // A few pixels take as long as many: a step can't start before the one before it is done. So a round counts as at
    // least this many pixels.
    constexpr double kFewPixels = 65536;
    pixels = std::max(pixels, kFewPixels);
    // Worth its round trip.
    wanted = std::max(wanted, m_roundTripMs / (msPerStep() * pixels));
    // At worst every pixel runs all the steps: keep that under a fixed amount of work, so one dispatch never keeps the
    // graphics card busy long enough for Windows to reset its driver (about 2 s)...
    double n = kWorkCap / pixels;
    // ...and no more than fits the time the caller has for this round, so the screen is never held up: unfinished
    // pixels go on in the next round.
    n = std::min(n, m_roundShare * sliceMs / (msPerStep() * pixels));
    // At least 250 steps a round (fewer would be mostly the cost of asking), less only where rounds of 250 ran over
    // their time or fewer are wanted.
    n = std::max(n, std::max(40.0, 250.0 * m_roundShare));
    return int(std::min({n, wanted, double(std::max(m_pass.maxIterations, 1))}));
}

bool GpuEngine::continuePass(RawFrame& frame, double budgetMs)
{
    if (frame.complete) return true;
    if (!m_ready) return false;
    QElapsedTimer timer;
    timer.start();
    ensurePassBuffers();
    glUseProgram(m_passProg);
    bindPassUniforms();
    glBindImageTexture(0, frame.tex0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindImageTexture(1, frame.tex1, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, m_refF);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, m_refX);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, m_blaF);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, m_blaX);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, m_stats);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, m_blocks);

    // Runs one round's dispatches with this many pixels on the list before it, and says how many are on it after.
    auto round = [&](quint32 before, auto&& dispatches) {
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_stats);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, offsetof(PassStats, unfinished), sizeof(before), &before);
        dispatches();
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        quint32 after = 0;
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, offsetof(PassStats, unfinished), sizeof(after), &after);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
        return after;
    };
    constexpr quint32 kListPixels = quint32(kListTiles) * kMaxTile * kMaxTile;
    // The first steps of new tiles, and of the list's first round after them: enough for most pixels of an easy view,
    // few enough that the ones that are done don't wait long for the others they run together with. (Measured with 64
    // to 1024 on six views.)
    constexpr double kFirstSteps = 128;
    bool didRound = false;
    while (!m_tiles.empty()) {
        const double left = budgetMs - double(timer.nsecsElapsed()) / 1e6;
        if (didRound && left <= 0) break;
        if (m_nextTile >= m_tiles.size() && m_listCount == 0) {
            // Every pixel of the phase is done (or every block marked): on to what comes next.
            m_nextTile = 0;
            if (m_marking) {
                m_marking = false;
                ++m_phase;
            } else if (m_phase == 1 || m_phase == 2) {
                quint32 inside = 0;
                if (m_phase == 1) {
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_stats);
                    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, offsetof(PassStats, inside), sizeof(inside), &inside);
                    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
                }
                // Next to no inside pixels on the big blocks' borders: nothing worth boxing. All the other pixels at
                // once, instead of the small blocks' borders and then the rest.
                if (m_phase == 1 && double(inside) < 0.01 * double(m_startedPixels)) m_phase = 4;
                else m_marking = true;
            } else {
                m_tiles.clear();
            }
            continue;
        }
        didRound = true;
        if (m_marking) {
            // The borders are done: mark the blocks whose border is all inside.
            glUseProgram(m_progBoxes);
            const int origin = glGetUniformLocation(m_progBoxes, "uOrigin"), size = glGetUniformLocation(m_progBoxes, "uTileSize"),
                      base = glGetUniformLocation(m_progBoxes, "uBlockBase");
            glBindImageTexture(0, frame.tex0, 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
            glUniform2i(glGetUniformLocation(m_progBoxes, "uSize"), frame.rawW, frame.rawH);
            glUniform1i(glGetUniformLocation(m_progBoxes, "uLevel"), m_phase);
            for (int i = 0; i < 256 && m_nextTile < m_tiles.size(); ++i, ++m_nextTile) {
                const QRect& r = m_tiles[m_nextTile];
                glUniform2i(origin, r.x(), r.y());
                glUniform2i(size, r.width(), r.height());
                glUniform1i(base, int(m_nextTile) * kBlocksPerTile);
                glDispatchCompute(1, 1, 1);   // at most 64 blocks a level
            }
            glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
            glUseProgram(m_passProg);
            glBindImageTexture(0, frame.tex0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA32F);
            continue;
        }

        QElapsedTimer t;
        t.start();
        const double sliceMs = std::max({1.5, left, m_roundTripMs});
        // New tiles while there is room on the list, as many as fit the time (and are worth a round trip).
        const size_t firstTile = m_nextTile;
        qint64 pixels = 0;
        const double fits = std::min(double(m_groupTiles) * kMaxTile * kMaxTile,
                                     std::max(m_roundShare * sliceMs, m_roundTripMs) / (msPerStep() * kFirstSteps));
        while (m_nextTile < m_tiles.size() && m_nextTile - firstTile < 256) {
            const qint64 more = phasePixels(m_tiles[m_nextTile], m_phase);
            if (qint64(m_listCount) + pixels + more > kListPixels || (pixels > 0 && double(pixels + more) > fits)) break;
            pixels += more;
            ++m_nextTile;
        }
        int budget = 0;
        quint32 unfinished = 0;   // of the round's own pixels
        if (m_nextTile > firstTile) {
            budget = roundSteps(double(pixels), kFirstSteps, sliceMs);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, m_list[m_listAt]);   // behind those already there
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_list[1 - m_listAt]);
            const quint32 after = round(m_listCount, [&] {
                glUniform1i(m_loc.list, 0);
                glUniform1i(m_loc.budget, budget);
                glUniform1i(m_loc.pixelSet, m_phase);
                for (size_t i = firstTile; i < m_nextTile; ++i) {
                    const QRect& r = m_tiles[i];
                    glUniform2i(m_loc.origin, r.x(), r.y());
                    glUniform2i(m_loc.tileSize, r.width(), r.height());
                    glUniform1i(m_loc.blockBase, m_pass.boxing ? int(i) * kBlocksPerTile : 0);
                    glDispatchCompute(GLuint((r.width() + 7) / 8), GLuint((r.height() + 7) / 8), 1);
                }
            });
            unfinished = after - m_listCount;
            m_listCount = after;
            m_listRounds = 0;
            m_startedPixels += pixels;
        } else {
            // On with the unfinished ones, twice as long each time.
            pixels = m_listCount;
            budget = roundSteps(double(pixels), kFirstSteps * double(1 << std::min(m_listRounds, 14)), sliceMs);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, m_list[m_listAt]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, m_list[1 - m_listAt]);
            unfinished = round(0, [&] {
                glUniform1i(m_loc.list, 1);
                glUniform1ui(m_loc.listCount, m_listCount);
                glUniform1i(m_loc.budget, budget);
                glDispatchCompute((m_listCount + 63) / 64, 1, 1);
            });
            m_listCount = unfinished;
            m_listAt = 1 - m_listAt;
            ++m_listRounds;
        }
        const double roundMs = double(t.nsecsElapsed()) / 1e6;
        // A round with next to no work is all round trip (its steps, half a microsecond each, taken off).
        if (pixels < 16384 && budget <= 1024)
            m_roundTripMs = 0.7 * m_roundTripMs + 0.3 * std::clamp(roundMs - 5e-4 * double(budget), 0.05, 5.0);
        // How long one step takes when next to nothing else runs: a pixel's steps come one after the other, so a round
        // takes at least all of them, however few its pixels are.
        if (pixels < 16384 && budget >= 1024 && unfinished > 0) {
            const double per = std::max(0.0, roundMs - m_roundTripMs) / double(budget);
            m_msPerSerialStep = 0.7 * m_msPerSerialStep + 0.3 * std::clamp(per, 1e-4, 1e-2);
        }
        frame.serialMs += std::min(roundMs, m_roundTripMs + m_msPerSerialStep * double(budget));
        const double workMs = std::max(roundMs - m_roundTripMs, 0.2 * roundMs);
        // A round that ran well over its time: the next ones get proportionally less. Rounds with time to spare
        // win it back a step at a time.
        if (workMs > 1.4 * sliceMs && workMs > 3.0) m_roundShare = std::max(0.05, m_roundShare * sliceMs / workMs);
        else if (workMs < 0.7 * sliceMs) m_roundShare = std::min(1.0, m_roundShare * 1.2);
        frame.gpuMs += roundMs;
        ++frame.rounds;
        frame.worstRoundMs = std::max(frame.worstRoundMs, roundMs);
        // The unfinished pixels ran all the round's steps. When they are most of its pixels, and not just a few, its
        // time tells what a pixel's step costs on this card, and so how much fits the next round. (A round where most
        // pixels left early tells nothing: its time is mostly the cost of asking.)
        if (pixels >= 16384 && double(unfinished) >= 0.5 * double(pixels)) {
            const double per = workMs / (double(unfinished) * double(budget));
            m_msPerWork = m_msPerWork < 0 ? per : 0.7 * m_msPerWork + 0.3 * per;
        }
    }
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    if (!m_tiles.empty()) return false;
    m_reuse = {};
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_FETCH_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, m_stats);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(PassStats), &frame.stats);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    // The next picture is most likely a neighbor of this one: with next to nothing black in it, boxing isn't tried.
    if (!frame.shifted) m_littleInside = double(frame.stats.inside) < 0.002 * double(m_totalPixels);
    frame.complete = true;
    return true;
}

void GpuEngine::setPalette(const QVector<quint32>& rgba)
{
    if (!m_ready || rgba.isEmpty()) return;
    glBindTexture(GL_TEXTURE_2D, m_paletteTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, GLsizei(rgba.size()), 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.constData());
    // The averaged smaller copies: colorize.frag takes a color averaged over a pixel's width of the palette from them.
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glBindTexture(GL_TEXTURE_2D, 0);
}

void GpuEngine::ensureTarget(ColorTarget& t, int w, int h)
{
    w = std::max(w, 1);
    h = std::max(h, 1);
    if (t.fbo && t.w == w && t.h == h) return;
    if (t.fbo && !m_spare.fbo && t.w == m_spareW && t.h == m_spareH) std::swap(m_spare, t);
    else freeTarget(t);
    if (m_spare.fbo && w == m_spareW && h == m_spareH) {
        const ColorTarget old = t;
        t = ColorTarget();
        t.fbo = m_spare.fbo;
        t.tex = m_spare.tex;
        t.w = w;
        t.h = h;
        t.usedAt = old.usedAt;
        m_spare = ColorTarget();
        return;
    }
    glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    int levels = 1;   // the smaller copies, for a picture drawn shrunk (display() fills and uses them)
    for (int m = std::max(w, h); m > 1; m >>= 1) ++levels;
    // Half floats: the window's pictures hold colors before the adjustments (contrast and gamma would show the steps
    // of 8 bits) and not cut off at white (highlights are averaged with their neighbors first, as in a saved picture).
    glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA16F, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    glGenFramebuffers(1, &t.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    t.w = w;
    t.h = h;
    t.valid = false;
    t.mips = false;
    t.samples = 1;
    t.plain = false;
}

void GpuEngine::keepSpare(int w, int h)
{
    if (w == m_spareW && h == m_spareH && (m_spare.fbo || w <= 0)) return;
    freeTarget(m_spare);
    m_spareW = m_spareH = 0;
    if (w <= 0 || h <= 0) return;
    ensureTarget(m_spare, w, h);
    // Written once, its smaller copies too: drivers reserve the memory with the first use.
    GLint prev = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    glBindFramebuffer(GL_FRAMEBUFFER, m_spare.fbo);
    const float black[4] = {0, 0, 0, 0};
    glClearBufferfv(GL_COLOR, 0, black);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prev));
    glBindTexture(GL_TEXTURE_2D, m_spare.tex);
    glGenerateMipmap(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    m_spareW = w;
    m_spareH = h;
}

void GpuEngine::freeTarget(ColorTarget& t)
{
    if (QOpenGLContext::currentContext()) {
        if (t.fbo) glDeleteFramebuffers(1, &t.fbo);
        if (t.tex) glDeleteTextures(1, &t.tex);
    }
    t.fbo = t.tex = 0;
    t.w = t.h = 0;
    t.valid = false;
}

void GpuEngine::ensureWidthMap(int w, int h)
{
    if (m_widthTex[0] && m_widthW >= w && m_widthH >= h) return;
    freeWidthMap();
    m_widthW = std::max(w, m_widthW);
    m_widthH = std::max(h, m_widthH);
    glGenTextures(2, m_widthTex);
    glGenFramebuffers(2, m_widthFbo);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, m_widthTex[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG16F, m_widthW, m_widthH);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, m_widthFbo[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_widthTex[i], 0);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void GpuEngine::freeWidthMap()
{
    if (m_widthTex[0]) {
        glDeleteFramebuffers(2, m_widthFbo);
        glDeleteTextures(2, m_widthTex);
    }
    m_widthTex[0] = m_widthTex[1] = m_widthFbo[0] = m_widthFbo[1] = 0;
}

static QVector3D toVec(const QColor& c) { return QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF())); }

void GpuEngine::colorize(const RawFrame& raw, const core::ColorParams& c, double timeSeconds, ColorTarget& target,
                         QSize whole, QPoint origin, Coloring how)
{
    if (!m_ready || !raw.tex0) return;
    const bool onePiece = whole.isEmpty();
    // A ball is made from the finished picture, and a picture in pieces is a saved one: those are always finished.
    if (c.sphereSize > 0 || !onePiece) how = Coloring::Finished;
    const bool plain = how != Coloring::Finished;
    const int down = how == Coloring::PlainSamples ? std::max(1, raw.ss) : 1;
    ensureTarget(target, raw.outW * down, raw.outH * down);
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
    glViewport(0, 0, target.w, target.h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(m_progColor);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progColor, n); };
    auto vec3 = [&](const char* n, const QVector3D& v) { glUniform3f(loc(n), v.x(), v.y(), v.z()); };
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, raw.tex0);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, secondTexture(raw));
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, m_paletteTex);
    glUniform1i(loc("uRaw0"), 0);
    glUniform1i(loc("uRaw1"), 1);
    glUniform1i(loc("uPalette"), 2);
    glUniform1i(loc("uSS"), down > 1 ? 1 : raw.ss);
    glUniform1i(loc("uDown"), down);
    glUniform1i(loc("uPlain"), plain ? 1 : 0);
    glUniform2i(loc("uRawSize"), raw.rawW, raw.rawH);
    glUniform1i(loc("uFilter"), m_paletteFilter ? 1 : 0);
    if (whole.isEmpty()) whole = QSize(raw.outW, raw.outH);
    glUniform2i(loc("uOutSize"), whole.width(), whole.height());
    glUniform2i(loc("uOrigin"), origin.x(), origin.y());
    glUniform1i(loc("uStyle"), c.style);
    glUniform1i(loc("uScale"), c.colorScale);
    glUniform1f(loc("uDensity"), float(c.density));
    const double off = c.offset + c.cycleSpeed * timeSeconds;
    glUniform1f(loc("uOffset"), float(off - std::floor(off)));
    vec3("uSineFreq", QVector3D(float(c.sineFreqR), float(c.sineFreqG), float(c.sineFreqB)));
    vec3("uSinePhase", QVector3D(float(c.sinePhaseR), float(c.sinePhaseG), float(c.sinePhaseB)));
    glUniform1f(loc("uSineBase"), float(c.sineBrightness));
    glUniform1f(loc("uSineHeight"), float(c.sineContrast));
    glUniform1f(loc("uMoireScale"), float(c.moireScale));
    vec3("uMoireTint", toVec(c.moireTint));
    glUniform1f(loc("uLightStrength"), float(c.lightStrength));
    const double a = c.lightAngle * M_PI / 180.0, h = c.lightHeight * M_PI / 180.0;
    vec3("uLightDir", QVector3D(float(std::cos(a) * std::cos(h)), float(std::sin(a) * std::cos(h)), float(std::sin(h))));
    glUniform1f(loc("uRelief"), float(c.relief));
    glUniform1f(loc("uSpecular"), float(c.specular));
    glUniform1f(loc("uEdgeGlow"), float(c.edgeGlow));
    glUniform1f(loc("uEdgeWidth"), float(c.edgeWidth));
    vec3("uEdgeColor", toVec(c.edgeColor));
    glUniform1i(loc("uInterior"), c.interiorStyle);
    vec3("uIn1", toVec(c.interiorColor));
    vec3("uIn2", toVec(c.interiorColor2));
    const bool detail = c.fineDetail != int(core::FineDetail::Averaged) && c.followsEscapeTime();
    glUniform1i(loc("uDetail"), detail ? c.fineDetail : 0);
    glUniform1f(loc("uBandOrigin"), float(c.bandOrigin));
    glUniform1i(loc("uWidths"), 3);
    glUniform1f(loc("uLogPower"), float(std::log(std::max(2, raw.pass.power))));
    // A preview's bands are those of the full picture.
    const int divisor = std::max(1, raw.divisor);
    glUniform1f(loc("uCoarse"), float(divisor / std::max(1.0, whole.height() * divisor / kBandLines)));
    glUniform1i(loc("uStride"), bandStride(whole.height()));
    glUniform1f(loc("uBandWidth"), c.fineDetail == int(core::FineDetail::FineBands) ? 0.25f : 0.09f);
    // A very large frame in strips, so that no draw comes near the driver's time limit on a slow card.
    auto draw = [&](int w, int h) {
        const int strip = std::max(1, int(double(kStripPixels) * h / (double(raw.rawW) * raw.rawH)));
        if (strip < h) glEnable(GL_SCISSOR_TEST);
        for (int y = 0; y < h; y += strip) {
            if (strip < h) glScissor(0, y, w, std::min(strip, h - y));
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
        if (strip < h) glDisable(GL_SCISSOR_TEST);
    };
    if (detail) {
        // How wide the bands are around each pixel, smoothed: it decides how much they slow down there.
        glActiveTexture(GL_TEXTURE3);   // (before ensureWidthMap, which binds its new textures)
        ensureWidthMap(raw.outW, raw.outH);
        glUniform2i(loc("uMapSize"), raw.outW, raw.outH);
        glViewport(0, 0, raw.outW, raw.outH);
        glBindVertexArray(m_vao);
        for (int stage = 1; stage <= 3; ++stage) {
            glBindTexture(GL_TEXTURE_2D, m_widthTex[stage == 2 ? 0 : 1]);
            glBindFramebuffer(GL_FRAMEBUFFER, m_widthFbo[stage == 2 ? 1 : 0]);
            glUniform1i(loc("uStage"), stage);
            draw(raw.outW, raw.outH);
        }
        glBindTexture(GL_TEXTURE_2D, m_widthTex[0]);
        glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
        glViewport(0, 0, target.w, target.h);
    }
    glUniform1i(loc("uStage"), 0);
    glUniform1f(loc("uHue"), float(c.hue * M_PI / 180.0));
    glUniform1f(loc("uSat"), float(c.saturation));
    glUniform1f(loc("uBright"), float(c.brightness));
    glUniform1f(loc("uContrast"), float(c.contrast));
    glUniform1f(loc("uGamma"), float(c.gamma));
    glUniform1f(loc("uVignette"), float(c.vignette));
    glUniform1f(loc("uGrain"), float(c.grain));
    glUniform1f(loc("uSeed"), 0.0f);
    glBindVertexArray(m_vao);
    draw(target.w, target.h);
    glBindVertexArray(0);
    glUseProgram(0);
    for (int unit : {3, 2, 1, 0}) {
        glActiveTexture(GLenum(GL_TEXTURE0 + unit));
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    // A picture drawn in pieces gets its ball and bloom once whole (on the CPU, RenderCore::renderImage).
    if (c.sphereSize > 0 && onePiece) sphere(target, c);
    if (c.bloom > 0 && onePiece && !plain) bloom(target, c);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(prevFbo));
    target.view = raw.view;
    target.valid = true;
    target.fixed = c.sphereSize > 0;
    target.divisor = raw.divisor;
    target.mips = false;   // made when the picture is first drawn shrunk
    target.samples = down;
    target.plain = plain;
    target.ss = std::max(1, raw.ss);
}

void GpuEngine::sphere(ColorTarget& target, const core::ColorParams& c)
{
    ensureTarget(m_scratch, target.w, target.h);
    glBindFramebuffer(GL_FRAMEBUFFER, m_scratch.fbo);
    glViewport(0, 0, target.w, target.h);
    glUseProgram(m_progSphere);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progSphere, n); };
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, target.tex);
    glUniform1i(loc("uSrc"), 0);
    glUniform2i(loc("uSize"), target.w, target.h);
    glUniform1f(loc("uRadius"), float(c.sphereSize * target.h / 2.0));
    const double a = c.lightAngle * M_PI / 180.0, h = c.lightHeight * M_PI / 180.0;
    glUniform3f(loc("uLight"), float(std::cos(a) * std::cos(h)), float(std::sin(a) * std::cos(h)), float(std::sin(h)));
    glUniform1f(loc("uShade"), float(c.sphereShade));
    glUniform1f(loc("uShine"), float(c.sphereShine));
    glUniform3f(loc("uBg"), float(c.sphereBackground.redF()), float(c.sphereBackground.greenF()), float(c.sphereBackground.blueF()));
    glBindVertexArray(m_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_scratch.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.fbo);
    glBlitFramebuffer(0, 0, target.w, target.h, 0, 0, target.w, target.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, target.fbo);
}

void GpuEngine::bloom(ColorTarget& target, const core::ColorParams& c)
{
    const core::BloomPlan p = core::bloomPlan(target.w, target.h, c.bloomSize);
    if (m_bloomW != p.smallW || m_bloomH != p.smallH) {
        for (int i = 0; i < 2; ++i) {
            if (m_bloomFbo[i]) glDeleteFramebuffers(1, &m_bloomFbo[i]);
            if (m_bloomTex[i]) glDeleteTextures(1, &m_bloomTex[i]);
            glGenTextures(1, &m_bloomTex[i]);
            glBindTexture(GL_TEXTURE_2D, m_bloomTex[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, p.smallW, p.smallH);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glGenFramebuffers(1, &m_bloomFbo[i]);
            glBindFramebuffer(GL_FRAMEBUFFER, m_bloomFbo[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_bloomTex[i], 0);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        m_bloomW = p.smallW;
        m_bloomH = p.smallH;
    }
    glUseProgram(m_progBloom);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progBloom, n); };
    glUniform1i(loc("uSrc"), 0);
    glUniform1i(loc("uFactor"), p.factor);
    glUniform1f(loc("uThreshold"), float(c.bloomThreshold));
    glUniform1f(loc("uSigma"), float(p.sigma));
    glUniform1i(loc("uRadius"), p.radius);
    glUniform1f(loc("uStrength"), float(c.bloom));
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(m_vao);
    auto pass = [&](int mode, unsigned src, QSize srcSize, unsigned fbo, QSize outSize, QPoint dir) {
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glViewport(0, 0, outSize.width(), outSize.height());
        glBindTexture(GL_TEXTURE_2D, src);
        glUniform1i(loc("uMode"), mode);
        glUniform2i(loc("uSrcSize"), srcSize.width(), srcSize.height());
        glUniform2i(loc("uDir"), dir.x(), dir.y());
        glDrawArrays(GL_TRIANGLES, 0, 3);
    };
    const QSize full(target.w, target.h), small(p.smallW, p.smallH);
    pass(0, target.tex, full, m_bloomFbo[0], small, {});
    pass(1, m_bloomTex[0], small, m_bloomFbo[1], small, {1, 0});
    pass(1, m_bloomTex[1], small, m_bloomFbo[0], small, {0, 1});
    // Screen blend: picture + glow - picture * glow.
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_COLOR);
    pass(2, m_bloomTex[0], small, target.fbo, full, {});
    glDisable(GL_BLEND);
    glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
}

void GpuEngine::beginScreen(int w, int h)
{
    if (!m_ready) return;
    GLint prev = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
    m_screenPrevFbo = GLuint(prev);
    ensureTarget(m_screen, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, m_screen.fbo);
}

void GpuEngine::endScreen(const core::ColorParams& c)
{
    if (!m_ready || !m_screen.fbo) return;
    if (c.bloom > 0) bloom(m_screen, c);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_screen.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_screenPrevFbo);
    glBlitFramebuffer(0, 0, m_screen.w, m_screen.h, 0, 0, m_screen.w, m_screen.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_FRAMEBUFFER, m_screenPrevFbo);
}

void GpuEngine::display(const ColorTarget& picture, const core::View& cur, int screenW, int screenH, const QColor& bg,
                        bool over, const ScreenLook& look, double opacity, double rim)
{
    if (!m_ready) return;
    glViewport(0, 0, screenW, screenH);
    if (!picture.valid) {
        if (!over) clear(screenW, screenH, bg);
        return;
    }
    // q_old = M q_new + T, with M = (s1 / s0) R(a1 - a0) and T = R(-a0) (c1 - c0) / s0. A ball stays where it is
    // (its picture changes on it with the next render).
    const core::View& old = picture.fixed ? cur : picture.view;
    const double ratio = (cur.scale / old.scale).toDouble();
    const double da = cur.angle - old.angle;
    const core::ComplexExp dcen = cur.centerOffsetFrom(old.cx, old.cy) * (core::FloatExp(1.0) / old.scale);
    std::complex<double> t = dcen.toComplex();
    if (!std::isfinite(t.real()) || !std::isfinite(t.imag()) || std::abs(t) > 1e6) t = {1e6, 1e6};
    const double ca = std::cos(-old.angle), sa = std::sin(-old.angle);
    const double tx = t.real() * ca - t.imag() * sa, ty = t.real() * sa + t.imag() * ca;
    const double r = std::isfinite(ratio) ? std::min(ratio, 1e6) : 1e6;
    const float m[4] = {float(r * std::cos(da)), float(r * std::sin(da)), float(-r * std::sin(da)), float(r * std::cos(da))};
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glUseProgram(m_progDisplay);
    auto loc = [&](const char* n) { return glGetUniformLocation(m_progDisplay, n); };
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, picture.tex);
    // Picture pixels per screen pixel: under 1 the picture is magnified (a sharper filter than bilinear), over 1 it
    // is shrunk (its smaller copies, blended, so fine detail doesn't shimmer as the view moves).
    const double density = r * double(picture.h) / double(std::max(screenH, 1));
    // Exactly a whole number of times smaller and pixel on pixel (a picture that keeps its samples, at rest on its
    // own view): the plain average of each pixel's samples, as a saved picture averages them.
    int box = 0;
    if (!picture.fixed && density > 1.5 && std::fabs(density - std::round(density)) < 1e-6 && std::fabs(da) < 1e-12
        && std::fabs(tx) < 1e-9 && std::fabs(ty) < 1e-9 && std::round(density) <= 8
        && picture.w == int(std::lround(screenW * density)) && picture.h == int(std::lround(screenH * density)))
        box = int(std::round(density));
    const bool sharp = density < 0.97, shrunk = density > 1.03 && box == 0;
    // Does it reach every corner of the screen?
    bool covers = true;
    for (const double sx : {-1.0, 1.0})
        for (const double sy : {-1.0, 1.0}) {
            const double qx = sx * double(screenW) / double(std::max(screenH, 1)), qy = sy;
            const double ox = m[0] * qx + m[2] * qy + tx, oy = m[1] * qx + m[3] * qy + ty;
            if (std::fabs(ox) > double(picture.w) / double(std::max(picture.h, 1)) + 1e-3 || std::fabs(oy) > 1.0 + 1e-3) covers = false;
        }
    const bool around = !over && !covers && !picture.fixed;   // what lies past it is filled from its smaller copies
    if (shrunk || around) {
        if (!picture.mips) {
            glGenerateMipmap(GL_TEXTURE_2D);
            const_cast<ColorTarget&>(picture).mips = true;
        }
        if (!m_mipSampler) {
            glGenSamplers(1, &m_mipSampler);
            glSamplerParameteri(m_mipSampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glSamplerParameteri(m_mipSampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glSamplerParameteri(m_mipSampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glSamplerParameteri(m_mipSampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        glBindSampler(0, m_mipSampler);
    }
    glUniform1i(loc("uImage"), 0);
    glUniform2f(loc("uImageSize"), float(picture.w), float(picture.h));
    glUniform2f(loc("uScreen"), float(screenW), float(screenH));
    glUniformMatrix2fv(loc("uM"), 1, GL_FALSE, m);
    glUniform2f(loc("uT"), float(tx), float(ty));
    glUniform3f(loc("uBackground"), float(bg.redF()), float(bg.greenF()), float(bg.blueF()));
    glUniform1i(loc("uOver"), over ? 1 : 0);
    glUniform1i(loc("uSharp"), sharp ? 1 : 0);
    glUniform1i(loc("uBox"), box);
    // Twice magnified and more: the full strength.
    glUniform1f(loc("uSharpen"), look.sharpen && sharp ? float(std::clamp((1.0 / std::max(density, 1e-6) - 1.0) * 0.9, 0.0, 0.9)) : 0.f);
    glUniform1f(loc("uVignette"), float(look.vignette));
    glUniform1f(loc("uGrain"), float(look.grain));
    glUniform1f(loc("uHue"), float(look.hue * M_PI / 180.0));
    glUniform1f(loc("uSat"), float(look.saturation));
    glUniform1f(loc("uBright"), float(look.brightness));
    glUniform1f(loc("uContrast"), float(look.contrast));
    glUniform1f(loc("uGamma"), float(look.gamma));
    // Over another picture, this one's rim fades out, so no seam shows where the two meet (they differ in
    // sharpness and glow). Not when it covers the whole screen: then nothing of the other one may show through.
    float feather = 0.f;
    if (over) {
        if (!covers) feather = float(rim);
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);   // the screen's own alpha stays
    }
    glUniform1f(loc("uFeather"), feather);
    glUniform1f(loc("uAround"), around ? float(std::max(1.0, std::log2(double(picture.h) / 12.0))) : 0.f);
    glUniform1f(loc("uOpacity"), float(std::clamp(opacity, 0.0, 1.0)));
    glBindVertexArray(m_vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    if (over) glDisable(GL_BLEND);
    if (shrunk || around) glBindSampler(0, 0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
}

void GpuEngine::clear(int w, int h, const QColor& c)
{
    glViewport(0, 0, w, h);
    glClearColor(float(c.redF()), float(c.greenF()), float(c.blueF()), 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
}

std::vector<float> GpuEngine::readRaw(const RawFrame& f, int which)
{
    std::vector<float> all(size_t(f.allocW) * size_t(f.allocH) * 4);
    glBindTexture(GL_TEXTURE_2D, which == 0 ? f.tex0 : f.tex1);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_FLOAT, all.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    std::vector<float> out(size_t(f.rawW) * size_t(f.rawH) * 4);
    for (int y = 0; y < f.rawH; ++y)
        std::copy_n(all.begin() + ptrdiff_t(size_t(y) * size_t(f.allocW) * 4), size_t(f.rawW) * 4,
                    out.begin() + ptrdiff_t(size_t(y) * size_t(f.rawW) * 4));
    return out;
}

std::vector<float> GpuEngine::readRawSmall(const RawFrame& f, int maxW, int* outW, int* outH)
{
    const int w = std::max(1, std::min(f.rawW, maxW));
    const int h = std::max(1, int(std::lround(double(f.rawH) * w / std::max(f.rawW, 1))));
    *outW = w;
    *outH = h;
    std::vector<float> out(size_t(w) * size_t(h) * 4);
    unsigned fb[2], small = 0;
    glGenFramebuffers(2, fb);
    glGenTextures(1, &small);
    glBindTexture(GL_TEXTURE_2D, small);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, w, h);
    glBindTexture(GL_TEXTURE_2D, 0);
    GLint prevRead = 0, prevDraw = 0;
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDraw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[0]);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, f.tex0, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb[1]);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, small, 0);
    glBlitFramebuffer(0, 0, f.rawW, f.rawH, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[1]);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, out.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(prevRead));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(prevDraw));
    glDeleteFramebuffers(2, fb);
    glDeleteTextures(1, &small);
    return out;
}

QImage GpuEngine::readTarget(const ColorTarget& t)
{
    Readback r;
    startRead(t, r);
    const QImage img = takeRead(r);
    freeRead(r);
    return img;
}

void GpuEngine::startRead(const ColorTarget& t, Readback& r)
{
    r.pending = false;
    if (!t.fbo) return;
    GLint draw = 0, read = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
    if (!r.fbo || r.w != t.w || r.h != t.h) {
        freeRead(r);
        glGenTextures(1, &r.tex);
        glBindTexture(GL_TEXTURE_2D, r.tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, t.w, t.h);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &r.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, r.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r.tex, 0);
        glGenBuffers(1, &r.buffer);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, r.buffer);
        glBufferData(GL_PIXEL_PACK_BUFFER, GLsizeiptr(t.w) * t.h * 4, nullptr, GL_STREAM_READ);
        r.w = t.w;
        r.h = t.h;
    }
    // The target holds 16-bit floats. Asked for bytes, the driver would turn them into bytes on the processor, with
    // everything waiting (8 of the 10 ms a 1080p movie frame took): the card does it in no time.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, t.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, r.fbo);
    glBlitFramebuffer(0, 0, t.w, t.h, 0, 0, t.w, t.h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, r.fbo);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, r.buffer);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, t.w, t.h, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);   // into the buffer: returns at once
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(draw));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(read));
    glFlush();
    r.pending = true;
}

QImage GpuEngine::takeRead(Readback& r)
{
    if (!r.pending) return {};
    r.pending = false;
    QImage img(r.w, r.h, QImage::Format_RGB32);
    if (img.isNull()) return {};
    glBindBuffer(GL_PIXEL_PACK_BUFFER, r.buffer);
    const qsizetype bytes = qsizetype(r.w) * r.h * 4;
    const void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, GLsizeiptr(bytes), GL_MAP_READ_BIT);   // (waits for the copy)
    if (p) std::memcpy(img.bits(), p, size_t(bytes));
    const bool whole = p && glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    return whole ? img : QImage();
}

void GpuEngine::freeRead(Readback& r)
{
    if (QOpenGLContext::currentContext()) {
        if (r.fbo) glDeleteFramebuffers(1, &r.fbo);
        if (r.tex) glDeleteTextures(1, &r.tex);
        if (r.buffer) glDeleteBuffers(1, &r.buffer);
    }
    r = Readback();
}

}  // namespace render
