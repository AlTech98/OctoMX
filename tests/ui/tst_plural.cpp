// SPDX-License-Identifier: GPL-3.0-or-later
// [plural-1] the texts that count: each family of counted texts with 0, 1, 2, 5 and 21 in English, Italian and
// Russian (one: 1, 21, 31 ...; few: 2-4, 22-24 ...; many: 0, 5-20 ...). [plural-2] The Russian rows are what the
// translator wrote (the Russian file writes no "ё"); German, Spanish, French and Brazilian Portuguese have rows
// where their translations are built in a way of their own: the dative after "von", the first form that French
// and Brazilian Portuguese use for 0 too, a label in front of the numbers, a gender the translator comment decides.
// The English the lower layers keep for the log, the API and mxcli (TypedText::english()) is checked too.
#include <QtCore/QCoreApplication>
#include <QtCore/QTranslator>
#include <QtTest/QtTest>
#include <functional>

#include "mx/typed_text.h"
#include "mx/ui_text.h"
#include "mx/types.h"
#include "ui/kit/core_text.h"
#include "ui/kit/format.h"
#include "ui/kit/selection_menu.h"
#include "ui/kit/translation.h"

using namespace mx;
using namespace mx::ui;

namespace {

const QList<int> kCounts = {0, 1, 2, 5, 21};

struct Family {
    const char *name;
    std::function<QString(int)> shown;     // the text as the interface shows it, in the language set
    std::function<QString(int)> english;   // the core's English (log, API, mxcli); empty for interface texts
    QStringList en, it, ru;                // for kCounts, in order
};

QString ui(const char *ctx, const char *src, int n) { return QCoreApplication::translate(ctx, src, nullptr, n); }

QList<Family> families()
{
    QList<Family> f;
    // 1. a counted noun of the core: bytes (humanBytes, the sizes of the HTTP and Gnutella texts)
    f << Family{"core noun: byte", [](int n) { return coreText(typedNoun(n, MX_TR("byte"))); },
                [](int n) { return typedNoun(n, MX_TR("byte")).english(); },
                {"0 bytes", "1 byte", "2 bytes", "5 bytes", "21 bytes"},
                {"0 byte", "1 byte", "2 byte", "5 byte", "21 byte"},
                {"0 байт", "1 байт", "2 байта", "5 байт", "21 байт"}};
    // 2. the attempts of the HTTP source
    f << Family{"core noun: attempt", [](int n) { return coreText(MX_TT("%1 (after %2)").ours(MX_TT("Connection timed out")).arg(typedNoun(n, MX_TR("attempt")))); },
                [](int n) { return MX_TT("%1 (after %2)").ours(MX_TT("Connection timed out")).arg(typedNoun(n, MX_TR("attempt"))).english(); },
                {"Connection timed out (after 0 attempts)", "Connection timed out (after 1 attempt)", "Connection timed out (after 2 attempts)", "Connection timed out (after 5 attempts)", "Connection timed out (after 21 attempts)"},
                {"Connessione scaduta (dopo 0 tentativi)", "Connessione scaduta (dopo 1 tentativo)", "Connessione scaduta (dopo 2 tentativi)", "Connessione scaduta (dopo 5 tentativi)", "Connessione scaduta (dopo 21 tentativi)"},
                {"Истекло время ожидания соединения (всего 0 попыток)", "Истекло время ожидания соединения (всего 1 попытка)", "Истекло время ожидания соединения (всего 2 попытки)",
                 "Истекло время ожидания соединения (всего 5 попыток)", "Истекло время ожидания соединения (всего 21 попытка)"}};
    // 3. a counted sentence whose verb follows the count (MX_TN)
    f << Family{"counted sentence: answers received", [](int n) { return coreText(MX_TN("%n answer received", "%n answers received", n)); },
                [](int n) { return MX_TN("%n answer received", "%n answers received", n).english(); },
                {"0 answers received", "1 answer received", "2 answers received", "5 answers received", "21 answers received"},
                {"0 risposte ricevute", "1 risposta ricevuta", "2 risposte ricevute", "5 risposte ricevute", "21 risposte ricevute"},
                {"получено 0 ответов", "получен 1 ответ", "получено 2 ответа", "получено 5 ответов", "получен 21 ответ"}};
    f << Family{"counted sentence: download slot",
                [](int n) { return coreText(MX_TN("Waiting for a free download slot: %n download is active and the limit is %1 "
                                                  "(Settings, File Transfers, Max total downloads).",
                                                  "Waiting for a free download slot: %n downloads are active and the limit is %1 "
                                                  "(Settings, File Transfers, Max total downloads).", n).num(5)).section(QLatin1Char(':'), 1).section(QLatin1Char('('), 0, 0).trimmed(); },
                [](int n) { return MX_TN("Waiting for a free download slot: %n download is active and the limit is %1 "
                                         "(Settings, File Transfers, Max total downloads).",
                                         "Waiting for a free download slot: %n downloads are active and the limit is %1 "
                                         "(Settings, File Transfers, Max total downloads).", n).num(5).english().section(QLatin1Char(':'), 1).section(QLatin1Char('('), 0, 0).trimmed(); },
                {"0 downloads are active and the limit is 5", "1 download is active and the limit is 5", "2 downloads are active and the limit is 5",
                 "5 downloads are active and the limit is 5", "21 downloads are active and the limit is 5"},
                {"0 download sono attivi e il limite è 5", "1 download è attivo e il limite è 5", "2 download sono attivi e il limite è 5",
                 "5 download sono attivi e il limite è 5", "21 download sono attivi e il limite è 5"},
                {"активно 0 загрузок при пределе 5", "активна 1 загрузка при пределе 5", "активны 2 загрузки при пределе 5", "активно 5 загрузок при пределе 5", "активна 21 загрузка при пределе 5"}};
    // 4. a participle that follows the count; English is the same for every count
    f << Family{"counted participle: resolve", [](int n) { return coreText(MX_TN("%n of %1 resolve", "%n of %1 resolve", n).num(30)); },
                [](int n) { return MX_TN("%n of %1 resolve", "%n of %1 resolve", n).num(30).english(); },
                {"0 of 30 resolve", "1 of 30 resolve", "2 of 30 resolve", "5 of 30 resolve", "21 of 30 resolve"},
                {"0 di 30 si risolvono", "1 di 30 si risolve", "2 di 30 si risolvono", "5 di 30 si risolvono", "21 di 30 si risolvono"},
                {"0 из 30 разрешаются", "1 из 30 разрешается", "2 из 30 разрешаются", "5 из 30 разрешаются", "21 из 30 разрешается"}};
    f << Family{"counted list: failed", [](int n) { return coreText(MX_TT("failed: %1").arg(typedList({MX_TN("%n timed out", "%n timed out", n), MX_TN("%n refused", "%n refused", n)}))); },
                [](int n) { return MX_TT("failed: %1").arg(typedList({MX_TN("%n timed out", "%n timed out", n), MX_TN("%n refused", "%n refused", n)})).english(); },
                {"failed: 0 timed out, 0 refused", "failed: 1 timed out, 1 refused", "failed: 2 timed out, 2 refused", "failed: 5 timed out, 5 refused", "failed: 21 timed out, 21 refused"},
                {"falliti: 0 timeout, 0 rifiutati", "falliti: 1 timeout, 1 rifiutato", "falliti: 2 timeout, 2 rifiutati", "falliti: 5 timeout, 5 rifiutati", "falliti: 21 timeout, 21 rifiutati"},
                {"неудачно: тайм-аут у 0, отказ у 0", "неудачно: тайм-аут у 1, отказ у 1", "неудачно: тайм-аут у 2, отказ у 2", "неудачно: тайм-аут у 5, отказ у 5",
                 "неудачно: тайм-аут у 21, отказ у 21"}};
    // 5. a part of a whole: the noun follows the whole
    f << Family{"part of a whole: answers", [](int n) { return coreText(MX_TN("Kad firewall check running (%1 of %n answer)", "Kad firewall check running (%1 of %n answers)", n).num(1)); },
                [](int n) { return MX_TN("Kad firewall check running (%1 of %n answer)", "Kad firewall check running (%1 of %n answers)", n).num(1).english(); },
                {"Kad firewall check running (1 of 0 answers)", "Kad firewall check running (1 of 1 answer)", "Kad firewall check running (1 of 2 answers)",
                 "Kad firewall check running (1 of 5 answers)", "Kad firewall check running (1 of 21 answers)"},
                {"Controllo firewall Kad in corso (1 di 0 risposte)", "Controllo firewall Kad in corso (1 di 1 risposta)", "Controllo firewall Kad in corso (1 di 2 risposte)",
                 "Controllo firewall Kad in corso (1 di 5 risposte)", "Controllo firewall Kad in corso (1 di 21 risposte)"},
                {"Идет проверка брандмауэра Kad (1 из 0 ответов)", "Идет проверка брандмауэра Kad (1 из 1 ответа)", "Идет проверка брандмауэра Kad (1 из 2 ответов)",
                 "Идет проверка брандмауэра Kad (1 из 5 ответов)", "Идет проверка брандмауэра Kad (1 из 21 ответа)"}};
    // 6. times
    f << Family{"counted: searched times", [](int n) { return coreText(MX_TN("none (searched %n time)", "none (searched %n times)", n)); },
                [](int n) { return MX_TN("none (searched %n time)", "none (searched %n times)", n).english(); },
                {"none (searched 0 times)", "none (searched 1 time)", "none (searched 2 times)", "none (searched 5 times)", "none (searched 21 times)"},
                {"nessuno (cercato 0 volte)", "nessuno (cercato 1 volta)", "nessuno (cercato 2 volte)", "nessuno (cercato 5 volte)", "nessuno (cercato 21 volte)"},
                {"нет (поиск выполнен 0 раз)", "нет (поиск выполнен 1 раз)", "нет (поиск выполнен 2 раза)", "нет (поиск выполнен 5 раз)", "нет (поиск выполнен 21 раз)"}};
    // 7. the damaged parts of Verify File
    f << Family{"counted: parts damaged", [](int n) { return coreText(MX_TN("%n part damaged, downloading again", "%n parts damaged, downloading again", n)); },
                [](int n) { return MX_TN("%n part damaged, downloading again", "%n parts damaged, downloading again", n).english(); },
                {"0 parts damaged, downloading again", "1 part damaged, downloading again", "2 parts damaged, downloading again",
                 "5 parts damaged, downloading again", "21 parts damaged, downloading again"},
                {"0 parti danneggiate, di nuovo in download", "1 parte danneggiata, di nuovo in download", "2 parti danneggiate, di nuovo in download",
                 "5 parti danneggiate, di nuovo in download", "21 parti danneggiate, di nuovo in download"},
                {"повреждено 0 частей, скачиваются заново", "повреждена 1 часть, скачивается заново", "повреждено 2 части, скачиваются заново",
                 "повреждено 5 частей, скачиваются заново", "повреждена 21 часть, скачивается заново"}};
    // 8. sources known (the status of Auto Find Sources); a noun and its participle in one counted text
    f << Family{"counted: sources known", [](int n) { return coreText(MX_TN("%n source known, connecting to it.", "%n sources known, connecting to them.", n)); },
                [](int n) { return MX_TN("%n source known, connecting to it.", "%n sources known, connecting to them.", n).english(); },
                {"0 sources known, connecting to them.", "1 source known, connecting to it.", "2 sources known, connecting to them.",
                 "5 sources known, connecting to them.", "21 sources known, connecting to them."},
                {"0 fonti note, connessione in corso.", "1 fonte nota, connessione in corso.", "2 fonti note, connessione in corso.",
                 "5 fonti note, connessione in corso.", "21 fonti note, connessione in corso."},
                {"Известно 0 источников, идет подключение к ним.", "Известен 1 источник, идет подключение к нему.", "Известно 2 источника, идет подключение к ним.",
                 "Известно 5 источников, идет подключение к ним.", "Известен 21 источник, идет подключение к нему."}};
    // 9. the interface: a count of the Networks page
    f << Family{"ui: primary connections", [](int n) { return ui("mx::ui::NetworksPage", "%n Primary Connection(s)", n); }, nullptr,
                {"0 Primary Connections", "1 Primary Connection", "2 Primary Connections", "5 Primary Connections", "21 Primary Connections"},
                {"0 connessioni primarie", "1 connessione primaria", "2 connessioni primarie", "5 connessioni primarie", "21 connessioni primarie"},
                {"0 основных подключений", "1 основное подключение", "2 основных подключения", "5 основных подключений", "21 основное подключение"}};
    // 10. several only (the English is the same for every count; the other languages are not)
    f << Family{"ui: delete items", [](int n) { return ui("QObject", "Delete %n Items", n); }, nullptr,
                {"Delete 0 Items", "Delete 1 Items", "Delete 2 Items", "Delete 5 Items", "Delete 21 Items"},
                {"Elimina 0 elementi", "Elimina 1 elemento", "Elimina 2 elementi", "Elimina 5 elementi", "Elimina 21 elementi"},
                {"Удалить 0 элементов", "Удалить 1 элемент", "Удалить 2 элемента", "Удалить 5 элементов", "Удалить 21 элемент"}};
    // 11. a text whose count is never 0 (tools/lang/never_zero.txt); [plural-2] the English for 1 writes the number
    f << Family{"ui: more notes", [](int n) { return ui("QObject", "... and %n more note(s).", n); }, nullptr,
                {"... and 0 more notes.", "... and 1 more note.", "... and 2 more notes.", "... and 5 more notes.", "... and 21 more notes."},
                {"... e altre 0 note.", "... e un'altra nota.", "... e altre 2 note.", "... e altre 5 note.", "... e altre 21 note."},
                {"... и еще 0 примечаний.", "... и еще 1 примечание.", "... и еще 2 примечания.", "... и еще 5 примечаний.", "... и еще 21 примечание."}};
    // 12. matches of a source (es)
    f << Family{"ui: matches", [](int n) { return ui("mx::ui::SearchTab", "%n match(es)", n); }, nullptr,
                {"0 matches", "1 match", "2 matches", "5 matches", "21 matches"},
                {"0 corrispondenze", "1 corrispondenza", "2 corrispondenze", "5 corrispondenze", "21 corrispondenze"},
                {"0 совпадений", "1 совпадение", "2 совпадения", "5 совпадений", "21 совпадение"}};
    // 13. a part of a whole in the interface
    f << Family{"ui: files hashed", [](int n) { return ui("mx::ui::SharedPage", "%1 of %n file(s) hashed", n).arg(0); }, nullptr,
                {"0 of 0 files hashed", "0 of 1 file hashed", "0 of 2 files hashed", "0 of 5 files hashed", "0 of 21 files hashed"},
                {"Hash calcolato per 0 file su 0", "Hash calcolato per 0 file su 1", "Hash calcolato per 0 file su 2", "Hash calcolato per 0 file su 5", "Hash calcolato per 0 file su 21"},
                {"Хеш вычислен для 0 из 0 файлов", "Хеш вычислен для 0 из 1 файла", "Хеш вычислен для 0 из 2 файлов", "Хеш вычислен для 0 из 5 файлов", "Хеш вычислен для 0 из 21 файла"}};
    // 14. the selection notes
    f << Family{"ui: selected items", [](int n) { return selmenu::itemsNote(n); }, nullptr,
                {"0 items", "1 item", "2 items", "5 items", "21 items"},
                {"0 elementi", "1 elemento", "2 elementi", "5 elementi", "21 elementi"},
                {"0 элементов", "1 элемент", "2 элемента", "5 элементов", "21 элемент"}};
    // 15. exact byte counts (Show exact byte counts)
    f << Family{"ui: exact bytes", [](int n) { return fmt::exactBytes(n); }, nullptr,
                {"0 bytes", "1 byte", "2 bytes", "5 bytes", "21 bytes"},
                {"0 byte", "1 byte", "2 byte", "5 byte", "21 byte"},
                {"0 байт", "1 байт", "2 байта", "5 байт", "21 байт"}};
    // 16. Edit Trackers: each count its own form
    f << Family{"ui: trackers added", [](int n) { return ui("mx::ui::EditManyTrackersDialog", "%n tracker(s) added", n); }, nullptr,
                {"0 trackers added", "1 tracker added", "2 trackers added", "5 trackers added", "21 trackers added"},
                {"0 tracker aggiunti", "1 tracker aggiunto", "2 tracker aggiunti", "5 tracker aggiunti", "21 tracker aggiunti"},
                {"добавлено 0 трекеров", "добавлен 1 трекер", "добавлено 2 трекера", "добавлено 5 трекеров", "добавлен 21 трекер"}};
    f << Family{"ui: did not answer", [](int n) { return ui("mx::ui::EditManyTrackersDialog", "%n did not answer yet and are left out.", n); }, nullptr,
                {"0 did not answer yet and are left out.", "1 did not answer yet and is left out.", "2 did not answer yet and are left out.",
                 "5 did not answer yet and are left out.", "21 did not answer yet and are left out."},
                {"0 non hanno ancora risposto e sono esclusi.", "1 non ha ancora risposto ed è escluso.", "2 non hanno ancora risposto e sono esclusi.",
                 "5 non hanno ancora risposto e sono esclusi.", "21 non hanno ancora risposto e sono esclusi."},
                {"0 торрентов еще не ответили и не учитываются.", "1 торрент еще не ответил и не учитывается.", "2 торрента еще не ответили и не учитываются.",
                 "5 торрентов еще не ответили и не учитываются.", "21 торрент еще не ответил и не учитывается."}};
    // 17. the theme limits (a fixed number, the language's form for it)
    f << Family{"ui: theme limit", [](int n) { return ui("mx::ui::themes", "it has more than %n file(s)", n); }, nullptr,
                {"it has more than 0 files", "it has more than 1 file", "it has more than 2 files", "it has more than 5 files", "it has more than 21 files"},
                {"ha più di 0 file", "ha più di 1 file", "ha più di 2 file", "ha più di 5 file", "ha più di 21 file"},
                {"в нем больше 0 файлов", "в нем больше 1 файла", "в нем больше 2 файлов", "в нем больше 5 файлов", "в нем больше 21 файла"}};
    // 18. the piece bar's tool tip
    f << Family{"ui: parts downloading", [](int n) { return ui("PieceBar", ", %n part(s) downloading", n); }, nullptr,
                {", 0 parts downloading", ", 1 part downloading", ", 2 parts downloading", ", 5 parts downloading", ", 21 parts downloading"},
                {", 0 parti in download", ", 1 parte in download", ", 2 parti in download", ", 5 parti in download", ", 21 parti in download"},
                {", скачивается 0 частей", ", скачивается 1 часть", ", скачиваются 2 части", ", скачивается 5 частей", ", скачивается 21 часть"}};
    return f;
}

// [plural-2] one language's own construction: a text at one count, as the interface shows it
struct Special {
    const char *lang;
    const char *what;
    std::function<QString()> shown;
    const char *want;
    bool prefix = false;   // the text starts with want (a long sentence)
};

QList<Special> specials()
{
    const auto keywords = [](int n) { return coreText(MX_TN("%1 of %n keyword", "%1 of %n keywords", n).num(0)); };
    const auto refused = [](int n) {
        return coreText(MX_TN("%1 tried, %n refused the connection: most peers in the lists are gone, still looking for live ones.",
                              "%1 tried, %n refused the connection: most peers in the lists are gone, still looking for live ones.", n)
                            .arg(typedNoun(12, MX_TR("address"), MX_TR("addresses"))));
    };
    QList<Special> s;
    // German: the dative plural after "von" ("von 5 Stichwörtern"), the singular as it is ("von 1 Stichwort")
    s << Special{"de", "dative after von, 1", [=] { return keywords(1); }, "0 von 1 Stichwort"}
      << Special{"de", "dative after von, 5", [=] { return keywords(5); }, "0 von 5 Stichwörtern"}
      << Special{"de", "dative after von, interface", [] { return ui("mx::ui::SearchTab", "the limit of %n result(s) was reached", 21); },
                 "die Grenze von 21 Ergebnissen wurde erreicht"}
      // a label in front of the numbers: no word follows the count
      << Special{"de", "label", [] { return coreText(MX_TN("%1 of %n packet sent obfuscated", "%1 of %n packets sent obfuscated", 5).num(3)); },
                 "Verschleiert gesendet: 3 von 5 Paketen"}
      // [lang-3] the noun counted in the sentence after a preposition: the dative ("mit 3 Servern", "auf 2 Adaptern")
      << Special{"de", "dative in the sentence, 1", [] { return coreText(MX_TN("Connecting to %n server...", "Connecting to %n servers...", 1)); },
                 "Verbinde mit 1 Server..."}
      << Special{"de", "dative in the sentence, 3", [] { return coreText(MX_TN("Connecting to %n server...", "Connecting to %n servers...", 3)); },
                 "Verbinde mit 3 Servern..."}
      << Special{"de", "dative in the sentence, adapters", [] {
                     return coreText(MX_TN("searched on %n adapter, %1", "searched on %n adapters, %1", 2).ours(MX_TR("nothing answered")));
                 }, "gesucht auf 2 Adaptern, ", true}
      // a counted piece with an adjective stays in the nominative: in front, not after "von"
      << Special{"de", "label: of them", [] {
                     return coreText(MX_TN("%n of %1 published", "%n of %1 published", 3).arg(typedNoun(12, MX_TR("shared file"))));
                 }, "12 freigegebene Dateien, davon 3 veröffentlicht"};
    // French: the first form serves 0 and 1
    s << Special{"fr", "0 takes the first form", [] { return coreText(MX_TN("%n answer received", "%n answers received", 0)); }, "0 réponse reçue"}
      << Special{"fr", "1 takes the first form", [] { return coreText(MX_TN("%n answer received", "%n answers received", 1)); }, "1 réponse reçue"}
      << Special{"fr", "2 takes the second form", [] { return coreText(MX_TN("%n answer received", "%n answers received", 2)); }, "2 réponses reçues"}
      << Special{"fr", "0 in the interface", [] { return ui("QObject", "Delete %n Items", 0); }, "Supprimer 0 élément"}
      << Special{"fr", "label: tries", [=] { return refused(1); }, "Essais : 12 adresses, 1 a refusé la connexion :", true}
      << Special{"fr", "a source is feminine (the comment says what is counted)", [] { return coreText(MX_TN("%n known", "%n known", 2)); }, "2 connues"};
    // Spanish: the count before the verb after a label ("Tras probar 12 direcciones, 1 rechazó")
    s << Special{"es", "label: after trying", [=] { return refused(1); }, "Tras probar 12 direcciones, 1 rechazó la conexión:", true}
      << Special{"es", "a download is feminine", [] { return coreText(MX_TN("%n active of %1, torrents %2 at once", "%n active of %1, torrents %2 at once", 1).num(3).num(2)); },
                 "1 activa de 3, torrents a la vez: 2"}
      << Special{"es", "a source is feminine", [] { return coreText(MX_TN("%n known", "%n known", 1)); }, "1 conocida"};
    // Brazilian Portuguese: the first form serves 0 and 1 (as French)
    s << Special{"pt_BR", "0 takes the first form", [] { return coreText(MX_TN("%n answer received", "%n answers received", 0)); }, "0 resposta recebida"}
      << Special{"pt_BR", "2 takes the second form", [] { return ui("mx::ui::SearchTab", "%n match(es)", 2); }, "2 correspondências"}
      << Special{"pt_BR", "a complete source is feminine", [] { return ui("QObject", " (%n complete)", 3); }, " (3 completas)"};
    // Russian: the label of the counted part ("всего %1, из них ..."), the form for 21
    s << Special{"ru", "label: of them", [] { return coreText(MX_TN("%n of %1 connected", "%n of %1 connected", 21).arg(typedNoun(40, MX_TR("peer")))); },
                 "40 пиров, из них подключен 21"}
      // [lang-3] the dative after "к" in each form
      << Special{"ru", "dative in the sentence, 21", [] { return coreText(MX_TN("Connecting to %n server...", "Connecting to %n servers...", 21)); },
                 "Подключение к 21 серверу..."}
      << Special{"ru", "dative in the sentence, 3", [] { return coreText(MX_TN("Connecting to %n server...", "Connecting to %n servers...", 3)); },
                 "Подключение к 3 серверам..."};
    return s;
}

} // namespace

class TestPlural : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        // the test's own languages (not the system's)
        qputenv("MX_DIGIT_GROUPING", "space");
    }

    void cleanupTestCase() { translation::setLanguage(QStringLiteral("en")); }

    void everyFamilyInEveryCount_data()
    {
        QTest::addColumn<int>("family");
        QTest::addColumn<QString>("lang");
        const QList<Family> f = families();
        for (int i = 0; i < f.size(); ++i)
            for (const char *l : {"en", "it", "ru"})
                QTest::newRow(qPrintable(QStringLiteral("%1/%2").arg(QLatin1String(f.at(i).name), QLatin1String(l)))) << i << QString::fromLatin1(l);
    }

    void everyFamilyInEveryCount()
    {
        QFETCH(int, family);
        QFETCH(QString, lang);
        const Family f = families().at(family);
        QVERIFY(translation::setLanguage(lang));
        coretext::clearCache();
        const QStringList want = lang == QLatin1String("en") ? f.en : lang == QLatin1String("it") ? f.it : f.ru;
        QCOMPARE(want.size(), kCounts.size());
        for (int i = 0; i < kCounts.size(); ++i) {
            const QString got = f.shown(kCounts.at(i));
            QVERIFY2(got == want.at(i), qPrintable(QStringLiteral("%1, n = %2: got \"%3\", want \"%4\"").arg(QLatin1String(f.name)).arg(kCounts.at(i)).arg(got, want.at(i))));
        }
        // the core's English (the log, the API, mxcli) is the same whatever the interface shows
        if (f.english)
            for (int i = 0; i < kCounts.size(); ++i)
                QCOMPARE(f.english(kCounts.at(i)), f.en.at(i));
    }

    // [plural-2] the constructions of German, French, Spanish, Brazilian Portuguese and Russian
    void constructionsOfEachLanguage_data()
    {
        QTest::addColumn<int>("row");
        const QList<Special> s = specials();
        for (int i = 0; i < s.size(); ++i)
            QTest::newRow(qPrintable(QStringLiteral("%1: %2").arg(QLatin1String(s.at(i).lang), QLatin1String(s.at(i).what)))) << i;
    }

    void constructionsOfEachLanguage()
    {
        QFETCH(int, row);
        const Special s = specials().at(row);
        QVERIFY(translation::setLanguage(QString::fromLatin1(s.lang)));
        coretext::clearCache();
        const QString got = s.shown();
        const QString want = QString::fromUtf8(s.want);
        QVERIFY2(s.prefix ? got.startsWith(want) : got == want, qPrintable(QStringLiteral("got \"%1\", want \"%2\"").arg(got, want)));
    }

    // a byte count in a number place (what humanBytes writes for less than 1 KB) is read as the counted noun
    void bytesInANumberPlace()
    {
        for (const char *l : {"en", "it"}) {
            QVERIFY(translation::setLanguage(QString::fromLatin1(l)));
            coretext::clearCache();
            const bool en = QLatin1String(l) == QLatin1String("en");
            for (int n : kCounts) {
                const QString got = coreText(MX_TT("Streaming: %1, %2 buffered ahead").arg(typedNoun(1, MX_TR("player"))).num(countNoun(n, MX_TR("byte"))));
                const QString bytes = en ? (n == 1 ? QStringLiteral("1 byte") : QStringLiteral("%1 bytes").arg(n)) : QStringLiteral("%1 byte").arg(n);
                const QString want = en ? QStringLiteral("Streaming: 1 player, %1 buffered ahead").arg(bytes)
                                        : QStringLiteral("Streaming: 1 lettore, %1 nel buffer").arg(bytes);
                QCOMPARE(got, want);
            }
        }
    }

    // every counted sentence of the lower layers (MX_TN, core_texts_gen.h) is in the Italian file with its forms;
    // the other languages say how many their translators still have to do
    void everyCountedTextTranslated()
    {
        const QList<coretext::CountedText> counted = coretext::countedTexts();
        QVERIFY(counted.size() > 80);
        for (const translation::Language &l : translation::shippedLanguages()) {
            if (l.code == QLatin1String("en"))
                continue;
            QTranslator qm;
            QVERIFY(qm.load(QStringLiteral(":/i18n/octomx_%1.qm").arg(l.code)));
            QStringList missing;
            for (const auto &c : counted) {
                const QByteArray src = c.numerus.toUtf8(), dis = c.disambiguation.toUtf8();
                const char *d = dis.isEmpty() ? nullptr : dis.constData();
                if (qm.translate("CoreText", src.constData(), d, 1).isEmpty() || qm.translate("CoreText", src.constData(), d, 5).isEmpty())
                    missing << c.numerus + (dis.isEmpty() ? QString() : QStringLiteral(" (") + c.disambiguation + QLatin1Char(')'));
            }
            if (l.code == QLatin1String("it"))
                QVERIFY2(missing.isEmpty(), qPrintable(missing.join(QLatin1Char('\n'))));
            else
                qInfo("%s: %d of %d counted sentences still to translate", qPrintable(l.code), int(missing.size()), int(counted.size()));
        }
    }

    // a count past int keeps the plural form of its last digits (bytes of a long session)
    void largeCounts()
    {
        QVERIFY(translation::setLanguage(QStringLiteral("en")));
        coretext::clearCache();
        QCOMPARE(coreText(MX_TN("%n answer received", "%n answers received", 4294967297LL)), QStringLiteral("4294967297 answers received"));
        QCOMPARE(MX_TN("%n answer received", "%n answers received", 4294967297LL).english(), QStringLiteral("4294967297 answers received"));
        QCOMPARE(fmt::exactBytes(4294967296LL), QStringLiteral("4 294 967 296 bytes"));
        QVERIFY(translation::setLanguage(QStringLiteral("it")));
        coretext::clearCache();
        QCOMPARE(coreText(MX_TN("%n answer received", "%n answers received", 4294967297LL)), QStringLiteral("4294967297 risposte ricevute"));
    }
};

QTEST_MAIN(TestPlural)
#include "tst_plural.moc"
