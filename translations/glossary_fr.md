# Glossaire français d'OctoMX

Ce glossaire fixe les mots que l'interface française emploie toujours de la même façon. Qui traduit ou
relit `octomx_fr.ts` le suit ; un mot nouveau s'ajoute ici avant d'être employé. Les consignes générales
pour les traducteurs sont dans [docs/TRANSLATING.md](../docs/TRANSLATING.md).

## Ton

- Français standard de France, lisible aussi en Belgique, en Suisse et au Québec. On vouvoie l'utilisateur
  ("vous", "votre"), avec des phrases simples et complètes, au ton factuel et calme de l'anglais.
- Boutons, entrées de menu et commandes à l'infinitif, comme les logiciels français : "Enregistrer",
  "Rechercher", "Se connecter", "Ouvrir le dossier". Les info-bulles qui décrivent une commande commencent
  aussi par un infinitif ("Retirer le téléchargement de la liste..."). Les cases à cocher des paramètres
  aussi : "Activer BitTorrent", "Utiliser I2P".
- Majuscule au premier mot seulement : "Ouvrir le dossier", pas "Ouvrir Le Dossier". Les noms propres
  gardent la leur (OctoMX, Hotlist, BitTorrent, Windows).
- Les titres de colonnes, d'onglets et les boutons restent courts : on préfère le plus court de deux bons
  mots, et l'article peut tomber sur un bouton étroit ("Effacer terminés").
- Typographie : une espace ordinaire avant : ; ! ? ("Filtre :", "Recommencer "%1" ?") ; pas d'espace
  insécable (la police du programme n'a pas U+202F ni U+00A0). Pas d'espace avant ":" dans une adresse,
  une heure ou un lien (`host:port`, `12:30`, `ed2k://`). Apostrophe ASCII ('), guillemets droits (")
  là où l'anglais en a ; pas de guillemets français. Trois points ASCII "..." là où l'anglais les a ; pas
  de tiret long ni demi-cadratin : on met une virgule ou deux-points.
- Nombres décimaux avec la virgule : "2,5 Go". Les versions, adresses et noms gardent leurs points
  ("Gnutella 0.6", "127.0.0.1").
- Unités à la française : o, Ko, Mo, Go, To, Ko/s, Mo/s ; KiB, MiB, GiB deviennent Kio, Mio, Gio ;
  kbps (débit d'un fichier audio) devient kbit/s ; Mbit, Gbit restent. "1 byte" = "1 octet".
  Temps : s, min, h restent ; d (jours) devient j.

## Mots fixes

| Anglais | Français | Notes |
|---|---|---|
| download (nom) | téléchargement | la page des transferts : "Téléchargements" |
| to download | télécharger | "Télécharger", "en cours de téléchargement" |
| upload (nom) | envoi | "Envois", "file d'attente d'envoi", "slot d'envoi" |
| to upload | envoyer | les fichiers que les autres téléchargent chez vous |
| downloaded / uploaded (quantité) | reçu / envoyé | "%1 reçus, %2 envoyés" ; abréviations "Réc." / "Env." |
| share, to share | partager, partage | "Partager un dossier...", "fichiers partagés" |
| shared files | fichiers partagés | la page "Shared Files" s'appelle "Fichiers partagés" |
| un-share | ne plus partager | "Ne plus partager le dossier" |
| library | bibliothèque | les fichiers que vous partagez |
| source | source | "sources", "source complète" |
| peer | pair | le pair, les pairs (comme qBittorrent) |
| seed (un pair) | seed | un seed, des seeds |
| to seed, seeding | partager, en partage | comme qBittorrent : "En partage", "Arrêter le partage" ; la page "Torrent Seeding" = "Partage des torrents" |
| leecher | leecher | |
| swarm | essaim | |
| queue | file d'attente | "en file d'attente", "file distante" ; on peut abréger en "file" quand le contexte est clair |
| queued (état) | en file d'attente | locally / remotely queued : "en file locale" / "en file distante" |
| Enter Queue | Rejoindre la file | Enter Remote Queue : "Rejoindre la file distante" |
| transfer | transfert | la page "Transfers" s'appelle "Transferts" |
| search | recherche / rechercher | nom "recherche" (la page "Recherche"), bouton "Rechercher" |
| result | résultat | |
| Hotlist | Hotlist | nom de la liste d'amis, inchangé comme dans l'original |
| Browse (voir les fichiers d'un utilisateur) | Parcourir | "Parcourir les fichiers" |
| Browse... (choisir un fichier ou un dossier) | Parcourir... | |
| Whois | Whois | inchangé |
| chat | chat | la page "Chat" ; "discussion" pour une conversation |
| chat room | salon | "salon de chat", "entrer dans le salon" |
| channel | canal, canaux | là où l'anglais dit channel : "Liste des canaux" |
| private message | message privé | |
| screen name | pseudo | le nom que les autres voient |
| user name (connexion à un service) | nom d'utilisateur | |
| user | utilisateur | |
| connection type | type de connexion | |
| bandwidth | bande passante | "limite de bande passante", "priorité de bande passante" |
| speed / rate | vitesse / débit | |
| speed limit | limite de vitesse | |
| firewall | pare-feu | "Pare-feu Windows" ; firewalled : "derrière un pare-feu" |
| port | port | "port TCP" |
| port forwarding | redirection de ports | "rediriger les ports" |
| port mapping (UPnP / NAT-PMP) | mappage de port | |
| router | routeur | |
| tracker | tracker | le tracker, les trackers |
| magnet link | lien magnet | "lien ed2k", "lien http" |
| torrent | torrent | le torrent, les torrents ; "fichier .torrent" |
| hash | hash | la valeur : le hash, les hashs |
| hashing | hachage | "Hachage %1 sur %2", "Suspendre le hachage" |
| hash set | jeu de hashs | |
| checksum | somme de contrôle | |
| verify | vérifier | "Vérifier le fichier" |
| piece, block, part | pièce, bloc, partie | |
| incomplete | incomplet | "fichiers incomplets", "Charger incomplets" |
| incoming folder | dossier de réception | où arrivent les téléchargements terminés |
| incoming / outgoing (connexions, vitesse) | entrant / sortant | "connexions entrantes" |
| inbound / outbound (tunnels I2P) | entrant / sortant | "tunnels entrants", "longueur sortante" |
| tunnel (I2P) | tunnel | la page "I2P Tunnels" s'appelle "Tunnels I2P" |
| hop (I2P) | saut, sauts | "3 sauts" ; "hops (0 to 7)" = "sauts (0 à 7)" |
| None yet / Not shared (colonne Réseau) | Aucun pour l'instant / Non partagé | les noms des réseaux restent |
| pause (action) | suspendre | "Suspendre", "Tout suspendre" |
| paused (état) | en pause | |
| resume | reprendre | "Reprendre", "Tout reprendre" |
| cancel | annuler | |
| clear (vider une liste) | effacer | "Effacer terminés", "Effacer incomplets" ; rien n'est supprimé du disque |
| remove (d'une liste) | retirer | "Retirer de la liste" |
| delete (du disque) | supprimer | "Supprimer le fichier..." |
| retry | réessayer | |
| restart (le programme) | redémarrer | "Redémarrer maintenant", "Plus tard" |
| Restart Download (depuis le début) | Recommencer le téléchargement | |
| complete / finished | terminé (un téléchargement), complet (un fichier, une source) | |
| partial file | fichier partiel | |
| preview | aperçu | "Lecteur d'aperçu" |
| player | lecteur | |
| settings | paramètres | la fenêtre "Settings" s'appelle "Paramètres" |
| options | options | |
| appearance | apparence | |
| theme / skin / color scheme | thème / jeu de couleurs | |
| language / system language | langue / langue du système | |
| interface size | taille de l'interface | |
| setup wizard | assistant de configuration | bouton "Suivant" |
| tray | zone de notification | |
| connection test | test de connexion | |
| proxy | proxy | |
| server | serveur | |
| network | réseau | "réseau OctoMX", "autres réseaux" |
| connect / disconnect | se connecter / se déconnecter | boutons "Connecter" / "Déconnecter" |
| connecting... | connexion... | |
| online / offline (un utilisateur, un réseau) | en ligne / hors ligne | |
| ignore | ignorer | "Ignorés", "liste des ignorés" |
| auto responder | répondeur automatique | |
| away | absent | |
| log | journal | |
| problem report | rapport de problème | "Signaler un problème..." |
| update | mise à jour | "Rechercher des mises à jour..." |
| clipboard | presse-papiers | |
| file manager | gestionnaire de fichiers | |
| folder | dossier | "sous-dossiers" |
| encryption, obfuscation, plain | chiffrement, obfuscation, en clair | jamais "cryptage" |
| timeout, timed out | délai d'attente, expiré | |
| network adapter, default gateway | carte réseau, passerelle par défaut | |
| relay | relais | ed3k aussi : l'utilisateur qui transmet les demandes de connexion ; "%n relais" (invariable) |
| ed3k | ed3k | nom du réseau, jamais traduit ni en majuscule ; liens ed3k:node, ed3k:nodes, ed3k:file et .ed3knod inchangés |
| preview (ed3k : réseau dont les règles sont un brouillon) | préversion | "ed3k (préversion)" ; pas "aperçu", qui désigne l'aperçu d'un fichier |
| node (ed3k, Kad, DHT) | nœud | "Nœuds ed3k", "%n nœud" / "%n nœuds" |
| index node (ed3k) | nœud d'index | garde les noms publiés et répond aux recherches, comme un serveur eD2k |
| router (ed3k : nœud qui fait fonctionner le réseau pour les autres) | nœud de routage | "Servir de nœud de routage ed3k" ; "routeur" reste l'appareil du réseau domestique |
| node list / node list source (ed3k) | liste de nœuds / source de listes de nœuds | |
| draft (d'une spécification) / wire version | brouillon / version du protocole | "brouillon %1, version du protocole %2" |
| buddy, ultrapeer, leaf, web seed, handshake | inchangés | termes des protocoles |
| slot | slot | le slot, les slots : "slots d'envoi" |
| trash / Recycle Bin / Trash (macOS) | corbeille / Corbeille / Corbeille | féminin partout : "déplacé dans la %1" |
| theme, themes | thème, thèmes | la page "Themes" s'appelle "Thèmes" ; "Thème :" ; la ligne de recherche des paramètres "sombre / clair claire / skin : thème couleur" trouve ces mots |
| built-in / installed theme | thème intégré / thème installé | colonne Type : "Intégré", "Installé", "Endommagé" |
| themes folder | dossier des thèmes | "Ouvrir le dossier des thèmes" |
| Classic, Classic Light, Modern Dark, Modern Light | Classique, Classique clair, Moderne sombre, Moderne clair | noms des thèmes intégrés ; l'id (`classic`, `modern-dark`) et `--theme classic` restent tels quels |
| Follow system | Comme le système | |
| Keep This Theme? / Keep / Go Back | Garder ce thème ? / Garder / Revenir | |
| Install Theme, Install From File..., Install and Use | Installer un thème, Installer depuis un fichier..., Installer et utiliser | |
| Remove Theme (le fichier est effacé) | Supprimer le thème | supprimer, car le fichier quitte le disque |
| Export Current Look As Theme, My Look, My Theme | Exporter l'apparence actuelle comme thème, Mon apparence, Mon thème | |
| Reset To Theme | Revenir au thème | |
| look (d'un thème) | apparence / aspect | |
| rename (verbe / nom) | renommer / renommage | "Renommer...", "Un renommage est déjà en cours" |
| Rename it to the free name, Another Name... | Le renommer avec le nom libre, Autre nom... | |
| never overwritten | jamais écrasé | |
| login (eD2k, connexion à un serveur) | identification | "Identification refusée", "aucune réponse à l'identification" |
| HighID / LowID | HighID / LowID | inchangés |
| keyword (Kad) | mot-clé | |
| system package | paquet système | "Installé par un paquet système" |
| package manager | gestionnaire de paquets | |
| software updates (du système) | mises à jour logicielles | comme Ubuntu et Debian en français |
| in a terminal | dans un terminal | la commande reste sur sa propre ligne, comme en anglais |
| clés d'un theme.ini ([theme], name, variant, dark, light, bold, yes, no, tile ...) | inchangées | ce sont les mots du fichier |

## Autres mots décidés pendant la première traduction

| Anglais | Français |
|---|---|
| Pages des paramètres : Appearance, Interface, Internet Connection, Connection Options, File Transfers, Queuing, Bandwidth Throttle, File Launching, Links and Files, Search Options, Torrent Seeding, Miscellaneous | Apparence, Interface, Connexion Internet, Options de connexion, Transferts de fichiers, Files d'attente, Limite de bande passante, Ouverture des fichiers, Liens et fichiers, Options de recherche, Partage des torrents, Divers |
| Pause All / Resume All | Tout suspendre / Tout reprendre |
| Clear Complete / Clear Incomplete | Effacer terminés / Effacer incomplets |
| Load Incomplete | Charger incomplets |
| Purge Users | Relancer sources (le bouton reconnecte aussitôt les sources des téléchargements échoués, expirés ou en file distante ; ni "Purger" ni "Supprimer" : il ne retire personne) |
| Find Sources Now | Chercher des sources |
| Auto Find Sources / Auto Enter Queue | Recherche automatique de sources / Entrée automatique en file ; sur les boutons, faute de place : "Sources auto - 10m" et "File auto - 100" |
| Add To Hotlist | Ajouter à la Hotlist |
| Time Left (colonne) | Restant |
| Unshare Folder | Ne plus partager (bouton), Ne plus partager le dossier (menu) |
| Open Containing Folder | Ouvrir le dossier du fichier |
| Open Incoming Files Folder | Ouvrir le dossier de réception |
| Float / Dock (une page) | Détacher / Ancrer |
| Host (un salon) | Créer |
| Kick / Ban | Expulser / Bannir |
| topic, timestamp, backscroll, message of the day | sujet, horodatage, historique, message du jour |
| release, release notes, What's New | version, notes de version, Nouveautés |
| Log In, Access token | Se connecter, Jeton d'accès |
| Terms of Use, I Agree | Conditions d'utilisation, J'accepte |
| On / Off (choix d'un paramètre) | Activé / Désactivé |
| Unk (vitesse inconnue, bouton de couleur) | N/D |
| Status / Size / Progress / Name (colonnes) | État / Taille / Progression / Nom |
| Bitrate, Freq | Débit, Fréq. |
| Refresh, Collapse, Expand | Actualiser, Réduire, Développer |
| Play | Lire |
| Favorites | Favoris |
| web index | index web ; Web Torrent Indexes = Index web de torrents |
| licence | licence |
| OctoMX Peer Network | réseau de pairs OctoMX (jamais "pair à pair OctoMX") |
| over I2P : Only / Also over I2P | via I2P : Uniquement via I2P / Aussi via I2P (ne masque rien) ; "OctoMX via I2P", "BitTorrent via I2P" ; "passer par I2P" dans une phrase |
| schedule (limites de vitesse) | plage horaire : "Plage horaire de bande passante", "Début de la plage horaire" |
| stream, streaming | flux (un lien), lecture en continu (l'action, l'état, le cache) |
| core (le moteur du programme) | moteur |
| Test Now / Check Ports Online | Tester maintenant / Tester les ports en ligne |
| connect-back, bootstrap | connexion en retour, amorçage (nœuds, pairs, hôtes d'amorçage) |
| message floods | rafales de messages : "Bloquer les rafales de messages" |
| Incoming Message Alert, Incoming Msgs & Privacy | Alerte de nouveau message, Messages reçus et confidentialité |
| Speed Limits / Speed Limits On | Limites de vitesse / Limites de vitesse actives |
| Max total downloads / uploads, Max uploads per user | Téléchargements max. au total / Envois max. au total, Envois max. par utilisateur (même nom dans la boîte de dialogue et dans la page Avancé) |
| Down %1 / Up %1, Down Speed / Up Speed (barre d'état, colonnes) | Réc. %1 / Env. %1, Vit. réception / Vit. envoi |
| AFS / AEQ (colonne) | SA / FA (Sources auto, File auto) |
| Search In New Window (bouton de Recherche) | Nouvel onglet (le bouton ouvre un onglet) |
| Select All / Select None (cases à cocher) | Tout cocher / Tout décocher ; "Tout sélectionner" dans une liste |
| Move Up / Move Down, Tier Up / Tier Down | Monter / Descendre |
| Delivered / Not delivered (message privé) | Remis / Non remis |
| Enqueue (lecteur multimédia) | Ajouter à la file de lecture |
| Exit, Show / Hide | Quitter, Afficher / Masquer |
| Finish, Next (assistant) | Terminer, Suivant |
| Usage: (commandes) | Syntaxe : |
| Stalled | Bloqué |
| ISDN | RNIS |
| tier (trackers) | niveau |
| bundle, multi-point | lot, multisource |
| After a restart. (fin d'info-bulle) | Prend effet après un redémarrage. |
| A user joins / leaves (chat) | "%1 a rejoint le salon" / "%1 a quitté le salon" ; "Vous ignorez désormais %1" (sans accord avec le pseudo) |
| Moved / Deleted %1 (messages) | "Déplacé dans la %2 : %1.", "Supprimé définitivement : %1." (le participe ne s'accorde pas avec le nom inséré) |

Note : les commandes du chat (`/msg <user> <text>`) restent en anglais, comme le serveur les attend ; seule
l'explication se traduit. Les pages de Windows et de macOS s'écrivent comme le système les affiche en
français ("Sécurité Windows", "Pare-feu et protection du réseau", "Réglages Système", "Confidentialité et
sécurité").

## Noms qui ne se traduisent pas

OctoMX, WinMX, BitTorrent, eD2k, eMule, Kad, Gnutella, OpenNap, Soulseek, I2P, DHT, UPnP, NAT-PMP, HTTP,
TLS, SOCKS, Tor, Big Buck Bunny, Ubuntu, Debian, et les noms de programmes (VLC, Lecteur Windows Media,
Finder).

## Publication des fichiers partagés (colonne "Publié", fenêtre "Où est-ce partagé ?")

Les sept états sont des mots fixes, toujours les mêmes (colonne État, infobulles, comptes d'un dossier "%n
confirmés"...). Seul "Confirmé" veut dire publié ; "Envoyé" et "Dans votre liste" ne se traduisent jamais
par "publié".

| Anglais | Français | Sens |
|---|---|---|
| Confirmed | Confirmé | des nœuds du réseau ont accusé réception du fichier |
| Sent | Envoyé | remis à un serveur qui ne confirme rien |
| In your list | Dans votre liste | dans la liste d'où l'on répond aux recherches |
| Waiting | En attente | sera fait (hachage, tour dans une file) |
| Off | Désactivé | réseau désactivé ou non connecté |
| Not possible | Impossible | une règle écarte le fichier de ce réseau |
| Not known | Inconnu | le réseau ne peut pas le dire |
| Published (colonne) | Publié | |
| Where Is This Shared? | Où est-ce partagé ? | |
| not offered / not published / not seeding | non proposé / non publié / pas en partage | début des détails, en minuscules après "Réseau : " |
| store (Kad, ed3k) | enregistrer, enregistrement | "enregistré sur %n nœuds" |
| share list (Soulseek) | liste de partage | |
| push proxy | push proxy | inchangé, comme ultrapeer |

Les détails sont des fragments en minuscules, sans point final, après le nom du réseau et " : ".
Deux nombres "%1 of %2" deviennent une étiquette : "annoncé aux trackers : %1 sur %2".

## Pluriels

Le français a deux formes : singulier (0 et 1) et pluriel (2, 3 ...). Les messages avec `%n` les écrivent
toutes les deux : "%n fichier" / "%n fichiers", "%n source" / "%n sources".

Un emplacement `%1` qui reçoit un nombre ou un nom : la phrase doit rester juste quelle que soit la
valeur. On évite les accords qui dépendent du mot inséré ("%1 : terminé" plutôt que "%1 est terminée").

Deux nombres dans une phrase : "%n sur %1" (la partie compte, `%n`) s'accorde avec `%n` ("%n connectés
sur %1", "%n sur %1 sont injoignables") ; "%1 sur %n" (le tout compte, `%n`) prend une étiquette pour que
rien ne dépende de `%1` ("Fichiers hachés : %1 sur %n", "Index qui répondent : %1 sur %n"). Quand `%1`
reçoit un nom compté ("12 adresses"), on ne lui accorde pas de participe : "Essais : %1".

| Anglais | Français | Note |
|---|---|---|
| %n timed out (liste d'échecs) | %n délai dépassé / %n délais dépassés | |
| %n handshake (liste d'échecs) | %n au handshake | échec pendant le handshake |
| %n ok / %n failed | %n réussi / %n échoué | |
| %n player(s) reading | %n lecteur en lecture | |

Le commentaire du traducteur nomme ce qui est compté : l'accord suit ce nom (sources, copies, connexions :
féminin ; pairs, téléchargements, fichiers, noms d'hôte : masculin). Quand l'adjectif seul se lirait mal, on
écrit le nom : "%n connexions TLS entrantes", "%n connexions entrantes en clair refusées".

## Raccourcis clavier (&)

Chaque entrée d'un même menu ou d'une même fenêtre a une lettre différente après "&". On choisit une lettre
du mot français, de préférence l'initiale ; si elle est déjà prise, une autre lettre du même mot.
