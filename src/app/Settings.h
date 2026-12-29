// Everything the app remembers between runs, saved as JSON in the app data folder.
#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

struct Settings {
    // The app's language ("en", "es"): asked at the first start, changed in File > Settings > Language.
    // Empty: not asked yet. Kept by Reset View Options and Reset Settings.
    QString language;

    // View options (View > Reset View Options)
    QString theme = QStringLiteral("dark");
    QStringList foldedCards = {QStringLiteral("EDGES"), QStringLiteral("INTERIOR"), QStringLiteral("EFFECTS"),
                               QStringLiteral("SPHERE")};
    bool cardsBothSides = true;       // the cards in two columns, one each side of the picture
    // Where the cards were dragged to (their titles in English capitals, top to bottom). Empty: the built-in order.
    QStringList cardsLeft, cardsRight;   // with the cards on both sides
    QStringList cardsOneColumn;          // with every card on the left
    bool lockCards = false;              // View > Lock Cards: dragging a card does nothing
    QStringList lockedCards;             // cards locked one by one (their padlock), by title in English capitals
    int leftColumnWidth = 0;             // the card columns' dragged widths in pixels; 0: the usual width
    int rightColumnWidth = 0;
    bool alwaysOnTop = false;
    int windowOpacity = 100;          // 30..100 %
    bool juliaPreview = false;        // the Julia set of the point under the pointer, in a corner
    int antiAliasing = 3;             // samples per pixel side once the view rests: 1..4
    QByteArray geometry;

    // Exploring
    int zoomSpeedPct = 100;           // 25..400: how far one wheel step zooms
    // View > Zooming: what is kept and computed ahead so a zoom shows a finished picture at once.
    // 0 classic (nothing), 1 the anti-aliasing samples kept, 2..4 that and pictures 1..3 levels ahead.
    int zooming = 3;
    bool zoomFade = true;             // new pictures fade in
    bool zoomSharpen = true;          // a picture shown magnified is sharpened meanwhile

    // The last session, restored at start
    QJsonObject session;              // a location (view, formula, colors)

    // Files
    QString lastFolder;
    QJsonObject recording;            // Record Zoom's format, size and quality, as chosen last (RecordDialog::choices)

    // The user's own palettes: [{"name": ..., "stops": [[position, "#RRGGBB"], ...]}, ...]
    QJsonArray customPalettes;

    bool load(const QString& path);
    bool save(const QString& path) const;
    void resetView();
};
