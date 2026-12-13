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
    m_spot = new QFrame(window);
    m_spot->setObjectName(QStringLiteral("dropSpot"));
    m_spot->hide();
    // Once the drag has begun the card is hidden, and a hidden widget gets no more mouse events: this one holds
    // the mouse for the whole drag instead, wherever the pointer goes.
    m_grabber = new QWidget(window);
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

void CardMover::addCard(QFrame* card)
{
    m_cards.insert(card);
    card->installEventFilter(this);
    showDraggable(card);
}

void CardMover::showDraggable(QFrame* card)
{
    // The title shows an open hand and says the card can be dragged, unless the cards are locked.
    if (auto* title = card->findChild<QLabel*>(QStringLiteral("cardTitle"))) {
        if (m_locked) {
            title->unsetCursor();
            title->setToolTip(QString());
        } else {
            title->setCursor(Qt::OpenHandCursor);
            title->setToolTip(T("Drag to move this card (from its title or any empty part of it)."));
        }
    }
}

void CardMover::setLocked(bool locked)
{
    m_locked = locked;
    for (QFrame* c : std::as_const(m_cards)) showDraggable(c);
}

int CardMover::columnOf(const QWidget* w) const
{
    for (int i = 0; i < m_columns.size(); ++i)
        if (m_columns[i].layout->indexOf(const_cast<QWidget*>(w)) >= 0) return i;
    return -1;
}

int CardMover::spotColumn() const
{
    return m_drag ? columnOf(m_spot) : -1;
}

QList<QFrame*> CardMover::cardsIn(int column) const
{
    QList<QFrame*> out;
    QVBoxLayout* l = m_columns[column].layout;
    for (int i = 0; i < l->count(); ++i)
        if (auto* f = qobject_cast<QFrame*>(l->itemAt(i)->widget()); f && m_cards.contains(f)) out << f;
    return out;
}

int CardMover::endIndex(int column) const
{
    QVBoxLayout* l = m_columns[column].layout;
    int end = 0;
    for (int i = 0; i < l->count(); ++i)
        if (auto* f = qobject_cast<QFrame*>(l->itemAt(i)->widget()); f && (f == m_spot || m_cards.contains(f))) end = i + 1;
    return end;
}

bool CardMover::eventFilter(QObject* watched, QEvent* e)
{
    const QEvent::Type t = e->type();
    if (watched == m_grabber) {   // during the drag
        if (!m_drag) return false;
        if (t == QEvent::MouseMove) {
            auto* me = static_cast<QMouseEvent*>(e);
            if (!(me->buttons() & Qt::LeftButton)) release(me->globalPosition().toPoint());   // the release was missed
            else moveTo(me->globalPosition().toPoint());
            return true;
        }
        if (t == QEvent::MouseButtonRelease && static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {
            release(static_cast<QMouseEvent*>(e)->globalPosition().toPoint());
            return true;
        }
        return t == QEvent::MouseButtonPress || t == QEvent::MouseButtonDblClick;
    }
    auto* card = qobject_cast<QFrame*>(watched);
    if (!card || !m_cards.contains(card)) return false;
    if (t == QEvent::MouseButtonPress && static_cast<QMouseEvent*>(e)->button() == Qt::LeftButton) {
        // Any press that reaches the card: its title, its empty space or plain text. Buttons, sliders, fields and
        // lists keep their own presses, so they never get here.
        if (!m_locked && !m_drag) {
            press(card, static_cast<QMouseEvent*>(e)->globalPosition().toPoint());
            return true;
        }
    } else if (t == QEvent::MouseMove && m_pressed == card) {
        moveTo(static_cast<QMouseEvent*>(e)->globalPosition().toPoint());
        return true;
    } else if (t == QEvent::MouseButtonRelease && m_pressed == card) {
        release(static_cast<QMouseEvent*>(e)->globalPosition().toPoint());
        return true;
    }
    return false;
}

void CardMover::press(QFrame* card, const QPoint& global)
{
    if (m_locked || m_drag || !m_cards.contains(card)) return;
    m_pressed = card;
    m_pressGlobal = global;
}

void CardMover::moveTo(const QPoint& global)
{
    if (!m_pressed) return;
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
    if (!m_pressed) return;
    m_moveTimer.stop();
    m_pending = global;
    m_hasPending = true;
    handlePending();   // a quick drag may not have started yet
    m_pressed = nullptr;
    if (m_drag) finish(global);
}

void CardMover::handlePending()
{
    if (!m_hasPending || !m_pressed) return;
    m_hasPending = false;
    m_sinceHandled.restart();
    if (!m_drag) {
        if ((m_pending - m_pressGlobal).manhattanLength() < QApplication::startDragDistance()) return;
        start();
        if (!m_drag) return;
    }
    track(m_pending);
}

void CardMover::start()
{
    QFrame* card = m_pressed;
    const int column = columnOf(card);
    if (column < 0) return;
    settle();
    const Column& col = m_columns[column];
    m_drag = card;
    m_originColumn = column;
    const QList<QFrame*> cards = cardsIn(column);
    const int at = int(cards.indexOf(card));
    m_originBefore = nullptr;
    for (int i = at + 1; i < cards.size() && !m_originBefore; ++i)
        if (!cards[i]->isHidden()) m_originBefore = cards[i];
    m_grabOffset = card->mapFromGlobal(m_pressGlobal);
    // The copy is drawn see-through once, into a picture: an opacity effect would draw the card, and whatever it
    // covers, again at every move.
    const QPixmap shot = card->grab();
    QPixmap pix(shot.size());
    pix.setDevicePixelRatio(shot.devicePixelRatio());
    pix.fill(Qt::transparent);
    {
        QPainter p(&pix);
        p.setOpacity(0.8);
        p.drawPixmap(0, 0, shot);
    }
    m_ghost = new QLabel(m_window);
    m_ghost->setPixmap(pix);
    m_ghost->setFixedSize(card->size());
    m_ghost->setAttribute(Qt::WA_TransparentForMouseEvents);
    // The outline takes the card's place in the column.
    const int index = col.layout->indexOf(card);
    m_spot->setParent(col.inner);
    m_spot->setFixedHeight(card->height());
    col.layout->removeWidget(card);
    col.layout->insertWidget(index, m_spot);
    m_spot->show();
    m_grabber->move(0, 0);
    m_grabber->show();
    m_grabber->raise();
    m_grabber->grabMouse();   // before the card hides: from now on every move and the release come here
    card->hide();
    col.layout->activate();
    m_ghost->show();
    m_ghost->raise();
    QApplication::setOverrideCursor(Qt::ClosedHandCursor);
    m_scrollTimer.start();
}

QFrame* CardMover::slotBefore(int column, int y) const
{
    // In front of the first card whose middle is below y (where the layout has that card, not where it is in the
    // middle of sliding).
    QVBoxLayout* l = m_columns[column].layout;
    for (QFrame* c : cardsIn(column)) {
        const bool shown = !c->isHidden() || m_slides.contains(c);   // a sliding card is hidden behind its picture
        if (shown && y < l->itemAt(l->indexOf(c))->geometry().center().y()) return c;
    }
    return nullptr;
}

void CardMover::track(const QPoint& global)
{
    m_lastGlobal = global;
    m_ghost->move(m_window->mapFromGlobal(global) - m_grabOffset);
    for (int i = 0; i < m_columns.size(); ++i) {
        const Column& c = m_columns[i];
        if (!c.area->isVisible() || !c.area->rect().contains(c.area->mapFromGlobal(global))) continue;
        putSpot(i, slotBefore(i, c.inner->mapFromGlobal(global).y()));
        return;
    }
    putSpot(m_originColumn, m_originBefore);   // outside the columns: back where it came from
}

void CardMover::putSpot(int column, QFrame* before)
{
    const int from = columnOf(m_spot);
    if (from == column) {
        // Already there? (The next shown card after the outline is `before`.)
        QFrame* next = nullptr;
        const QList<QFrame*> cards = cardsIn(column);
        QVBoxLayout* l = m_columns[column].layout;
        const int spotAt = l->indexOf(m_spot);
        for (QFrame* c : cards)
            if (l->indexOf(c) > spotAt && (!c->isHidden() || m_slides.contains(c))) {
                next = c;
                break;
            }
        if (next == before) return;
    }
    QHash<QWidget*, QPoint> was;
    for (int i : {from, column})
        if (i >= 0)
            for (QFrame* c : cardsIn(i)) was.insert(c, shownAt(c));
    if (from >= 0) m_columns[from].layout->removeWidget(m_spot);
    const Column& col = m_columns[column];
    if (m_spot->parentWidget() != col.inner) m_spot->setParent(col.inner);
    col.layout->insertWidget(before ? col.layout->indexOf(before) : endIndex(column), m_spot);
    m_spot->show();
    // Every card gets its new place at once, and is slid there from where it was.
    for (int i : {from, column})
        if (i >= 0) m_columns[i].layout->activate();
    for (auto it = was.constBegin(); it != was.constEnd(); ++it) {
        QWidget* c = it.key();
        if (c->isHidden() && !m_slides.contains(c)) continue;
        const int ci = columnOf(c);
        if (ci < 0) continue;
        QVBoxLayout* l = m_columns[ci].layout;
        const QPoint now = l->itemAt(l->indexOf(c))->geometry().topLeft();
        if (now != it.value()) slide(c, it.value(), now);
    }
}

QPoint CardMover::shownAt(QWidget* card) const
{
    const auto it = m_slides.constFind(card);
    return (it != m_slides.constEnd() && it->standIn) ? it->standIn->pos() : card->pos();
}

void CardMover::slide(QWidget* card, const QPoint& from, const QPoint& to)
{
    // A picture of the card slides; the card itself waits at the end, hidden (its room kept), and shows again when
    // the picture arrives. Moving the live card would draw everything in it again at every step.
    if (const auto it = m_slides.find(card); it != m_slides.end() && it->anim && it->standIn) {
        it->anim->stop();   // already sliding: its picture turns to the new place
        if (it->standIn->parentWidget() != card->parentWidget()) {
            const QPoint at = it->standIn->pos();
            it->standIn->setParent(card->parentWidget());
            it->standIn->move(at);
            it->standIn->show();
            it->standIn->raise();
        }
        it->anim->setStartValue(it->standIn->pos());
        it->anim->setEndValue(to);
        it->anim->start();
        return;
    }
    auto* standIn = new QLabel(card->parentWidget());
    standIn->setPixmap(card->grab());
    standIn->setFixedSize(card->size());
    standIn->setAttribute(Qt::WA_TransparentForMouseEvents);
    standIn->move(from);
    standIn->show();
    standIn->raise();
    Slide s;
    s.policy = card->sizePolicy();
    QSizePolicy keep = s.policy;
    keep.setRetainSizeWhenHidden(true);   // hidden, it keeps its room in the column
    card->setSizePolicy(keep);
    card->hide();
    auto* anim = new QPropertyAnimation(standIn, "pos", this);
    anim->setDuration(kSlideMs);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    anim->setStartValue(from);
    anim->setEndValue(to);
    connect(anim, &QPropertyAnimation::finished, this, [this, card] { endSlide(card); });
    s.anim = anim;
    s.standIn = standIn;
    m_slides.insert(card, s);
    anim->start();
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
    // The card takes the outline's place, sliding there from where its copy was.
    track(global);
    m_scrollTimer.stop();
    QFrame* card = m_drag;
    m_drag = nullptr;
    const int column = columnOf(m_spot);
    const Column& col = m_columns[column];
    const int at = col.layout->indexOf(m_spot);
    const QPoint fromHere = col.inner->mapFromGlobal(m_ghost->mapToGlobal(QPoint(0, 0)));
    m_grabber->releaseMouse();
    m_grabber->hide();
    col.layout->removeWidget(m_spot);
    m_spot->hide();
    col.layout->insertWidget(at, card);
    card->show();
    col.layout->activate();
    slide(card, fromHere, col.layout->itemAt(at)->geometry().topLeft());
    m_ghost->hide();
    m_ghost->deleteLater();
    m_ghost = nullptr;
    QApplication::restoreOverrideCursor();
    // Moved? (Another column, or another card after it.)
    QFrame* nowBefore = nullptr;
    const QList<QFrame*> cards = cardsIn(column);
    for (int i = int(cards.indexOf(card)) + 1; i < cards.size() && !nowBefore; ++i)
        if (!cards[i]->isHidden() || m_slides.contains(cards[i])) nowBefore = cards[i];
    if (column != m_originColumn || nowBefore != m_originBefore) emit moved();
}

void CardMover::autoScroll()
{
    if (!m_drag) return;
    for (const Column& c : std::as_const(m_columns)) {
        if (!c.area->isVisible()) continue;
        const QPoint p = c.area->mapFromGlobal(m_lastGlobal);
        if (p.x() < 0 || p.x() >= c.area->width()) continue;
        const int edge = 36;
        int step = 0;
        if (p.y() < edge) step = -14;
        else if (p.y() > c.area->height() - edge) step = 14;
        if (step == 0) continue;
        QScrollBar* bar = c.area->verticalScrollBar();
        const int before = bar->value();
        bar->setValue(before + step);
        if (bar->value() != before) track(m_lastGlobal);
    }
}
