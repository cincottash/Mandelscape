#include "RecordDialog.h"
#include "FileDialogs.h"
#include "core/Tr.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QStandardPaths>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

RecordDialog::RecordDialog(const core::View& current, bool canLoop, const QString& whyNoLoop, const QSize& windowSize,
                           QWidget* parent)
    : QDialog(parent), m_current(current), m_end(current),
      m_folder(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation)),
      m_name(QStringLiteral("zoom-%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss")))),
      m_window(windowSize.width() & ~1, windowSize.height() & ~1)
{
    setWindowTitle(T("Record Zoom"));
    setMinimumWidth(520);   // the same for every choice
    auto* lay = new QVBoxLayout(this);
    // One row of what to record; below it only what that choice needs.
    m_zoomIn = new QRadioButton(T("Zoom to a Point"));
    m_zoomIn->setProperty("testId", QStringLiteral("zoomIn"));
    m_zoomIn->setToolTip(T("Starts at the whole set and ends at the coordinates below."));
    m_loop = new QRadioButton(T("Seamless Loop"));
    m_loop->setProperty("testId", QStringLiteral("loop"));
    m_loop->setToolTip(canLoop ? T("Dives from the whole set into a tiny copy of it inside this view. The copy looks "
                                   "like the start, so the movie can repeat forever.")
                               : whyNoLoop);
    m_loop->setEnabled(canLoop);
    m_live = new QRadioButton(T("Live Screen"));
    m_live->setProperty("testId", QStringLiteral("live"));
    m_live->setToolTip(T("Records the window as it is, from now until Stop Recording: nothing is computed twice, "
                         "so the movie is ready the moment it stops."));
    auto* group = new QButtonGroup(this);
    auto* kinds = new QHBoxLayout;
    kinds->setSpacing(22);
    for (QRadioButton* b : {m_zoomIn, m_loop, m_live}) {
        group->addButton(b);
        kinds->addWidget(b);
    }
    kinds->addStretch();
    m_zoomIn->setChecked(true);
    lay->addLayout(kinds);
    lay->addSpacing(6);
    buildEnd(lay);
    m_loopInfo = new QLabel;
    m_loopInfo->setWordWrap(true);
    m_loopInfo->setObjectName(QStringLiteral("muted"));
    lay->addWidget(m_loopInfo);
    m_liveAutopilot = new QCheckBox(T("Fly the Autopilot"));
    m_liveAutopilot->setProperty("testId", QStringLiteral("liveAutopilot"));
    m_liveAutopilot->setChecked(true);
    m_liveAutopilot->setToolTip(T("Starts the autopilot with the recording: it zooms in on its own, steering toward "
                                  "the richest detail. Off, the recording keeps whatever you do."));
    lay->addWidget(m_liveAutopilot);

    auto* formTitle = new QLabel(T("MOVIE"));
    formTitle->setObjectName(QStringLiteral("cardTitle"));
    lay->addSpacing(6);
    lay->addWidget(formTitle);
    // The main choices: format, size and length. The rest waits under More Options, ready as it is.
    auto* form = new QFormLayout;
    m_format = new QComboBox;
    m_format->setProperty("testId", QStringLiteral("format"));
    for (int i = 0; i < MovieWriter::formatNames().size(); ++i) {
        m_format->addItem(MovieWriter::formatNames()[i]);
        QString why;
        if (!MovieWriter::available(MovieWriter::Format(i), &why)) {
            m_format->setItemData(i, why, Qt::ToolTipRole);
            m_format->setItemData(i, 0, Qt::UserRole - 1);   // disabled entry
        }
    }
    int first = 0;   // the first format this system can write: MP4 on Windows, WebP on Linux
    while (first + 1 < m_format->count() && !MovieWriter::available(MovieWriter::Format(first), nullptr)) ++first;
    m_format->setCurrentIndex(first);
    m_format->setToolTip(T("MP4 plays everywhere; animated WebP loops by itself in browsers and chats; "
                           "animated GIF loops anywhere, with 256 colors a frame; "
                           "PNG Frames saves every frame as a picture in a folder."));
    form->addRow(T("Format"), m_format);
    m_size = new QComboBox;
    m_size->setProperty("testId", QStringLiteral("size"));
    form->addRow(T("Size"), m_size);
    auto* wh = new QHBoxLayout;
    m_w = new QSpinBox;
    m_h = new QSpinBox;
    for (QSpinBox* b : {m_w, m_h}) {
        b->setRange(16, 8192);
        b->setSingleStep(2);
        b->setSuffix(QStringLiteral(" px"));
    }
    wh->addWidget(m_w);
    wh->addWidget(new QLabel(QStringLiteral("×")));
    wh->addWidget(m_h);
    wh->addStretch();
    form->addRow(T("Width and Height"), wh);   // shown for a Custom size only
    auto* secRow = new QHBoxLayout;
    m_seconds = new QDoubleSpinBox;
    m_seconds->setRange(1, 600);
    m_seconds->setDecimals(1);
    m_seconds->setSuffix(QStringLiteral(" s"));
    m_seconds->setToolTip(T("How long the movie plays. Longer zooms more slowly."));
    autoLength(zoomSeconds());
    secRow->addWidget(m_seconds);
    secRow->addStretch();
    form->addRow(T("Length"), secRow);
    // Where the movie goes, chosen here so that Record starts at once.
    auto* pathRow = new QHBoxLayout;
    m_path = new QLineEdit;
    m_path->setProperty("testId", QStringLiteral("recordPath"));
    m_path->setReadOnly(true);
    m_path->setFocusPolicy(Qt::ClickFocus);
    auto* choose = new QPushButton(T("Browse"));
    choose->setAutoDefault(false);
    choose->setToolTip(T("Choose another folder or name for the movie."));
    connect(choose, &QPushButton::clicked, this, &RecordDialog::browse);
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(choose);
    form->addRow(T("Save To"), pathRow);
    lay->addLayout(form);

    auto* more = new QToolButton;
    more->setObjectName(QStringLiteral("link"));
    more->setCursor(Qt::PointingHandCursor);
    more->setProperty("testId", QStringLiteral("moreOptions"));
    lay->addWidget(more, 0, Qt::AlignLeft);
    auto* moreBox = new QWidget;
    auto* moreForm = new QFormLayout(moreBox);
    moreForm->setContentsMargins(0, 0, 0, 0);
    m_fps = new QComboBox;
    m_fps->addItems({QStringLiteral("24"), QStringLiteral("30"), QStringLiteral("60")});
    m_fps->setCurrentIndex(1);
    m_fps->setToolTip(T("30 is smooth; 60 is smoother still and takes twice as long to render."));
    auto* fpsRow = new QHBoxLayout;
    fpsRow->addWidget(m_fps);
    fpsRow->addWidget(new QLabel(T("Frames per Second")));
    fpsRow->addStretch();
    moreForm->addRow(T("Frame Rate"), fpsRow);
    m_aa = new QComboBox;
    m_aa->addItems({T("Off"), QStringLiteral("2 × 2"), QStringLiteral("3 × 3"), QStringLiteral("4 × 4")});
    m_aa->setCurrentIndex(1);
    m_aa->setToolTip(T("Samples per pixel: smoother edges and less shimmer between frames, for 4, 9 or 16 "
                       "times the work."));
    moreForm->addRow(T("Anti-Aliasing"), m_aa);
    m_fullQuality = new QCheckBox(T("Full Quality"));
    m_fullQuality->setProperty("testId", QStringLiteral("fullQuality"));
    m_fullQuality->setToolTip(T("Computes every frame on its own. Off, frames are taken from a sharper picture "
                                "made twice per halving of the view: several times faster, and only a little "
                                "softer in the finest detail."));
    moreForm->addRow(QString(), m_fullQuality);
    lay->addWidget(moreBox);
    auto showMore = [this, more, moreBox](bool on) {
        moreBox->setVisible(on);
        more->setText(on ? T("Fewer Options ▾") : T("More Options ▴"));
        more->setToolTip(on ? QString() : T("Frame rate, anti-aliasing and Full Quality."));
        adjustSize();
    };
    showMore(false);
    connect(more, &QToolButton::clicked, this, [moreBox, showMore] { showMore(moreBox->isHidden()); });
    m_info = new QLabel;
    m_info->setWordWrap(true);
    m_info->setObjectName(QStringLiteral("muted"));
    lay->addWidget(m_info);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    m_ok = buttons->button(QDialogButtonBox::Ok);
    m_ok->setText(T("Record"));
    m_ok->setProperty("testId", QStringLiteral("recordStart"));
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &RecordDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto applySize = [this, form, wh] {
        const QSize s = m_size->currentData().toSize();
        const bool custom = !s.isValid();
        m_w->setEnabled(custom);
        m_h->setEnabled(custom);
        form->setRowVisible(wh, custom);
        if (!custom) {
            m_w->setValue(s.width());
            m_h->setValue(s.height());
        }
        updateInfo();
    };
    fillSizes();
    applySize();
    connect(m_size, &QComboBox::currentIndexChanged, this, applySize);
    // A live recording keeps the window's pictures as they are: no length, anti-aliasing or Full Quality to choose.
    auto applyMode = [this, form, secRow, moreForm, applySize] {
        const bool live = m_live->isChecked();
        fillSizes();
        applySize();
        form->setRowVisible(secRow, !live);
        moreForm->setRowVisible(m_aa, !live);
        moreForm->setRowVisible(m_fullQuality, !live);
        m_liveAutopilot->setVisible(live);
        m_ok->setText(live ? T("Start Recording") : T("Record"));
        updateInfo();
        adjustSize();
    };
    applyMode();
    connect(m_live, &QRadioButton::toggled, this, applyMode);
    for (QSpinBox* b : {m_w, m_h}) connect(b, &QSpinBox::valueChanged, this, &RecordDialog::updateInfo);
    connect(m_seconds, &QDoubleSpinBox::valueChanged, this, [this] {
        if (!m_settingLength) m_lengthChosen = true;
        updateInfo();
    });
    connect(m_zoomIn, &QRadioButton::toggled, this, [this](bool on) {
        m_endBox->setVisible(on);
        if (on) autoLength(zoomSeconds());
        updateInfo();
        adjustSize();
    });
    connect(m_autopilot, &QRadioButton::toggled, this, [this] {
        autoLength(zoomSeconds());
        updateInfo();
    });
    connect(m_fps, &QComboBox::currentIndexChanged, this, &RecordDialog::updateInfo);
    connect(m_aa, &QComboBox::currentIndexChanged, this, &RecordDialog::updateInfo);
    connect(m_fullQuality, &QCheckBox::toggled, this, &RecordDialog::updateInfo);
    connect(m_format, &QComboBox::currentIndexChanged, this, [this] {
        // GIF files grow very large: picking GIF moves a big size down to Medium (it can be raised again).
        if (MovieWriter::Format(m_format->currentIndex()) == MovieWriter::Format::Gif
            && m_w->value() * m_h->value() > 960 * 540 && m_size->findData(QSize(960, 540)) >= 0)
            m_size->setCurrentIndex(m_size->findData(QSize(960, 540)));
        updateInfo();
    });
    connect(m_loop, &QRadioButton::toggled, this, [this](bool on) {
        if (on && !m_minibrot.found && !m_searching) startSearch();
        updateInfo();
        adjustSize();
    });
    updateInfo();
    resize(520, sizeHint().height());
}

// Where the zoom ends, filled in with the point it was opened for, and how it gets there.
void RecordDialog::buildEnd(QVBoxLayout* lay)
{
    m_endBox = new QWidget;
    auto* box = new QVBoxLayout(m_endBox);
    box->setContentsMargins(0, 0, 0, 0);
    auto* head = new QHBoxLayout;
    auto* title = new QLabel(T("COORDINATES"));
    title->setObjectName(QStringLiteral("cardTitle"));
    auto* hint = new QLabel(T("Type or paste any point"));
    hint->setObjectName(QStringLiteral("muted"));
    head->addWidget(title);
    head->addStretch();
    head->addWidget(hint);
    box->addLayout(head);
    auto* form = new QFormLayout;
    form->setContentsMargins(0, 0, 0, 4);
    auto field = [&](QLineEdit*& e, const char* id, const QString& label, const QString& tip) {
        e = new QLineEdit;
        e->setProperty("testId", QString::fromLatin1(id));
        e->setToolTip(tip);
        form->addRow(label, e);
    };
    field(m_re, "endRe", QStringLiteral("X"),
          T("How far right of 0 the point lies (its real part). Copied coordinates pasted here fill in both boxes."));
    field(m_im, "endIm", QStringLiteral("Y"), T("How far above 0 the point lies (its imaginary part)."));
    field(m_zoom, "endZoom", T("Zoom"), T("How far the movie zooms in: 1000 or 1e3 is a thousand times."));
    connect(m_im, &QLineEdit::textEdited, this, &RecordDialog::endTyped);
    connect(m_zoom, &QLineEdit::textEdited, this, &RecordDialog::endTyped);
    connect(m_re, &QLineEdit::textEdited, this, [this](const QString& text) {
        // A whole point pasted at once: "-0.7436 0.1318", as Copy Coordinates gives it, or "-0.7436 + 0.1318i"
        static const QRegularExpression pair(QStringLiteral(
            R"(^\s*([+-]?[\d.]+(?:e[+-]?\d+)?)(?:\s*;\s*|,\s+|\s+|(?=[+-]))([+-]?)\s*([\d.]+(?:e[+-]?\d+)?)\s*i?\s*$)"),
            QRegularExpression::CaseInsensitiveOption);
        // Typed key by key, the second number isn't complete yet: only more than one character at once counts.
        qsizetype kept = 0, tail = 0;
        const qsizetype most = std::min(text.size(), m_reBefore.size());
        while (kept < most && text[kept] == m_reBefore[kept]) ++kept;
        while (tail < most - kept && text[text.size() - 1 - tail] == m_reBefore[m_reBefore.size() - 1 - tail]) ++tail;
        const QRegularExpressionMatch m = pair.match(text);
        if (m.hasMatch() && text.size() - kept - tail > 1) {
            m_re->setText(m.captured(1));
            m_im->setText((m.captured(2) == QLatin1String("-") ? QStringLiteral("-") : QString()) + m.captured(3));
            m_re->setCursorPosition(0);
            m_im->setCursorPosition(0);
        }
        m_reBefore = m_re->text();
        endTyped();
    });
    m_straight = new QRadioButton(T("Straight In"));
    m_straight->setProperty("testId", QStringLiteral("straight"));
    m_straight->setToolTip(T("Moves above the point first, then goes straight down to it."));
    m_straight->setChecked(true);
    m_autopilot = new QRadioButton(T("Autopilot"));
    m_autopilot->setProperty("testId", QStringLiteral("flyThere"));
    m_autopilot->setToolTip(T("Steers past the richest detail around the point on the way, and ends on the point."));
    auto* flight = new QHBoxLayout;
    flight->setSpacing(22);
    flight->addWidget(m_straight);
    flight->addWidget(m_autopilot);
    flight->addStretch();
    form->addRow(T("Flight"), flight);
    box->addLayout(form);
    lay->addWidget(m_endBox);
    setEnd(m_end);
}

void RecordDialog::zoomTo(const core::View& v)
{
    setEnd(v);
    autoLength(zoomSeconds());
    updateInfo();
}

void RecordDialog::setLimits(const core::FloatExp& deepest, bool autopilot)
{
    m_deepest = deepest;
    m_autopilot->setEnabled(autopilot);
    if (!autopilot) {
        m_straight->setChecked(true);
        m_autopilot->setToolTip(T("The autopilot can't steer through the Buddhabrot."));
    }
}

void RecordDialog::setEnd(const core::View& v)
{
    m_end = v;
    m_endError.clear();
    const QJsonObject o = v.toJson();
    m_re->setText(o.value(QStringLiteral("re")).toString());
    m_im->setText(o.value(QStringLiteral("im")).toString());
    m_zoom->setText(core::formatFloatExp(v.magnification(), 5));
    for (QLineEdit* e : {m_re, m_im, m_zoom}) e->setCursorPosition(0);   // long numbers show their start
    m_reBefore = m_re->text();
}

void RecordDialog::endTyped()
{
    auto number = [](const QLineEdit* e) { return e->text().trimmed().replace(QLatin1Char(','), QLatin1Char('.')); };
    m_endError.clear();
    core::BigFloat probe(64);
    core::FloatExp times;
    if (!probe.parse(number(m_re).toStdString()) || !probe.parse(number(m_im).toStdString())) {
        m_endError = T("The coordinates must be plain numbers, such as -0.7436.");
    } else if (!core::parseFloatExp(number(m_zoom), &times) || !(times > core::FloatExp(0.0))) {
        m_endError = T("The zoom must be a number above 0, such as 5000 or 1e12.");
    } else {
        // An untouched zoom stays exactly what it was (the field shows it rounded).
        const bool sameZoom = m_zoom->text() == core::formatFloatExp(m_end.magnification(), 5);
        QJsonObject o = m_end.toJson();
        o.insert(QStringLiteral("re"), number(m_re));
        o.insert(QStringLiteral("im"), number(m_im));
        if (!sameZoom)
            o.insert(QStringLiteral("scale"), core::formatFloatExp(core::FloatExp(core::View::kHomeScale) / times, 17));
        core::View v;
        if (!v.fromJson(o, nullptr)) {
            m_endError = T("That point or zoom is out of range.");
        } else if (v.scale < m_deepest) {
            m_endError = T("This fractal zooms in %1 times at most.")
                             .arg(core::formatFloatExp(core::FloatExp(core::View::kHomeScale) / m_deepest, 2));
        } else {
            m_end = v;
            autoLength(zoomSeconds());
        }
    }
    updateInfo();
}

double RecordDialog::zoomSeconds() const
{
    // A doubling a second; the autopilot gets half as much time again to look around.
    const double doublings = std::max(1.0, m_end.log10Magnification() * 3.3219);
    return std::clamp(std::round(doublings * (m_autopilot->isChecked() ? 1.5 : 1.0)), 5.0, 180.0);
}

void RecordDialog::autoLength(double seconds)
{
    if (m_lengthChosen) return;
    m_settingLength = true;
    m_seconds->setValue(seconds);
    m_settingLength = false;
}

void RecordDialog::setFolder(const QString& folder)
{
    if (folder.isEmpty()) return;
    m_folder = folder;
    showPath();
}

QString RecordDialog::path() const
{
    const auto format = MovieWriter::Format(m_format->currentIndex());
    const QString ext = format == MovieWriter::Format::PngFrames ? QString() : MovieWriter::extension(format);
    const QDir dir(m_folder);
    QString p = dir.filePath(m_name + ext);
    // Never over a file that is there, unless the file dialog asked about it.
    for (int i = 2; p != m_replace && QFileInfo::exists(p); ++i) p = dir.filePath(QStringLiteral("%1-%2%3").arg(m_name).arg(i).arg(ext));
    return p;
}

void RecordDialog::showPath()
{
    const QString p = QDir::toNativeSeparators(path());
    if (m_path->text() == p) return;
    m_path->setText(p);
    m_path->setToolTip(p);
}

void RecordDialog::browse()
{
    const auto format = MovieWriter::Format(m_format->currentIndex());
    if (format == MovieWriter::Format::PngFrames) {
        const QString dir = QFileDialog::getExistingDirectory(this, T("Choose a Folder for the Frames"), m_folder,
                                                              filedialogs::options());
        if (!dir.isEmpty()) m_folder = dir;
    } else {
        const QString ext = MovieWriter::extension(format);
        const QString filter = format == MovieWriter::Format::Mp4   ? T("MP4 Videos (*.mp4)")
                               : format == MovieWriter::Format::Gif ? T("Animated GIF (*.gif)")
                                                                    : T("Animated WebP (*.webp)");
        QString p = QFileDialog::getSaveFileName(this, T("Save Zoom Movie"), path(), filter, nullptr, filedialogs::options());
        if (!p.isEmpty()) {
            const bool complete = p.endsWith(ext, Qt::CaseInsensitive);
            m_folder = QFileInfo(p).absolutePath();
            m_name = QFileInfo(p).fileName();
            if (complete) m_name.chop(ext.size());
            m_replace = complete ? QDir(m_folder).filePath(m_name + ext) : QString();
        }
    }
    showPath();
}

void RecordDialog::accept()
{
    if (!QDir().mkpath(m_folder)) {
        m_info->setText(T("The folder %1 can't be made. Choose another one with Browse.").arg(QDir::toNativeSeparators(m_folder)));
        return;
    }
    QDialog::accept();
}

QJsonObject RecordDialog::choices() const
{
    QJsonObject o;
    o.insert(QStringLiteral("format"), m_format->currentIndex());
    o.insert(QStringLiteral("fps"), m_fps->currentText().toInt());
    o.insert(QStringLiteral("anti_aliasing"), m_aa->currentIndex() + 1);
    o.insert(QStringLiteral("full_quality"), m_fullQuality->isChecked());
    if (m_size->currentIndex() == 0) o.insert(QStringLiteral("size"), QStringLiteral("window"));
    else o.insert(QStringLiteral("size"), QJsonArray{m_w->value(), m_h->value()});
    return o;
}

void RecordDialog::setChoices(const QJsonObject& o)
{
    const int format = o.value(QStringLiteral("format")).toInt(-1);
    if (format >= 0 && format < m_format->count() && MovieWriter::available(MovieWriter::Format(format), nullptr))
        m_format->setCurrentIndex(format);
    m_fps->setCurrentIndex(std::max(0, m_fps->findText(QString::number(o.value(QStringLiteral("fps")).toInt(30)))));
    m_aa->setCurrentIndex(std::clamp(o.value(QStringLiteral("anti_aliasing")).toInt(2), 1, m_aa->count()) - 1);
    m_fullQuality->setChecked(o.value(QStringLiteral("full_quality")).toBool());
    const QJsonValue size = o.value(QStringLiteral("size"));
    if (size.isString()) {
        m_size->setCurrentIndex(0);
    } else if (size.isArray() && size.toArray().size() == 2) {
        const QSize s(size.toArray()[0].toInt(), size.toArray()[1].toInt());
        const int known = s.isEmpty() ? -1 : m_size->findData(s);
        if (known > 0) {
            m_size->setCurrentIndex(known);
        } else if (!s.isEmpty()) {
            m_size->setCurrentIndex(m_size->count() - 1);   // Custom
            m_w->setValue(s.width());
            m_h->setValue(s.height());
        }
    }
    updateInfo();
}

void RecordDialog::fillSizes()
{
    const bool live = m_live->isChecked();
    const QSize keep = m_size->currentData().toSize();
    const QSignalBlocker block(m_size);
    m_size->clear();
    const QSize win = m_window;
    m_size->addItem(T("Window Size (%1 × %2)").arg(win.width()).arg(win.height()), win);
    if (live) {
        // The window's own pixels, or half as many across (smaller files); never more than the screen shows.
        const QSize half((win.width() / 2) & ~1, (win.height() / 2) & ~1);
        m_size->addItem(T("Half Size (%1 × %2)").arg(half.width()).arg(half.height()), half);
        m_size->setCurrentIndex(std::max(0, m_size->findData(keep)));
    } else {
        m_size->addItem(T("Small (640 × 360)"), QSize(640, 360));
        m_size->addItem(T("Medium (960 × 540)"), QSize(960, 540));
        m_size->addItem(QStringLiteral("720p (1280 × 720)"), QSize(1280, 720));
        m_size->addItem(QStringLiteral("1080p (1920 × 1080)"), QSize(1920, 1080));
        m_size->addItem(QStringLiteral("1440p (2560 × 1440)"), QSize(2560, 1440));
        m_size->addItem(QStringLiteral("4K (3840 × 2160)"), QSize(3840, 2160));
        m_size->addItem(T("Square (1080 × 1080)"), QSize(1080, 1080));
        m_size->addItem(T("Custom", "size"), QSize());
        const int k = m_size->findData(keep);
        m_size->setCurrentIndex(keep.isValid() && k >= 0 ? k : m_size->findData(QSize(1920, 1080)));
    }
    const QSize s = m_size->currentData().toSize();
    if (s.isValid()) {
        m_w->setValue(s.width());
        m_h->setValue(s.height());
    }
}

RecordDialog::~RecordDialog()
{
    if (m_cancel) m_cancel->store(true);
    if (m_watcher) m_watcher->waitForFinished();
}

void RecordDialog::startSearch()
{
    m_searching = true;
    m_loopInfo->setText(T("Looking for a mini Mandelbrot in this view"));
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    m_watcher = new QFutureWatcher<core::Minibrot>(this);
    connect(m_watcher, &QFutureWatcher<core::Minibrot>::finished, this, [this] {
        m_searching = false;
        m_minibrot = m_watcher->result();
        if (m_minibrot.found) {
            const double doublings = -m_minibrot.size.log2Abs();
            m_loopInfo->setText(T("Found one: period %1, about %2 across. The loop zooms %3 times in "
                                  "(%4 halvings of the view).")
                                    .arg(QLocale().toString(m_minibrot.period))
                                    .arg(core::formatFloatExp(m_minibrot.size.abs(), 2))
                                    .arg(core::formatFloatExp(core::FloatExp(1.0) / m_minibrot.size.abs(), 2))
                                    .arg(QLocale().toString(doublings, 'f', 1)));
            autoLength(std::clamp(std::round(doublings * 1.2), 5.0, 600.0));
        } else {
            m_loopInfo->setText(T("No mini Mandelbrot in this view. Zoom closer to one (the small black "
                                  "copies of the set) and open Record Zoom again."));
        }
        updateInfo();
    });
    const core::View v = m_current;
    auto cancel = m_cancel;
    m_watcher->setFuture(QtConcurrent::run([v, cancel] { return core::findMinibrot(v, 400000, cancel.get()); }));
    updateInfo();
}

void RecordDialog::updateInfo()
{
    m_loopInfo->setVisible(m_loop->isChecked() && !m_loopInfo->text().isEmpty());
    showPath();
    if (m_zoomIn->isChecked() && !m_endError.isEmpty()) {
        m_info->setText(m_endError);
        m_ok->setEnabled(false);
        m_ok->setToolTip(m_endError);
        return;
    }
    const RecordSettings s = settings();
    if (s.live) {
        QStringList parts;
        parts << T("Records until Stop Recording, %1 frames a second").arg(s.fps);
        parts << T("the movie is ready the moment it stops");
        if (s.format == MovieWriter::Format::Mp4 && (s.size.width() > 4096 || s.size.height() > 2304))
            parts << T("MP4 works up to 4096 × 2304");
        if (s.format == MovieWriter::Format::Gif && s.size.width() * s.size.height() > 960 * 540)
            parts << T("GIF files grow very large above 960 × 540");
        m_info->setText(parts.join(QStringLiteral(" · ")) + QStringLiteral("."));
        const bool tooBig = s.format == MovieWriter::Format::Mp4 && (s.size.width() > 4096 || s.size.height() > 2304);
        m_ok->setEnabled(!tooBig);
        m_ok->setToolTip(tooBig ? T("MP4 works up to 4096 × 2304; choose Half Size or PNG Frames.") : QString());
        return;
    }
    const bool loopReady = !s.loop || m_minibrot.found;
    const double doublings = s.loop ? (m_minibrot.found ? -m_minibrot.size.log2Abs() : 0)
                                    : std::max(0.0, m_end.log10Magnification() * 3.3219);
    QStringList parts;
    parts << T("%1 frames").arg(QLocale().toString(s.frames()));
    if (doublings > 0)
        parts << T("the view halves %1 times a second").arg(QLocale().toString(doublings / s.seconds, 'f', 2));
    if (!s.keyframes) parts << T("full quality takes several times longer");
    if (s.format == MovieWriter::Format::WebP && s.size.width() * s.size.height() > 1280 * 720)
        parts << T("animated WebP files grow large above 720p");
    if (s.format == MovieWriter::Format::Mp4 && (s.size.width() > 4096 || s.size.height() > 2304))
        parts << T("MP4 works up to 4096 × 2304");
    if (s.format == MovieWriter::Format::Gif) {
        if (s.size.width() * s.size.height() > 960 * 540) parts << T("GIF files grow very large above 960 × 540");
        if (s.fps > 50) parts << T("GIF plays at most 50 frames a second, so it keeps every other frame (%1 a second)").arg(s.fps / 2);
    }
    m_info->setText(parts.join(QStringLiteral(" · ")) + QStringLiteral("."));
    const bool mp4TooBig = s.format == MovieWriter::Format::Mp4 && (s.size.width() > 4096 || s.size.height() > 2304);
    m_ok->setEnabled(loopReady && !m_searching && !mp4TooBig);
    m_ok->setToolTip(m_searching ? T("Still looking for a mini Mandelbrot.")
                     : !loopReady ? T("The loop needs a mini Mandelbrot in the view.")
                     : mp4TooBig ? T("MP4 works up to 4096 × 2304; choose a smaller size or PNG Frames.")
                                 : QString());
}

RecordSettings RecordDialog::settings() const
{
    RecordSettings s;
    s.loop = m_loop->isChecked();
    s.live = m_live->isChecked();
    s.liveAutopilot = m_liveAutopilot->isChecked();
    s.autopilot = m_autopilot->isChecked();
    s.seconds = m_seconds->value();
    s.fps = m_fps->currentText().toInt();
    s.size = QSize(m_w->value() & ~1, m_h->value() & ~1);
    s.samplesPerSide = m_aa->currentIndex() + 1;
    s.keyframes = !m_fullQuality->isChecked();
    s.format = MovieWriter::Format(m_format->currentIndex());
    s.minibrot = m_minibrot;
    if (s.loop && m_minibrot.found) {
        s.from = core::View::home(false);
        s.to = core::minibrotHome(m_minibrot);
    } else {
        s.from = core::View::home(false);   // the caller puts the formula's own home here
        s.to = m_end;
    }
    s.path = path();
    return s;
}
