// Drags the cards of the window to another place: up or down in their column, or into the other column. A card is
// picked up by its title or any empty part of it. While it is dragged, a see-through copy follows the pointer, a
// dashed outline shows where it will land, and the other cards slide aside to make room (at every move, not only
// when the card is let go). Let go outside the columns, everything slides back.
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QSizePolicy>
#include <QTimer>

class QFrame;
class QLabel;
class QPropertyAnimation;
class QScrollArea;
class QVBoxLayout;
class QWidget;

class CardMover : public QObject {
    Q_OBJECT
public:
    explicit CardMover(QWidget* window);

    // A column: its layout (the cards first, then a stretch), the widget the layout is on, and its scroll area.
    void addColumn(QVBoxLayout* layout, QWidget* inner, QScrollArea* area);
    void addCard(QFrame* card);
    // Lock Cards: no card can be picked up (one being dragged is still let go as usual).
    void setLocked(bool locked);
    bool locked() const { return m_locked; }
    bool dragging() const { return m_drag != nullptr; }
    // Ends every slide now: each card stands where its column has it.
    void settle();

    // The steps the mouse takes, at global positions (the mouse events call these; tests call them directly).
    void press(QFrame* card, const QPoint& global);
    void moveTo(const QPoint& global);
    void release(const QPoint& global);
    // Tests: where the outline is (its column's number and its place among that column's layout items), or -1.
    int spotColumn() const;
    int slidesRunning() const { return int(m_slides.size()); }
    static constexpr int kSlideMs = 160;

signals:
    void moved();   // a card was let go in another place than it was picked up from

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Column { QVBoxLayout* layout; QWidget* inner; QScrollArea* area; };
    struct Slide { QPointer<QPropertyAnimation> anim; QPointer<QLabel> standIn; QSizePolicy policy; };

    void showDraggable(QFrame* card);
    int columnOf(const QWidget* w) const;
    QList<QFrame*> cardsIn(int column) const;
    void handlePending();
    void start();
    void track(const QPoint& global);
    void finish(const QPoint& global);
    // The card (of the column) the outline goes in front of for a pointer at height y of the column; null: the end.
    QFrame* slotBefore(int column, int y) const;
    void putSpot(int column, QFrame* before);
    int endIndex(int column) const;            // the layout index after the column's last card
    QPoint shownAt(QWidget* card) const;       // where a card shows: its picture's place while it slides
    void slide(QWidget* card, const QPoint& from, const QPoint& to);
    void endSlide(QWidget* card);
    void autoScroll();

    QWidget* m_window;
    QList<Column> m_columns;
    QSet<QFrame*> m_cards;
    bool m_locked = false;

    QFrame* m_pressed = nullptr;       // the card the button went down on
    QPoint m_pressGlobal;
    QFrame* m_drag = nullptr;          // the card being dragged (hidden; its copy follows the pointer)
    int m_originColumn = -1;
    QFrame* m_originBefore = nullptr;  // the card it stood in front of when picked up (null: the last one)
    QPoint m_grabOffset;               // where in the card it was picked up
    QPoint m_lastGlobal;
    QLabel* m_ghost = nullptr;         // the see-through copy under the pointer
    QFrame* m_spot;                    // the outline where the card will land
    QWidget* m_grabber;                // holds the mouse for the whole drag (a hidden card gets no more events)
    QHash<QWidget*, Slide> m_slides;

    // A mouse can report its position a thousand times a second: only the newest one counts, about 60 times a second.
    bool m_hasPending = false;
    QPoint m_pending;
    QElapsedTimer m_sinceHandled;
    QTimer m_moveTimer;
    QTimer m_scrollTimer;              // the column scrolls while the card is held near its top or bottom edge
};
