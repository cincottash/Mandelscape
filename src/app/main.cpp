#include "AppData.h"
#include "FractalView.h"
#include "Language.h"
#include "MainWindow.h"
#include "Settings.h"
#include "Themes.h"

#include "MovieWriter.h"
#include "RecordDialog.h"

#include "core/Location.h"
#include "core/Minibrot.h"
#include "render/GpuEngine.h"
#include "render/GraphicsCheck.h"
#include "render/RenderCore.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QProcess>
#include <QRegularExpression>
#include <QSurfaceFormat>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>

namespace {

void say(const QString& text)
{
    // In one piece: stderr has no buffer, and fprintf wrote character by character (minutes, to a file on a busy disk).
    const QByteArray line = text.toLocal8Bit() + '\n';
    fwrite(line.constData(), 1, size_t(line.size()), stderr);
}

// The graphics card without any window: a context, an invisible surface and the engine.
struct HiddenGraphics {
    QOpenGLContext ctx;
    QOffscreenSurface surface;
    render::GpuEngine gpu;
    // False, and the reason said, when this computer can't.
    bool start()
    {
        QSurfaceFormat fmt;
        fmt.setVersion(4, 3);
        fmt.setProfile(QSurfaceFormat::CoreProfile);
        ctx.setFormat(fmt);
        if (!ctx.create()) {
            say(QStringLiteral("No OpenGL context could be created."));
            return false;
        }
        surface.setFormat(ctx.format());
        surface.create();
        if (!ctx.makeCurrent(&surface)) {
            say(QStringLiteral("The OpenGL context couldn't be used."));
            return false;
        }
        QString err;
        if (gpu.init(&err)) return true;
        say(err);
        return false;
    }
    void stop()
    {
        gpu.release();
        ctx.doneCurrent();
    }
};

// --check-graphics: small pictures against exact arithmetic on the processor.
int checkGraphicsDriver()
{
    HiddenGraphics g;
    if (!g.start()) return 3;
    say(QStringLiteral("Graphics driver: %1").arg(g.gpu.rendererName()));
    const bool ok = render::checkGraphics(g.gpu, say);
    g.stop();
    say(ok ? QStringLiteral("This graphics driver computes the fractals right.")
           : QStringLiteral("This graphics driver computes some fractals wrong. A newer driver may fix it."));
    return ok ? 0 : 4;
}

// --render: a picture of a location file, without any window.
int renderFile(const QString& locationPath, const QString& out, const QString& size, int aa)
{
    core::Location loc;
    QString err;
    if (!loc.load(locationPath, &err)) {
        say(QStringLiteral("Can't open %1: %2").arg(locationPath, err));
        return 2;
    }
    int w = 1920, h = 1080;
    if (!size.isEmpty()) {
        const auto m = QRegularExpression(QStringLiteral(R"(^\s*(\d+)\s*[xX]\s*(\d+)\s*$)")).match(size);
        if (!m.hasMatch() || m.captured(1).toInt() < 1 || m.captured(2).toInt() < 1 || m.captured(1).toInt() > 32768
            || m.captured(2).toInt() > 32768) {
            say(QStringLiteral("The size must look like 3840x2160 (1 to 32768 pixels each way)."));
            return 2;
        }
        w = m.captured(1).toInt();
        h = m.captured(2).toInt();
    }
    HiddenGraphics g;
    if (!g.start()) return 3;
    QImage img;
    {
        render::RenderCore core(g.gpu);
        core.setFractal(loc.fractal);
        core.setColors(loc.colors);
        int lastPct = -1;
        img = core.renderImage(loc.view, w, h, aa, &err, [&](double p) {
            const int pct = int(p * 100);
            if (pct / 10 != lastPct / 10) say(QStringLiteral("%1 %").arg(pct));
            lastPct = pct;
            return true;
        });
    }
    g.stop();
    if (img.isNull()) {
        say(QStringLiteral("The picture couldn't be rendered: %1").arg(err));
        return 4;
    }
    if (!MovieWriter::savePicture(img, out)) {
        say(QStringLiteral("Couldn't save %1.").arg(out));
        return 5;
    }
    say(QStringLiteral("Saved %1 (%2 x %3).").arg(QDir::toNativeSeparators(QFileInfo(out).absoluteFilePath())).arg(w).arg(h));
    return 0;
}

#ifdef Q_OS_LINUX
// The AppImage carries Qt's X11 plugin only; many Wayland desktops tell every Qt program to use Wayland, which would
// abort. Run through XWayland instead (chosen before QApplication reads the setting).
bool chooseDisplayPlugin()
{
    const QByteArray asked = qgetenv("QT_QPA_PLATFORM").toLower();
    if (!asked.isEmpty() && !asked.startsWith("wayland")) return true;
    if (!qEnvironmentVariableIsEmpty("DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "xcb");
        return true;
    }
    fprintf(stderr, "%s needs an X11 display, and none was found (DISPLAY isn't set).\n"
                    "On a Wayland session it runs through XWayland: turn XWayland on in the desktop's settings,\n"
                    "or choose an \"X11\" or \"Xorg\" session at the login screen.\n", APP_TITLE);
    return false;
}
#endif

}  // namespace

int main(int argc, char* argv[])
{
#ifdef Q_OS_LINUX
    const bool pluginGiven = qEnvironmentVariableIsSet("QT_QPA_PLATFORM");
    const QByteArray plugin = qgetenv("QT_QPA_PLATFORM");
    if (!chooseDisplayPlugin()) return 1;
#endif
    QApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    QApplication app(argc, argv);
#ifdef Q_OS_LINUX
    // That choice was for this window only: the browser and the file manager get the system's own setting back.
    if (pluginGiven) qputenv("QT_QPA_PLATFORM", plugin);
    else qunsetenv("QT_QPA_PLATFORM");
#endif
    QApplication::setApplicationName(QStringLiteral(APP_NAME));
    QApplication::setApplicationDisplayName(QStringLiteral(APP_TITLE));
    QApplication::setApplicationVersion(QStringLiteral(APP_VERSION));
    QApplication::setOrganizationName(QStringLiteral(APP_ORG));
    themes::installStyle();   // Fusion, without underlined shortcut letters
    QApplication::setWindowIcon(QIcon(QStringLiteral(":/icon.svg")));

    QCommandLineParser cli;
    cli.setApplicationDescription(QStringLiteral("Explore the Mandelbrot and Julia sets, zooming as deep as you like."));
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption dataFolder(QStringLiteral("data-folder"), QStringLiteral("Keep settings in FOLDER for this run."), QStringLiteral("FOLDER"));
    QCommandLineOption screenshot(QStringLiteral("screenshot"), QStringLiteral("Save a picture of the window to FILE.png and quit (throwaway settings, never a dialog)."), QStringLiteral("FILE"));
    QCommandLineOption render(QStringLiteral("render"), QStringLiteral("Render the location file LOCATION to a picture (with --out) and quit."), QStringLiteral("LOCATION"));
    QCommandLineOption out(QStringLiteral("out"), QStringLiteral("The picture --render saves (.png or .jpg)."), QStringLiteral("FILE"));
    QCommandLineOption size(QStringLiteral("size"), QStringLiteral("The picture size for --render, like 3840x2160 (default 1920x1080)."), QStringLiteral("WxH"));
    QCommandLineOption aa(QStringLiteral("anti-aliasing"), QStringLiteral("Samples per pixel side for --render and --record, 1 to 4 (default 2)."), QStringLiteral("N"), QStringLiteral("2"));
    QCommandLineOption record(QStringLiteral("record"), QStringLiteral("Record a zoom movie from the whole set into the location file LOCATION (with --out: .mp4, .webp, .gif, or a folder for PNG frames) and quit."), QStringLiteral("LOCATION"));
    QCommandLineOption seconds(QStringLiteral("seconds"), QStringLiteral("The movie's length for --record (default 20)."), QStringLiteral("S"), QStringLiteral("20"));
    QCommandLineOption fps(QStringLiteral("fps"), QStringLiteral("Frames per second for --record (default 30)."), QStringLiteral("N"), QStringLiteral("30"));
    QCommandLineOption loop(QStringLiteral("loop"), QStringLiteral("With --record: a seamless loop into the mini Mandelbrot nearest the location's center."));
    QCommandLineOption fullQuality(QStringLiteral("full-quality"), QStringLiteral("With --record: compute every frame on its own instead of taking frames from keyframes (several times slower)."));
    QCommandLineOption languageOpt(QStringLiteral("language"), QStringLiteral("Show the app in this language for this run only: en (English) or es (Spanish)."), QStringLiteral("CODE"));
    QCommandLineOption check(QStringLiteral("check-graphics"), QStringLiteral("Check that this computer's graphics driver computes the fractals right (small pictures against exact arithmetic) and quit."));
    cli.addOptions({dataFolder, check, screenshot, render, out, size, aa, record, seconds, fps, loop, fullQuality, languageOpt});
    cli.addPositionalArgument(QStringLiteral("location"), QStringLiteral("A location file to open."));
    cli.process(app);
    if (cli.isSet(languageOpt) && !language::isKnown(cli.value(languageOpt))) {
        say(QStringLiteral("Unknown language \"%1\": use en or es.").arg(cli.value(languageOpt)));
        return 2;
    }

    if (cli.isSet(check)) return checkGraphicsDriver();

    if (cli.isSet(render)) {
        if (!cli.isSet(out)) {
            say(QStringLiteral("--render needs --out FILE."));
            return 2;
        }
        return renderFile(cli.value(render), cli.value(out), cli.value(size), std::clamp(cli.value(aa).toInt(), 1, 4));
    }

    if (cli.isSet(record)) {
        // A movie without any window on the screen; progress and problems go to the command line.
        if (!cli.isSet(out)) {
            say(QStringLiteral("--record needs --out FILE (.mp4, .webp or .gif) or --out FOLDER (PNG frames)."));
            return 2;
        }
        core::Location loc;
        QString err;
        if (!loc.load(cli.value(record), &err)) {
            say(QStringLiteral("Can't open %1: %2").arg(cli.value(record), err));
            return 2;
        }
        QSize sz(1920, 1080);
        if (cli.isSet(size)) {
            const auto m = QRegularExpression(QStringLiteral(R"(^\s*(\d+)\s*[xX]\s*(\d+)\s*$)")).match(cli.value(size));
            if (!m.hasMatch()) {
                say(QStringLiteral("The size must look like 1920x1080."));
                return 2;
            }
            sz = QSize(m.captured(1).toInt(), m.captured(2).toInt());
        }
        QTemporaryDir tmp;
        appdata::resolve(tmp.path(), nullptr);
        Settings settings;
        themes::apply(themes::forChoice(settings.theme));
        MainWindow w(settings, false);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.resize(1280, 800);
        w.show();
        w.applyLocation(loc);
        RecordSettings rs;
        rs.seconds = std::clamp(cli.value(seconds).toDouble(), 0.5, 3600.0);
        rs.fps = std::clamp(cli.value(fps).toInt(), 1, 240);
        rs.size = sz;
        rs.samplesPerSide = std::clamp(cli.value(aa).toInt(), 1, 4);
        rs.keyframes = !cli.isSet(fullQuality);
        const QString o = cli.value(out);
        rs.format = MovieWriter::fromPath(o);
        rs.from = loc.fractal.home();
        rs.to = loc.view;
        if (cli.isSet(loop)) {
            if (loc.fractal.julia() || !loc.fractal.deepCapable()) {
                say(QStringLiteral("Loops need the classic Mandelbrot set at power 2."));
                return 2;
            }
            say(QStringLiteral("Looking for a mini Mandelbrot..."));   // plain dots: consoles show any code page
            rs.minibrot = core::findMinibrot(loc.view);
            if (!rs.minibrot.found) {
                say(QStringLiteral("No mini Mandelbrot near the location's center."));
                return 4;
            }
            say(QStringLiteral("Found period %1, size %2.").arg(rs.minibrot.period).arg(core::formatFloatExp(rs.minibrot.size.abs(), 3)));
            rs.loop = true;
            rs.from = core::View::home(false);
            rs.to = core::minibrotHome(rs.minibrot);
        }
        int lastPct = -1;
        const bool ok = w.recordZoomTo(rs, o, &err, [&](int done, int total) {
            const int pct = 100 * done / std::max(total, 1);
            if (pct / 5 != lastPct / 5) say(QStringLiteral("%1 % (frame %2 of %3)").arg(pct).arg(done).arg(total));
            lastPct = pct;
            return true;
        });
        if (!ok) {
            say(QStringLiteral("The movie wasn't made: %1").arg(err));
            return 4;
        }
        say(QStringLiteral("Saved %1.").arg(QDir::toNativeSeparators(QFileInfo(o).absoluteFilePath())));
        return 0;
    }

    if (cli.isSet(screenshot)) {
        // Throwaway settings, never the user's, and never a dialog: problems go to the command line.
        QTemporaryDir tmp;
        appdata::resolve(tmp.path(), nullptr);
        language::install(cli.isSet(languageOpt) ? cli.value(languageOpt) : QStringLiteral("en"));   // never asked here
        Settings settings;
        themes::apply(themes::forChoice(settings.theme));
        MainWindow w(settings, false);
        w.setAttribute(Qt::WA_DontShowOnScreen);
        if (!cli.positionalArguments().isEmpty()) {
            core::Location loc;
            QString err;
            if (!loc.load(cli.positionalArguments().first(), &err)) {
                say(QStringLiteral("Can't open %1: %2").arg(cli.positionalArguments().first(), err));
                return 2;
            }
            w.applyLocation(loc);
        }
        w.resize(1500, 920);
        w.show();
        int rc = 1;
        QTimer::singleShot(300, &w, [&] {
            w.view()->renderUntilIdle(20000);
            w.refreshStatus();
            rc =w.grab().save(cli.value(screenshot)) ? 0 : 1;
            if (rc) say(QStringLiteral("Couldn't save %1.").arg(cli.value(screenshot)));
            app.quit();
        });
        app.exec();
        return rc;
    }

    // The language: the one kept in the settings file, or asked now. Asked before the welcome window (which asks
    // where to keep the settings), so that one shows in the chosen language too.
    Settings saved;
    if (const QString known = appdata::knownSettingsFile(cli.value(dataFolder)); !known.isEmpty()) saved.load(known);
    themes::apply(themes::forChoice(saved.theme));   // the question and the welcome window in the app's theme
    QString lang = cli.value(languageOpt);
    if (lang.isEmpty()) lang = saved.language;
    const bool keepLanguage = !cli.isSet(languageOpt);
    if (!language::isKnown(lang)) lang = language::ask(nullptr, language::systemDefault());
    language::install(lang);

    const QString folder = appdata::resolve(cli.value(dataFolder), nullptr);
    if (folder.isEmpty()) return 0;   // the first-run window was cancelled
    Settings settings;
    settings.load(appdata::settingsFile());
    if (keepLanguage && settings.language != lang) {   // kept in the app data folder at once
        settings.language = lang;
        settings.save(appdata::settingsFile());
    }
    themes::apply(themes::forChoice(settings.theme));
    int rc = 0;
    {   // the window ends here, before a restart (File > Settings > Language) starts the next copy
        MainWindow w(settings, true);
        if (!cli.positionalArguments().isEmpty()) w.openLocationFile(cli.positionalArguments().first());
        w.show();
        rc = app.exec();
    }
    if (!MainWindow::restartAfterQuit().program.isEmpty()) {
        const auto& again = MainWindow::restartAfterQuit();
        if (!QProcess::startDetached(again.program, again.args)) say(QStringLiteral(APP_TITLE " couldn't start again by itself: open it again."));
    }
    return rc;
}
