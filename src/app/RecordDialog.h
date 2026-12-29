// Record Zoom: the choices for a zoom movie (path, length, frame rate, size, format).
#pragma once

#include "MovieWriter.h"

#include "core/Minibrot.h"
#include "core/View.h"

#include <QDialog>
#include <QFutureWatcher>
#include <QJsonObject>
#include <QSize>
#include <QString>

#include <atomic>
#include <memory>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QRadioButton;
class QVBoxLayout;

struct RecordSettings {
    bool loop = false;              // a seamless loop into a mini Mandelbrot, or a zoom to a point
    bool autopilot = false;         // the zoom to a point: steered past the richest detail, or straight at it
    bool live = false;              // what's on screen, live, until stopped (seconds, anti-aliasing and the path unused)
    bool liveAutopilot = true;      // live: the autopilot flies meanwhile
    double seconds = 20;
    int fps = 30;
    QSize size{1920, 1080};
    int samplesPerSide = 2;
    MovieWriter::Format format = MovieWriter::Format::Mp4;
    core::View from, to;            // the path's ends (the loop's "to" is the minibrot's copy of the start)
    core::Minibrot minibrot;
    double crossfadeSeconds = 0.75; // loops only
    bool keyframes = true;          // frames from a keyframe per halving (fast); false: every frame computed in full
    QString path;                   // the movie's file, or the folder for PNG frames
    int frames() const { return std::max(2, int(std::lround(seconds * fps))); }
};

class RecordDialog : public QDialog {
    Q_OBJECT
public:
    // `canLoop` false (Julia sets, powers above 2) explains why the loop isn't offered.
    RecordDialog(const core::View& current, bool canLoop, const QString& whyNoLoop, const QSize& windowSize, QWidget* parent);
    ~RecordDialog() override;
    RecordSettings settings() const;

    // Fills in this view as the zoom's end (the point right-clicked in the picture) instead of the one on screen.
    void zoomTo(const core::View& v);
    // The deepest scale the fractal goes to, and whether the autopilot can steer through it.
    void setLimits(const core::FloatExp& deepest, bool autopilot);
    void setFolder(const QString& folder);       // where the movie goes unless another place is chosen
    QString folder() const { return m_folder; }
    // Format, size, frame rate and quality, kept between recordings (the flight always starts as Straight In).
    QJsonObject choices() const;
    void setChoices(const QJsonObject& o);

    void accept() override;

private:
    void updateInfo();
    void buildEnd(QVBoxLayout* lay);
    void setEnd(const core::View& v);            // shows it in the fields
    void endTyped();                             // reads the fields
    double zoomSeconds() const;                  // the length offered for the zoom to the point
    void autoLength(double seconds);             // unless a length was chosen by hand
    void browse();
    void showPath();
    QString path() const;
    void startSearch();
    void fillSizes();   // the sizes offered: any for a computed movie, the window's (or half) for a live one

    core::View m_current;                        // the one on screen
    core::View m_end;                            // where the zoom ends
    core::FloatExp m_deepest;                    // 0: no limit
    QString m_endError;                          // what is wrong with the typed numbers
    QWidget* m_endBox = nullptr;
    QString m_reBefore;                          // the X box's text before an edit (a paste adds a lot at once)
    QRadioButton* m_straight = nullptr;
    QRadioButton* m_autopilot = nullptr;
    QLineEdit* m_re = nullptr;
    QLineEdit* m_im = nullptr;
    QLineEdit* m_zoom = nullptr;
    bool m_lengthChosen = false, m_settingLength = false;
    QString m_folder, m_name;                    // the movie's place; the name has no extension
    QString m_replace;                           // a file chosen in the file dialog, which asked before replacing it
    QLineEdit* m_path = nullptr;
    QSize m_window;
    QRadioButton* m_zoomIn = nullptr;
    QRadioButton* m_loop = nullptr;
    QRadioButton* m_live = nullptr;
    QCheckBox* m_liveAutopilot = nullptr;
    QWidget* m_computedOnly = nullptr;   // what a live recording doesn't use
    QLabel* m_loopInfo = nullptr;
    QDoubleSpinBox* m_seconds = nullptr;
    QComboBox* m_fps = nullptr;
    QComboBox* m_size = nullptr;
    QSpinBox* m_w = nullptr;
    QSpinBox* m_h = nullptr;
    QComboBox* m_aa = nullptr;
    QCheckBox* m_fullQuality = nullptr;
    QComboBox* m_format = nullptr;
    QLabel* m_info = nullptr;
    QPushButton* m_ok = nullptr;
    core::Minibrot m_minibrot;
    bool m_searching = false;
    std::shared_ptr<std::atomic<bool>> m_cancel;
    QFutureWatcher<core::Minibrot>* m_watcher = nullptr;
};
