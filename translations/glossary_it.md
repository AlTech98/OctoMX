# Glossario italiano di OctoMX

Questo glossario fissa le parole che l'interfaccia italiana usa sempre allo stesso modo. Chi traduce o
rivede `octomx_it.ts` lo segue; una parola nuova si aggiunge qui prima di usarla. Le istruzioni generali
per chi traduce sono in [docs/TRANSLATING.md](../docs/TRANSLATING.md).

## Tono

- Si dà del tu, con frasi brevi e semplici, come in un programma per tutti (non "Lei", non "voi").
- Pulsanti e voci di menu all'infinito o con un sostantivo: "Scarica", "Rimuovi download", "Apri cartella".
  Le voci dei menu e i titoli dei pulsanti seguono la maiuscola iniziale italiana (solo la prima parola),
  non le maiuscole inglesi su ogni parola: "Apri cartella", non "Apri Cartella". Fanno eccezione i nomi
  propri (OctoMX, Hotlist, BitTorrent).
- Tre puntini ASCII "..." dove l'inglese li ha (la voce apre una finestra); niente lineette lunghe, si usa
  la virgola o i due punti.
- Le unità restano quelle dell'inglese dove gli italiani le leggono così (KB, MB, GB, KB/s); le cifre le
  scrive il programma secondo le impostazioni internazionali del sistema.

## Parole fisse

| Inglese | Italiano | Note |
|---|---|---|
| download (sostantivo) | download | il download, i download (invariabile) |
| to download | scaricare | "Scarica", "Scaricamento in corso" solo se serve il verbo |
| upload (sostantivo) | upload | l'upload, gli upload |
| to upload | inviare / caricare | "invia" per i file che gli altri scaricano da te |
| share, to share | condividere | "Condividi cartella...", "file condivisi" |
| shared files | file condivisi | la pagina "Shared Files" si chiama "File condivisi" |
| un-share | non condividere più | "Smetti di condividere la cartella" |
| library | libreria | i file che condividi |
| tunnel (I2P) | tunnel | invariabile: "i tunnel"; la pagina "I2P Tunnels" si chiama "Tunnel I2P" |
| hop (I2P) | salto, salti | "3 salti"; "hops (0 to 7)" è "salti (da 0 a 7)" |
| inbound / outbound | in entrata / in uscita | "Tunnel in entrata", "Lunghezza in uscita" |
| None yet / Not shared (colonna Rete) | Nessuna finora / Non condiviso | "nessuna rete finora"; i nomi delle reti (BT, I2P, eD2k, Kad) restano |
| source | fonte | "fonti", "trova fonti ora", "fonte completa" |
| peer | peer | il peer, i peer (invariabile) |
| seed / seeder | seed | il seed, i seed |
| leecher | leecher | |
| queue | coda | "in coda", "coda remota", "Entra in coda" |
| remotely queued | in coda remota | |
| transfer | trasferimento | la pagina "Transfers" si chiama "Trasferimenti" |
| search | ricerca / cerca | sostantivo "ricerca", pulsante "Cerca" |
| result | risultato | |
| Hotlist | Hotlist | nome della lista degli amici, invariato come nell'originale |
| Browse (vedere i file di un utente) | Sfoglia | "Sfoglia i file", il comando del menu utente |
| Browse... (scegliere un file o una cartella) | Sfoglia... | |
| Whois | Whois | invariato |
| chat room / channel | stanza / canale | "stanza" per la chat di OctoMX, "canale" dove l'inglese dice channel |
| private message | messaggio privato | |
| screen name | nome utente | il nome che gli altri vedono |
| connection type | tipo di connessione | |
| bandwidth | banda | "limite di banda", "priorità di banda" |
| speed limit | limite di velocità | |
| firewalled | dietro firewall | "sei dietro un firewall" |
| port | porta | "porta TCP", "inoltro delle porte" |
| port forwarding | inoltro delle porte | |
| tracker | tracker | |
| magnet link | link magnet | |
| torrent | torrent | il torrent, i torrent |
| hash, hashing | hash, calcolo degli hash | "Calcolo hash 12 di 340" |
| incomplete | incompleto | "file incompleti", "Carica incompleti" |
| preview | anteprima | |
| player | lettore | "lettore per l'anteprima" |
| settings | impostazioni | la finestra "Settings" si chiama "Impostazioni" |
| setup wizard | configurazione guidata | |
| tray | area di notifica | |
| restart | riavvio / riavvia | "Riavvia ora", "Più tardi" |
| connection test | test di connessione | |
| proxy | proxy | |
| server | server | il server, i server |
| network | rete | "rete OctoMX", "altre reti" |
| online / offline | in linea / non in linea | nella barra di stato "Online" resta "Online" se più chiaro |
| connecting... | connessione in corso... | |
| ignore | ignora | "Lista ignorati" |
| auto responder | risposta automatica | |
| skin, color scheme | schema di colori | |
| interface size | dimensione dell'interfaccia | |
| system language | lingua del sistema | |

## Altre parole decise durante la prima traduzione

| Inglese | Italiano |
|---|---|
| Settings pages: Appearance, Interface, Internet Connection, Connection Options, File Transfers, Queuing, Bandwidth Throttle, File Launching, Links and Files, Search Options, Torrent Seeding, Miscellaneous | Aspetto, Interfaccia, Connessione Internet, Opzioni di connessione, Trasferimento file, Code, Limite di banda, Apertura file, Link e file, Opzioni di ricerca, Seed dei torrent, Varie |
| Pause All / Resume All | Sospendi tutto / Riprendi tutto |
| Clear Complete / Clear Incomplete | Rimuovi completati / Rimuovi incompleti |
| Purge Users | Ricontatta utenti (il pulsante ricontatta subito le fonti dei download falliti, scaduti o in coda remota; non "Riprova utenti", che si confonde con "Riprova" (Retry) sotto, né "Elimina" o "Pulisci", perché non toglie nessuno) |
| Auto Find Sources / Auto Enter Queue | Trova fonti automaticamente / Entra in coda automaticamente; sui pulsanti, per lo spazio, "Trova fonti - 10m" e "Entra in coda - 100" |
| Add To Hotlist | Metti in Hotlist |
| Time Left (colonna) | Manca |
| Unshare Folder | Non condividere (pulsante), Non condividere cartella (menu) |
| Locally / Remotely Queued | In coda locale / In coda remota |
| Float / Dock (una pagina) | Stacca / Aggancia |
| Host (una stanza) | Crea |
| Problem Report... | Segnala problema... |
| encryption, obfuscation, plain | cifratura, offuscamento, in chiaro |
| network adapter, port mapping, default gateway | scheda di rete, mappatura delle porte, gateway predefinito |
| piece, block, part, hash set | pezzo, blocco, parte, set di hash |
| buddy, relay, ultrapeer, leaf, web seed, swarm, handshake, timeout | invariati |
| trash / Recycle Bin / Trash (macOS) | cestino / Cestino / Cestino |
| online / offline (un utente) | online / non è online |
| Unk (velocità sconosciuta, pulsante colore) | N/D |
| the Next button of the wizard | Successivo (il nome che Qt dà al pulsante) |
| topic, timestamp, backscroll | argomento, orario, storico |
| release, release notes, What's New | versione, note di versione, Novità |
| Log In, Access token | Accedi, Token di accesso |
| Terms of Use, I Agree | Condizioni d'uso, Accetto |
| On / Off (scelte di un'impostazione) | Sì / No; "attivo" / "spento" per uno stato |
| Online / Offline nelle liste | Online / Offline |
| theme, themes; look | tema, temi; aspetto ("Installa tema", "Tenere questo tema?") |
| Classic, Classic Light, Modern Dark, Modern Light (temi inclusi) | Classico, Classico chiaro, Moderno scuro, Moderno chiaro (i temi di altri restano come li ha scritti l'autore; --theme classic resta) |
| Follow system (tema) | Come il sistema |
| rename, Rename... | rinominare, Rinomina... ("%1 ora si chiama %2.") |

## Parole della rete ed3k (6.02)

| Inglese | Italiano | Note |
|---|---|---|
| preview (lo stato di ed3k: le sue regole sono ancora una bozza) | in anteprima | sempre la locuzione: "ed3k (in anteprima)", "ed3k è in anteprima", "Attiva ed3k (in anteprima)"; mai "anteprima" da sola, che nel programma è l'anteprima di un file; "in anteprima" è la forma italiana abituale per una funzione o un servizio in prova; "versione preliminare" no (ed3k è una rete, non una versione), "sperimentale" no (direbbe che il programma è instabile, mentre è la specifica che può cambiare) |
| node (ed3k) | nodo, nodi | come nei testi Kad e DHT ("Nodi Kad", "%n nodi") |
| index node | nodo indice, nodi indice | un nodo che tiene i nomi pubblicati e risponde alle ricerche, come un server eD2k; "indice" resta invariato: "%n nodi indice" |
| router (ed3k: un nodo che porta la rete per gli altri) | nodo router | "Fai da nodo router ed3k"; "nodo" dice che è un ruolo del computer nella rete e non l'apparecchio di casa, che resta "router" da solo ("Dietro un router senza una porta aperta"); "nodo di instradamento" è troppo tecnico e dice solo una parte del lavoro (tiene anche l'indice e prova le porte) |
| relay (ed3k: inoltra le richieste di connessione per chi non è raggiungibile) | relay | invariabile ("%n relay"), come "Fai da relay per altri utenti" della rete peer OctoMX |
| first nodes (link ed3k:node) | nodi di avvio | come "Nodi di avvio DHT" e i nodi di avvio di Kad |
| node list (file .ed3knod) | lista di nodi, liste di nodi | come "lista server", "Liste di server" |
| node list source (link ed3k:nodes) | fonte delle liste di nodi | l'indirizzo web da cui si scaricano; "Usa questa fonte"; "fonte" come in "Fonti web HTTP e FTP" |
| specification, draft, wire version | specifica, bozza, versione del protocollo | riga "Specifica" del test di connessione: "bozza %1, versione del protocollo %2" |
| user hash | hash utente | come nei testi eD2k |
| hash values (di un file ed3k) | hash | "Nessun hash", "Hash sbagliati"; il "set di hash" resta quello di eD2k |

## Dove è condiviso un file (colonna "Pubblicato", finestra "Dov'è condiviso?")

Gli stati sono sette e si usano sempre con queste parole: nella colonna Stato, nei suggerimenti e nei conteggi delle
cartelle ("%n confermati", "%n inviati" ...). Solo "Confermato" vuol dire pubblicato: "Inviato" e "Nella tua lista"
non si traducono mai con parole come "pubblicato", "annunciato" o "condiviso in rete". I dettagli dopo "Rete:" sono
frammenti minuscoli senza punto finale ("Kad: memorizzato su 9 nodi alle 14:02, fino alle 19:02").

| Inglese | Italiano | Note |
|---|---|---|
| Confirmed | Confermato | i nodi della rete hanno confermato il file; l'unico stato "pubblicato"; conteggio "%n confermati", intestazione "Confermati" |
| Sent | Inviato | dato a un server che non conferma nulla (la lista del server eD2k); "%n inviati" |
| In your list | Nella tua lista | il file è nella lista da cui rispondiamo alle ricerche (Gnutella, OctoMX, Soulseek); "%n nella tua lista"; l'intestazione stretta "Sent or listed" è "Inviati o in lista" |
| Waiting | In attesa | "%n in attesa" |
| Off | Spento | la rete è spenta o non connessa; "%n spenti"; come "Spento" della pagina Reti |
| Not possible | Impossibile | una regola tiene il file fuori dalla rete; "%n impossibili" |
| Not known | Sconosciuto | la rete non lo può dire; "%n sconosciuti", intestazione "Sconosciuti", frammento "sconosciuto" |
| Not there (intestazione dei conteggi) | Assenti | spenti o impossibili insieme |
| Published (colonna di File condivisi) | Pubblicato | |
| Where Is This Shared? | Dov'è condiviso? | voce di menu e titolo della finestra |
| Since, Details, Why (colonne) | Da quando, Dettagli, Motivo | |
| Check Again | Ricontrolla | |
| offered / not offered | offerto / non offerto | "non offerto: il file è vuoto" |
| store, stored (Kad, ed3k) | memorizzazione, memorizzato | "memorizzato su %n nodi", "fonte memorizzata" |
| announce, announced (BitTorrent) | annuncio, annunciato | "annunciato a %1 di %2 tracker", "annunciato alla DHT" |
| seeding, not seeding | in seed, non in seed | come nei testi dei trasferimenti |
| share list (Soulseek, Gnutella) | lista di condivisione | |
| search table (Gnutella QRP) | tabella di ricerca | |
| push proxy | push proxy | invariato, come "push" e "buddy" |

Nota: i comandi della chat (`/msg <user> <text>`) restano in inglese, come il server li vuole; si traduce solo la
spiegazione. I nomi delle pagine di Windows e macOS si scrivono come li mostra il sistema in italiano
("Protezione firewall e della rete", "Privacy e sicurezza").

## Nomi che non si traducono

OctoMX, WinMX, BitTorrent, eD2k, eMule, Kad, Gnutella, OpenNap, Soulseek, I2P, DHT, UPnP, NAT-PMP,
Big Buck Bunny, Ubuntu, Debian, e i nomi di programmi (VLC, Windows Media Player, Finder).

## Plurali

L'italiano ha due forme: singolare (1) e plurale (0, 2, 3 ...). Nei messaggi con `%n` si scrivono
entrambe: "%n file" / "%n file", "%n fonte" / "%n fonti".

## Tasti di scelta rapida (&)

Ogni voce di uno stesso menu o finestra ha una lettera diversa dopo "&". Si sceglie una lettera della
parola italiana, preferibilmente l'iniziale; se è già usata, un'altra lettera della stessa parola.
