// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [theme-1] the theme file format (docs/THEMES.md): reading, checking and writing themes.
//
// A theme is one `<name>.octotheme` file, a zip archive with a manifest (theme.ini) and data only:
// PNG pictures, TrueType / OpenType fonts, WAV sounds and text files. A theme may also be an unpacked
// folder with the same files (for the person making one). Everything a theme leaves out is the
// Classic value, so a theme can be three colours or everything.
//
// Theme files come from strangers: everything here treats them as hostile. The archive is read by our
// own small zip reader with hard limits (kit/theme_file.cpp, Limits below) before anything is
// unpacked; every file is checked by its content (not its name); a theme that breaks a limit or a rule
// is refused as a whole with one message that says what is wrong. Nothing in a theme is ever run,
// fetched or followed: no scripts, no style sheets, no links, no paths outside the theme.
//
// Format versions: `format = N` in [theme]. This OctoMX reads every format up to kFormat (newer
// programs keep reading older themes); a theme of a newer format is refused with a message that names
// both numbers. Unknown keys of a known format are ignored with a note, so small additions do not
// need a new format number.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QHash>
#include <QtCore/QList>
#include <QtCore/QMap>
#include <QtCore/QString>
#include <QtCore/QSize>
#include <QtCore/QStringList>
#include <QtGui/QColor>
#include <QtGui/QImage>

#include <memory>

namespace mx::ui::themes {

// the newest theme format this program reads (and the one it writes)
inline constexpr int kFormat = 1;
// the file name extension and the manifest inside a theme
inline constexpr char kExtension[] = "octotheme";
inline constexpr char kManifest[] = "theme.ini";

// The hard limits (docs/THEMES.md "Limits"). A theme beyond one of them is refused.
namespace limits {
inline constexpr qint64 kFileBytes = 16 * 1024 * 1024;     // the .octotheme file itself
inline constexpr int kEntries = 256;                       // files (and folders) in the archive or the folder
inline constexpr qint64 kEntryBytes = 8 * 1024 * 1024;     // one unpacked file
inline constexpr qint64 kTotalBytes = 32 * 1024 * 1024;    // all unpacked files together
inline constexpr int kRatio = 100;                         // unpacked : packed size of one file ...
inline constexpr qint64 kRatioFrom = 64 * 1024;            // ... checked for files larger than this
inline constexpr int kPathLength = 120;                    // characters of a path in the theme
inline constexpr int kPathDepth = 4;                       // folders in a path
inline constexpr qint64 kManifestBytes = 64 * 1024;
inline constexpr int kManifestLines = 2000;
inline constexpr int kValueLength = 1000;                  // characters of one value
inline constexpr int kIconSide = 256;                      // pixels, icons (at 3x)
inline constexpr int kPreviewSide = 1024;                  // pixels, the preview picture
inline constexpr int kPictureSide = 4096;                  // pixels, background pictures
inline constexpr int kInfoPreviewWidth = 576;              // the preview kept for the list of themes
inline constexpr int kInfoPreviewHeight = 360;
inline constexpr int kPngChunks = 4096;                    // parts (chunks) of one PNG file
// the decoded pictures a theme keeps (4 bytes a pixel, a file named several times counted once); a
// decoding allocates nothing else but two rows
inline constexpr qint64 kDecodedBytes = 128 * 1024 * 1024;

inline constexpr qint64 kSoundBytes = 2 * 1024 * 1024;    // one sound file
inline constexpr int kSoundMs = 10000;                     // length of one sound
inline constexpr int kSoundChunks = 64;                    // parts (chunks) of one WAV file
inline constexpr double kContrastFloor = 3.0;              // below: reported as hard to read
inline constexpr int kShownName = 60;                      // characters of a theme's name, author ... on the screen
inline constexpr int kShownText = 500;                     // characters of its description, a note, an error
}

// The look of the window chrome beyond its colours (docs/THEMES.md [shape]). Classic = all defaults.
struct Shape {
    bool flat = false;          // bevel = classic | flat
    int border = 1;             // flat: outline width, in lines (1 ... 3)
    int radius = 0;             // flat: corner radius in design pixels (0 ... 8) of buttons, page buttons, tabs,
                                // text fields, drop-down lists, menus, tool tips and group boxes
    bool flatHeader = false;    // header = classic | flat (list column headers)
    bool thinScrollBar = false; // scrollbar = classic (arrows, bevelled thumb) | thin (no arrows, rounded thumb)
    int scrollBarWidth = 16;    // design pixels (8 ... 16)
    int rowPadding = 0;         // extra design pixels of height of the rows of the lists (0 ... 8)
    bool operator==(const Shape &o) const
    {
        return flat == o.flat && border == o.border && radius == o.radius && flatHeader == o.flatHeader &&
               thinScrollBar == o.thinScrollBar && scrollBarWidth == o.scrollBarWidth && rowPadding == o.rowPadding;
    }
    bool operator!=(const Shape &o) const { return !(*this == o); }
};

// A picture area of the window (docs/THEMES.md [pictures])
enum class Area { Toolbar, List, NewsBar, About };
struct Picture {
    QImage image;
    enum Mode { Tile, Stretch, Center } mode = Tile;
    bool isNull() const { return image.isNull(); }
};

// One theme, read and checked. Shared read-only once made (std::shared_ptr<const ThemeData>).
struct ThemeData {
    // [theme]
    QString id;                 // file name without .octotheme ("modern-dark"); built-ins: classic, classic-light, ...
    QString name, author, version, description, madeFor;
    int format = kFormat;
    QString variant;            // "dark" | "light": which half of "Follow system" it can stand for
    QImage preview;
    bool builtin = false;
    QString path;               // the file or folder it was read from (":/mx/themes/x.octotheme" for built-ins)
    // [colors]: "colors/listBackground" -> colour; [chrome]: "face" -> colour
    QMap<QString, QColor> colors;
    QMap<QString, QColor> chrome;
    Shape shape;
    // [fonts]: "Family,points[,bold]" with "@system" for the system's UI font; empty = Classic
    QString fontNormal, fontDynamic, fontLarge;
    int antialias = -1;         // -1 = Classic rule (Settings > Interface, Smooth font edges), 0 = off, 1 = on
    // (6.00 reads no font files from themes: [fonts] files is ignored with a note, docs/THEMES.md)
    // [icons]: icon name -> picture at 1x (index 0), 2x, 3x (null where the theme has none)
    QHash<QString, QList<QImage>> icons;
    QHash<int, Picture> pictures;           // Area -> picture
    QHash<QString, QByteArray> sounds;      // "message" | "online" | "download" -> WAV file, rebuilt by us (cleanWav)
    // notes found while reading (unknown keys ignored, hard-to-read colours): shown, never fatal
    QStringList warnings;

    // the colour of a colour key / chrome key in this theme (the Classic value where the theme has none)
    QColor color(const QString &key) const;
    QColor chromeColor(const QString &key) const;
    // the manifest text that describes this theme (Export, tests)
    QString manifestText() const;
};
using ThemePtr = std::shared_ptr<const ThemeData>;

// ---- reading
// Reads a theme from an .octotheme file, a folder or a theme.ini inside a folder. On a refusal returns
// null and sets *error to one sentence for the user ("The theme ... : <what is wrong>").
ThemePtr readTheme(const QString &path, QString *error);
// the same from the bytes of an .octotheme file (`origin` names it in messages)
ThemePtr readThemeData(const QByteArray &zip, const QString &origin, QString *error);
// Only [theme] (name, author, preview ...) for the list: only theme.ini and the preview are unpacked
ThemePtr readThemeInfo(const QString &path, QString *error);

// A regular file, at most maxBytes: links, devices, pipes, sockets and folders are refused without being
// opened for reading (POSIX: lstat, then open with O_NOFOLLOW | O_NONBLOCK and fstat again on the open
// file; Windows: no reparse points, only disk files). Never blocks. Qt resources (":/...") are read as such.
bool readRegularFile(const QString &path, qint64 maxBytes, QByteArray *out, QString *error);

// ---- texts of a theme on the screen
// Every text that comes from a theme (name, author, description, version, notes, error texts that quote
// its values or file names) passes through here before a window shows it, and is shown as plain text
// (Qt::PlainText, never rich text): control characters and direction overrides removed, line breaks and
// runs of spaces made one space, cut to maxChars with "...".
QString plainText(const QString &text, int maxChars = limits::kShownText);

// ---- ids
// Ids a theme on disk may not have: "system" (Follow system), the built-in ids, the "file-" ids of
// --theme <file>, and the device names of Windows (con, nul, com1 ...). installedIdFor() gives the id an
// installed theme gets (and so its file name): the theme's own id, with "-user" added when it is reserved.
bool isReservedId(const QString &id);
QString installedIdFor(const QString &id);

// ---- the parts, public for tests
// The files of a zip archive within the limits (path -> content). False with *error when it breaks a rule.
bool unzip(const QByteArray &zip, QMap<QString, QByteArray> *files, QString *error, bool manifestOnly = false);
// A zip archive of these files (deflated, or stored when that is smaller)
QByteArray zip(const QMap<QString, QByteArray> &files);
// PNG: read by OctoMX itself, no picture library sees the file. The chunks are walked (signature, IHDR
// first with sizes up to maxSide and a valid bit depth / colour type, every chunk's length and CRC; IHDR,
// PLTE, tRNS, IDAT and IEND are used, every other chunk is skipped unread; an unknown critical chunk,
// chunks out of order and data after IEND are refused). The image data is inflated into exactly the rows
// IHDR gives (Adam7 passes when interlaced): it must end after the last row with nothing after it, and
// inflating stops at the first byte too many, so the work is bounded by the pixels. Rows are unfiltered
// into an ARGB32 premultiplied picture (all a decoding allocates, plus two rows).
// pngSize: the walk only (the size, before anything is inflated).
bool pngSize(const QByteArray &data, int maxSide, QSize *size, QString *error);
bool checkPng(const QByteArray &data, int maxSide, QImage *out, QString *error);
// tests: the bytes the image data must inflate to (from IHDR), -1 when the walk refuses the file
qint64 pngImageDataBytes(const QByteArray &data, int maxSide);
// WAV: "RIFF" with a size that matches the file, "WAVE", exactly one fmt chunk (PCM, mono or stereo, 8 or
// 16 bits, 8000 to 48000 Hz) before exactly one data chunk of at most limits::kSoundMs; other chunks are
// left out. *canonical = a new file of the checked fmt and data only (what a player gets).
bool cleanWav(const QByteArray &data, QByteArray *canonical, QString *error);
bool checkWav(const QByteArray &data, QString *error);
// "com1.png", "nul", "aux.txt", "CONIN$": a name Windows opens as a device whatever the folder and the
// extension (refused inside themes, never opened)
bool isDeviceName(const QString &fileName);
// a path inside a theme is allowed ("icons/networks.png"); explains why not
bool checkPath(const QString &path, QString *error);

// ---- colours
// every colour key a theme can set in [chrome], and its Classic value
QStringList chromeKeys();
QColor classicChrome(const QString &key);
// the text / background pairs that must stay readable, with the effective colours of `t`:
// one line per pair whose contrast is below limits::kContrastFloor ("List text on list background: 1.8")
QStringList contrastProblems(const ThemeData &t);

// ---- writing (Export Current Look As Theme...)
// `files`: theme.ini and every picture / font / sound the theme uses. False with *error.
bool writeTheme(const ThemeData &t, const QString &path, QString *error);

// a theme id made from a name ("Modern Dark" -> "modern-dark")
QString idFromName(const QString &name);

} // namespace mx::ui::themes
