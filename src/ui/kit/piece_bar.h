// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI [ui-i]: the classic progress cell of the Transfers lists as a map of the file.
//
// The look of the original WinMX bar (a 6-px block, a 2-px gap, then a bar with a 1-px outline in the
// bar colour, flat colours, the text centred and inverted over the fill) stretched over the whole cell.
// With a map (TransferInfo::pieceMap / pieceFill) the bar shows the file from its first byte (left)
// to its last byte (right), one flat colour per pixel column:
//   verified       the bar colour (colors/progressBar, the classic blue)
//   partly there   [bar-1] one of kTones flat tones between the background and the bar colour, by the column's
//                  verified share (1 ... 254 in kTones bins of equal width): the more there, the nearer the bar
//                  colour. The tones cut the mix of the two colours where the steps a person sees are equal
//                  (CIELAB distance), at 1/8 ... 7/8 of the way, so none is the background or the bar colour, in
//                  the user's own colours too. (Before: one tone for every share, so a torrent, whose parts come
//                  from all over the file, looked the same at 10 % and at 80 %.)
//   arriving now   colors/progressActive (green: the colour of the original WinMX for "transferring"); wins over the
//                  rest, so a single cell in progress stays visible at any width
//   missing        the bar background (colors/progressBackground)
// Columns are full height, so a glyph of the centred text changes colour only at column edges, as at
// the classic fill edge. Without a map the bar fills from the left by the percentage (as before).
// [bar-1] With a map, a progress line as in eMule's bar: kLineDesignPx high along the bottom of the inner part
// (the centred percentage does not reach it at 125 and 150 %, and only with its last row at 100 %, where the
// inside of the bar is 10 px and the digits 8; along the top it reached into the digits at every scale), one chrome
// line of the background above it, the bar colour from the left edge to the percentage: the whole download
// at one look, the map above it says which parts. No line without a map (that bar is the line) or at 100 %.
// The text: over the parts arriving now textOverActive; over the others at most two colours per bar (textPens),
// one over the parts nearer the background and one over those nearer the bar colour, chosen for the parts that
// lie under the text: the classic pair (the text colour, the background colour over the verified part and the
// outline) while it reads well enough there, else the pair of the text colour, the background colour, black
// and white that reads best. One colour per glyph, as far as it goes: a pen per column made the glyphs stripy.
// Drawn with a mask of the glyphs (kept per text, font and size) over the colours of the parts under it: one
// text drawing per distinct text, not one per colour through a clip (a sparse torrent has a run every few px).
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QRect>
#include <QtCore/QString>
#include <QtCore/QVector>
#include <QtGui/QColor>

class QPainter;

namespace mx::ui::piecebar {

inline constexpr int kTones = 7;          // [bar-1] tones of "partly there"
inline constexpr int kLineDesignPx = 2;   // [bar-1] height of the progress line

struct Column {
    int  share = 0;        // verified share: 0 none, 1 ... 254 partly, 255 all
    bool active = false;   // the column covers a cell in progress
    bool operator==(const Column &o) const { return share == o.share && active == o.active; }
    bool operator!=(const Column &o) const { return !(*this == o); }
};

// The columns of a bar `width` pixels wide for a map (state: 0 missing, 1 in progress, 2 complete;
// fill: 0 ... 255 share of verified bytes per cell, may be empty). Pixel x covers the cells
// [x * n / width, (x + 1) * n / width) weighted by overlap. Empty map or width < 1: no columns.
QVector<Column> columns(const QByteArray &state, const QByteArray &fill, int width);
// The classic incremental bar: the first width * percent / 100 columns full.
QVector<Column> incremental(int percent, int width);

struct Colors {
    QColor bar;          // outline, block, verified parts (colors/progressBar)
    QColor background;   // missing parts (colors/progressBackground)
    QColor active;       // parts arriving now (colors/progressActive)
    QColor text;         // text over the missing parts (default: bar)
};
Colors themeColors();    // from mx::ui::Colors (current theme / user colours)
// [bar-1] the tone level of a verified share: 0 none, 1 ... kTones partly (1 ... 254), kTones + 1 all
int toneLevel(int share);
// the kTones "partly there" tones, from the background towards the bar colour (cached for the last pair)
QVector<QColor> tones(const Colors &c);
QColor partialColor(const Colors &c, int share);   // the tone of a share (1 ... 254)
// the text colour over the active colour: the more legible of background / bar, else black or white
QColor textOverActive(const Colors &c);
// [bar-1] how legible the text over a tone must be: as over the classic parts (the text colour on the
// background, the background colour on the bar), at most 4.5:1
double textFloor(const Colors &c);
// the colour of a kind of part: 0 the background, 1 ... kTones the tones, kTones + 1 the bar colour
QColor partColor(const Colors &c, int kind);
// the two text colours over the parts whose kinds (bit k: kind k, 0 ... kTones + 1) lie under the text:
// `low` over kinds <= split, `high` over the others (cached for the last colours)
struct TextPens {
    QColor low, high;
    int split = 0;
};
TextPens textPens(const Colors &c, quint32 kinds);
// [bar-1] pixels of the progress line in a line `width` wide: -1 none (percent < 0 or 100), 0 at 0 %, else at
// least 1 and at most width - 1
int lineWidth(int percent, int width);

// Geometry inside a list cell (design pixels scaled): the block, then the frame up to the right
// cell margin. A cell too narrow for the block shows the frame alone.
struct Geometry {
    QRect block;   // may be empty
    QRect frame;   // outline rectangle
    QRect inner;   // frame minus the outline: where the columns go (no line)
    QRect line;    // [bar-1] the progress line along the bottom of inner (empty: no room)
    QRect map;     // [bar-1] inner above the line and its gap: where the columns go with a line
};
Geometry geometry(const QRect &cell);

// Paint a bar into `cell` (block, frame, columns, centred text elided to the frame). [bar-1] linePercent
// 0 ... 99: the progress line, and the columns (as wide as inner) go into `map`; else no line, columns in inner.
void paint(QPainter *p, const QRect &cell, const QVector<Column> &cols, const QString &text, const Colors &c,
           int linePercent = -1);

// Count of runs of cells in progress ("6 parts downloading") and the tool tip line:
// "412 MB of 1.09 GB (38 %), 6 parts downloading".
int activeRuns(const QByteArray &state);
QString tipLine(qint64 done, qint64 size, const QByteArray &state);
// [bar-1] the tool tip line that says what the parts of the bar mean (a bar with a map and a line)
QString legendLine();

} // namespace mx::ui::piecebar
