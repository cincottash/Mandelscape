#include "CardMover.h"

#include "core/Tr.h"

#include <QApplication>
#include <QEasingCurve>
#include <QEvent>
#include <QFrame>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPropertyAnimation>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>

CardMover::CardMover(QWidget* window) : QObject(window), m_window(window)
{
    // Where the card lands: the card itself, faint (YT Arch's and Biblioglot's cards).
    m_spot = new QFrame(window);
    m_spot->setObjectName(QStringLiteral("dropSpot"));
    m_spot->hide();
    m_spotPicture = new QLabel(m_spot);
    m_spotPicture->setAttribute(Qt::WA_TransparentForMouseEvents);
    // Once the drag has begun the card is hidden, and a hidden widget gets no more mouse events: this one holds
    // the mouse for the whole drag instead, wherever the pointer goes.
    m_grabber = new QWidget(window);
    m_grabber->setObjectName(QStringLiteral("cardGrabber"));
    m_grabber->setFixedSize(1, 1);
    m_grabber->setMouseTracking(true);   // moves without the button too: they show that a release was missed
    m_grabber->hide();
    m_grabber->installEventFilter(this);
    m_sinceHandled.start();
    m_moveTimer.setSingleShot(true);
    m_moveTimer.setInterval(16);
    connect(&m_moveTimer, &QTimer::timeout, this, [this] { handlePending(); });
    m_scrollTimer.setInterval(30);
    connect(&m_scrollTimer, &QTimer::timeout, this, [this] { autoScroll(); });
}

void CardMover::addColumn(QVBoxLayout* layout, QWidget* inner, QScrollArea* area)
{
    m_columns.append({layout, inner, area});
}

void CardMover::addCard(QFrame* card, const QString& name, QWidget* titleRow)
{
    m_cards.insert(card, {name, titleRow, false});
    m_built << card;
    card->installEventFilter(this);
    showDraggable(card);
}

// ---------------------------------------------------------------------------------------------------------------
// Locks

bool CardMover::movable(QFrame* card) const { return !m_locked && m_cards.contains(card) && !m_cards.value(card).fixed; }

void CardMover::showDraggable(QFrame* card)
{
    // The title shows an open hand and says the card can be dragged, or why it can't.
    const Card& c = m_cards[card];
    QString tip;
    if (movable(card)) tip = T("Drag to move this card (from its title or any empty part of it).");
    else if (!m_locked) tip = T("Locked in place: its padlock unlocks it.");
    else tip = T("Lock Cards is on: every card stays where it is.");
    const QList<QLabel*> labels = c.titleRow ? c.titleRow->findChildren<QLabel*>() : QList<QLabel*>();
    for (QLabel* l : labels) {
        l->setCursor(movable(card) ? Qt::OpenHandCursor : Qt::ArrowCursor);
        l->setToolTip(tip);
    }
}

void CardMover::setLocked(bool locked)
{
    m_locked = locked;
    for (QFrame* c : std::as_const(m_built)) showDraggable(c);
}

QFrame* CardMover::cardNamed(const QString& name) const
{
    for (QFrame* f : m_built)
        if (m_cards.value(f).name == name) return f;
    return nullptr;
}

void CardMover::setCardLocked(const QString& name, bool locked)
{
    QFrame* f = cardNamed(name);
    if (!f) return;
    m_cards[f].fixed = locked;
    showDraggable(f);
}

bool CardMover::cardLocked(const QString& name) const
{
    QFrame* f = cardNamed(name);
    return f && m_cards.value(f).fixed;
}

bool CardMover::canMove(const QString& name) const
{
    QFrame* f = cardNamed(name);
    return f && movable(f);
}

// ---------------------------------------------------------------------------------------------------------------
// Columns

int CardMover::columnOf(const QWidget* w) const
{
    for (int i = 0; i < m_columns.size(); ++i)
        if (m_columns[i].layout->indexOf(const_cast<QWidget*>(w)) >= 0) return i;
    return -1;
}

QList<QFrame*> CardMover::cardsIn(int column) const
{
    QList<QFrame*> out;
    if (column < 0 || column >= m_columns.size()) return out;
    const QVBoxLayout* l = m_columns[column].layout;
    for (int i = 0; i < l->count(); ++i)
        if (auto* f = qobject_cast<QFrame*>(l->itemAt(i)->widget()))
            if (m_cards.contains(f)) out << f;
    return out;
}

// The cards of a column in this order, from the top (the stretch stays below them). A card from another column is
// taken out of that one, keeping its share of the spare height.
void CardMover::place(int column, const QList<QWidget*>& seq)
{
    const Column& col = m_columns[column];
    for (int i = 0; i < seq.size(); ++i) {
        QWidget* w = seq.at(i);
        if (col.layout->indexOf(w) == i) continue;
        int stretch = 0;
        if (const int from = columnOf(w); from >= 0) {
            QVBoxLayout* l = m_columns[from].layout;
            stretch = l->stretch(l->indexOf(w));
            l->removeWidget(w);
        }
        if (w->parentWidget() != col.inner) {
            const bool wasHidden = w->isHidden();
            w->setParent(col.inner);   // a widget given a new parent is hidden: shown again unless it was before
            if (!wasHidden) w->show();
        }
        col.layout->insertWidget(i, w, stretch);
    }
}

// A column's cards with its locked ones at their places: free cards fill the other places, in order. A locked card
// whose place is past the end (its column has fewer cards now) comes last.
QList<QWidget*> CardMover::compose(const QList<QPair<int, QWidget*>>& fixed, const QList<QWidget*>& free)
{
    QList<QWidget*> out;
    const int n = int(fixed.size() + free.size());
    int fi = 0, li = 0;
    for (int i = 0; i < n; ++i) {
        if (li < fixed.size() && (fixed.at(li).first <= i || fi >= free.size())) out << fixed.at(li++).second;
        else out << free.at(fi++);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// The mouse

bool CardMover::eventFilter(QObject* watched, QEvent* e)
{
    const QEvent::Type t = e->type();
    if (watched == m_grabber) {   // during a drag it has the mouse
        if (!m_drag) return false;
        auto* me = static_cast<QMouseEvent*>(e);
        if (t == QEvent::MouseMove) {
            if (!(me->buttons() & Qt::LeftButton)) release(me->globalPosition().toPoint());   // a release was missed
            else moveTo(me->globalPosition().toPoint());
            return true;
        }
        if (t == QEvent::MouseButtonRelease && me->button() == Qt::LeftButton) {
            release(me->globalPosition().toPoint());
            return true;
        }
        return t == QEvent::MouseButtonPress || t == QEvent::MouseButtonDblClick;
    }
    auto* card = qobject_cast<QFrame*>(watched);
    if (!card || !m_cards.contains(card)) return false;
    auto* me = static_cast<QMouseEvent*>(e);
    // Any press that reaches the card: its title, its empty space or plain text. Buttons, fields, sliders and lists
    // keep their own presses, so they never get here.
    if (t == QEvent::MouseButtonPress && me->button() == Qt::LeftButton && !m_drag) {
        press(card, me->globalPosition().toPoint());
        return true;
    }
    if (t == QEvent::MouseMove && m_pressed == card) {
        moveTo(me->globalPosition().toPoint());
        return true;
    }
    if (t == QEvent::MouseButtonRelease && m_pressed == card) {
        release(me->globalPosition().toPoint());
        return true;
    }
    return false;
}

void CardMover::press(QFrame* card, const QPoint& global)
{
    if (m_drag || !m_cards.contains(card)) return;
    m_pressed = card;
    m_pressGlobal = global;
}

void CardMover::moveTo(const QPoint& global)
{
    if (!m_pressed) return;
    m_pending = global;
    m_hasPending = true;
    if (!m_drag) {   // the drag starts at once: the card hides and its copy appears under the pointer
        handlePending();
        return;
    }
    pointerMoved(global);
}

void CardMover::pointerMoved(const QPoint& global)
{
    m_pending = global;
    m_hasPending = true;
    if (m_sinceHandled.elapsed() >= 16) {
        m_moveTimer.stop();
        handlePending();
    } else if (!m_moveTimer.isActive()) {
        m_moveTimer.start();
    }
}

void CardMover::release(const QPoint& global)
{
    m_moveTimer.stop();
    QFrame* pressed = m_pressed;
    if (!m_drag && pressed) {
        // A click: no drag began, nothing happens (only Hide / Show fold a card).
        const bool moved = (global - m_pressGlobal).manhattanLength() >= QApplication::startDragDistance();
        m_pressed = nullptr;
        m_hasPending = false;
        if (!moved || !movable(pressed)) return;
        m_pressed = pressed;   // a quick drag that hasn't started yet: start it now
    }
    m_pending = global;
    m_hasPending = true;
    handlePending();
    m_pressed = nullptr;
    if (m_drag) finish(global);
}

void CardMover::handlePending()
{
    if (!m_hasPending || !m_pressed) return;
    const QPoint pos = m_pending;
    m_hasPending = false;
    m_sinceHandled.restart();
    if (!m_drag) {
        if (!movable(m_pressed)) return;
        if ((pos - m_pressGlobal).manhattanLength() < QApplication::startDragDistance()) return;
        start();
        if (!m_drag) return;
    }
    track(pos);
}

// ---------------------------------------------------------------------------------------------------------------
// The drag

void CardMover::start()
{
    QFrame* card = m_pressed;
    const int column = columnOf(card);
    if (column < 0) return;
    settle();
    // Each column's plan: its locked cards keep their places (counted with the dragged card where it is now), the
    // others are free to move.
    m_plans.clear();
    for (int c = 0; c < m_columns.size(); ++c) {
        Plan p;
        const QList<QFrame*> cards = cardsIn(c);
        for (int i = 0; i < cards.size(); ++i) {
            QFrame* f = cards.at(i);
            if (f == card) m_originSlot = int(p.free.size());
            else if (m_cards.value(f).fixed) p.fixed.append({i, f});
            else p.free << f;
        }
        m_plans << p;
    }
    const Column& col = m_columns[column];
    m_drag = card;
    m_originColumn = column;
    m_spotColumn = column;
    m_spotSlot = m_originSlot;
    m_grabOffset = card->mapFromGlobal(m_pressGlobal);
    // The copy under the pointer is a little see-through, the card left at its place faint (0.85 and 0.3, as YT Arch
    // and Biblioglot). Both are drawn once, into pictures (an opacity effect would redraw them at every move).
    const QPixmap shot = card->grab();
    auto faded = [&shot](qreal opacity) {
        QPixmap pix(shot.size());
        pix.setDevicePixelRatio(shot.devicePixelRatio());
        pix.fill(Qt::transparent);
        QPainter p(&pix);
        p.setOpacity(opacity);
        p.drawPixmap(0, 0, shot);
        return pix;
    };
    m_spotPicture->setPixmap(faded(0.3));
    m_spotPicture->setGeometry(0, 0, card->width(), card->height());
    m_ghost = new QLabel(m_window);
    m_ghost->setPixmap(faded(0.85));
    m_ghost->setFixedSize(card->size());
    m_ghost->setAttribute(Qt::WA_TransparentForMouseEvents);
    // The faint card takes the card's place.
    const int at = col.layout->indexOf(card);
    m_originStretch = col.layout->stretch(at);
    m_spot->setParent(col.inner);
    m_spot->setFixedHeight(card->height());
    col.layout->removeWidget(card);
    col.layout->insertWidget(at, m_spot);
    m_spot->show();
    m_grabber->move(0, 0);
    m_grabber->show();
    m_grabber->raise();
    m_grabber->grabMouse();   // before the card hides: from now on every move and the release come here
    card->hide();
    col.layout->activate();
    m_ghost->move(m_window->mapFromGlobal(m_pressGlobal) - m_grabOffset);
    m_ghost->show();
    m_ghost->raise();
    QApplication::setOverrideCursor(Qt::ClosedHandCursor);
    m_scrollTimer.start();
}

// The place among the column's free cards for a pointer at height y of the column: in front of the first one whose
// middle is below y (where the layout has it, not where it is in the middle of sliding). This doesn't flip back and
// forth: whichever side the place moves to, the pointer stays on the same side of the next card's middle.
int CardMover::slotAt(int column, int y) const
{
    const Plan& p = m_plans.at(column);
    const QVBoxLayout* layout = m_columns[column].layout;
    for (int i = 0; i < p.free.size(); ++i) {
        QWidget* c = p.free.at(i);
        const bool shown = c->isVisible() || m_slides.contains(c);   // a sliding card is hidden behind its picture
        if (shown && y < layout->itemAt(layout->indexOf(c))->geometry().center().y()) return i;
    }
    return int(p.free.size());
}

void CardMover::track(const QPoint& global)
{
    m_lastGlobal = global;
    if (m_ghost) m_ghost->move(m_window->mapFromGlobal(global) - m_grabOffset);
    for (int c = 0; c < m_columns.size(); ++c) {
        const Column& col = m_columns[c];
        if (!col.area->isVisible() || !col.area->rect().contains(col.area->mapFromGlobal(global))) continue;
        putSpot(c, slotAt(c, col.inner->mapFromGlobal(global).y()));
        return;
    }
    putSpot(m_originColumn, m_originSlot);   // outside the columns: back where it came from
}

void CardMover::putSpot(int column, int index)
{
    if (column == m_spotColumn && index == m_spotSlot) return;
    QList<int> touched = {m_spotColumn};
    if (column != m_spotColumn) touched << column;
    QHash<QWidget*, QPoint> before;
    for (int c : touched)
        for (QFrame* f : cardsIn(c)) before.insert(f, shownAt(f));
    m_columns[m_spotColumn].layout->removeWidget(m_spot);
    m_spotColumn = column;
    m_spotSlot = index;
    if (m_spot->parentWidget() != m_columns[column].inner) m_spot->setParent(m_columns[column].inner);
    for (int c : touched) {
        QList<QWidget*> free = m_plans.at(c).free;
        if (c == column) free.insert(index, m_spot);
        place(c, compose(m_plans.at(c).fixed, free));
    }
    m_spot->show();
    for (int c : touched) m_columns[c].layout->activate();   // every card gets its new place at once...
    for (auto it = before.cbegin(); it != before.cend(); ++it) {
        QWidget* card = it.key();
        if (card->isHidden() && !m_slides.contains(card)) continue;
        const int c = columnOf(card);
        if (c < 0) continue;
        const QVBoxLayout* l = m_columns[c].layout;
        const QPoint now = l->itemAt(l->indexOf(card))->geometry().topLeft();
        if (now != it.value()) slide(card, it.value(), now);   // ...and is slid there from where it was
    }
}

QPoint CardMover::shownAt(QWidget* card) const
{
    const auto it = m_slides.constFind(card);
    return (it != m_slides.cend() && it->standIn) ? it->standIn->pos() : card->pos();
}

// A picture of the card slides from `from` to `to`; the card itself waits at `to`, hidden (its room kept), and shows
// again when the picture arrives. Moving the live card would draw everything in it again at every step.
void CardMover::slide(QWidget* card, const QPoint& from, const QPoint& to)
{
    if (m_slideMs <= 0) return;
    auto it = m_slides.find(card);
    if (it != m_slides.end() && it->anim && it->standIn) {   // already sliding: its picture turns to the new place
        if (it->standIn->parentWidget() == card->parentWidget()) {
            it->anim->stop();
            it->anim->setStartValue(it->standIn->pos());
            it->anim->setEndValue(to);
            it->anim->start();
            return;
        }
        endSlide(card);   // it changed column meanwhile: a new picture there
    }
    Slide s;
    s.standIn = new QLabel(card->parentWidget());
    s.standIn->setPixmap(card->grab());
    s.standIn->setFixedSize(card->size());
    s.standIn->setAttribute(Qt::WA_TransparentForMouseEvents);
    s.standIn->move(from);
    s.standIn->show();
    s.standIn->raise();
    s.policy = card->sizePolicy();
    QSizePolicy keep = s.policy;
    keep.setRetainSizeWhenHidden(true);   // hidden, it keeps its room in the column
    card->setSizePolicy(keep);
    card->hide();
    s.anim = new QPropertyAnimation(s.standIn, "pos", this);
    s.anim->setDuration(m_slideMs);
    s.anim->setEasingCurve(QEasingCurve::OutCubic);
    s.anim->setStartValue(from);
    s.anim->setEndValue(to);
    connect(s.anim, &QPropertyAnimation::finished, this, [this, card] { endSlide(card); });
    m_slides.insert(card, s);
    s.anim->start();
}

void CardMover::endSlide(QWidget* card)
{
    const auto it = m_slides.find(card);
    if (it == m_slides.end()) return;
    const Slide s = *it;
    m_slides.erase(it);
    if (s.anim) {
        s.anim->stop();
        s.anim->deleteLater();
    }
    card->setSizePolicy(s.policy);
    card->show();
    if (s.standIn) {
        s.standIn->hide();
        s.standIn->deleteLater();
    }
}

void CardMover::settle()
{
    const QList<QWidget*> sliding = m_slides.keys();
    for (QWidget* c : sliding) endSlide(c);
}

void CardMover::finish(const QPoint& global)
{
    // The card takes the faint card's place, sliding there from where its copy was.
    track(global);
    m_scrollTimer.stop();
    QFrame* card = m_drag;
    m_drag = nullptr;
    const int column = m_spotColumn;
    const Column& col = m_columns[column];
    const int at = col.layout->indexOf(m_spot);
    const QPoint fromHere = m_ghost ? col.inner->mapFromGlobal(m_ghost->mapToGlobal(QPoint(0, 0))) : card->pos();
    m_grabber->releaseMouse();
    m_grabber->hide();
    col.layout->removeWidget(m_spot);
    m_spot->hide();
    if (card->parentWidget() != col.inner) card->setParent(col.inner);
    // Back in its own column it keeps its share of the spare height; elsewhere the window shares it out again.
    col.layout->insertWidget(at, card, column == m_originColumn ? m_originStretch : 0);
    card->show();
    col.layout->activate();
    slide(card, fromHere, col.layout->itemAt(at)->geometry().topLeft());
    if (m_ghost) {
        m_ghost->hide();
        m_ghost->deleteLater();
    }
    QApplication::restoreOverrideCursor();
    const bool movedIt = column != m_originColumn || m_spotSlot != m_originSlot;
    m_spotColumn = m_spotSlot = -1;
    m_plans.clear();
    if (movedIt) emit moved();
}

void CardMover::autoScroll()
{
    if (!m_drag) return;
    for (const Column& c : std::as_const(m_columns)) {
        QScrollArea* area = c.area;
        if (!area || !area->isVisible()) continue;
        const QPoint p = area->mapFromGlobal(m_lastGlobal);
        if (p.x() < 0 || p.x() >= area->width()) continue;
        const int edge = 36;
        int step = 0;
        if (p.y() < edge) step = -14;
        else if (p.y() > area->height() - edge) step = 14;
        if (step == 0) continue;
        QScrollBar* bar = area->verticalScrollBar();
        const int was = bar->value();
        bar->setValue(was + step);
        if (bar->value() != was) track(m_lastGlobal);
    }
}
