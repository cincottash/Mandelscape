#include "PanelEdge.h"

#include "core/Tr.h"

#include <QContextMenuEvent>
#include <QEvent>
#include <QMenu>
#include <QMouseEvent>

PanelEdge::PanelEdge(QWidget* panel, Side side, int width, const char* testId)
    : QWidget(panel->parentWidget()), m_panel(panel), m_side(side), m_width(width)
{
    setCursor(Qt::SizeHorCursor);
    setToolTip(T("Drag to make the column wider or narrower; double-click for its usual width."));
    setProperty("testId", testId);
    setFocusPolicy(Qt::NoFocus);
    panel->installEventFilter(this);
    if (parentWidget()) parentWidget()->installEventFilter(this);
    m_moveTimer.setSingleShot(true);
    m_moveTimer.setInterval(16);
    connect(&m_moveTimer, &QTimer::timeout, this, [this] { sendPending(); });
    m_sinceSent.start();
    place();
}

void PanelEdge::place()
{
    // In the gap beside the panel's edge, above everything there.
    const QRect r = m_panel->geometry();
    const int x = m_side == Side::Right ? r.right() + 1 : r.left() - m_width;
    setGeometry(x, r.top(), m_width, r.height());
    setVisible(m_panel->isVisibleTo(parentWidget()));
    raise();
}

bool PanelEdge::eventFilter(QObject* o, QEvent* e)
{
    const QEvent::Type t = e->type();
    if (o == m_panel && (t == QEvent::Resize || t == QEvent::Move || t == QEvent::Show || t == QEvent::Hide)) place();
    else if (o == parentWidget() && t == QEvent::ChildAdded) raise();   // a widget added later goes on top otherwise
    return QWidget::eventFilter(o, e);
}

int PanelEdge::widthAt(qreal x) const
{
    const int moved = int(x - m_startX);
    return m_startWidth + (m_side == Side::Right ? moved : -moved);
}

void PanelEdge::mousePressEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;
    m_startX = e->globalPosition().x();
    m_startWidth = m_panel->width();
    m_dragging = true;
}

void PanelEdge::mouseMoveEvent(QMouseEvent* e)
{
    if (!m_dragging) return;
    // A mouse can report its position a thousand times a second, and each width lays the window out again: only the
    // newest counts, about 60 times a second.
    m_pending = widthAt(e->globalPosition().x());
    if (m_sinceSent.elapsed() >= 16) {
        m_moveTimer.stop();
        sendPending();
    } else if (!m_moveTimer.isActive()) {
        m_moveTimer.start();
    }
}

void PanelEdge::sendPending()
{
    if (m_pending < 0) return;
    const int w = m_pending;
    m_pending = -1;
    m_sinceSent.restart();
    if (moving) moving(w);
}

void PanelEdge::mouseReleaseEvent(QMouseEvent* e)
{
    if (!m_dragging || e->button() != Qt::LeftButton) return;
    m_dragging = false;
    m_moveTimer.stop();
    m_pending = -1;
    if (done) done(widthAt(e->globalPosition().x()));
}

// Double-click: back to the usual width.
void PanelEdge::mouseDoubleClickEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton) return;
    m_dragging = false;
    m_moveTimer.stop();
    m_pending = -1;
    if (reset) reset();
}

QMenu* PanelEdge::menu()
{
    auto* m = new QMenu(this);
    m->setAttribute(Qt::WA_DeleteOnClose);
    QAction* a = m->addAction(T("Reset Column Width"), this, [this] {
        if (reset) reset();
    });
    a->setProperty("testId", "columnResetWidth");
    return m;
}

void PanelEdge::contextMenuEvent(QContextMenuEvent* e)
{
    menu()->popup(e->globalPos());
}
