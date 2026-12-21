// Drags the cards of the window to another place: up or down in their column, or into the other column, as in
// YT Arch. A card is picked up by its title or any empty part of it. While it is dragged, a see-through copy follows
// the pointer, the card itself shows faint at the place it will land, and the other cards slide aside to make room
// (at every move, not only when the card is let go). Let go outside the columns, everything slides back. Only its
// Hide / Show link folds a card; a click on the title does nothing.
//
// Locks: Lock Cards (setLocked) keeps every card still. A card locked on its own (setCardLocked, its padlock) can't
// be picked up, and keeps its place in its column (the same number of cards above it) while the others are moved
// around it.
//
// Traps it handles (Red Dawn, lessons-learned 14.1): once the dragged card is hidden it no longer gets the mouse on a
// real desktop, so a small widget on the window takes the mouse (grabMouse) before the card hides, and lets it go at
// the drop. (Not the place it lands: that changes column, and a widget given a new parent loses the grab.)
#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QSizePolicy>
#include <QString>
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
    // A card: its frame, its name (the settings' key) and its title row (the cursor and the tooltip go there).
    void addCard(QFrame* card, const QString& name, QWidget* titleRow);
    // Lock Cards: no card can be picked up (one being dragged is still let go as usual).
    void setLocked(bool locked);
    bool locked() const { return m_locked; }
    void setCardLocked(const QString& name, bool locked);   // its padlock: this card alone
    bool cardLocked(const QString& name) const;
    bool canMove(const QString& name) const;                // neither lock is on
    bool dragging() const { return m_drag != nullptr; }
    // Ends every slide now: each card stands where its column has it.
    void settle();

    // The steps the mouse takes, at global positions (the mouse events call these; tests call them directly).
    void press(QFrame* card, const QPoint& global);
    void moveTo(const QPoint& global);
    void release(const QPoint& global);
    // Tests: the column the dragged card would land in (0 left, 1 right), or -1.
    int spotColumn() const { return m_drag ? m_spotColumn : -1; }
    int slidesRunning() const { return int(m_slides.size()); }
    void setSlideMs(int ms) { m_slideMs = ms; }   // tests: 0, no sliding
    static constexpr int kSlideMs = 180;          // as YT Arch's and Biblioglot's cards

signals:
    void moved();   // a card was let go in another place than it was picked up from

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Column { QVBoxLayout* layout; QWidget* inner; QScrollArea* area; };
    struct Card { QString name; QWidget* titleRow = nullptr; bool fixed = false; };
    struct Plan {                              // a column during a drag: its locked cards stay at their places
        QList<QPair<int, QWidget*>> fixed;     // place in the column, card
        QList<QWidget*> free;                  // the others, in order (not the dragged card)
    };
    struct Slide { QPointer<QPropertyAnimation> anim; QPointer<QLabel> standIn; QSizePolicy policy; };

    bool movable(QFrame* card) const;
    void showDraggable(QFrame* card);
    QFrame* cardNamed(const QString& name) const;
    int columnOf(const QWidget* w) const;
    QList<QFrame*> cardsIn(int column) const;
    void place(int column, const QList<QWidget*>& seq);   // the column's layout gets these, from the top
    static QList<QWidget*> compose(const QList<QPair<int, QWidget*>>& fixed, const QList<QWidget*>& free);
    void pointerMoved(const QPoint& global);
    void handlePending();
    void start();
    int slotAt(int column, int y) const;
    void track(const QPoint& global);
    void putSpot(int column, int slot);
    void finish(const QPoint& global);
    QPoint shownAt(QWidget* card) const;       // where a card shows: its picture's place while it slides
    void slide(QWidget* card, const QPoint& from, const QPoint& to);
    void endSlide(QWidget* card);
    void autoScroll();

    QWidget* m_window;
    QList<Column> m_columns;
    QHash<QFrame*, Card> m_cards;
    QList<QFrame*> m_built;                    // in the order they were added
    bool m_locked = false;

    QFrame* m_pressed = nullptr;               // the card the button went down on
    QPoint m_pressGlobal;
    QFrame* m_drag = nullptr;                  // the card being dragged (hidden; its copy follows the pointer)
    QList<Plan> m_plans;                       // one per column, made when the drag starts
    int m_originColumn = -1;
    int m_originSlot = 0;
    int m_originStretch = 0;
    int m_spotColumn = -1;
    int m_spotSlot = -1;
    QPoint m_grabOffset;                       // where in the card it was picked up
    QPoint m_lastGlobal;
    QPointer<QLabel> m_ghost;                  // the see-through copy under the pointer
    QFrame* m_spot;                            // where the card will land: the card itself, faint
    QLabel* m_spotPicture;
    QWidget* m_grabber;                        // holds the mouse for the whole drag (a hidden card gets no more events)
    QHash<QWidget*, Slide> m_slides;
    int m_slideMs = kSlideMs;

    // A mouse can report its position a thousand times a second: only the newest one counts, about 60 times a second.
    bool m_hasPending = false;
    QPoint m_pending;
    QElapsedTimer m_sinceHandled;
    QTimer m_moveTimer;
    QTimer m_scrollTimer;                      // the column scrolls while the card is held near its top or bottom edge
};
