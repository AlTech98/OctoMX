// SPDX-License-Identifier: GPL-3.0-or-later
// OctoMX UI: [ui-h] the tool tips of the Settings controls, one per setting key. PageKit gives every
// bound control the tip of its key (settingTip); a page may set a more specific one afterwards. The
// default value is added when the text does not name it already. tst_uig checks that every control
// has a tip, tst_settings_registry that every key bound on a page has a hand-written one here.
#include "ui/kit/core_text.h"
#include "ui/dialogs/settings_pages.h"

#include <QtCore/QHash>

namespace mx::ui {

namespace {

const QHash<QString, const char *> &tipTable()
{
    static const QHash<QString, const char *> t = {
        // ---- identity / Internet Connection
        {"identity/screenName", QT_TRANSLATE_NOOP("QObject", "The name other users see in chat rooms, the Hotlist and transfers. A five-digit number is added on the OctoMX Peer Network.")},
        {"identity/connection", QT_TRANSLATE_NOOP("QObject", "The kind of internet line you have. Other users see it next to your name, and OctoMX sets upload slots, downloads and queues for it.")},
        {"identity/primaryConnection", QT_TRANSLATE_NOOP("QObject", "What OctoMX shows: with a primary connection the status line counts your connections and searches per minute and the Chat page offers Host; without, only the time online. The OctoMX Peer Network itself treats every user alike; passing connections on for others is \"Act as a relay\" below.")},
        {"connection/tcpPort", QT_TRANSLATE_NOOP("QObject", "The port of the OctoMX Peer Network, for TCP and UDP alike. Change it when another program uses it or your router forwards another one. After a restart.")},
        {"connection/acceptIncoming", QT_TRANSLATE_NOOP("QObject", "Whether other users can connect to you. Choose \"Unable\" only when no port can be opened: OctoMX then counts as firewalled and downloads only from users who accept connections.")},
        {"connection/randomizePorts", QT_TRANSLATE_NOOP("QObject", "Use a new random port for the OctoMX Peer Network and BitTorrent at every start, instead of the fixed ones. Port forwarding by hand then stops working.")},
        {"connection/firewalled", QT_TRANSLATE_NOOP("QObject", "Whether others can reach you. Detect automatically watches for incoming connections; choose one of the others only when the detection is wrong.")},
        {"connection/ipv6", QT_TRANSLATE_NOOP("QObject", "Use IPv6 addresses when your line has them: BitTorrent, the OctoMX network, Rats and HTTP / web downloads. eD2k, Kad, Gnutella and Soulseek are IPv4 only. Off: no network uses IPv6. Applies at once.")},
        {"connection/bindInterface", QT_TRANSLATE_NOOP("QObject", "The network adapter (its name, for example a VPN adapter, or its address) every network uses: all connections, datagrams, web requests, the update check and port mapping. When it is missing or loses its address, every network stops until it is back; nothing uses another adapter. The OctoMX network and Rats run with it only while the internet route goes through it. Name lookups use the system's DNS. Empty uses every adapter. Applies at once.")},
        {"connection/proxyType", QT_TRANSLATE_NOOP("QObject", "Send every network through a proxy server: BitTorrent, eD2k servers and peers, Gnutella, Soulseek, HTTP, web indexes, the update check. Kad, the OctoMX network, Rats and the UDP parts of eD2k and Gnutella are off while a proxy is set (they cannot go through one); BitTorrent's DHT and uTP only through a SOCKS5 proxy that relays UDP. Nobody can connect to you through a proxy. Nothing connects directly. Applies at once.")},
        {"connection/proxyHost", QT_TRANSLATE_NOOP("QObject", "The proxy server's address, or address:port when its port is not 1080. Empty with a proxy chosen: every network stays off.")},
        {"connection/proxyPort", QT_TRANSLATE_NOOP("QObject", "The proxy server's address, or address:port when its port is not 1080. Empty with a proxy chosen: every network stays off.")},
        {"connection/proxyUser", QT_TRANSLATE_NOOP("QObject", "The user name the proxy asks for. Empty when the proxy needs no login.")},
        {"connection/proxyPassword", QT_TRANSLATE_NOOP("QObject", "The password the proxy asks for. It is stored in your profile as typed.")},
        {"connection/proxyHostnames", QT_TRANSLATE_NOOP("QObject", "Let the SOCKS5 proxy look up server, tracker and web names, so this computer makes no name lookups of its own for them (and the Connection Test does not look them up either). An HTTP proxy always does.")},
        {"connection/connectTimeoutSec", QT_TRANSLATE_NOOP("QObject", "How long OctoMX waits for another computer to answer a connection attempt before it gives up: eD2k peers and Gnutella. BitTorrent, HTTP and the web indexes have their own time outs.")},
        {"connection/upnp", QT_TRANSLATE_NOOP("QObject", "Ask your router to forward the ports to this computer by itself (UPnP and NAT-PMP, IPv4 only), so you need not do it by hand. Not while a proxy is set; with a chosen adapter only on that adapter.")},
        {"connection/natpmp", QT_TRANSLATE_NOOP("QObject", "Ask your router to forward the ports to this computer by itself (UPnP and NAT-PMP, IPv4 only), so you need not do it by hand. Not while a proxy is set; with a chosen adapter only on that adapter.")},
        {"network/connectOnStart", QT_TRANSLATE_NOOP("QObject", "Join the networks by itself at every start. Otherwise connect from the Networks page.")},
        // ---- OctoMX Peer Network
        {"overlay/enabled", QT_TRANSLATE_NOOP("QObject", "Search, chat and share on the OctoMX Peer Network, the network of OctoMX users.")},
        {"overlay/maxPeers", QT_TRANSLATE_NOOP("QObject", "How many other OctoMX users may open a direct link to this computer (the links it opens itself are not counted). More links find more users but cost a little bandwidth. Applies when the OctoMX network connects again.")},
        {"overlay/bootstrapPeers", QT_TRANSLATE_NOOP("QObject", "Addresses (host:port) to join through, besides the ones OctoMX finds by itself. Separate several with ;. Usually empty.")},
        // ---- BitTorrent
        {"bt/enabled", QT_TRANSLATE_NOOP("QObject", "Search for and download torrents, and seed them to other BitTorrent users.")},
        {"bt/listenPort", QT_TRANSLATE_NOOP("QObject", "The port other BitTorrent users connect to. 0 picks a free random port at every start.")},
        {"bt/dht", QT_TRANSLATE_NOOP("QObject", "Find peers without a tracker through the BitTorrent DHT. Needed for most magnet links.")},
        {"bt/utp", QT_TRANSLATE_NOOP("QObject", "Also talk to peers over uTP, which yields to other traffic on your line. Turn it off only when uTP connections fail.")},
        {"bt/encryption", QT_TRANSLATE_NOOP("QObject", "Prefer encrypts connections when the peer can. Require refuses plain peers (fewer sources). It hides the content from simple filtering, not your address.")},
        {"bt/maxConnections", QT_TRANSLATE_NOOP("QObject", "Connections to BitTorrent peers for all torrents together. Lower it when your router struggles with many connections.")},
        {"bt/maxConnectionsPerTorrent", QT_TRANSLATE_NOOP("QObject", "Connections to peers for one torrent at most.")},
        {"bt/maxUploads", QT_TRANSLATE_NOOP("QObject", "How many peers receive data from you at the same time, for all torrents together, peers of your own network included. These are BitTorrent's own slots: Max total uploads (File Transfers) does not count them.")},
        {"bt/maxUploadsPerTorrent", QT_TRANSLATE_NOOP("QObject", "How many peers of one torrent receive data from you at the same time, peers of your own network included.")},
        {"bt/maxActiveDownloads", QT_TRANSLATE_NOOP("QObject", "How many torrents download at the same time; the others wait in the queue.")},
        {"bt/maxActiveSeeds", QT_TRANSLATE_NOOP("QObject", "How many complete torrents are seeded at the same time; the others wait in the queue. A seed that uploads almost nothing does not count. Shared files offered as torrents are not counted: they seed for as long as they are shared.")},
        {"bt/seedRatioLimit", QT_TRANSLATE_NOOP("QObject", "Stop seeding a downloaded torrent when you have uploaded this many times its size. 0 seeds without a limit. Shared files offered as torrents are not limited.")},
        {"bt/seedTimeLimitMin", QT_TRANSLATE_NOOP("QObject", "Stop seeding a downloaded torrent after it has seeded this many minutes. 0 seeds without a limit. Shared files offered as torrents are not limited.")},
        {"bt/seedLimitAction", QT_TRANSLATE_NOOP("QObject", "What happens when a seed limit is reached: stop seeding and keep the entry, or remove it from the list (the files stay).")},
        {"bt/seedCompleted", QT_TRANSLATE_NOOP("QObject", "Keep giving complete torrents to other users. Untick it to stop each torrent when its download is complete. A finished torrent whose shared file you stop sharing stops seeding as well.")},
        {"bt/seedLibrary", QT_TRANSLATE_NOOP("QObject", "Also offer your shared files as torrents, so BitTorrent users can download them.")},
        {"bt/extraTrackers", QT_TRANSLATE_NOOP("QObject", "Trackers added to every magnet link when it is added, so a link with few trackers finds more peers. Magnet links only: a .torrent file keeps its own list (for every torrent, see Trackers Added To Every Torrent below). Separate several with ;.")},
        {"bt/autoTrackers", QT_TRANSLATE_NOOP("QObject", "On: every torrent also asks the trackers of the list below that it does not have yet, new torrents and those in the list now, again when the list changes and at every start. Never a private torrent, never one only over I2P. Default: off.")},   // [iss-4]
        {"bt/autoTrackerList", QT_TRANSLATE_NOOP("QObject", "One tracker per line, starting with udp://, http:// or https://. A list copied from a site can be pasted: blank lines are skipped, trackers separated by ; or blanks are read, what is no tracker address is ignored and counted below. Each tracker is added once, also when it is written otherwise (upper case, :80, a last /). It is written when you leave the box or close the window.")},   // [iss-4]
        {"bt/dhtBootstrapNodes", QT_TRANSLATE_NOOP("QObject", "The DHT routers (host:port) used to join the DHT the first time. Separate several with ;. After a restart.")},
        {"bt/announceToAllTrackers", QT_TRANSLATE_NOOP("QObject", "Ask every tracker of a torrent for peers, not only the first one that answers.")},
        {"bt/validateHttpsTrackers", QT_TRANSLATE_NOOP("QObject", "Check the certificate of https trackers. Untick it only for a tracker you trust that has a broken certificate.")},
        {"bt/allowMultipleConnectionsPerIp", QT_TRANSLATE_NOOP("QObject", "Allow several peers behind the same address, for example several computers at one home or a shared network.")},
        {"bt/preallocate", QT_TRANSLATE_NOOP("QObject", "Reserve the whole size of a torrent on disk as soon as its first data is written. Avoids fragmented files, takes the space at once.")},
        {"bt/anonymousMode", nullptr}, {"bt/superSeeding", nullptr}, {"bt/lsd", nullptr}, {"bt/pex", nullptr}, {"bt/webSeeds", nullptr},
        // ---- [i2p-1] I2P
        {"i2p/enabled", QT_TRANSLATE_NOOP("QObject", "Start the I2P router and use it for the torrents and the network you choose on these two pages. Off: nothing of it runs, and what is \"only over I2P\" waits. The first start contacts a public I2P server for a list of routers.")},
        {"i2p/ownRouter", QT_TRANSLATE_NOOP("QObject", "The SAM bridge of an I2P router you run yourself, for example 127.0.0.1:7656. Empty: OctoMX runs one. Its own connections do not follow the proxy and adapter settings of OctoMX.")},
        {"i2p/passTraffic", QT_TRANSLATE_NOOP("QObject", "Every I2P user passes on encrypted traffic of others, that is what hides who talks to whom. Off: nothing is passed on, but then the little traffic there is belongs to you.")},
        {"i2p/passKBps", QT_TRANSLATE_NOOP("QObject", "How much traffic of other I2P users this computer passes on at most. The limit for file transfers does not include it.")},
        {"i2p/torrentMode", QT_TRANSLATE_NOOP("QObject", "Only over I2P hides your address from the other users of a torrent; nothing else is used for the file. Also over I2P finds more sources and hides nothing. Each torrent can be changed in Transfers (it then waits 10 to 30 minutes): to Only over I2P as long as it has not run on the normal network; back to normal, its users see your internet address and can tie it to your other torrents that are only over I2P.")},
        {"i2p/trackers", QT_TRANSLATE_NOOP("QObject", "Open trackers inside I2P. They tell users of a torrent that is used over I2P of each other. The OctoMX network uses them only when you allow it on the page OctoMX over I2P.")},
        {"i2p/overlayTrackers", QT_TRANSLATE_NOOP("QObject", "On: the trackers inside I2P learn that an OctoMX user is at your I2P address and when, and tell you of others, so you find people without knowing an address. Off: nobody is asked; you meet only users whose I2P address you add and those you met before.")},
        {"i2p/overlayMode", QT_TRANSLATE_NOOP("QObject", "Only over I2P hides your address from the other OctoMX users, under another identity; it has no contact with the open network and only chat works there. Also over I2P connects to them too and hides nothing. A change to or from \"only\" waits 15 to 60 minutes.")},
        {"i2p/hiddenName", QT_TRANSLATE_NOOP("QObject", "The name others see while you are only there over I2P. Do not use your usual one. Empty: Guest.")},
        // [iss-10] issue #38
        {"i2p/inboundLength", QT_TRANSLATE_NOOP("QObject", "How many routers the tunnels that bring data to your I2P addresses pass. More hide you better and are slower. 0 shows your internet address to those who send to you. Takes effect a moment later: the I2P sessions open again.")},
        {"i2p/outboundLength", QT_TRANSLATE_NOOP("QObject", "How many routers the tunnels that carry your data out pass. More hide you better and are slower. 0 shows your internet address to the first router your data reaches. Takes effect a moment later: the I2P sessions open again.")},
        {"i2p/inboundQuantity", QT_TRANSLATE_NOOP("QObject", "How many tunnels bring data to your I2P addresses at once. More carry more and stand a lost tunnel better, at a little more traffic. Takes effect a moment later: the I2P sessions open again.")},
        {"i2p/outboundQuantity", QT_TRANSLATE_NOOP("QObject", "How many tunnels carry your data out at once. More carry more and stand a lost tunnel better, at a little more traffic. Takes effect a moment later: the I2P sessions open again.")},
        // ---- eD2k / Kad
        {"ed2k/enabled", QT_TRANSLATE_NOOP("QObject", "Search and download on eD2k servers (the eDonkey / eMule network).")},
        {"ed2k/tcpPort", QT_TRANSLATE_NOOP("QObject", "The eD2k TCP port other clients connect to. Forward it in the router for a high ID. After a restart.")},
        {"ed2k/udpPort", QT_TRANSLATE_NOOP("QObject", "The eD2k UDP port, shared with Kad (Kad has no port of its own). No UDP at all while a proxy is set. After a restart.")},
        {"ed2k/maxConnections", QT_TRANSLATE_NOOP("QObject", "Connections to eD2k clients and servers at most.")},
        {"ed2k/maxSourcesPerFile", QT_TRANSLATE_NOOP("QObject", "How many eD2k sources one download keeps at most.")},
        {"ed2k/obfuscation", QT_TRANSLATE_NOOP("QObject", "Encrypt eD2k connections when the other side can, so simple filtering by a provider does not see what is transferred. Off: plain connections only, both ways. Kad packets are obfuscated whenever the contact supports it.")},
        {"ed2k/requireObfuscation", QT_TRANSLATE_NOOP("QObject", "Refuse every eD2k client and server that does not encrypt, and Kad connections over TCP. Fewer sources. Kad's own packets stay obfuscated where the contact supports it.")},
        {"ed2k/autoConnect", QT_TRANSLATE_NOOP("QObject", "Connect to an eD2k server by itself when the networks connect.")},
        {"ed2k/reconnect", QT_TRANSLATE_NOOP("QObject", "Connect to another server when the connection to the current one is lost.")},
        {"ed2k/staticServersOnly", QT_TRANSLATE_NOOP("QObject", "Only connect to servers marked static in the server list.")},
        {"ed2k/addServersFromServer", QT_TRANSLATE_NOOP("QObject", "Add the servers the current server tells about to the server list.")},
        {"ed2k/autoUpdateServerList", QT_TRANSLATE_NOOP("QObject", "Download a fresh server list from the address below at every start.")},
        {"ed2k/serverListUrl", QT_TRANSLATE_NOOP("QObject", "Where the server list (server.met) is downloaded from.")},
        {"ed2k/uploadSlots", QT_TRANSLATE_NOOP("QObject", "eD2k clients that download from you at the same time, kept apart for eD2k. 0: eD2k shares Max total uploads (File Transfers) with the OctoMX Peer Network and Gnutella.")},
        {"ed2k/maxHalfOpen", QT_TRANSLATE_NOOP("QObject", "Connection attempts that may wait for an answer at the same time. Old routers and Windows versions need a low value.")},
        {"ed2k/maxConnectsPer5s", QT_TRANSLATE_NOOP("QObject", "New eD2k connections in five seconds at most.")},
        {"ed2k/parallelServerConnects", QT_TRANSLATE_NOOP("QObject", "How many servers are tried at the same time when connecting.")},
        {"ed2k/compressUploads", QT_TRANSLATE_NOOP("QObject", "Compress the data sent to clients that support it when it gets smaller.")},
        {"ed2k/udpPing", QT_TRANSLATE_NOOP("QObject", "Ask servers over UDP how many users and files they have, for the server list.")},
        {"ed2k/udpSearch", QT_TRANSLATE_NOOP("QObject", "Also search the other servers of the list over UDP, not only the one you are connected to.")},
        {"ed2k/udpSources", QT_TRANSLATE_NOOP("QObject", "Ask the other servers of the list over UDP for more sources of a download.")},
        {"kad/enabled", QT_TRANSLATE_NOOP("QObject", "Search and find sources on Kad, the serverless part of eD2k.")},
        {"kad/autoBootstrap", QT_TRANSLATE_NOOP("QObject", "Join Kad with the contacts of a nodes.dat downloaded from the address below.")},
        {"kad/nodesDatUrl", QT_TRANSLATE_NOOP("QObject", "Where nodes.dat, the list of Kad contacts to join with, is downloaded from.")},
        {"kad/bootstrapNodes", QT_TRANSLATE_NOOP("QObject", "Kad contacts (host:port) to join through, besides nodes.dat. Separate several with ;.")},
        {"kad/publish", QT_TRANSLATE_NOOP("QObject", "Tell Kad which files you share, so others find you as a source.")},
        {"kad/storeIndex", QT_TRANSLATE_NOOP("QObject", "Keep the keywords and sources other Kad users publish to you, as every Kad node does.")},
        {"kad/firewallChecks", QT_TRANSLATE_NOOP("QObject", "Ask other Kad nodes whether they can reach you, to know whether you are firewalled.")},
        {"kad/buddies", QT_TRANSLATE_NOOP("QObject", "A firewalled user finds a buddy through which others can reach him; an open user may be such a buddy.")},
        {"kad/maxPacketsPerSec", QT_TRANSLATE_NOOP("QObject", "Kad packets sent per second at most.")},
        // ---- Gnutella
        // ---- [slsk-1] Soulseek
        {"soulseek/enabled", QT_TRANSLATE_NOOP("QObject", "Search, download and share on Soulseek. Nothing happens there before a user name and a password are entered below.")},
        {"soulseek/userName", QT_TRANSLATE_NOOP("QObject", "Your name on Soulseek, up to 30 letters, digits and signs without accents. After a change press Log In.")},
        {"soulseek/password", QT_TRANSLATE_NOOP("QObject", "The password of your Soulseek account. With a new user name, the first login creates the account with this password. Keep it: there is no way to get a new one. It is stored in your profile as typed. After a change press Log In.")},
        {"soulseek/port", QT_TRANSLATE_NOOP("QObject", "The port other Soulseek users connect to. Obfuscated connections use the next one.")},
        {"soulseek/obfuscation", QT_TRANSLATE_NOOP("QObject", "Scramble the messages between you and users whose program can do it too, against simple filtering by a provider. Files themselves are sent as they are, and it is no encryption.")},
        {"soulseek/server", QT_TRANSLATE_NOOP("QObject", "The Soulseek server (host:port). There is one; change it only when it moves.")},
        {"gnutella/enabled", QT_TRANSLATE_NOOP("QObject", "Search and download on Gnutella, as a leaf of a few ultrapeers.")},
        {"gnutella/port", QT_TRANSLATE_NOOP("QObject", "The port other Gnutella users connect to. After a restart.")},
        {"gnutella/maxUltrapeers", QT_TRANSLATE_NOOP("QObject", "How many ultrapeers OctoMX keeps as a leaf. More find more results and cost a little bandwidth.")},
        {"gnutella/browseHost", QT_TRANSLATE_NOOP("QObject", "Let Gnutella users see the list of your shared files.")},
        {"gnutella/autoBootstrap", QT_TRANSLATE_NOOP("QObject", "Find ultrapeers through the web caches and UDP host caches below. Untick it to use only the bootstrap hosts.")},
        {"gnutella/gwebcaches", QT_TRANSLATE_NOOP("QObject", "Web caches that tell Gnutella clients where ultrapeers are. Separate several with ;.")},
        {"gnutella/udpHostCaches", QT_TRANSLATE_NOOP("QObject", "UDP host caches (host:port) besides the built-in ones. Separate several with ;.")},
        {"gnutella/bootstrapHosts", QT_TRANSLATE_NOOP("QObject", "Ultrapeers (host:port) to connect to first. Separate several with ;.")},
        {"gnutella/uploadSlots", QT_TRANSLATE_NOOP("QObject", "Gnutella users that download from you at the same time, kept apart for Gnutella. 0: Gnutella shares Max total uploads (File Transfers) with the OctoMX Peer Network and eD2k.")},
        {"gnutella/uploadQueueSize", QT_TRANSLATE_NOOP("QObject", "How many Gnutella requests wait in your queue when the slots are busy.")},
        {"gnutella/uploadQueuePollSec", QT_TRANSLATE_NOOP("QObject", "How often a queued Gnutella user must ask again to keep his place.")},
        {"gnutella/encryption", nullptr},
        // ---- [ed3k-1] ed3k ([ed3k-12] a preview)
        {"ed3k/enabled", QT_TRANSLATE_NOOP("QObject", "Search, download and share on ed3k too. A preview: its specification is a draft and can still change.")},
        {"ed3k/port", QT_TRANSLATE_NOOP("QObject", "The UDP port other ed3k users connect to. With 0 it is the number of the eD2k TCP port, where eD2k users who also run ed3k look for you. A change reconnects ed3k at once.")},
        {"ed3k/nodes", QT_TRANSLATE_NOOP("QObject", "ed3k starts from a list of nodes built into OctoMX. Add here ed3k:node links of nodes you know; separate several with ;. A node list file (.ed3knod) is imported on the Networks page, Import .MET.")},
        {"ed3k/nodeSources", QT_TRANSLATE_NOOP("QObject", "Web addresses ed3k fetches signed node lists from when it finds fewer than 10 nodes, at most every 6 hours: the ed3k:nodes links you said yes to. Separate several with ;.")},
        {"ed3k/seedFromEd2k", QT_TRANSLATE_NOOP("QObject", "While ed3k knows few nodes, eD2k users whose user hash shows that they also run ed3k are asked over ed3k for more.")},
        {"ed3k/router", QT_TRANSLATE_NOOP("QObject", "Help carry the ed3k network: while other users can reach you from outside (an open port), you keep part of its search index, pass on their connection requests and test their ports. It takes some memory and bandwidth, with limits. Behind a router without an open port it does nothing.")},
        {"ed3k/indexNode", QT_TRANSLATE_NOOP("QObject", "Keep the names and addresses other ed3k users publish to you and answer their searches, as an eD2k server does. Never their files.")},
        // ---- HTTP / web / rats
        {"http/enabled", QT_TRANSLATE_NOOP("QObject", "Download from web and FTP addresses, and use web sources of torrents and eD2k links.")},
        {"http/maxConnectionsPerServer", QT_TRANSLATE_NOOP("QObject", "Connections to one web server at most, for all downloads together.")},
        {"http/connectionsPerSource", QT_TRANSLATE_NOOP("QObject", "Parts of one file fetched from the same web source at the same time.")},
        {"http/timeoutSec", QT_TRANSLATE_NOOP("QObject", "How long a web server may take to answer before the request is given up.")},
        {"http/stallTimeoutSec", QT_TRANSLATE_NOOP("QObject", "A web request that sends nothing for this long is started again.")},
        {"http/maxRetries", QT_TRANSLATE_NOOP("QObject", "How often a failed web request is tried again before the source is dropped.")},
        {"http/retryBaseMs", QT_TRANSLATE_NOOP("QObject", "The wait before the first retry; each further retry waits longer.")},
        {"http/verifyTls", QT_TRANSLATE_NOOP("QObject", "Check the certificates of https servers. Untick it only for a server you trust that has a broken certificate.")},
        {"http/allowInsecureRedirect", QT_TRANSLATE_NOOP("QObject", "Follow an https address that sends you on to a plain http one. Off: such downloads fail, which is safer.")},
        {"http/userAgent", QT_TRANSLATE_NOOP("QObject", "The program name OctoMX gives web servers. Change it only for a server that refuses unknown programs.")},
        {"web/enabled", QT_TRANSLATE_NOOP("QObject", "Also search the public web torrent indexes. Their results are torrents: BitTorrent downloads them.")},
        {"web/maxResults", QT_TRANSLATE_NOOP("QObject", "Results per search taken from the web indexes at most.")},
        {"web/timeoutSec", QT_TRANSLATE_NOOP("QObject", "How long a web index may take to answer a search.")},
        {"web/trackers", QT_TRANSLATE_NOOP("QObject", "Trackers added to the magnet links of web results. Empty: the extra trackers of the BitTorrent page.")},
        {"web/adultKeywords", QT_TRANSLATE_NOOP("QObject", "Words that mark a result as adult for \"Filter adult content\" (Search Options). Empty: the built-in list.")},
        {"web/userAgent", QT_TRANSLATE_NOOP("QObject", "The program name given to web indexes. Empty: the built-in one.")},
        {"web/probeOnStart", nullptr},
        // ---- [str-1] the streaming API
        {"api/enabled", QT_TRANSLATE_NOOP("QObject", "Let another program on this computer use OctoMX: search the networks, get a link a video player opens, download files of any type into the incoming folder, and pause, resume or remove downloads. It needs the access token below. Off: nothing listens. Applies at once.")},
        {"api/port", QT_TRANSLATE_NOOP("QObject", "The port the local API listens on (only this computer, unless the box below is checked). When another program uses it, the line below says so; OctoMX takes no other port by itself. Applies at once.")},
        {"api/allowLan", QT_TRANSLATE_NOOP("QObject", "Also listen on this computer's addresses in your home network (10.x, 172.16 to 31.x, 192.168.x), so a TV or another PC can play a stream link. Every device in that network that knows the token can then search, stream, download and remove downloads. Never on a public address.")},
        {"api/allowDelete", QT_TRANSLATE_NOOP("QObject", "Let a program that uses the API delete the files of a download it removes (permanently). Off: a program can still take a download off the list, and its files stay. Applies at once.")},
        {"api/token", QT_TRANSLATE_NOOP("QObject", "The access token: every call to the API must send it, and every stream link carries a key made from it. Give it only to programs you trust. New Token makes the old token and all old links stop working.")},
        {"api/cacheLimitMB", QT_TRANSLATE_NOOP("QObject", "When the caches of all streams together hold more than this (in the incomplete folder), streams nobody reads are ended and their caches deleted, the longest unread first. A stream that is being played is never cut: its cache can grow to the size of its file.")},
        {"api/idleMin", QT_TRANSLATE_NOOP("QObject", "A stream nobody reads (no player, or a paused one) for this long ends and its cache is deleted. Its sources are let go much earlier, about 20 seconds after the last player left.")},
        {"api/keepStreams", QT_TRANSLATE_NOOP("QObject", "When a stream ends, keep what was fetched and turn it into a normal download that completes into the incoming folder, instead of deleting it.")},
        {"rats/enabled", QT_TRANSLATE_NOOP("QObject", "Search the rats-search network, a peer-to-peer index of torrents.")},
        {"rats/safeSearch", QT_TRANSLATE_NOOP("QObject", "Ask rats-search peers to leave out adult results.")},
        {"rats/listenPort", QT_TRANSLATE_NOOP("QObject", "The port other rats-search peers connect to (a free one is taken when it is busy). After a restart.")},
        {"rats/dhtPort", QT_TRANSLATE_NOOP("QObject", "The DHT port of the rats-search network. 0 picks a random one. After a restart.")},
        {"rats/maxPeers", QT_TRANSLATE_NOOP("QObject", "rats-search peers that may connect to you at most (the ones OctoMX calls itself are not counted). Applies when Rats starts again.")},
        {"rats/maxResults", QT_TRANSLATE_NOOP("QObject", "Results per search taken from rats-search at most (the search's own limit still applies).")},
        {"rats/bootstrapPeers", QT_TRANSLATE_NOOP("QObject", "rats-search peers (host:port) dialled at start, besides the ones the DHT finds. Separate several with ;.")},
        {"other/defaultLogin", QT_TRANSLATE_NOOP("QObject", "The user name OctoMX gives eD2k servers and other users there. Empty: your screen name.")},
        // ---- messages / chat / hotlist
        {"messages/allowFrom", QT_TRANSLATE_NOOP("QObject", "Who may send you private messages: anyone, or only the kinds of users ticked below.")},
        {"messages/allowFromHotlist", QT_TRANSLATE_NOOP("QObject", "With \"Only allow messages from the following sources\": users on your Hotlist may write to you.")},
        {"messages/allowFromDownloadingFrom", QT_TRANSLATE_NOOP("QObject", "With \"Only allow messages from the following sources\": users you download from may write to you.")},
        {"messages/allowFromUploadingTo", QT_TRANSLATE_NOOP("QObject", "With \"Only allow messages from the following sources\": users who download from you may write to you.")},
        {"messages/allowFromSameRoom", QT_TRANSLATE_NOOP("QObject", "With \"Only allow messages from the following sources\": users in a chat room you are in may write to you.")},
        {"messages/allowPrivateMessages", QT_TRANSLATE_NOOP("QObject", "Who may send you private messages on the OctoMX Peer Network.")},
        {"messages/allowBrowse", QT_TRANSLATE_NOOP("QObject", "Who may see the list of your shared files: users of the OctoMX Peer Network, and Gnutella users (they are anonymous, so Hotlist and Nobody both refuse every Gnutella browse), and Soulseek users. eD2k users cannot browse OctoMX.")},
        {"messages/allowWhois", QT_TRANSLATE_NOOP("QObject", "Tell other users of the OctoMX Peer Network your connection, files and client when they ask (Whois).")},
        {"messages/blockFloods", QT_TRANSLATE_NOOP("QObject", "Mute a user who sends many messages in a short time, in private and in chat rooms.")},
        {"messages/floodLimit", QT_TRANSLATE_NOOP("QObject", "Messages in 10 seconds after which a sender is muted (with \"Block message floods\").")},
        {"messages/filterWords", QT_TRANSLATE_NOOP("QObject", "Messages that contain one of these words are not shown. Separate several with ;.")},
        {"messages/openWindowOnMessage", QT_TRANSLATE_NOOP("QObject", "Open a Private Message window by itself when someone writes to you. Off: the alert still plays and the message waits; it is shown when you open a message window to that user.")},
        {"messages/flashOnMessage", QT_TRANSLATE_NOOP("QObject", "Flash the message window (or OctoMX's taskbar button) when a private message arrives.")},
        {"messages/soundOnMessage", QT_TRANSLATE_NOOP("QObject", "Play the Incoming Message Alert (Incoming Msgs & Privacy) when a private message arrives.")},
        {"messages/autoReply", QT_TRANSLATE_NOOP("QObject", "Answer every new private message with the text below, for example while you are away.")},
        {"messages/autoReplyText", QT_TRANSLATE_NOOP("QObject", "The automatic answer (with \"Send an automatic reply\").")},
        {"messages/ignoreNonHotlist", nullptr},
        {"hotlist/notifyOnline", QT_TRANSLATE_NOOP("QObject", "Say in the status bar and the tray when a user of your Hotlist comes online.")},
        {"hotlist/soundOnline", QT_TRANSLATE_NOOP("QObject", "Also play the Incoming Message Alert when a Hotlist user comes online (with the notification above).")},
        {"hotlist/autoBrowse", QT_TRANSLATE_NOOP("QObject", "A double-click on a Hotlist user opens his file list instead of a message window.")},
        {"chat/fetchListImmediately", QT_TRANSLATE_NOOP("QObject", "Load the channel list as soon as the list is opened, instead of waiting for Refresh.")},
        {"chat/topicInFilter", QT_TRANSLATE_NOOP("QObject", "The channel list filter also looks at the topics, not only the channel names.")},
        {"chat/allowLargeBackscroll", QT_TRANSLATE_NOOP("QObject", "Keep more than 1000 lines in a channel window (see Lines kept per room). Resizing such windows gets slow.")},
        {"chat/showJoinsParts", QT_TRANSLATE_NOOP("QObject", "Show a line when a user joins or leaves a room.")},
        {"chat/showTimestamps", QT_TRANSLATE_NOOP("QObject", "Start every chat line with the time it arrived.")},
        {"chat/timestampFormat", QT_TRANSLATE_NOOP("QObject", "How the time looks: hh hours, mm minutes, ss seconds (for example hh:mm:ss).")},
        {"chat/backlogLines", QT_TRANSLATE_NOOP("QObject", "Lines a room window keeps; older ones are dropped. Above 1000 only with the box on the Channels page.")},
        {"chat/fontFamily", QT_TRANSLATE_NOOP("QObject", "The font of chat rooms and private messages, when this computer has it; else the standard font. Open windows follow at once.")},
        {"chat/fontSize", QT_TRANSLATE_NOOP("QObject", "The font size of chat rooms and private messages.")},
        {"chat/autoJoinFavourites", QT_TRANSLATE_NOOP("QObject", "Join your favourite rooms by themselves when the OctoMX Peer Network connects.")},
        {"chat/defaultRoom", QT_TRANSLATE_NOOP("QObject", "A room joined at every connect. Empty: none.")},
        // ---- search
        {"search/typeButtonAudioLabel", QT_TRANSLATE_NOOP("QObject", "The caption of the first quick type button on the Search page.")},
        {"search/typeButtonVideoLabel", QT_TRANSLATE_NOOP("QObject", "The caption of the second quick type button on the Search page.")},
        {"search/typeButtonPicturesLabel", QT_TRANSLATE_NOOP("QObject", "The caption of the third quick type button on the Search page.")},
        {"search/groupsExpanded", QT_TRANSLATE_NOOP("QObject", "Whether a result that several users have shows its users (source rows) at once or only after a click on [+].")},
        {"search/maxResults", QT_TRANSLATE_NOOP("QObject", "Results one search collects at most from all networks.")},
        {"search/mergeByNameAndSize", QT_TRANSLATE_NOOP("QObject", "Show results of different networks as one row when they have exactly the same size, the same extension and nearly the same name, even without a common hash. Every block is still checked while downloading. Off: besides results with the same hash, only plain files with exactly the same name and size are joined, the classic rule (both above the size on the Search Networks page).")},
        {"search/timeoutSec", QT_TRANSLATE_NOOP("QObject", "A search stops asking the networks after this time; results keep their sources.")},
        {"search/showFullPaths", QT_TRANSLATE_NOOP("QObject", "Show the folder of a result as the other user shares it, not only the file name.")},
        {"search/fakeFilter", QT_TRANSLATE_NOOP("QObject", "Leave out results that disguise a program as media, such as \"song.mp3.exe\".")},
        {"search/flagSuspects", QT_TRANSLATE_NOOP("QObject", "Show results that look like fakes in their own colour, with the reason in the tool tip.")},
        {"search/hideSuspects", QT_TRANSLATE_NOOP("QObject", "Leave out the results marked as likely fakes altogether.")},
        {"search/dropTorrentBridges", QT_TRANSLATE_NOOP("QObject", "Leave out eD2k entries that only point to a torrent or Kad hash and cannot be downloaded as such.")},
        {"search/adultFilter", QT_TRANSLATE_NOOP("QObject", "Leave out results whose names contain adult words (list on the Web Search page).")},
        {"search/autoComplete", QT_TRANSLATE_NOOP("QObject", "Complete the search text from earlier searches while you type.")},
        {"search/saveHistory", QT_TRANSLATE_NOOP("QObject", "Remember the searches you made, also after a restart.")},
        {"search/historySize", QT_TRANSLATE_NOOP("QObject", "How many searches are remembered.")},
        {"search/networks", QT_TRANSLATE_NOOP("QObject", "The networks a search asks, by name, separated by ;. Empty asks every network that is on.")},
        {"search/blockedExtensions", QT_TRANSLATE_NOOP("QObject", "Results with these extensions are not shown, for example programs that pretend to be music. Separate several with ;.")},
        {"search/minCandidateSize", QT_TRANSLATE_NOOP("QObject", "Files of the same name and size above this size count as one file from several users (checked by hash when downloaded).")},
        // ---- transfers / queue / bandwidth
        {"transfers/switchToTransfers", QT_TRANSLATE_NOOP("QObject", "Show the Transfers page as soon as a download is added.")},
        {"transfers/newDownloadsExpanded", QT_TRANSLATE_NOOP("QObject", "Show the sources of every download at once, also after a restart. Unticked, a download is one line and its sources open with a click on the plus sign.")},
        {"transfers/suppressDangerousWarning", QT_TRANSLATE_NOOP("QObject", "Never ask before opening programs, scripts and archives you downloaded. Risky: they may contain a virus.")},
        {"transfers/autoClearCompleted", QT_TRANSLATE_NOOP("QObject", "A finished download leaves the Transfers list after the time on the right. The file stays on disk.")},
        {"transfers/clearCompleteDownloadsSec", QT_TRANSLATE_NOOP("QObject", "How long a finished download stays in the list (with the box on the left ticked).")},
        {"transfers/autoClearUploads", QT_TRANSLATE_NOOP("QObject", "An upload that went through leaves the upload list after the time on the right.")},
        {"transfers/clearCompleteUploadsSec", QT_TRANSLATE_NOOP("QObject", "How long an upload that went through stays in the list (with the box on the left ticked).")},
        {"transfers/clearIncompleteUploads", QT_TRANSLATE_NOOP("QObject", "An upload that ended early (disconnected, cancelled, timed out, failed) leaves the upload list after the time on the right.")},
        {"transfers/clearIncompleteUploadsSec", QT_TRANSLATE_NOOP("QObject", "How long an upload that ended early stays in the list (with the box on the left ticked).")},
        {"transfers/pendingDownloadTimeoutSec", QT_TRANSLATE_NOOP("QObject", "A download whose sources do not answer within this time is marked as timed out and tried again later.")},
        {"transfers/maxDownloads", QT_TRANSLATE_NOOP("QObject", "Files that download at the same time; the others wait (Locally Queued). Set for your connection type.")},
        {"transfers/maxUploads", QT_TRANSLATE_NOOP("QObject", "Users that download from you at the same time: one total for the OctoMX Peer Network, eD2k, Gnutella and Soulseek together, shared fairly between them (eD2k or Gnutella keep their own number apart when their page sets one). 0: nobody downloads from you on these networks. BitTorrent has its own upload slots (BitTorrent page). Set for your connection type.")},
        {"transfers/maxUploadsPerUser", QT_TRANSLATE_NOOP("QObject", "Files one user of the OctoMX Peer Network or of Soulseek may download from you at the same time.")},
        {"transfers/autoRetry", QT_TRANSLATE_NOOP("QObject", "Try a failed download again by itself after the time below.")},
        {"transfers/retryIntervalSec", QT_TRANSLATE_NOOP("QObject", "The wait before a failed download is tried again.")},
        {"transfers/retryMaxAttempts", QT_TRANSLATE_NOOP("QObject", "How often a failed download is tried again. 0 tries for ever.")},
        {"transfers/sourceSearchIntervalMin", QT_TRANSLATE_NOOP("QObject", "How often a download that needs sources searches for more.")},
        {"transfers/maxSourcesPerDownload", QT_TRANSLATE_NOOP("QObject", "Sources one download takes data from at the same time, from all networks. Further sources it knows wait and take over when one stops (BitTorrent peers are set on the BitTorrent page).")},
        {"transfers/metadataTimeoutSec", QT_TRANSLATE_NOOP("QObject", "A magnet link whose torrent information does not arrive within this time also uses the file's other sources.")},
        {"transfers/minFreeSpaceMB", QT_TRANSLATE_NOOP("QObject", "Downloads pause when the disk has less free space than this, so the disk never runs full.")},
        {"transfers/verifyCompleted", QT_TRANSLATE_NOOP("QObject", "Check a finished file against its hash before it counts as complete.")},
        {"transfers/preallocate", QT_TRANSLATE_NOOP("QObject", "Reserve the whole size of a download on disk when it starts.")},
        {"transfers/startPaused", QT_TRANSLATE_NOOP("QObject", "New downloads wait paused until you resume them.")},
        // [ask-files]
        {"transfers/askTorrentFiles", QT_TRANSLATE_NOOP("QObject", "When you start a torrent of several files, OctoMX first fetches only its list of files and shows it: nothing is downloaded until you choose the files and click OK. Off: every file is downloaded at once, and you can untick files later with Select Files...")},
        {"transfers/confirmCancel", QT_TRANSLATE_NOOP("QObject", "Ask before a download is cancelled and its partial file deleted.")},
        {"transfers/removeAction", QT_TRANSLATE_NOOP("QObject", "What happens to the file when you remove a download from the Transfers list (Cancel, Clear, Del). Ask: a question each time. Keep the file: a finished file stays, a partial one can be continued later. Delete the file too: you are still asked each time, because the file is deleted permanently. Default: Ask.")},
        {"transfers/shareCompleted", QT_TRANSLATE_NOOP("QObject", "Share finished downloads (the Incoming Files Folder) with other users, under the same rules as your shared folders. Finished torrents keep seeding as set on the Torrent Seeding page; one that was shared here stops seeding when its file stops being shared.")},
        {"transfers/uploadsToHotlistOnly", nullptr},
        {"queue/changeSpeedWhenBusy", QT_TRANSLATE_NOOP("QObject", "While this many uploads run on the OctoMX Peer Network, other users see the connection type on the right instead of yours, so fewer of them queue.")},
        {"queue/changeSpeedThreshold", QT_TRANSLATE_NOOP("QObject", "The number of uploads from which the other connection type is shown (with the box on the left).")},
        {"queue/changedSpeed", QT_TRANSLATE_NOOP("QObject", "The connection type others see while you are busy (with the box on the left).")},
        {"queue/enabled", QT_TRANSLATE_NOOP("QObject", "Users of the OctoMX Peer Network who ask while every upload slot is busy wait in a queue instead of being refused (eD2k and Gnutella keep their own queues).")},
        {"queue/maxLength", QT_TRANSLATE_NOOP("QObject", "Requests that may wait in your OctoMX Peer Network queue at most; more are refused.")},
        {"queue/maxPerUser", QT_TRANSLATE_NOOP("QObject", "Files one user may have in your OctoMX Peer Network queue at most.")},
        {"queue/timeoutMin", QT_TRANSLATE_NOOP("QObject", "A queued user who does not ask again within this time loses his place (OctoMX asks again every minute while it waits, so at least 2 minutes).")},
        {"queue/smallFileBypassKB", QT_TRANSLATE_NOOP("QObject", "Files smaller than this are sent at once on the OctoMX Peer Network, without waiting in the queue. 0: none.")},
        {"queue/sendPosition", QT_TRANSLATE_NOOP("QObject", "Tell queued users their place in the queue (they see \"Remotely Queued (3)\" instead of \"Remotely Queued\").")},
        {"queue/hotlistPriority", nullptr},
        {"bandwidth/graphAverageSec", QT_TRANSLATE_NOOP("QObject", "The Bandwidth graphs show the average of this many seconds: longer is smoother, shorter shows every peak.")},
        {"bandwidth/scheduleEnabled", QT_TRANSLATE_NOOP("QObject", "Use the limits below on the chosen days and times, for example less upload while you work.")},
        {"bandwidth/scheduleDownKBs", QT_TRANSLATE_NOOP("QObject", "The download limit during the scheduled time. 0 = no limit.")},
        {"bandwidth/scheduleUpKBs", QT_TRANSLATE_NOOP("QObject", "The upload limit during the scheduled time. 0 = no limit (uploads never go below 10 KB/s).")},
        {"bandwidth/scheduleStart", QT_TRANSLATE_NOOP("QObject", "When the scheduled limits start (hours:minutes).")},
        {"bandwidth/scheduleEnd", QT_TRANSLATE_NOOP("QObject", "When the scheduled limits end (hours:minutes). Earlier than the start: the time runs over midnight.")},
        {"bandwidth/scheduleDays", QT_TRANSLATE_NOOP("QObject", "The days the schedule applies.")},
        {"bandwidth/limitLan", QT_TRANSLATE_NOOP("QObject", "Also limit transfers with computers of your own network. Off: they run at full speed. A change applies to new connections.")},
        // ---- launching / library / misc
        {"launch/entries", QT_TRANSLATE_NOOP("QObject", "The extra entries of the Transfers menu for complete files: a title, the extensions (* = all), and a program with its parameters, or a Windows verb such as Enqueue.")},
        {"launch/useOsDefault", QT_TRANSLATE_NOOP("QObject", "Open files with the programs your system uses for their type. Untick it to use the programs below.")},
        {"launch/doubleClickAction", QT_TRANSLATE_NOOP("QObject", "What a double-click on a complete download does.")},
        {"launch/previewIncomplete", QT_TRANSLATE_NOOP("QObject", "Offer Preview for audio and video downloads that are not complete yet.")},
        {"launch/audioCommand", QT_TRANSLATE_NOOP("QObject", "The program for audio files when the system default is off, %1 stands for the file (else it is added at the end). Empty: the system default.")},
        {"launch/videoCommand", QT_TRANSLATE_NOOP("QObject", "The program for video files when the system default is off, %1 stands for the file. Empty: the system default.")},
        {"launch/imageCommand", QT_TRANSLATE_NOOP("QObject", "The program for pictures when the system default is off, %1 stands for the file. Empty: the system default.")},
        {"launch/documentCommand", QT_TRANSLATE_NOOP("QObject", "The program for documents when the system default is off, %1 stands for the file. Empty: the system default.")},
        {"launch/otherCommand", QT_TRANSLATE_NOOP("QObject", "The program for all other files when the system default is off, %1 stands for the file. Empty: the system default.")},
        {"launch/previewPlayer", nullptr}, {"launch/previewProgram", nullptr},
        {"library/watchFolders", QT_TRANSLATE_NOOP("QObject", "Notice new, changed and deleted files in shared folders at once, not only at the next rescan.")},
        {"library/shareHidden", QT_TRANSLATE_NOOP("QObject", "Also share hidden files and folders.")},
        {"library/shareUnlistedTypes", QT_TRANSLATE_NOOP("QObject", "Share files whose type is in none of the groups of Shared File Types too.")},
        {"library/rescanIntervalMin", QT_TRANSLATE_NOOP("QObject", "Look through the shared folders again at this interval. 0 only at start and when you press Refresh.")},
        {"library/hashThreads", QT_TRANSLATE_NOOP("QObject", "Files hashed at the same time. More is faster on a fast disk, slower on a single hard disk.")},
        {"library/hashLimit", QT_TRANSLATE_NOOP("QObject", "How fast shared files are read for their hashes, at most. Finished downloads are always hashed at full speed.")},
        {"library/hashGiveWay", QT_TRANSLATE_NOOP("QObject", "Read shared files for their hashes more slowly while files download or a download is checked, so both run well. It never stops for them.")},
        {"library/hashByDisk", QT_TRANSLATE_NOOP("QObject", "A test, off by default: read shared files for their hashes, and a file for Verify File, more slowly while other programs read or write the same disk, as the system counts it. Not yet checked on Windows.")},
        {"library/hashPaused", QT_TRANSLATE_NOOP("QObject", "Do not hash new shared files until you resume it (also the Pause Hashing button on the Shared Files page). Hashed files stay shared, finished downloads are still hashed.")},
        {"library/excludePatterns", QT_TRANSLATE_NOOP("QObject", "Files matching one of these patterns are never shared (* = any text). Separate several with ;.")},
        {"library/shareIncomplete", nullptr},
        {"misc/closeAction", QT_TRANSLATE_NOOP("QObject", "What the X of the main window does: ask each time, keep OctoMX running in the tray, or exit.")},
        {"misc/startWithOs", QT_TRANSLATE_NOOP("QObject", "Start OctoMX hidden in the tray when you log in, so sharing and downloads go on.")},
        {"misc/startMinimized", QT_TRANSLATE_NOOP("QObject", "Start with the main window minimized to the taskbar.")},
        {"misc/trayBalloons", QT_TRANSLATE_NOOP("QObject", "Show notifications (download complete, Hotlist user online) as balloons from the tray icon. The status bar shows them anyway.")},
        {"misc/confirmExit", QT_TRANSLATE_NOOP("QObject", "Ask before OctoMX exits while downloads or uploads are running.")},
        {"misc/associateMagnet", QT_TRANSLATE_NOOP("QObject", "Clicking a magnet: link in the web browser starts the download in OctoMX.")},
        {"misc/associateEd2k", QT_TRANSLATE_NOOP("QObject", "Clicking an ed2k:// link in the web browser starts the download in OctoMX.")},
        {"misc/associateTorrent", QT_TRANSLATE_NOOP("QObject", "Opening a .torrent file starts the download in OctoMX.")},
        {"misc/checkAssociations", QT_TRANSLATE_NOOP("QObject", "At every start, register OctoMX again for the links and files ticked above when another program took them.")},
        {"misc/alwaysOnTop", QT_TRANSLATE_NOOP("QObject", "Keep the main window above other windows.")},
        {"misc/flashTaskbar", QT_TRANSLATE_NOOP("QObject", "Flash OctoMX's taskbar button when a download completes or a Hotlist user comes online while OctoMX is in the background.")},
        {"misc/sounds", QT_TRANSLATE_NOOP("QObject", "Switches every sound of OctoMX on or off: message alerts, Hotlist and download sounds.")},
        {"misc/soundDownloadComplete", QT_TRANSLATE_NOOP("QObject", "Play the built-in chime when a download completes (with \"Play sounds\").")},
        {"misc/logLevel", QT_TRANSLATE_NOOP("QObject", "How much the log file (logs/octomx.log in your profile) records. Warning: problems only. Info: also searches, downloads and connections. Debug: every detail, only when you look for a fault (it grows fast). No level records the text of a message or a password.")},
        {"misc/logMaxSizeMB", QT_TRANSLATE_NOOP("QObject", "When the log file is larger than this, it is renamed to octomx.1.log and a new one starts.")},
        {"misc/logKeepFiles", QT_TRANSLATE_NOOP("QObject", "How many old log files (octomx.1.log ...) are kept.")},
        {"ui/restoreLastPage", QT_TRANSLATE_NOOP("QObject", "Open the page that was shown when OctoMX was closed, instead of the Networks page.")},
        {"ui/showGrid", QT_TRANSLATE_NOOP("QObject", "Draw lines between the rows and columns of every list, in the Grid Lines colour (Appearance, Main Window).")},
        {"ui/scale", nullptr}, {"ui/smoothFonts", nullptr}, {"ui/exactSizes", nullptr}, {"ui/searchHistoryMenu", nullptr},
        {"ui/notifyDownloadDone", nullptr}, {"ui/theme", nullptr}, {"updates/mode", nullptr},
        {"transfers/sequentialDefault", nullptr}, {"transfers/firstLastDefault", nullptr},
    };
    return t;
}

QString defaultText(const SettingDef &d)
{
    const QVariant v = d.defaultValue;
    switch (d.type) {
    case SettingType::Bool:
        return v.toBool() ? QObject::tr("on") : QObject::tr("off");
    case SettingType::Int:
    case SettingType::Double:
        return v.toString();
    case SettingType::Enum: {
        const int i = int(d.choices.indexOf(v.toString()));
        return i >= 0 && i < d.choiceLabels.size() ? settingText(d.choiceLabels.at(i)) : v.toString();
    }
    case SettingType::String:
    case SettingType::Path:
        return v.toString().isEmpty() ? QObject::tr("empty") : v.toString();
    case SettingType::StringList:
        return v.toStringList().isEmpty() ? QObject::tr("empty") : QObject::tr("the built-in list");
    default:
        return QString();
    }
}

} // namespace

bool hasSettingTip(const QString &key)
{
    return tipTable().contains(key);
}

QStringList settingTipKeys()
{
    QStringList out;
    for (auto it = tipTable().constBegin(); it != tipTable().constEnd(); ++it)
        if (it.value())
            out << it.key();
    out.sort();
    return out;
}

QString settingTip(const QString &key)
{
    const SettingDef *d = findSetting(key);
    const auto it = tipTable().constFind(key);
    QString t = it != tipTable().constEnd() && it.value() ? QObject::tr(it.value()) : QString();
    if (t.isEmpty()) {
        // keys whose page sets its own tip (nullptr above), and the Advanced page: the schema label
        if (!d)
            return QString();
        t = settingText(d->label) + QLatin1Char('.');
    }
    if (d && !t.contains(QLatin1String("default"), Qt::CaseInsensitive)) {
        const QString def = defaultText(*d);
        if (!def.isEmpty() && def.size() < 60)
            t += QLatin1Char(' ') + QObject::tr("Default: %1.").arg(def);
    }
    // [set-1] every setting that waits for the next start says so at the control
    if (d && d->restartRequired && !t.contains(QLatin1String("restart"), Qt::CaseInsensitive))
        t += QLatin1Char(' ') + QObject::tr("Takes effect after a restart.");
    return t;
}

} // namespace mx::ui
