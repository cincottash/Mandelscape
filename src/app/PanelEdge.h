// A column's edge, dragged to make the column wider or narrower, as YT Arch's PanelEdge (and Biblioglot's): the
// left column's right edge and the right column's left edge, beside the picture. A strip with the resize pointer,
// drawn as nothing, in the gap beside the column, above the neighbours.
//
// While it is dragged, `moving` gets the width asked for (at most about 60 times a second, the newest one); on
// release, `done`. A double-click asks for the usual width (`reset`); a right-click shows Reset Column Width.
#pragma once

#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>

#include <functional>

class QMenu;

class PanelEdge : public QWidget {
public:
    enum class Side { Right, Left };   // which edge of the panel: dragging it outward makes the panel wider
    // width: how wide the strip is (it sits in the gap beside the panel).
    PanelEdge(QWidget* panel, Side side, int width, const char* testId);
    void place();
    QWidget* panel() const { return m_panel; }
    QMenu* menu();   // the right-click menu (the tests read it without opening it)

    std::function<void(int)> moving, done;
    std::function<void()> reset;

protected:
    bool eventFilter(QObject* o, QEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;

private:
    int widthAt(qreal x) const;
    void sendPending();

    QWidget* m_panel;
    Side m_side;
    int m_width;
    qreal m_startX = 0;
    int m_startWidth = 0;
    bool m_dragging = false;
    int m_pending = -1;
    QElapsedTimer m_sinceSent;
    QTimer m_moveTimer;
};
