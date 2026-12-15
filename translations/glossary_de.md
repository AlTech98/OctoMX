# Deutsches Glossar für OctoMX

Dieses Glossar legt die Wörter fest, die die deutsche Oberfläche immer gleich verwendet. Wer `octomx_de.ts`
übersetzt oder prüft, hält sich daran; ein neues Wort kommt zuerst hierher und dann in die Übersetzung. Die
allgemeinen Hinweise für Übersetzer stehen in [docs/TRANSLATING.md](../docs/TRANSLATING.md).

## Ton

- Standarddeutsch (Deutschland, in Österreich und der Schweiz gut lesbar), ß wie üblich.
- Der Benutzer wird gesiezt: „Sie“, „Ihr“, „Ihre Dateien“, „Prüfen Sie ...“. Nie „du“.
- Schaltflächen und Menüeinträge im Infinitiv oder als Substantiv, wie in deutscher Software üblich:
  „Speichern“, „Suchen“, „Verbinden“, „Ordner öffnen“, „Download entfernen“. Keine Imperative mit „Sie“ auf
  Schaltflächen.
- Groß- und Kleinschreibung nach deutscher Rechtschreibung, nicht nach englischer Titelschreibung:
  „Ordner öffnen“, nicht „Ordner Öffnen“.
- Zusammengesetzte Wörter werden zusammen oder mit Bindestrich geschrieben, nie getrennt („Download-Ordner“,
  „Portweiterleitung“, „BitTorrent-Netzwerk“, „eD2k-Server“). Ein Name oder eine Abkürzung als erster Teil
  bekommt einen Bindestrich: „I2P-Tunnel“, „UDP-Port“, „Kad-Optionen“, „Magnet-Link“.
- Kurz: Schaltflächen, Menüeinträge, Spaltenköpfe und Registerkarten etwa so lang wie das Englische; von zwei
  guten Wörtern das kürzere. Sätze in Dialogen und Hinweisen natürlich und vollständig, sachlich und ruhig wie
  das Englische, keine englische Wortstellung.
- Drei ASCII-Punkte „...“, wo das Englische sie hat; keine langen Gedankenstriche, stattdessen Komma oder
  Doppelpunkt.
- Anführungszeichen in deutschen Sätzen: „...“; in Befehlen, Einstellungsschlüsseln und Suchbeispielen, die
  man so eintippt, bleiben die geraden Anführungszeichen des Englischen.
- Dezimalzahlen mit Komma („2,5 Gbit“, „1,5 MB“); Versionen und Adressen behalten ihre Punkte.
- Einheiten wie im Englischen: B, KB, MB, GB, TB, KB/s, ms, s, min, h; „Byte“ für bytes. Tag: „T“
  („%1 T %2 h“). Wochentage: Mo, Di, Mi, Do, Fr, Sa, So.
- Platzhalter (%1, %n): der Satz muss für jeden Wert stimmen. Wo ein Platzhalter einen Namen oder einen
  anderen Text aufnimmt, wird er so gestellt, dass Genus und Kasus des eingesetzten Wortes keine Rolle spielen
  (oft mit Doppelpunkt: „Gelöscht: %1“).

## Feste Wörter

| Englisch | Deutsch | Anmerkungen |
|---|---|---|
| download (Substantiv) | Download | der Download, die Downloads |
| to download | herunterladen | „Herunterladen“ auf Schaltflächen, „Ausgewählte herunterladen“ |
| upload (Substantiv) | Upload | der Upload, die Uploads |
| to upload | hochladen | für Dateien, die andere von Ihnen laden |
| share, to share | freigeben | „Ordner freigeben...“, „freigegebene Dateien“ |
| shared files | freigegebene Dateien | die Seite „Shared Files“ heißt „Freigaben“ |
| shared folder | freigegebener Ordner | |
| un-share | Freigabe aufheben | „Unshare Folder“ = „Freigabe aufheben“ |
| library | Bibliothek | die Dateien, die Sie freigeben |
| tunnel (I2P) | Tunnel | der Tunnel, die Tunnel; die Seite „I2P Tunnels“ heißt „I2P-Tunnel“ |
| hop (I2P) | Sprung, Sprünge | „3 Sprünge“; „hops (0 to 7)“ = „Sprünge (0 bis 7)“ |
| inbound / outbound | eingehend / ausgehend | „Eingehende Tunnel“, „Länge ausgehend“ |
| incoming / outgoing | eingehend / ausgehend | „Eingehende Verbindungen“ |
| None yet / Not shared (Spalte Netzwerk) | Noch keine / Nicht freigegeben | Netzwerknamen (BT, I2P, eD2k, Kad) bleiben |
| source | Quelle | „Quellen“, „Quellen jetzt suchen“, „vollständige Quelle“ |
| peer | Peer | der Peer, die Peers |
| seed (Substantiv) / seeder | Seed | der Seed, die Seeds |
| seeding, to seed | Seeden, seeden | „Seeden beenden bei Verhältnis“ |
| leecher | Leecher | |
| swarm | Schwarm | |
| queue (Substantiv) | Warteschlange | „Upload-Warteschlange“, „entfernte Warteschlange“ |
| to queue, enqueue, enter queue | einreihen | „Einreihen“; „Auto Enter Queue“ = „Automatisch einreihen“ |
| locally / remotely queued | lokal eingereiht / entfernt eingereiht | Status in den Listen |
| queuing (Einstellungsseite) | Warteschlangen | |
| transfer | Übertragung | die Seite „Transfers“ heißt „Übertragungen“ |
| search (Substantiv / Schaltfläche) | Suche / Suchen | |
| result | Ergebnis | |
| match (Suchtreffer) | Treffer | |
| Hotlist | Hotlist | Name der Freundesliste, unverändert wie im Original |
| Browse (Dateien eines Benutzers) | Dateien ansehen | kurz „Ansehen“; das Fenster heißt „Dateiliste“ |
| Browse... (Datei oder Ordner wählen) | Durchsuchen... | wie in Windows |
| Whois | Whois | unverändert |
| chat room | Chatraum, kurz Raum | |
| channel | Kanal | wo das Englische „channel“ sagt |
| private message | Privatnachricht | |
| message of the day (MOTD) | Nachricht des Tages | |
| screen name, user name | Benutzername | der Name, den die anderen sehen |
| user | Benutzer | |
| connection type | Verbindungsart | |
| bandwidth | Bandbreite | „Bandbreitenlimit“, „Bandbreitenpriorität“ |
| speed limit | Geschwindigkeitslimit | kurz „Limit“: „Download-Limit“, „Upload-Limit“ |
| throttle | Limit | „Bandwidth Throttle“ = „Bandbreitenlimit“ |
| firewalled | hinter einer Firewall | „Sie sind hinter einer Firewall“ |
| port | Port | der Port; „TCP-Port“ |
| port forwarding | Portweiterleitung | |
| port mapping | Portzuordnung | |
| tracker | Tracker | |
| magnet link | Magnet-Link | |
| torrent | Torrent | der Torrent, die Torrents |
| hash, hashing | Hash, Hashen | „Hashe %1 von %2“, „Hashen pausieren“ |
| hash set | Hashset | |
| verify | prüfen | „Datei prüfen“ |
| incomplete | unvollständig | „unvollständige Dateien“, „Unvollständige laden“ |
| complete(d) (Status) | fertig | „Fertige entfernen“, Status „Fertig“ |
| preview | Vorschau | |
| player | Player | „Player für die Vorschau“ |
| settings | Einstellungen | |
| setup wizard | Einrichtungsassistent | |
| tray | Infobereich | wie in Windows |
| restart | Neustart / neu starten | „Jetzt neu starten“, „Später“ |
| connection test | Verbindungstest | |
| proxy | Proxy | |
| server | Server | der Server, die Server |
| network | Netzwerk | „OctoMX-Netzwerk“, „andere Netzwerke“ |
| online / offline | online / offline | |
| connecting... | Verbinde... | Status |
| connect / disconnect | Verbinden / Trennen | |
| ignore | ignorieren | „Ignorierte Benutzer“ |
| auto responder | automatische Antwort | kurz „Autoantwort“ |
| color scheme, skin | Farbschema | |
| theme, color theme | Design | die Designs; die Seite „Themes“ heißt „Designs“; die Suchzeile „dunkel / hell / skin: design“ findet sie |
| interface | Oberfläche | „Größe der Oberfläche“ |
| system language | Systemsprache | |
| log, log file | Protokoll, Protokolldatei | „Protokollordner öffnen“ |
| problem report | Problembericht | Menü „Problem Report...“ = „Problem melden...“ |
| update (Substantiv) | Update | „Nach Updates suchen...“, „Jetzt aktualisieren“ |
| refresh | aktualisieren | |
| pause / resume | Pausieren / Fortsetzen | Status „Pausiert“ |
| cancel | Abbrechen | Status „Abgebrochen“ |
| remove | Entfernen | aus einer Liste nehmen, die Datei bleibt |
| delete | Löschen | die Datei verschwindet |
| clear (Fenster, Feld, Verlauf) | Leeren / Löschen | „Fenster leeren“, „Suchverlauf löschen“ |
| folder | Ordner | |
| incoming folder | Download-Ordner | „Incoming Files Folder“ = „Ordner für eingehende Dateien“ |
| retry | Wiederholen | „Erneut versuchen“ in Sätzen |
| priority | Priorität | |
| ratio | Verhältnis | |
| tier (Tracker) | Ebene | |
| slot | Slot | |
| timeout | Timeout | „timed out“ = „Zeitüberschreitung“ |
| encryption, obfuscation, plain | Verschlüsselung, Verschleierung, unverschlüsselt | |
| network adapter | Netzwerkadapter | |
| default gateway | Standardgateway | |
| piece, block, part | Stück, Block, Teil | piece (BitTorrent), part (eD2k) |
| buddy, relay, ultrapeer, leaf, web seed, handshake | Buddy, Relay, Ultrapeer, Leaf, Webseed, Handshake | |
| trash / Recycle Bin / Trash (macOS) | Papierkorb | |

## Weitere Entscheidungen

| Englisch | Deutsch |
|---|---|
| Einstellungsseiten: Appearance, Interface, Internet Connection, Connection Options, File Transfers, Queuing, Bandwidth Throttle, File Launching, Links and Files, Search Options, Torrent Seeding, Miscellaneous | Darstellung, Oberfläche, Internetverbindung, Verbindungsoptionen, Dateiübertragung, Warteschlangen, Bandbreitenlimit, Dateien öffnen, Links und Dateien, Suchoptionen, Torrents seeden, Verschiedenes |
| Pause All / Resume All | Alle pausieren / Alle fortsetzen |
| Clear Complete / Clear Incomplete | Fertige entfernen / Unfertige entfernen |
| Purge Users | Neu anfragen (die Schaltfläche fragt die Quellen fehlgeschlagener, abgelaufener oder entfernt eingereihter Downloads sofort neu an; nicht „Wiederholen“, das daneben steht, und nicht „Löschen“, denn niemand wird entfernt) |
| Auto Find Sources / Auto Enter Queue | Quellen automatisch suchen / Automatisch einreihen; auf den Schaltflächen kurz „Quellen - 10m“-artig, siehe Übertragungen |
| Find Sources Now | Quellen jetzt suchen |
| Add To Hotlist | Zur Hotlist |
| Time Left (Spalte) | Restzeit |
| Float / Dock (eine Seite) | Abkoppeln / Andocken |
| Host (einen Raum) | Erstellen |
| Problem Report... | Problem melden... |
| online / offline (ein Benutzer) | online / offline |
| Unk (unbekannte Geschwindigkeit) | Unbek. |
| die Schaltfläche Next des Assistenten | Weiter (Qts Name) |
| topic, timestamp, backscroll | Thema, Zeitstempel, Verlauf |
| release, release notes, What's New | Version, Versionshinweise, Neuigkeiten |
| Log In, Access token | Anmelden, Zugriffstoken |
| Terms of Use, I Agree | Nutzungsbedingungen, Zustimmen |
| On / Off (Wahl in einer Einstellung) | Ein / Aus; als Zustand „aktiv“ / „aus“ |
| Kick, Ban | Kick, Ban (wie in deutschen Chaträumen; Verben „kicken“, „bannen“) |
| fake (Suchergebnis) | Fälschung („vermutliche Fälschung“) |
| Translation state | „Maschinelle Übersetzung, menschliche Prüfung ausstehend“ |

## Während der ersten Übersetzung entschieden

| Englisch | Deutsch |
|---|---|
| Auto Find Sources - %1m / - Never (Schaltflächen) | Quellensuche - %1m / Quellensuche - Nie |
| Auto Enter Queue - %1 / - Never (Schaltflächen) | Einreihen - %1 / Einreihen - Nie |
| Max total downloads / uploads, Max uploads per user | Max. Downloads gesamt / Max. Uploads gesamt, Max. Uploads pro Benutzer |
| Speed (Spalte), Down Speed / Up Speed | Tempo, DL-Tempo / UL-Tempo |
| Download (Schaltfläche der Suche) | Download (die Schaltflächenzeile wächst nicht) |
| Collapse / Expand, expanded | Einklappen / Ausklappen, ausgeklappt |
| Select All / Select None (kurz) | Alle / Keine |
| Move Up / Move Down | Nach oben / Nach unten |
| Un-share File / Un-share Folder (Menü) | Dateifreigabe aufheben / Ordnerfreigabe aufheben |
| Privacy | Privatsphäre (nur die macOS-Seite heißt „Datenschutz & Sicherheit“) |
| sound, chime, system beep | Klang, Gong, Systemton |
| font | Schrift („Chat-Schrift“); der Schriftknopf „Schriftart“ |
| Busy (Gegenseite) | Ausgelastet |
| Queued / Transferring / Paused / Timed Out | Eingereiht / Überträgt / Pausiert / Zeitüberschreitung |
| Complete / Completed / Finished / Done | Fertig / Abgeschlossen / Beendet / Erledigt |
| Connecting (Status) | Verbinde |
| over UDP | per UDP |
| Web Torrent Indexes, web index | Torrent-Webindizes, Webindex |
| bootstrap node, peer, host | Einstiegsknoten, Einstiegs-Peer, Einstiegshost |
| listen (an einem Port) | lauschen; in Sätzen auch „auf Verbindungen warten“ |
| Software (Dateityp) | Programme |
| Pictures, Disc Images | Bilder, Disk-Images |
| extension, Custom Extensions | Endung, Eigene Endungen |
| Favorites | Favoriten |
| Join / Part / Host (Raum) | Betreten / Verlassen / Erstellen |
| report (Verbindungstest, Problem) | Bericht; „Bericht gespeichert: %1“ |
| graph | Diagramm |
| core (Programmkern) | Core |
| schedule (Bandbreite) | Zeitplan |
| Require / Prefer encryption | Verschlüsselung erzwingen / bevorzugen |
| Download In Sequential Order; First And Last Pieces First | Der Reihe nach herunterladen; Erstes und letztes Stück zuerst |
| Finish (Assistent) | Fertigstellen |
| Remind Me Later / Skip This Version | Später erinnern / Version überspringen |
| Trash, Recycle Bin | Papierkorb (männlich: „in den %1 verschoben“) |
| LowID / HighID | unverändert |

## Designs und Umbenennen (6.00, zweite Runde)

| Englisch | Deutsch |
|---|---|
| theme, themes, theme file, themes folder | Design, Designs, Designdatei, Designordner |
| Classic / Classic Light / Modern Dark / Modern Light | Klassisch / Klassisch hell / Modern dunkel / Modern hell |
| Follow system | Wie System |
| Keep This Theme? / Keep / Go Back | Dieses Design behalten? / Behalten / Zurück |
| Install Theme / Install From File... / Install and Use | Design installieren / Aus Datei installieren... / Installieren und verwenden |
| Open Themes Folder / Remove Theme / Reset To Theme | Designordner öffnen / Design entfernen / Auf Design zurücksetzen |
| Export Current Look As Theme...; look | Aktuelles Aussehen als Design exportieren...; Aussehen |
| My Theme / My Look | Mein Design / Mein Aussehen |
| Built in / Installed / Damaged; Kind (Spalte) | Eingebaut / Installiert / Beschädigt; Art |
| (in use), apply | (in Verwendung), Anwenden |
| font (in Designs) | Schrift („Farben und Schriften“) |
| picture, sound (in Designs) | Bild, Klang |
| chrome (Fensterrahmen) | Fensterrahmen |
| [section], key = value (theme.ini) | [Abschnitt], „Schlüssel = Wert“; Schlüssel und Werte der Datei (name, variant, dark, bold ...) bleiben englisch |
| Hard to read: %1 | Schwer lesbar: %1 |
| rename, Rename..., Rename: | umbenennen / Umbenennung, Umbenennen..., Umbenennen: |
| Another Name... | Anderer Name... |
| it is never overwritten | Vorhandenes wird nie überschrieben |
| info-hash | Info-Hash |
| link (Verknüpfung im Dateisystem) | Verknüpfung |
| truncated file | abgeschnittene Datei |
| system package, installed by a system package | Systempaket, „über ein Systempaket installiert“ |
| package manager | Paketverwaltung (wie in Debian und Ubuntu) |
| software updates (des Systems) | Software-Aktualisierung des Systems |
| terminal | Terminal |

Hinweis: Die Chatbefehle (`/msg <user> <text>`) bleiben englisch, wie der Server sie erwartet; übersetzt wird
nur die Erklärung. Seiten von Windows und macOS heißen so, wie das System sie auf Deutsch zeigt
(„Windows-Sicherheit ▸ Firewall- & Netzwerkschutz ▸ Zugriff von App durch Firewall zulassen“,
„Datenschutz & Sicherheit“, „Systemeinstellungen“).

## ed3k (6.02)

| Englisch | Deutsch | Anmerkungen |
|---|---|---|
| ed3k | ed3k | Name, klein wie eD2k; Komposita mit Bindestrich: „ed3k-Netzwerk“, „ed3k-Knoten“, „ed3k-Link“ |
| preview (ed3k) | Vorabversion | „ed3k (Vorabversion)“; „Vorschau“ ist die Dateivorschau (Vorschau-Player) und bleibt ihr vorbehalten |
| node | Knoten | wie „Kad-Knoten“, „Einstiegsknoten“ |
| first nodes (eigene Startknoten) | Einstiegsknoten | wie bootstrap node |
| index node | Indexknoten | Plural gleich: „%n Indexknoten“ |
| router (ed3k-Rolle) | Routing-Knoten | „Als ed3k-Routing-Knoten dienen“; „Router“ bleibt das Gerät im Heimnetz („Hinter einem Router ohne offenen Port“) |
| relay | Relay / Relays | wie im Glossar (buddy, relay ...) |
| node list / node list source | Knotenliste / Knotenlisten-Quelle | Bindestrich zur Lesbarkeit; „Knotenlisten-Datei (.ed3knod)“ |
| node link | Knotenlink; „ed3k:node-Links“, „ed3k:nodes-Links“ | die Linknamen bleiben unverändert, Bindestrich davor |
| specification / draft / wire version | Spezifikation / Entwurf / Protokollversion | |
| hash values | Hashwerte | „Keine Hashwerte“, „Falsche Hashwerte“ |
| identity key | Identitätsschlüssel | |
| record kinds | Eintragsarten | Betreibereinstellung |
| keep an index | einen Index führen | |
| has the turn (Quelle) | ist an der Reihe | „ein anderer Download bei diesem Benutzer ist an der Reihe“ |
| asks again in %1 / later | fragt in %1 erneut / fragt später erneut | |
| ed3k (QUIC) | ed3k (QUIC) | in same_de.txt |

## Veröffentlicht-Spalte und „Wo ist das freigegeben?“ (pubview)

Die sieben Zustände sind feste Wörter, überall genau so (Spalte „Zustand“, Tooltips, Ordnerzählungen „%n ...“):

| Englisch | Deutsch | Anmerkungen |
|---|---|---|
| Confirmed | Bestätigt | der einzige Zustand, der „veröffentlicht“ heißen darf; „%n bestätigt“ |
| Sent | Gesendet | an einen Server, der nichts bestätigt; nie „veröffentlicht“; „%n gesendet“ |
| In your list | In Ihrer Liste | wir antworten auf Suchen daraus; nie „veröffentlicht“; „%n in Ihrer Liste“ |
| Waiting | Wartet | „%n wartet“ / „%n warten“; Fragment „wartet: ...“ |
| Off | Aus | „%n aus“ |
| Not possible | Nicht möglich | „%n nicht möglich“ |
| Not known | Unbekannt | „%n unbekannt“; Fragment „unbekannt“ |
| Published (Spaltenkopf) | Veröffentlicht | |
| Where Is This Shared? | Wo ist das freigegeben? | Fenstertitel und Menüeintrag |
| Sent or listed / Not there (Zählspalten) | Gesendet/gelistet / Fehlt | Tooltip der Spalte: „%4 fehlt“ |
| Network, State, Since, Details, Files, File, Why | Netzwerk, Zustand, Seit, Details, Dateien, Datei, Grund | |
| Check Again | Erneut prüfen | |
| not offered | nicht angeboten | Fragment nach „Netzwerk:“; danach Satz mit Großbuchstaben: „nicht angeboten: Die Datei ist leer“ |
| not seeding / seeding / seeded as a torrent | seedet nicht / wird geseedet / als Torrent geseedet | |
| announced to %1 of %2 trackers / to the DHT | an %1 von %2 Trackern gemeldet / an die DHT gemeldet | die DHT (feminin); „noch kein Announce beantwortet“ |
| share list | Freigabeliste | |
| store, stored (Kad, ed3k) | Speicherung, gespeichert | „auf %n Knoten gespeichert“, „wartet auf die Speicherung“ |
| push proxy | Push-Proxy | |
| search table (QRP) | Suchtabelle | |
| due at %2 | fällig um %2 | |
| asked for %n times / last asked for %1 ago | %n-mal angefragt / zuletzt angefragt vor %1 | |
| %n times a file waits on a network or is kept from it | %n Fall / %n Fälle, in dem/denen eine Datei in einem Netzwerk wartet oder ausgeschlossen ist | |

## Namen, die nicht übersetzt werden

OctoMX, WinMX, BitTorrent, eD2k, ed3k, eMule, Kad, Gnutella, OpenNap, Soulseek, I2P, DHT, UPnP, NAT-PMP, HTTP, TLS,
SOCKS, Tor, QUIC, Big Buck Bunny, Ubuntu, Debian und Programmnamen (VLC, Windows Media Player, Finder); die Links
`ed3k:node`, `ed3k:nodes`, `ed3k:file` und die Endung `.ed3knod`.

## Pluralformen

Deutsch hat zwei Formen: Singular (1) und Plural (0, 2, 3 ...). In Texten mit `%n` werden beide geschrieben:
„%n Datei“ / „%n Dateien“, „%n Quelle“ / „%n Quellen“. Partizipien und Adjektive nach der Zahl ändern sich
nicht („%n bekannt“, „%n verbunden“); Verben schon („%n wartet“ / „%n warten“, „%n liefert“ / „%n liefern“).

| Englisch | Deutsch | Anmerkungen |
|---|---|---|
| %1 of %n files | %1 von %n Datei / %1 von %n Dateien | „von“ verlangt den Dativ: „von %n Stichwörtern“, „von %n Paketen“, „von %n Ergebnissen“; „mehr als %n Kanälen“ nach „in“ |
| %1 of %n ... (Verb hängt an %1) | Bezeichnung voran: „Antwortend: %1 von %n Indizes“, „Verschleiert gesendet: %1 von %n Paketen“ | so hängt kein Wort von %1 ab; beschreibt der Zusatz aber die Gesamtmenge %n, steht er nach %n: „%1 von %n mit Stücken, die uns fehlen“ (%n: Peers mit solchen Stücken, %1: die davon, die uns warten lassen) |
| %n of %1 active | %n von %1 aktiv (beide Formen gleich) | |
| %n times | %n-mal | „keine (%n-mal gesucht)“ |
| %n timed out | %n Timeout / %n Timeouts | |
| %n ok | %n erfolgreich | „%n OK“ wäre wie das Englische |
| %n other (Fehlerart) | %n sonstiger / %n sonstige | |
| %n attempt(s) als eingesetzter Teil (%2) | %n Versuch / %n Versuche; im Satz „(%2 erfolglos)“, nie „nach %2“ (Dativ) | |
| primary link, rats-search link | primäre Verbindung, rats-search-Link | |
| lookup | Abfrage | |
| mapping (UPnP) | Zuordnung | |
| a counted piece after a preposition (damage found in %2) | Bezeichnung mit Doppelpunkt statt Präposition: „Geprüft, Schäden gefunden: %1. Die beschädigten Daten ...“ | der eingesetzte Teil steht im Nominativ; keine Klammer um ihn, er hat oft selbst eine („3 Blöcke (1,5 MiB)“) |
| a counted piece with an adjective after „von“ (%n of %1 published, %1 = „12 freigegebene Dateien“) | „%1, davon %n veröffentlicht“ | „von %1“ verlangte „freigegebenen“ |
| the noun counted in the sentence after a preposition (Connecting to %n servers..., searched on %n adapters) | im Dativ schreiben: „Verbinde mit %n Server...“ / „Verbinde mit %n Servern...“, „auf %n Adapter“ / „auf %n Adaptern“ | 6.01: diese Texte zählen das Wort selbst, weil ein eingesetzter Teil den Fall nicht nehmen kann |
| Pronomen, Artikel, Adjektive mit Endung | nach dem Gezählten im `<extracomment>`: „hat uns in ihrer Upload-Warteschlange“ (Quelle), „%n weiterer Peer“, „%n weitere Quelle“, „%n sonstiger“ (Versuch) | Partizipien bleiben gleich |
| and %n more | Dateien: „und %n weitere“; gemischt (Dateien, Downloads, Torrents): „und noch %n“; Fehler, Tracker: „und %n weiterer“ / „und %n weitere“ | „and 1 more of this kind“ (Dateien) = „und 1 weitere dieser Art“ |
| Available users: %1 + %2 | Verfügbare Benutzer: %1 + %2 | Bezeichnung, kein Wort nach der Summe |

## Tastenkürzel (&)

Jeder Eintrag desselben Menüs oder Fensters bekommt nach „&“ einen anderen Buchstaben. Möglichst den
Anfangsbuchstaben des deutschen Worts; ist er schon vergeben, einen anderen Buchstaben desselben Worts.
