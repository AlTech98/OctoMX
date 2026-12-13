# Translating OctoMX

OctoMX shows its windows in English and in every language shipped in `translations/`. This page is for
volunteers who translate a language or review one. You need no programming knowledge for the texts
themselves; to try a translation in the program you build OctoMX once (docs/BUILDING.md) or load your
file with Settings > Appearance > "Load Language From File...".

## The files

| File | What it is |
|---|---|
| `translations/octomx_<lang>.ts` | every text of the interface with its translation (Qt Linguist XML) |
| `translations/octomx_en.ts` | English plural forms only ("%n file(s)" -> "1 file" / "2 files") |
| `translations/glossary_<lang>.md` | the fixed words of a language: read it before you start, add to it |
| `tools/lang-update.sh` | collects the texts from the source and updates every `.ts` file |
| `translations/same_<lang>.txt` | the texts your language keeps exactly as the English (names, units ...) |
| `tools/lang/check_ts.py` | the completeness check |
| `tools/lang/check_current.py` | is every `.ts` current with the source? |
| `tools/lang/check_all.sh` | every check at once: the one `ctest -R lang_checks` and `tools/release.sh` run |
| `tools/lang/en_plurals.txt` | English plural sentences that "(s)" cannot say |

`<lang>` is the language code: `it`, `es`, `fr`, `de`, `pt_BR`, `ru` ...

## Start a new language

    tools/lang-update.sh --add es

creates `translations/octomx_es.ts` with every text untranslated. Copy `translations/glossary_it.md` to
`glossary_es.md` and replace the Italian words with yours before you translate many texts: the same
English word must always become the same word in your language.

## Translate

Open the file in Qt Linguist (`linguist translations/octomx_es.ts`, part of Qt's tools) or in any editor
that understands `.ts` files. Each text has a context (the window or part it belongs to) and sometimes a
comment for translators. Mark a text finished when it is done (Linguist: Ctrl+Enter).

Rules the check enforces:

- **Places**: `%1`, `%2` ... and `%n` stand for values. Keep every one of them, as many times as the English
  has it, in any order your sentence needs. `%n` is a number of things (plural forms, below).
- **Accelerators**: `&` before a letter makes it the Alt shortcut ("&File"). Keep one `&` where the English
  has one, put it before a letter or digit of your word, and give every entry of the same menu or window a
  different letter. `&&` is a plain "&". In a language with its own alphabet (Russian) the letter is one of
  your word, Cyrillic ("&Файл"), as Windows and Qt's own Russian texts do; no Latin letter in brackets.
- **Plural forms**: a text with `%n` has one form per plural form of your language (Italian, Spanish,
  French, German, Portuguese: 2; Russian: 3; Japanese, Chinese: 1). Write all of them. The first form may
  say "this item" without `%n` only where it serves 1 alone: Russian uses it for 21, 31 ... too, French and
  Brazilian Portuguese for 0 too, so there it keeps `%n` unless `tools/lang/never_zero.txt` lists the text
  (its count is never 0).
- **Comments**: a short text that does not say what it counts ("%n banned", "%n of %1 resolve") comes with a
  comment in the `.ts` file (Qt Linguist shows it): what is counted and where it is shown. The noun's gender
  and number follow it. The same English that counts two different things is two texts, told apart by a
  disambiguation ("sources", "connections").
- **Tags and links**: HTML tags (`<b>`, `<a href=...>`) stay as they are; only the words between them change.
- **Chat commands**: the commands and their `<user>`, `<room>`, `<text>` ... stay as they are; translate the
  words around them ("Usage: /join <room>" -> "Uso: /join <room>").
- **Same as the English**: a translation identical to the English fails unless the English text is listed in
  `translations/same_<lang>.txt` (one text per line, `#` starts a comment): names, units, and words your
  language uses as they are ("Download", "Hotlist", "OK"). Keep the list short; an entry that is no longer
  needed fails too. Texts with no word (only places and punctuation, "%1: %2") need no entry.
- **Decimals**: in a language that writes decimals with a comma (Italian, Spanish, French, German,
  Portuguese, Russian) a number in a text is written with the comma: "2,5 Gbit", "2,5 MB". Versions,
  addresses and names keep their dots ("Gnutella 0.6", "127.0.0.1"); the check knows them when the English
  has them the same way, and a text that must keep a dotted decimal goes into `same_<lang>.txt`.
- **Patterns**: file patterns such as `*.qm` and texts like `ed2k://` stay as they are.
- **Dots and dashes**: three ASCII dots "..." where the English has them (the entry opens a window); no
  long dashes, use a comma or a colon.
- **Spaces**: a text that starts or ends with a space keeps it.
- **Length**: the windows make room for longer texts (the fitter, below), but short words read better in
  the classic small controls. Prefer the shorter of two good translations for buttons and menu entries.

Do not translate: the names of networks, programs and protocols (OctoMX, WinMX, BitTorrent, eD2k, Kad,
Gnutella, OpenNap, Soulseek, I2P, UPnP ...). Numbers, dates and times are written by the program in the
user's regional format; units (KB, MB, KB/s) are texts you may translate ("Ko", "Mo" in French).

The context `CoreText` holds the status texts of the transfers, the networks and the Connection Test.
They are shown translated; the log, the problem report, the local API and mxcli keep them in English so
reports from every user can be read. A message that comes from outside the program (a server's, a peer's or
a tracker's text, an error of the operating system) is shown as it arrived, so it may appear in English, and a
line that holds such a message may stay partly or wholly English when the program cannot tell its own words
from the message's: this is accepted for now (6.00 and 6.01). The windows, menus, Settings, the Setup Wizard, the dialogs
and the program's own status words and counts are always in your language. The context `Settings` holds the names of the settings (the Advanced
page, the restart notice). The context `Format` holds units and short time words.

### Settings search words

The search field of Settings finds a page by the words shown on it, in your language and in English: a
user who knows the English name of a setting finds it in every language. Extra search words are the
texts of the form "words: what they find" in the context `QObject` (comment "Settings search words").
The rule for those lines:

- **Left of the colon**: whole words a user may type, in your language, lower case, separated by spaces
  ("oscuro oscura: ..."). The program drops a final "s" of a typed word, so plurals need no second word.
- **Right of the colon**: words or word stems that stand on the page in your translation, so the search
  lands where the user sees them: "bloquear: ignor" finds "Ignorar", "ignorados", "ignorar". A stem has
  at least three letters and begins a word of the page. Join the words of a phrase with "_"
  ("apodo: nombre_de_usuario"), so they are matched together.
- **English**: do not repeat the English lines; the English words keep finding the page in your language.
  Translate a line only into words your language uses; a line whose words are the same as the English
  (German "autostart: start") goes into `same_<lang>.txt`.
- **Not too wide**: a word that finds half of the pages or more is no help; pick the stem of the page's own
  word instead.

`tests/ui/tst_lang2.cpp` checks every line of every language: each word must find a page, no line finds
half of them, and each stem must begin a word of a page in your translation.

## Check

    python3 tools/lang/check_ts.py --lang es

lists every text that is missing, unfinished, obsolete, or breaks one of the rules above. A release cannot
ship a language with problems: `tools/release.sh` runs the check (and `check_current.py`, below) and stops.

## See it in the program

    build/linux/bin/octomx --language es

starts OctoMX in that language for one run (the setting is not changed). The test program
`mx_langfit --lang es --shots <folder>` opens every window, dialog, settings page, wizard page and menu,
saves a picture of each, and lists every text that is cut or runs into another control:

    build/linux/bin/mx_langfit --lang es --scale 125 --shots /tmp/es-125 --report /tmp/es-125.txt

Look at the pictures: a text can fit and still read badly.

When a translation is longer than the English, OctoMX makes room for it by itself: a dialog grows wider by
the factor its texts need, a control takes free room beside it, a static text wraps onto free lines below
it (src/ui/kit/fit_layout.h), and a page button of the main window whose name is longer than its even share of
the row takes the room from the buttons with spare room. The English layout never changes. What still does not fit after that shows
in the report: shorten the wording there. The rows of buttons on the Search and Transfers pages (and the
legend under the search results) are placed by the page itself and do not grow: keep those texts about as
long as the English ones.

For developers: a label whose text is ours on its first lines and values after them (the players found on this
computer, a name and a path each) sets the property `mxFitTextLines` to the number of lines that are text, so the
pseudo-language check does not count the values as untranslated (src/ui/kit/fit_check.cpp).

## Keep a translation current

After the English texts change, a developer runs `tools/lang-update.sh`: new texts appear untranslated in
every `.ts` file, removed ones are dropped. Then the check lists what to do.

`python3 tools/lang/check_current.py` (part of `tools/lang/check_all.sh`: ctest `lang_checks`, and `tools/release.sh` before it builds)
fails while that is still to do: it runs lupdate on a copy of every `.ts` file and lists each text the
copy gains (new in the source), loses (gone from the source: obsolete) or gets back unfinished (changed
in the source). It never changes the files in `translations/`.

## For developers

- Every text a person sees goes through `tr()` (or `QCoreApplication::translate()`, `QT_TR_NOOP`,
  `QT_TRANSLATE_NOOP`). The check `tools/lang/check_literals.py` (part of ctest `lang_checks`) fails when a
  new text literal in src/ui or src/app looks like words for a person and does not. A literal that never
  shows (a key, a script verb) goes into `tools/lang/literals-allowlist.txt`; an entry whose literal is
  gone fails the check too, so the list stays short.
- A count is one text with `%n`: `tr("%n file(s)", nullptr, n)`, never "1 file" / "%1 files" by hand.
  When "(s)" cannot say the English, add the forms to `tools/lang/en_plurals.txt`.
- One sentence is one text with places for the values, never pieced together.
- Texts the lower layers (src/core, src/net, src/api, src/mock) build for the user are marked with
  `MX_TR("...")` (src/api/mx/ui_text.h) and stay English there; the interface translates them where it
  shows them with `coreText()` (src/ui/kit/core_text.h). Counted nouns use `countNoun(n, MX_TR("file"))`.
  - A place is translated only when every template that matches the whole text reads it as a text of
    ours, so a name, a path or a remote text is never translated. A place holds a text of ours only when
    the argument is exactly one: `MX_TR(...)`, `countNoun(...)`, `programText(x)` (x is a text of ours),
    a number (`QString::number`, `humanBytes`); anything else (a variable, a join, a `+`, a method call) is
    someone else's text (`tools/lang/collect.py`, kinds t, n, e, o).
  - Never build a sentence of ours with `+=` or join notes with ", ": write one template per case
    ("%1, not listening" with `programText(text)`), or give a list one line per item and show it with
    `coreTextLines()`. A template of punctuation only ("%1, %2") may hold texts of ours and numbers only.
  - A remote or device text gets a place of its own in a template with words of ours ("the tracker says:
    %1"), never a cell of its own that `coreText()` reads. A row whose name or description may be ours or
    someone else's says which (`ServerEntry::ownName`, `ownDescription`, `TransferSource::ownName`,
    `ownConnection`).
  - A typed text, `MX_TT("...")` (src/api/mx/typed_text.h), carries its pieces to the screen: `.arg()` a text
    of ours, `.num()` a number, `.user()` someone else's value, `.maybe()` ours only when it is one of our
    texts whole. The lines people see all the time are typed (the Transfers status column, the network status
    lines, the Connection Test, the search suspect reasons, the chat room lines); a template only ever made
    typed is not tried when a plain string is read. New lines may be either.
  - A sentence whose other words follow a count is counted as a whole: `MX_TN("%n download is active",
    "%n downloads are active", n)` (typed only, the English forms written out; the translations get the plural
    forms of their language). A text with two counts that both decide words is two counted pieces
    (`MX_TT("%1, %2").arg(MX_TN(...)).arg(MX_TN(...))`); in "%1 of %n files" the noun follows the whole. A word
    after the sum of two numbers ("3 + 18 available users") cannot be right in every language: use a label
    ("Available users: %1 + %2").
  - A counted piece that names nothing it counts ("%n banned") gets a translator comment right before it,
    `/*: download sources (Transfers, ...) */ MX_TN(...)` or a `//:` line, as lupdate reads them in the
    interface; `collect.py` carries it into the `.ts` files and fails when such a piece has none (its English
    forms are the same). The same English that counts two things takes a disambiguation, MX_TN's fourth
    argument: `MX_TN("%n banned", "%n banned", n, "sources")`.
  - The ctest `lang_shown_italian` reads every text the tests showed (what the screen showed, in Italian)
    and writes what stayed English to `lang_shown_it.txt` in the build folder; it is a report, it fails only
    when nothing was captured.
- The labels of the settings schema are shown with `settingText()`.
