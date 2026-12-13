#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""[lang-1] Is every shipped language complete and correct?

  check_ts.py [--root <checkout>] [--summary] [--fill-english] [--lang <code>] [--self-test]

Checks every translations/octomx_<lang>.ts (octomx_en.ts: only its plural forms):
  - no message unfinished, vanished or obsolete, no empty translation (whether the .ts is current with the
    source is tools/lang/check_current.py, ctest lang_checks: tools/lang/check_all.sh)
  - the same places as the source, counted: %1 ... %99, %L1, %n (plural texts), so "%1 di %1 %2" for
    "%1 of %2 %3" fails; the same HTML tags (b, i, br, a, font ...); the same <word> placeholders of the
    chat commands (<user>, <room>, <text> ...: kept as they are, the words around them are translated);
    the same file patterns (*.torrent), the same "..." at the end, the same leading and trailing spaces
  - plural texts: as many forms as the language has (Italian 2, Russian 3 ...)
  - accelerators: a source text with n "&X" has n in the translation (one keeps exactly one), every "&" of
    a translation stands before a letter or digit; where the source's accelerators of a context (a window
    or a menu) are unique, the translation's are unique too
  - a translation identical to its English source (the "&" left out) fails unless the source is listed in
    translations/same_<lang>.txt (names, units, words the language shares); texts without a word (only
    places and punctuation) need no entry; an entry no longer used fails, so the list stays short; a plural
    text whose plural form is the English plural ("%n torrents" for "%n torrent(s)") fails unless that English
    plural is listed (the line tst_lang reads for a counted noun)
  - [plural-2] plural texts: the first form serves more than 1 in some languages, so a first form without %n
    ("Supprimer cet élément ?") fails in Russian (1, 21, 31 ...) always and in French and Brazilian Portuguese
    (0 and 1) unless the source is listed in tools/lang/never_zero.txt (texts whose count is never 0, each
    with where that is so); octomx_en.ts: the English forms are the ones the source says (en_plurals.txt,
    the counted sentences of the lower layers, "(s)")
  - languages that write decimals with a comma (it, es, fr, de, pt, pt_BR, ru): a number such as "2.5" in a
    translation fails unless the same token is in the source as a version, an address or a name
    ("Gnutella 0.6", "172.16", "OctoMX-5.15") or the source is listed in translations/same_<lang>.txt
--fill-english writes the English plural forms ("%n file(s)" -> "%n file" / "%n files") into octomx_en.ts
where they are missing or differ from what the source says. --summary prints one line per language. --self-test checks the checker on a small
made-up file first. Exit code 1 when a language fails.
What it cannot see: whether a translation is right, fits its control (the fit detector does that), or
uses the glossary; texts that do not go through tr() (the pseudo-language run of the fit detector); the
accelerators of one window spread over several contexts (QObject holds texts of many windows: there the
uniqueness is checked over the whole context, stricter than a window needs); a decimal written in the
source after a capitalised word ("Ratio 1.5") passes as a version; a text with an address and a decimal
in the same sentence passes.
"""
import argparse
import collections
import os
import re
import sys
import xml.etree.ElementTree as ET

PLURALS = {"it": 2, "es": 2, "fr": 2, "de": 2, "pt_BR": 2, "pt": 2, "en": 2, "ru": 3, "ja": 1, "zh_CN": 1, "ko": 1}
COMMA_DECIMAL = {"it", "es", "fr", "de", "pt", "pt_BR", "ru"}
# [plural-2] languages whose first plural form serves more than 1: 0 and 1 (Qt's rule for French and Brazilian
# Portuguese), or 1, 21, 31 ... (Russian)
FIRST_FORM_ZERO = {"fr", "pt_BR"}
FIRST_FORM_TWENTY_ONE = {"ru", "uk", "be"}
PLACE = re.compile(r"%L?\d+|%n")
HTML_TAGS = {"a", "b", "big", "br", "center", "code", "div", "em", "font", "hr", "i", "img", "li", "nobr", "ol", "p",
             "pre", "qt", "s", "small", "span", "strong", "sub", "sup", "table", "td", "th", "tr", "tt", "u", "ul",
             "h1", "h2", "h3", "h4", "h5", "h6"}
TAG = re.compile(r"</?([a-zA-Z][a-zA-Z0-9]*)(?=[\s/>])[^<>]*>")
ANGLE = re.compile(r"<[A-Za-z][\w .\-]*>")          # <user>, <new topic>: placeholders when not an HTML tag
PATTERN = re.compile(r"\*\.[A-Za-z0-9]+")
ENTITY = re.compile(r"&(?:[A-Za-z]+|#\d+|#x[0-9A-Fa-f]+);")
DECIMAL = re.compile(r"(?<![\w.])\d+\.\d+(?!\w)(?!\.\d)")
DOTTED = re.compile(r"\b\d+\.(?:\d+\.)+(?:\d+|x)\b|\b\d+\.x\b")     # an address or a version x.y.z
UNITS = {"b", "kb", "mb", "gb", "tb", "kib", "mib", "gib", "tib", "bit", "kbit", "mbit", "gbit", "kbps", "mbps",
         "gbps", "kb/s", "mb/s", "gb/s", "k/s", "s", "ms", "sec", "seconds", "min", "minutes", "h", "hours", "%", "x",
         "times", "hz", "khz", "mhz", "ghz", "px", "pt", "="}
VERSION_WORDS = {"v", "ver", "version", "versions", "release"}


def tags(s):
    return sorted(m.group(1).lower() for m in TAG.finditer(s) if m.group(1).lower() in HTML_TAGS)


def angles(s):
    out = []
    for m in ANGLE.finditer(s):
        t = TAG.fullmatch(m.group(0))
        if not (t and t.group(1).lower() in HTML_TAGS):
            out.append(m.group(0))
    return sorted(out)


def accel(s):
    """the accelerator letters of a text ('&&' is a literal '&', '& ' a plain 'and')"""
    t = ENTITY.sub("", s.replace("&&", ""))
    return [t[i + 1].lower() for i in range(len(t) - 1) if t[i] == "&" and t[i + 1] not in " "]


def bad_amps(t, src):
    """'&' of a translation that does not stand before a letter or digit ('& ' only where the source has one)"""
    u = ENTITY.sub("", t.replace("&&", ""))
    s = ENTITY.sub("", src.replace("&&", ""))
    out = []
    for i, ch in enumerate(u):
        if ch != "&":
            continue
        nxt = u[i + 1] if i + 1 < len(u) else ""
        if nxt.isalnum() or (nxt == " " and "& " in s):
            continue
        out.append(u[max(0, i - 8):i + 2])
    return out


def plain(s):
    return s.replace("&&", "\0").replace("&", "").replace("\0", "&")


def has_words(s):
    return re.search(r"[^\W\d_]", PLACE.sub("", s)) is not None


def source_says_not_decimal(tok, src):
    """is the token, where the source has it, a version, an address or part of a name (not a decimal)?"""
    if DOTTED.search(src):
        return True
    for m in DECIMAL.finditer(src):
        if m.group(0) != tok:
            continue
        a = src.rfind(" ", 0, m.start()) + 1
        b = src.find(" ", m.end())
        b = len(src) if b < 0 else b
        run = src[a:b].strip("\"'()[],;:.!?")
        if run != tok:                      # OctoMX-5.15-win64, v5.15
            return True
        after = src[m.end():].split()
        if after and after[0].strip(",.;:)").lower() in UNITS:
            continue                        # 2.5 Gbit, 4.19 MB: a decimal
        before = src[:a].split()
        if before:
            w = before[-1].strip("\"'(,;:")
            if w.lower() in VERSION_WORDS or (w[:1].isupper() and w.isalnum()):
                return True                 # Gnutella 0.6, OctoMX 5.15, version 3.53
    return False


EN_PLURALS = {}   # source -> [singular, plural] for sentences that "(s)" cannot say (tools/lang/en_plurals.txt)


def load_en_plurals(root):
    path = os.path.join(root, "tools/lang/en_plurals.txt")
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            line = line.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            parts = line.split("\t")
            if len(parts) == 3:
                EN_PLURALS[parts[0]] = [parts[1], parts[2]]
    # [plural-1] the counted sentences of the lower layers (MX_TN): their English forms are in the code
    gen = os.path.join(root, "src/ui/kit/core_texts_gen.h")
    if os.path.exists(gen):
        lit = r'"((?:[^"\\]|\\.)*)"'
        dec = lambda x: bytes(x, "utf-8").decode("unicode_escape").encode("latin-1").decode("utf-8")
        text = open(gen, encoding="utf-8").read()
        # {{QT_TRANSLATE_N_NOOP("CoreText", many), ""}, one} and [plural-2] {QT_TRANSLATE_N_NOOP3("CoreText", many, dis), one}
        for m in re.finditer(r'\{\{QT_TRANSLATE_N_NOOP\("CoreText", ' + lit + r'\), ""\}, ' + lit + r'\}', text):
            EN_PLURALS[dec(m.group(1))] = [dec(m.group(2)), dec(m.group(1))]
        for m in re.finditer(r'\{QT_TRANSLATE_N_NOOP3\("CoreText", ' + lit + r', ' + lit + r'\), ' + lit + r'\}', text):
            EN_PLURALS[dec(m.group(1))] = [dec(m.group(3)), dec(m.group(1))]


NEVER_ZERO = {}   # [plural-2] source -> why its count is never 0 (tools/lang/never_zero.txt)


def load_never_zero(root):
    path = os.path.join(root, "tools/lang/never_zero.txt")
    if os.path.exists(path):
        for line in open(path, encoding="utf-8"):
            line = line.rstrip("\n")
            if line and not line.startswith("#"):
                src, _, why = line.partition("\t")
                NEVER_ZERO[src] = why


def load_same(tdir, lang):
    """translations/same_<lang>.txt: source texts a translation may keep as they are (matched without the
    leading and trailing spaces); lines starting with # are comments"""
    path = os.path.join(tdir, "same_%s.txt" % lang)
    same = {}
    if os.path.exists(path):
        for n, line in enumerate(open(path, encoding="utf-8"), 1):
            line = line.rstrip("\r\n")
            if line.strip() and not line.startswith("#"):
                same[line.strip()] = n
    return same


def english_forms(src):
    if src in EN_PLURALS:
        return EN_PLURALS[src]
    for a, one, many in (("y(ies)", "y", "ies"), ("(es)", "", "es"), ("(s)", "", "s")):
        if a in src:
            return [src.replace(a, one), src.replace(a, many)]
    return None


def text_of(el):
    return "".join(el.itertext()) if el is not None else ""


def check_file(path, lang, fill_english, problems, same=None):
    same = same if same is not None else {}
    same_used = set()
    same_seen = set()
    tree = ET.parse(path)
    root = tree.getroot()
    nforms = PLURALS.get(lang, PLURALS.get(lang.split("_")[0], 2))
    comma = lang in COMMA_DECIMAL or lang.split("_")[0] in COMMA_DECIMAL
    stats = collections.Counter()
    changed = False
    for ctx in root.iter("context"):
        cname = text_of(ctx.find("name"))
        accels = collections.defaultdict(list)   # source accelerator letter -> sources
        taccels = collections.defaultdict(list)
        for msg in ctx.iter("message"):
            src = text_of(msg.find("source"))
            tr = msg.find("translation")
            numerus = msg.get("numerus") == "yes"
            ttype = tr.get("type") if tr is not None else "unfinished"
            stats["messages"] += 1
            where = "%s: %s" % (cname, src[:70].replace("\n", " "))
            if lang == "en":
                if not numerus:
                    continue
                forms = [text_of(f) for f in tr.findall("numerusform")]
                ef = english_forms(src)
                if ef and ttype != "unfinished" and all(forms) and forms != ef:
                    if fill_english:
                        ttype = "unfinished"
                    else:
                        problems.append("%s: English forms %s, the source says %s: %s" % (lang, " / ".join(forms), " / ".join(ef), where))
                if (ttype == "unfinished" or not all(forms)) and fill_english:
                    if ef:
                        for f in list(tr):
                            tr.remove(f)
                        for f in ef:
                            ET.SubElement(tr, "numerusform").text = f
                        tr.attrib.pop("type", None)
                        changed = True
                        ttype = None
                        forms = ef
                if ttype in ("unfinished", "vanished", "obsolete") or not all(forms):
                    problems.append("%s: English plural forms missing: %s" % (lang, where))
                    stats["missing"] += 1
                continue
            if ttype in ("vanished", "obsolete"):
                problems.append("%s: obsolete (run tools/lang-update.sh): %s" % (lang, where))
                stats["obsolete"] += 1
                continue
            if numerus:
                forms = [text_of(f) for f in tr.findall("numerusform")]
            else:
                forms = [text_of(tr)]
            if ttype == "unfinished" or not any(forms):
                stats["unfinished"] += 1
                problems.append("%s: not translated: %s" % (lang, where))
                continue
            if numerus and (len(forms) != nforms or not all(forms)):
                problems.append("%s: %d plural forms, %s has %d: %s" % (lang, len([f for f in forms if f]), lang, nforms, where))
            listed = src.strip() in same
            if listed:
                same_seen.add(src.strip())
            # [lang-1] a counted text whose plural reads as the English plural ("2 torrents" in Spanish): the same
            # list names that plural ("%n torrents"), the line tst_lang looks for; the singular is not asked
            ef = english_forms(src) if numerus else None
            en_many = ef[-1].strip() if ef else None
            if en_many and en_many in same:
                same_seen.add(en_many)
            for fi, t in enumerate(forms):
                sp = sorted(p for p in PLACE.findall(src) if not (numerus and p == "%n"))
                tp = sorted(p for p in PLACE.findall(t) if not (numerus and p == "%n"))
                if sp != tp:
                    problems.append("%s: places %s, translation has %s: %s" % (lang, " ".join(sp), " ".join(tp), where))
                if numerus and "%n" in src and "%n" not in t and nforms > 1 and forms.index(t) > 0:
                    problems.append("%s: plural form without %%n: %s" % (lang, where))
                if numerus and "%n" in src and "%n" not in t and nforms > 1 and fi == 0:
                    if lang in FIRST_FORM_TWENTY_ONE:
                        problems.append("%s: the first plural form serves 21, 31 ... too: write %%n in it: %s" % (lang, where))
                    elif lang in FIRST_FORM_ZERO and src not in NEVER_ZERO:
                        problems.append("%s: the first plural form serves 0 too: write %%n in it (or list the source in "
                                        "tools/lang/never_zero.txt when its count is never 0): %s" % (lang, where))
                if tags(src) != tags(t):
                    problems.append("%s: HTML tags differ: %s" % (lang, where))
                if angles(src) != angles(t):
                    problems.append("%s: placeholders %s, translation has %s (keep them as they are): %s"
                                    % (lang, " ".join(angles(src)), " ".join(angles(t)), where))
                if sorted(PATTERN.findall(src)) != sorted(PATTERN.findall(t)):
                    problems.append("%s: file patterns differ: %s" % (lang, where))
                if src.endswith("...") != t.endswith("..."):
                    problems.append("%s: \"...\" at the end differs: %s" % (lang, where))
                if (src[:1] == " ") != (t[:1] == " ") or (src[-1:] == " ") != (t[-1:] == " "):
                    problems.append("%s: leading or trailing space differs: %s" % (lang, where))
                if "\u2014" in t or "\u2013" in t:   # em dash, en dash
                    problems.append("%s: dash character (use a comma): %s" % (lang, where))
                sa, ta = accel(src), accel(t)
                if len(sa) != len(ta):
                    problems.append("%s: %d accelerator(s) '&', translation has %d: %s" % (lang, len(sa), len(ta), where))
                for b in bad_amps(t, src):
                    problems.append("%s: '&' not before a letter or digit (\"%s\"): %s" % (lang, b, where))
                if en_many and fi > 0 and plain(t).strip() == plain(en_many) and has_words(en_many):
                    if en_many in same:
                        same_used.add(en_many)
                    else:
                        problems.append("%s: plural the same as the English \"%s\" (translate it, or list \"%s\" in "
                                        "translations/same_%s.txt): %s" % (lang, en_many, en_many, lang, where))
                if plain(t) == plain(src) and has_words(src):
                    if listed:
                        same_used.add(src.strip())
                    else:
                        problems.append("%s: same as the English (translate it, or list it in translations/same_%s.txt): %s"
                                        % (lang, lang, where))
                if comma:
                    for m in DECIMAL.finditer(t):
                        if listed:
                            same_used.add(src.strip())
                        elif not source_says_not_decimal(m.group(0), src):
                            problems.append("%s: decimal \"%s\" with a dot (%s writes a comma): %s" % (lang, m.group(0), lang, where))
            sa = accel(src)
            ta = accel(forms[0])
            if len(sa) == 1:
                accels[sa[0]].append(src)
                if ta:
                    taccels[ta[0]].append((src, forms[0]))
            stats["translated"] += 1
        # unique accelerators where the source's are unique
        if any(len(v) > 1 for v in accels.values()):
            continue
        for k, v in taccels.items():
            if len(v) > 1:
                problems.append("%s: accelerator '&%s' twice in %s: %s" % (lang, k, cname, " / ".join(t for _, t in v)))
    if lang != "en":
        for s, n in sorted(same.items(), key=lambda kv: kv[1]):
            if s not in same_seen:
                problems.append("%s: same_%s.txt line %d: no such source text (remove it): %s" % (lang, lang, n, s))
            elif s not in same_used:
                problems.append("%s: same_%s.txt line %d: translated now, not needed (remove it): %s" % (lang, lang, n, s))
    if changed:
        tree.write(path, encoding="utf-8", xml_declaration=True)
        # keep lupdate's DOCTYPE line
        data = open(path, encoding="utf-8").read()
        if "<!DOCTYPE TS>" not in data:
            data = data.replace("?>\n", "?>\n<!DOCTYPE TS>\n", 1)
        open(path, "w", encoding="utf-8").write(data)
    return stats


SELF_TEST_TS = """<?xml version="1.0" encoding="utf-8"?>
<!DOCTYPE TS>
<TS version="2.1" language="it">
<context>
    <name>T</name>
    <message><source>%1 of %2 %3</source><translation>%1 di %1 %2</translation></message>
    <message><source>%1 of %2</source><translation>%2 di %1</translation></message>
    <message><source>Usage: /msg &lt;user&gt; &lt;text&gt;</source><translation>Uso: /msg &lt;utente&gt; &lt;text&gt;</translation></message>
    <message><source>Usage: /join &lt;room&gt;</source><translation>Uso: /join &lt;room&gt;</translation></message>
    <message><source>&lt;b&gt;Bold&lt;/b&gt; text</source><translation>testo in grassetto</translation></message>
    <message><source>&amp;Open</source><translation>Apri&amp;</translation></message>
    <message><source>&amp;Close</source><translation>&amp;Chiudi</translation></message>
    <message><source>&amp;Save</source><translation>Sal&amp;va &amp;tutto</translation></message>
    <message><source>Settings</source><translation>Settings</translation></message>
    <message><source>Download</source><translation>Download</translation></message>
    <message><source>%1: %2</source><translation>%1: %2</translation></message>
    <message><source>2.5 Gbit</source><translation>2.5 Gbit</translation></message>
    <message><source>Type for example 2.5 MB</source><translation>Scrivi per esempio 2,5 MB</translation></message>
    <message><source>Sizes instead of 4.19 MB</source><translation>Dimensioni invece di 4.19 MB</translation></message>
    <message><source>not a Gnutella 0.6 servent</source><translation>non un servent Gnutella 0.6</translation></message>
    <message><source>(10.x, 172.16 to 31.x)</source><translation>(10.x, da 172.16 a 31.x)</translation></message>
    <message><source>Address 127.0.0.1:7656</source><translation>Indirizzo 127.0.0.1:7656</translation></message>
    <message numerus="yes"><source>%n torrent(s)</source><translation><numerusform>%n torrent</numerusform><numerusform>%n torrents</numerusform></translation></message>
    <message numerus="yes"><source>%n tracker(s)</source><translation><numerusform>%n tracker</numerusform><numerusform>%n trackers</numerusform></translation></message>
    <message numerus="yes"><source>%n peer(s)</source><translation><numerusform>%n peer</numerusform><numerusform>%n peer</numerusform></translation></message>
</context>
</TS>
"""
SELF_TEST_FR = """<?xml version="1.0" encoding="utf-8"?>
<TS version="2.1" language="fr"><context><name>T</name>
    <message numerus="yes"><source>Delete these %n items?</source><translation><numerusform>Supprimer cet élément ?</numerusform><numerusform>Supprimer ces %n éléments ?</numerusform></translation></message>
    <message numerus="yes"><source>Remove these %n servers?</source><translation><numerusform>Retirer ce serveur ?</numerusform><numerusform>Retirer ces %n serveurs ?</numerusform></translation></message>
</context></TS>
"""
SELF_TEST_RU = """<?xml version="1.0" encoding="utf-8"?>
<TS version="2.1" language="ru"><context><name>T</name>
    <message numerus="yes"><source>Remove these %n servers?</source><translation><numerusform>Удалить этот сервер?</numerusform><numerusform>Удалить эти %n сервера?</numerusform><numerusform>Удалить эти %n серверов?</numerusform></translation></message>
</context></TS>
"""
SELF_TEST_SAME = "# test\nDownload\nNot In The File\n%n torrents\n%n peers\n%n hosts\n"
SELF_TEST_WANT = [
    "places %1 %2 %3, translation has %1 %1 %2: T: %1 of %2 %3",
    "placeholders <text> <user>, translation has <text> <utente> (keep them as they are): T: Usage: /msg",
    "HTML tags differ: T: <b>Bold</b> text",
    "'&' not before a letter or digit (\"Apri&\"): T: &Open",
    "1 accelerator(s) '&', translation has 2: T: &Save",
    "same as the English (translate it, or list it in translations/same_it.txt): T: Settings",
    "decimal \"2.5\" with a dot (it writes a comma): T: 2.5 Gbit",
    "decimal \"4.19\" with a dot (it writes a comma): T: Sizes instead of 4.19 MB",
    "same_it.txt line 3: no such source text (remove it): Not In The File",
    "plural the same as the English \"%n trackers\" (translate it, or list \"%n trackers\" in translations/same_it.txt): T: %n tracker(s)",
    "same_it.txt line 5: translated now, not needed (remove it): %n peers",
    "same_it.txt line 6: no such source text (remove it): %n hosts",
    "fr: the first plural form serves 0 too: write %n in it (or list the source in tools/lang/never_zero.txt when its count is never 0): T: Delete these %n items?",
    "ru: the first plural form serves 21, 31 ... too: write %n in it: T: Remove these %n servers?",
]
SELF_TEST_NOT = ["fr: the first plural form serves 0 too: write %n in it (or list the source in tools/lang/never_zero.txt when its count is never 0): T: Remove", "T: %n torrent(s)", "%n torrents\n", "T: %n peer(s)", "T: %1 of %2\n", "T: Usage: /join", "T: &Close", "T: Download", "T: %1: %2", "Type for example",
                 "Gnutella", "172.16", "127.0.0.1"]


def self_test():
    import tempfile
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "octomx_it.ts")
        open(path, "w", encoding="utf-8").write(SELF_TEST_TS)
        open(os.path.join(d, "same_it.txt"), "w", encoding="utf-8").write(SELF_TEST_SAME)
        problems = []
        check_file(path, "it", False, problems, load_same(d, "it"))
        # [plural-2] the first plural form of French (0 and 1) and Russian (1, 21 ...) keeps %n
        for lang, ts in (("fr", SELF_TEST_FR), ("ru", SELF_TEST_RU)):
            p = os.path.join(d, "octomx_%s.ts" % lang)
            open(p, "w", encoding="utf-8").write(ts)
            NEVER_ZERO.setdefault("Remove these %n servers?", "(self test)")
            check_file(p, lang, False, problems, {})
    text = "\n".join(problems) + "\n"
    missing = [w for w in SELF_TEST_WANT if w not in text]
    wrong = [n for n in SELF_TEST_NOT if n in text]
    ok = not missing and not wrong
    print("self test: %d problems found, %d wanted: %s" % (len(problems), len(SELF_TEST_WANT), "ok" if ok else "FAILED"),
          file=sys.stderr)
    for w in missing:
        print("  not found: " + w, file=sys.stderr)
    for w in wrong:
        print("  found, should not be: " + w, file=sys.stderr)
    if not ok:
        for p in problems:
            print("  " + p, file=sys.stderr)
    return ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..")))
    ap.add_argument("--summary", action="store_true")
    ap.add_argument("--fill-english", action="store_true")
    ap.add_argument("--lang")
    ap.add_argument("--max-problems", type=int, default=60)
    ap.add_argument("--self-test", action="store_true", help="check the checker on a made-up file first")
    a = ap.parse_args()
    if a.self_test and not self_test():
        return 1
    load_en_plurals(a.root)
    load_never_zero(a.root)
    tdir = os.path.join(a.root, "translations")
    files = sorted(f for f in os.listdir(tdir) if re.match(r"octomx_.+\.ts$", f))
    failed = False
    for f in files:
        lang = f[len("octomx_"):-3]
        if a.lang and lang != a.lang:
            continue
        problems = []
        st = check_file(os.path.join(tdir, f), lang, a.fill_english, problems, load_same(tdir, lang))
        if a.summary or problems:
            print("%-6s %5d messages, %5d translated, %4d not translated, %d problem(s)%s"
                  % (lang, st["messages"], st["translated"] if lang != "en" else st["messages"] - st["missing"],
                     st["unfinished"], len(problems), "" if not problems else ":"))
        for p in problems[:a.max_problems]:
            print("  " + p)
        if len(problems) > a.max_problems:
            print("  ... %d more" % (len(problems) - a.max_problems))
        failed = failed or bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
