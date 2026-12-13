#include "Location.h"

#include "Palette.h"
#include "Tr.h"

#include <QBuffer>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>

namespace core {

namespace {
// The file format's name, from before the app was called Mandelscape. It stays, so files saved by any version open
// in every other.
const QString kFormat = QStringLiteral("mandelbrotSet location");
constexpr int kVersion = 1;
}  // namespace

QJsonObject Location::toJson(bool withThumbnail) const
{
    QJsonObject o;
    o.insert(QStringLiteral("format"), kFormat);
    o.insert(QStringLiteral("version"), kVersion);
    if (!name.isEmpty()) o.insert(QStringLiteral("name"), name);
    o.insert(QStringLiteral("view"), view.toJson());
    o.insert(QStringLiteral("fractal"), fractal.toJson());
    if (hasColors) o.insert(QStringLiteral("colors"), colors.toJson());
    if (withThumbnail && !thumbnail.isNull()) {
        QByteArray png;
        QBuffer b(&png);
        b.open(QIODevice::WriteOnly);
        thumbnail.save(&b, "PNG");
        o.insert(QStringLiteral("thumbnail_png"), QString::fromLatin1(png.toBase64()));
    }
    return o;
}

bool Location::fromJson(const QJsonObject& o, QString* error)
{
    if (o.value(QStringLiteral("format")).toString() != kFormat) {
        if (error) *error = T("This isn't a location file.");
        return false;
    }
    if (o.value(QStringLiteral("version")).toInt(1) > kVersion) {
        if (error) *error = T("This location was saved by a newer version of the app.");
        return false;
    }
    Location l;
    l.name = o.value(QStringLiteral("name")).toString().left(200);
    if (!l.view.fromJson(o.value(QStringLiteral("view")).toObject(), error)) return false;
    l.fractal.fromJson(o.value(QStringLiteral("fractal")).toObject());
    l.hasColors = o.value(QStringLiteral("colors")).isObject();
    if (l.hasColors) l.colors.fromJson(o.value(QStringLiteral("colors")).toObject());
    const QString png = o.value(QStringLiteral("thumbnail_png")).toString();
    if (!png.isEmpty()) {
        QImage img;
        if (img.loadFromData(QByteArray::fromBase64(png.toLatin1()), "PNG") && img.width() <= 512 && img.height() <= 512)
            l.thumbnail = img;
    }
    *this = l;
    return true;
}

bool Location::save(const QString& path, QString* error) const
{
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(toJson(false)).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error) *error = f.errorString();
        return false;
    }
    return true;
}

bool Location::load(const QString& path, QString* error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error) *error = f.errorString();
        return false;
    }
    if (f.size() > 64 * 1024 * 1024) {
        if (error) *error = T("The file is too large to be a location.");
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) {
        if (error) *error = T("This isn't a location file (it isn't valid JSON).");
        return false;
    }
    return fromJson(d.object(), error);
}

QList<Location> builtInPlaces()
{
    struct P { const char* name; const char* re; const char* im; const char* scale; double angle; bool julia;
               const char* jre; const char* jim; Formula formula = Formula::Classic; };
    static const P list[] = {
        {"Whole Set", "-0.6", "0", "1.25", 0, false, "", ""},
        {"Seahorse Valley", "-0.7435", "0.1314", "0.004", 0, false, "", ""},
        {"Elephant Valley", "0.2815", "0.0098", "0.012", 0, false, "", ""},
        {"Triple Spiral", "-0.0884", "0.6545", "0.012", 0, false, "", ""},
        {"Mini Mandelbrot", "-1.7548776662466927", "0", "0.025", 0, false, "", ""},
        {"Scepter Valley", "-1.3625", "0.0425", "0.018", 0, false, "", ""},
        {"Seahorse Spiral, 1e-12", "-0.743643887037158704752191506114774", "0.131825904205311970493132056385139", "3e-12", 0,
         false, "", ""},
        {"Seahorse Spiral, 1e-30", "-0.743643887037158704752191506114774", "0.131825904205311970493132056385139", "3e-30", 0,
         false, "", ""},
        {"Dendrite at i, 1e-100", "0", "1", "1e-100", 0, false, "", ""},
        {"Julia: Dragon", "0", "0", "1.25", 0, true, "-0.8", "0.156"},
        {"Julia: Douady Rabbit", "0", "0", "1.25", 0, true, "-0.123", "0.745"},
        {"Julia: Siegel Disk", "0", "0", "1.25", 0, true, "-0.390540870218399", "-0.586787907346969"},
        {"Julia: San Marco", "0", "0", "1.25", 0, true, "-0.75", "0"},
        {"Julia: Dendrite", "0", "0", "1.25", 0, true, "0", "1"},
        {"Julia: Spirals", "0", "0", "1.25", 0, true, "0.285", "0.01"},
        {"Burning Ship", "-0.45", "0.5", "1.25", 0, false, "", "", Formula::BurningShip},
        {"Burning Ship: The Ship", "-1.762", "0.034", "0.045", 0, false, "", "", Formula::BurningShip},
        {"Burning Ship: Julia", "0", "0", "1.25", 0, true, "-1.755", "0.03", Formula::BurningShip},
        {"Tricorn", "-0.2", "0", "1.25", 0, false, "", "", Formula::Tricorn},
    };
    QList<Location> out;
    for (const P& p : list) {
        Location l;
        l.name = QString::fromUtf8(p.name);
        QJsonObject v;
        v.insert(QStringLiteral("re"), QString::fromLatin1(p.re));
        v.insert(QStringLiteral("im"), QString::fromLatin1(p.im));
        v.insert(QStringLiteral("scale"), QString::fromLatin1(p.scale));
        v.insert(QStringLiteral("angle_degrees"), p.angle);
        QString err;
        l.view.fromJson(v, &err);
        l.fractal.type = p.julia ? FractalType::Julia : FractalType::Mandelbrot;
        l.fractal.formula = p.formula;
        if (p.julia) {
            l.fractal.juliaRe = QString::fromLatin1(p.jre);
            l.fractal.juliaIm = QString::fromLatin1(p.jim);
        }
        l.hasColors = false;
        l.builtIn = true;
        out << l;
    }
    {
        Location l;
        l.name = QStringLiteral("Buddhabrot");
        l.fractal.type = FractalType::Buddhabrot;
        l.view = l.fractal.home();
        l.hasColors = false;
        l.builtIn = true;
        out << l;
    }
    return out;
}

QList<Location> galleryPlaces()
{
    const QList<Location> spots = builtInPlaces();
    auto spot = [&](const char* name) {
        for (const Location& l : spots)
            if (l.name == QLatin1String(name)) return l;
        return spots.front();
    };
    auto look = [](int i) { return looks()[i].params; };
    QList<Location> out;
    auto add = [&](const char* name, Location l, const ColorParams& c) {
        l.name = QString::fromUtf8(name);
        l.colors = c;
        l.hasColors = true;
        l.builtIn = true;
        out << l;
    };
    ColorParams black = look(0);
    black.interiorColor = QColor(0, 0, 0);
    {
        ColorParams c = black;
        c.buddhaNebula = 1;
        add("Nebulabrot", spot("Buddhabrot"), c);
        c.buddhaNebula = 0;
        c.palette = QStringLiteral("Fire");
        add("Buddhabrot", spot("Buddhabrot"), c);
    }
    add("The Mandelbrot Set", spot("Whole Set"), look(0));
    add("Seahorse Valley", spot("Seahorse Valley"), look(2));
    // The others in the same calm manner as those two: smooth gradients with few color bands, a soft glow along
    // the set's edge, and no grain, stripes, traps or moiré. Busy colorings turn into speckle that flickers as
    // soon as the picture moves.
    auto soft = [&](const char* palette, double density, const QColor& glow, int scale = 0) {
        ColorParams c = look(2);   // Nebula Glow
        c.palette = QString::fromLatin1(palette);
        c.density = density;
        c.colorScale = scale;
        c.edgeColor = glow;
        c.grain = 0.0;
        return c;
    };
    auto classic = [&](const char* palette, double density) {
        ColorParams c = look(0);   // Seahorse Classic
        c.palette = QString::fromLatin1(palette);
        c.density = density;
        return c;
    };
    add("Elephant Valley", spot("Elephant Valley"), soft("Twilight", 0.5, QColor(0xFB, 0xD3, 0x8D)));
    add("Triple Spiral", spot("Triple Spiral"), soft("Ice", 0.6, QColor(0xDD, 0xF6, 0xFF)));
    add("Scepter Valley", spot("Scepter Valley"), soft("Sunset", 0.5, QColor(0xFF, 0xD5, 0x6B)));
    add("Mini Mandelbrot", spot("Mini Mandelbrot"), soft("Ocean", 0.5, QColor(0xE9, 0xD8, 0xA6)));
    add("The Burning Ship", spot("Burning Ship: The Ship"), soft("Fire", 0.45, QColor(0xFF, 0xD2, 0x3F)));
    add("The Tricorn", spot("Tricorn"), classic("Ice", 0.8));
    add("Douady Rabbit", spot("Julia: Douady Rabbit"), soft("Twilight", 0.6, QColor(0xFB, 0xD3, 0x8D)));
    add("Dragon Julia Set", spot("Julia: Dragon"), soft("Magma", 0.5, QColor(0xFC, 0xFD, 0xBF)));
    add("Siegel Disk", spot("Julia: Siegel Disk"), soft("Aurora", 0.5, QColor(0xC2, 0xF9, 0x70)));
    add("San Marco Dragon", spot("Julia: San Marco"), classic("Gold", 0.8));
    {
        Location l = spot("Whole Set");
        l.fractal.power = 3;
        l.view.cx = BigFloat(0.0, 128);
        add("Multibrot (Power 3)", l, look(2));
    }
    add("Burning Ship Julia Set", spot("Burning Ship: Julia"), soft("Copper", 0.5, QColor(0xFF, 0xF1, 0xE0)));
    add("Seahorse Spiral, 1e-12", spot("Seahorse Spiral, 1e-12"), soft("Nebula", 0.5, QColor(0xFF, 0xE9, 0xA8), 2));
    add("Seahorse Spiral, 1e-30", spot("Seahorse Spiral, 1e-30"), soft("Twilight", 1.2, QColor(0xFB, 0xD3, 0x8D), 2));
    return out;
}

}  // namespace core
