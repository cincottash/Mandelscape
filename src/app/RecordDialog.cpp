#include "RecordDialog.h"
#include "core/Tr.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

RecordDialog::RecordDialog(const core::View& current, bool canLoop, const QString& whyNoLoop, const QSize& windowSize,
                           QWidget* parent)
    : QDialog(parent), m_current(current), m_window(windowSize.width() & ~1, windowSize.height() & ~1)
{
    setWindowTitle(T("Record Zoom"));
    auto* lay = new QVBoxLayout(this);
    auto* intro = new QLabel(T("A zoom movie is computed frame by frame from the whole set into the picture on "
                               "screen, so zoom to where it should end before opening this. A live recording "
                               "keeps what the window shows, from now until Stop Recording: the autopilot's "
                               "flight, or your own zooming and dragging. Every other setting is ready as it is."));
    intro->setWordWrap(true);
    intro->setObjectName(QStringLiteral("muted"));
    lay->addWidget(intro);
    lay->addSpacing(4);
    auto* pathTitle = new QLabel(T("WHAT TO RECORD"));
    pathTitle->setObjectName(QStringLiteral("cardTitle"));
    lay->addWidget(pathTitle);
    m_zoomIn = new QRadioButton(T("Zoom In From the Whole Set to This View"));
    m_zoomIn->setToolTip(T("Starts fully zoomed out and dives into the view on screen, which ends the movie."));
    m_loop = new QRadioButton(T("Seamless Loop Into a Mini Mandelbrot"));
    m_loop->setToolTip(T("Dives from the whole set into a tiny copy of it inside this view. The copy looks "
                         "like the start, so the movie can repeat forever."));
    m_loop->setProperty("testId", QStringLiteral("loop"));
    m_live = new QRadioButton(T("What's on Screen, Live"));
    m_live->setProperty("testId", QStringLiteral("live"));
    m_live->setToolTip(T("Records the window as it is, from now until Stop Recording: nothing is computed twice, "
                         "so the movie is ready the moment it stops."));
    auto* group = new QButtonGroup(this);
    group->addButton(m_zoomIn);
    group->addButton(m_loop);
    group->addButton(m_live);
    m_zoomIn->setChecked(true);
    lay->addWidget(m_zoomIn);
    lay->addWidget(m_loop);
    m_loopInfo = new QLabel;
    m_loopInfo->setWordWrap(true);
    m_loopInfo->setObjectName(QStringLiteral("muted"));
    m_loopInfo->setContentsMargins(26, 0, 0, 0);
    lay->addWidget(m_loopInfo);
    if (!canLoop) {
        m_loop->setEnabled(false);
        m_loopInfo->setText(whyNoLoop);
    }
    lay->addWidget(m_live);
    m_liveAutopilot = new QCheckBox(T("Fly the Autopilot"));
    m_liveAutopilot->setProperty("testId", QStringLiteral("liveAutopilot"));
    m_liveAutopilot->setChecked(true);
    m_liveAutopilot->setToolTip(T("Starts the autopilot with the recording: it zooms in on its own, steering toward "
                                  "the richest detail. Off, the recording keeps whatever you do."));
    auto* apRow = new QHBoxLayout;
    apRow->setContentsMargins(26, 0, 0, 0);
    apRow->addWidget(m_liveAutopilot);
    apRow->addStretch();
    lay->addLayout(apRow);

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
    const double doublings = std::max(1.0, m_current.log10Magnification() * 3.3219);
    m_seconds->setValue(std::clamp(std::round(doublings), 5.0, 120.0));   // about one doubling per second
    secRow->addWidget(m_seconds);
    secRow->addStretch();
    form->addRow(T("Length"), secRow);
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
    m_ok->setText(T("Record…"));
    lay->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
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
        m_liveAutopilot->setEnabled(live);
        m_ok->setText(live ? T("Start Recording…") : T("Record…"));
        updateInfo();
        adjustSize();
    };
    applyMode();
    connect(m_live, &QRadioButton::toggled, this, applyMode);
    for (QSpinBox* b : {m_w, m_h}) connect(b, &QSpinBox::valueChanged, this, &RecordDialog::updateInfo);
    connect(m_seconds, &QDoubleSpinBox::valueChanged, this, &RecordDialog::updateInfo);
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
    });
    updateInfo();
    resize(520, sizeHint().height());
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
    m_loopInfo->setText(T("Looking for a mini Mandelbrot in this view…"));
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
            m_seconds->setValue(std::clamp(std::round(doublings * 1.2), 5.0, 600.0));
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
    m_loopInfo->setVisible(!m_loopInfo->text().isEmpty());   // no empty line between the choices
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
                                    : std::max(0.0, m_current.log10Magnification() * 3.3219);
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
        s.to = m_current;
    }
    return s;
}
