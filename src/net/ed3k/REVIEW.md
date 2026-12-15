# ed3k in OctoMX: answers to the review of the ed3k authors

This branch answers the review in ed3k-protocol/ed3k-spec issue 3. Every item has a test that failed with the fix
taken out again (the line it failed at is in brackets). After the fixes for your review, eight more rounds of our own
review went over the queue, slot and router code; their fixes are in the same commits (see the commit messages).
Our reviewer's rounds on b567f20 and 0862668 come first; the one on b567f20 builds your answer 3 (12.3: a size that is
not proven retries with another size, preferring the link's) again.
The answers to your third audit (comment 7596836854) and the changes of d674522 follow; the second audit and your
earlier answers come further down.
Router mode is on by default and takes effect only while the node is reachable from outside.

ed3k ships in OctoMX 6.02 as a preview, on by default (ed3k-12): the first contact needs no action of the user
(the list eMuleQt publishes, built into the program; eD2K peers with a derived user hash; node list sources the
user accepted from an ed3k:nodes link), see "ed3k-12" below.

## Your findings on 6.02 (issue 3, comment of 2026-12-14)
Each was reproduced first: the test below failed on the 6.02 code at the line in brackets (findings 1 to 4, 6), or
names the interface type 6.02 left out (5). The same line fails with the fix taken out again.

| finding | done | test (failing line without the fix) |
|---|---|---|
| 2, Medium: a queued source shown as Ready (12.4, 12.5) | after a BUSY to a HashRequest the state changes only while the source holds a slot; queued, it stays `Queued` with its rank, so the engine does not ask it and does not drop it | queue hashBusyWhileQueuedStaysQueued: slot taken back (rank 3) while a HashRequest is under way, BUSY 0.6 s later: `Queued`, "Remotely Queued (3)", one stream (2664: was `Ready`) |
| 3, Low: a late hash BUSY while queued read as "Queue is full" (rest of L2) | the late answer (BUSY or NOT_FOUND) of a HashRequest given up after 30 s is taken as such with or without a slot; the stream and the place stay | queue lateHashBusyWhileQueued: given up at 30 s, slot taken back (rank 2), BUSY at 35 s: `Queued`, "Remotely Queued (2)", one stream (2691: was "Queue is full, asks again later") |
| 1, Medium: a wrong-size link fails when its sources only queue us (12.3) | the time of the trial in which a source was queued and none held a slot does not count (`Download::m_trialQueuedMs`, saved as `trialQueued`); `sizeTrialOver` looks again when that time is left. A trial whose sources are gone, or give slots, ends as before. Time with the program closed still counts (kept small: a crash loop does not extend the trial) | core linkWithAnotherSize "queued past the trial": two sources with the file's true size keep us queued 9 s of a 6 s trial, then give slots: one notice, completed at their size (387: back on the link's size "and keeps it"). The 11 other rows and sizeVotes (22 rows) unchanged |
| 4, Low: a relay's BUSY without retry_after held 1 s (5.6) | 60 s without a value, at most 24 h | network relayBusyWithoutRetryHolds60s: BUSY with no value; asked again neither within its dial nor 20 s later, again after 70 s (361: asked twice within the first dial) |
| 6, Low: an emptied bucket never refreshed (10.2) | a bucket that held a contact once stays a bucket to refresh (`Kad::m_bucketsHeld`, at most 129) | router emptiedBucketRefreshed: every contact of one bucket removed; past 60 min every bucket gets its lookup, that one too (2152) |
| 5, Low: virtual interfaces gave no local signal (9.2, 10.2) | their addresses count like the others (`Kad::countsAsLocal`): a VPN going up or down is a local signal. Interfaces down, not running or loopback still do not count. A bridge of a container engine that comes up gives one signal too (a maintenance pass, nothing more) | router virtualInterfacesCount (2117: Virtual left out) |

Not changed, as you wrote: one honest source alone does not correct a wrong link size (two votes), and one liar
confirming the link's size blocks the correction.

## ed3k-avail: availability in search results and the sources of a download (OctoMX 6.04)
- A search counts every valid keyword record of every answer, page and level per file and publisher (10.3 Paging,
  10.7, 10.8): complete = max(publishers with `sources` > 0 or 0/0, the highest `sources` one record claims, the
  second highest `sites` of the nodes); partial likewise from `partial`. One publisher from many nodes counts once;
  a later answer raises its row (same link) instead of adding one. 4,096 publishers per search, counts at most
  100,000. Records that fail the signature or keyword check count nothing (`ed3k_avail.h`, tests/ed3k/tst_ed3k_avail).
- Source lookups of a download: at its start and after 1, 3, 7 and 15 min, then every 15 min; the engine's own asks
  at once, never two within a minute (tst_ed3k_sources laterSourceFoundSoon).
- Source exchange (12.1): the downloader asks `want_sources` = 20 in its first FileRequest and again on an open
  stream every 10 min, and takes the named peers through 10.3's checks (never itself nor the uploader). The
  uploader names the peers that asked it for the file within the hour on a verified connection and said they hold a
  piece, never the asker, at most once per 10 min to a later FileRequest (tst_ed3k_sources exchange*).

## ed3k-12: the first contact of a release (bootstrap.md 1 to 4, Protocol.md 14.1 and 14.2)
- Source 5, the shipped list: src/net/ed3k/res/nodes.ed3knod, a Qt resource (eMuleQt's published list, NOTICE),
  read by the reader of a list the user opens (signature by the key in the file, net_tag, created <= now + 1 h,
  sizes), never refused for its age. Used once where lists would be fetched: every candidate of sources 1 to 4
  dialled and answered or failed, or 60 s after the start, while the table holds < 10 (Kad::firstSourcesTried);
  firstContact dials the candidates not dialled yet first, so "every candidate" comes. Again at each rejoin (4.1),
  with the lists of the last fetch. Refreshed before each release by tools/release/refresh-ed3k-nodes.sh, which
  checks a new file with the same reader (ed3k_nodelist_check).
- Source 4, eD2K peers: an eD2K HighID peer whose handshake completed is offered to ed3k (mx/ed3k_links.h
  ed3kjoin); a derived user hash (nodeIdFromUserHash) is dialled by its obf_id at the number of its eD2K TCP port
  while the table holds < 10, at most one a second, each address once in 10 min (eMuleQt's limits), and only
  while ed3k/seedFromEd2k is on. The handshake proves the ID (WRONG_PEER otherwise). A ROUTER with nat = 1 enters
  the table as any dialled one; another is asked once with one KadRequest for its advertised routing ID with
  every bit flipped, and the nodes it names become candidates (a one-step lookup: we do not walk on from it).
  Dial-ins that do not enter the table are not asked (bootstrap.md 1 source 4, last sentence): not done.
- Source 6, fetched lists: only from the ed3k:nodes links the user accepted in the window's question (the host
  shown); the local API and the command line without a window refuse the link. At the check after the shipped
  list, with < 10 contacts, at most once per 6 h: 2 sources at random, another for each that fails. HTTPS only;
  a name's addresses and an address must be global unicast; redirects only to HTTPS on the same host and port, at
  most 3 (stricter than 3 to any HTTPS URL); 32 KiB; 15 s to connect, 30 s in all; no cookie, no referrer, the
  program's user agent; through the program's proxy or adapter (netpolicy::applyTo after
  netpolicy::verdict(Net::Unknown)); none while I2P only is chosen (i2p/torrentMode or i2p/overlayMode "only").
  The list must be signed by the link's key and at most 30 days old. Not done: the half-of-the-budget rule
  between two lists (4: at most 25 dials from one list while a second is expected) and the 4-handshakes rule for
  the first self lookup; a single list is used as soon as it arrives.
- 14.1 inbound: ed3k/port 0 (the default) is the number of the eD2K TCP port; taken: 4680, else any.
- 14.2 our own hash, for a NEW profile only: eD2K takes the hash derived from the profile's node ID when it has no
  hash yet and ed3k is on. An existing hash is never changed (the credits), and there is no migration in 6.02.

## Ninth fix round (our reviewer, after b567f20)
Our reviewer approved every ed3k fix of the eighth round and rejected b567f20 for your answer 3: only the sources
with another size were counted, so two liars were always "2 of 2"; the guard "no other source working at that
moment" was a race; nothing led back (a persisted flag, the record's size overwritten, Restart Download kept the
false size). His experiment E (a right link of 528,609 bytes, two sources claiming 786,449, two honest ones) ended
with the false size for good, and our own test asserted it. 12.3 says a size that is not proven "retries with
another size (preferring the link or record size if not yet tried ...)". Each test fails at the line in brackets
with that condition taken out alone (measured on this tree; all rows in tests/ed3k/tst_ed3k_core.cpp, functions
`linkWithAnotherSize` over the real ed3k network and `sizeVotes` with the engine's fake ed3k sources).

Our reviewer then checked 1107f1a: experiment E fixed, one Medium left. "Proven" was the final block held, and
any source of another network writes into the same part file unchecked (his experiment F: a Gnutella or HTTP
source, found by the link's SHA-1, serves the last 1,000 bytes of a garbage file of the false size; an honest
answer of the link's size then no longer brought the download back). Now a size on trial is proven only by the
ed3k plugin's word that it checked the final block under the root with that size, and while a size is on trial
the sources of other networks are not used at all. The rows below are measured on this tree.

**Leftovers, stated openly.**
1. A host's expired keyword records still hold its room for 3.5 days (10.8: kept for `kind lifetime / 2` for the
   quota, H-1 below), so a host that filled its 20,000 records at a router (`maxPerHost`) has no room there for
   3.5 days.
2. The scan budget is bounded per site like the N1 budgets, so about 6 hosts in 3 sites (taking the part outside
   the reserve) plus about 16 more /24s (taking the reserve) can still exhaust it for a minute.
3. One source answering the link's size, at any time, stops a switch for the rest of that start: a liar can keep
   a download with a wrong link at the link's size, as it was before answer 3. The way out is the user's Restart
   Download (it now forgets that answer, see the table) or adding the link again.
4. Going back to the link's size deletes what was held under the size on trial. Blocks of the real file can pass
   the check under a false larger size (the left part of the tree is the same), so up to one trial's worth of real
   data (4 min of transfer) can be fetched and then deleted, once in the download's life. We do not keep those
   blocks: that would need the proof that each is the same leaf under both sizes, and it is bandwidth lost once.
5. A download saved in the middle of a trial and opened by a build without this code keeps the tried size (only
   users of this branch can have such a download).
6. No test runs real sources of two networks over the wire: the other network in these tests is the engine's
   fake source (Gnutella and HTTP), the ed3k side is either the real plugin or the engine's fake ed3k source.

| item | done | test (failing line) |
|---|---|---|
| The link's size kept | The download keeps the size (and the hashes) of its link or record beside the size in use, for its whole life and over a program restart (`Download::linkSize()`, `linkHashes()`; saved in the engine state as `linkSize`, `linkHashes`, with `sizeTried` and `linkConfirmed`) | sizeVotes "program restart": switched to Y, the program stops and starts, the download goes back to the link's size with the link's hashes (562 the size not saved; 564 the hashes not saved; 562 the trial not armed again) |
| Every answer is a vote | The ed3k source puts the size of every `FileStatus` it gets into `descriptor().extra["fileSize"]`, the download's size or another (`Ed3kSource::onStatus`; a key of that connection only: dropped in the source's constructor, never copied into the stored descriptor). The engine counts one vote per source (`Download::noteSize`). Another size Y is tried only when: at least 2 sources have Y; more than half of all sources that answered have Y (the ones with the link's size counted); no source ever had the link's size in this download's life (persisted); nothing of the file is held; no source of any network is ready, transferring or queued | sizeVotes "one for Y" (458), "no majority" 2 Y and 2 Z (461), "the link's size first" X then Y Y (466), "data held" (480), "a source in use" (495); linkWithAnotherSize "one source alone" (320), "a confirmer gone": a source answers the link's size and goes, then two liars (314; and 314 with the ed3k source counting only the sizes that differ) |
| Reversible until proven | While another size Y is in use and not proven, a source with the link's size brings the download back to the link's size; so does the end of the trial, `Tuning::sizeTrialMs` (4 min) after the switch, without a proof. Back at the link's size the download never takes another size again (`sizeTried`, persisted). Once Y is proven it stays | sizeVotes "back on the link's size" (503), "back after the trial" (500; 508 a second switch when the size was tried), "proven by the plugin" (526); linkWithAnotherSize "E honest after the switch" (391), "liars alone" (359), "a proven size stays" (348) |
| Proven means checked (review of 1107f1a) | Y is proven only when the ed3k plugin checked the file's final block under the root with Y (12.3): `Ed3kSource::descriptor()` carries `extra["sizeProven"] = size` once `FileValues::sizeProven` is set, which happens only after `verifyBlock` passed for the final block (received, or found on disk); the source that proved it tells the engine at once after passing the block on (`stateChanged`). The engine reads the key of `Net::Ed3k` slots only and for the size in use, and saves it (`sizeProven`). Data held is no proof | sizeVotes "held is no proof": a fake ed3k source (no plugin check) serves the end of a garbage file of Y, then the link's size: back (523); "proven by the plugin": stays at Y past the trial and over a program restart (526; 534 the proof not saved); linkWithAnotherSize "a proven size stays": the real plugin checks the final block of the real size, a source of the link's size and the trial change nothing (348 without the key; 348 the engine not reading it) |
| Other networks wait during a trial (review of 1107f1a) | The stricter half, built: while another size is on trial (not the link's, not proven) the engine opens no source of another network (`Download::slotUsable`). They were found by the link's hashes, which belong to the link's size, and nothing checks their data before the whole file is in; ed3k sources pass on checked blocks only. So nothing unchecked is ever held under a tried size. They are used again when the download is back at the link's size or the size is proven | sizeVotes "Gnutella on trial", "HTTP on trial" (experiment F: a source of the other network, connecting at the switch, with the end of a garbage file of Y: nothing taken from it, then back on the link's size answer) and their controls "Gnutella control", "HTTP control" (the right file: nothing taken during the trial, then back, then it completes from that source): 623 in "Gnutella on trial", "Gnutella control" and "HTTP on trial" with the rule taken out ("HTTP control" passes without it: an HTTP source whose length is not the download's is dropped for its size anyway) |
| Restart Download | The user's Restart Download always goes back to the link's size and hashes, clears the tried flag and (review of 1107f1a) forgets a source's answer of the link's size: the user asked for a fresh start; a source that answers the link's size again forbids the switch again | sizeVotes "Restart Download" (549 the size; 552 the tried flag), "Restart Download, a link-size answer" (544) |
| Only its own empty part file | Refused for: a torrent, a bundle (a multi-file torrent: `isBundle` is set from a torrent's file list only, so it is a torrent too; checked again on its own), a stream, a download without a root, a repair in place of a library file (`m_repairPath`), a finished file's row (`m_notOwned`), a download whose part file is not its own `<id>.part` / `<id>-xxxxxxxx.part` (Manually Resume, which uses the user's file in place), a download that is paused, finishing, being verified or moved. When the size changes, the engine removes the download's own part file only, never the paths of a repair or of a resumed file (`engine.cpp`, `restart`) | sizeVotes "repair in place": a finished file damaged in the library, verified, repaired in place, two sources vote Y: no switch and the file stays (587; 585 with the engine's own-part-only rule taken out too: the file is gone). "manually resumed" from an empty file of the user's, two votes for Y: no switch (603) and the file stays (602 with the own-part-only rule taken out too) |
| Checked again when it acts | `EngineHost::restartWithSize` asks `Download::sizeSwitchRefused()` again at the moment it acts: all of the above, the votes, nothing held, the file kind | sizeVotes "refused when it acts": Y, Y, then the link's size before the switch is made (469) |
| ed3k sources only | The engine reads "fileSize" only from a source whose slot is of `Net::Ed3k`: a slot's source is opened through `pluginFor(slot net)`, which gives only a plugin whose `net()` is that net (`engine.cpp`, `pluginFor`), so it is the ed3k plugin's source. Any other plugin's key is ignored | sizeVotes "another network": a Gnutella source (the engine's fake source of another plugin) with "fileSize" Y and one ed3k vote for Y: no switch (486); linkWithAnotherSize "another network": two liars and a Gnutella source of the right file: completes, no notice |
| Experiment E | A right link of 528,609 bytes, two sources claiming 786,449, two honest ones | linkWithAnotherSize "E liars first" (the honest answer 1.5 s later: there and back), "E honest first" (no switch), "E as fast", "E honest after the switch" (exactly there and back, 391): all complete with the link's size and the right bytes |
| A wrong link | Two honest sources of the real size, the link 1,000 bytes off | linkWithAnotherSize "the link is wrong": one notice, completes at their size, the root and the final block prove it (324 when no switch is made) |

**What two liars can do now**, and what the user sees. Before anything of the file is held, with no other source
answering the link's size and none working, two sources claiming Y (and no third answering) move the download to Y:
"'NAME': the link says X bytes, the sources that answered have Y bytes (2 of 2). It starts again with that size; what
it gets is checked against the file's hash. It goes back to the link's size if a source has that size or nothing
proves the other one within 4 min." Nothing held is lost (nothing was held); what comes under Y is deleted on the way back (leftover 4),
and the sources of other networks wait meanwhile. Under Y every block they send fails the root check, the final
block first. The download comes back to X when any source answers X (at once: the download's known sources are
asked again under Y right after the start, and an honest one answers X), with "'NAME': a source has the file at the
link's size, X bytes. It starts again with that size and keeps it.", or at the latest 4 min after the switch:
"'NAME': nothing proved Y bytes within 4 min. It starts again with the link's size, X bytes, and keeps it."
(If the download is paused or busy then, it goes back as soon as it can, looked at every minute.) **Worst case: a
delay of 4 min** plus the time of the two starts, once in the download's life; then it keeps X for good, the liars
are avoided at X for 4 h (the key is the root and the size), and it is found as before (the ed3k source search is by
the root only). This bound holds because a size on trial is proven only by the plugin's check of a final block under
the root, which a false size cannot pass, and nothing of another network is used during the trial (review of
1107f1a; before, a source of another network serving the end of a garbage file stopped the way back for good).

**Only reasoned, not tested**: the torrent, stream and bundle exclusions (a torrent's download has no ed3k sources);
that the engine takes the proof of `Net::Ed3k` slots only (no other network's source is opened during a trial, so
that check is a second guard and cannot be reached by a test), and only for the size in use (an ed3k source is opened
with the size in use and its `FileValues` are of that size, so it cannot say another: that mutation passes); that the
prover's `stateChanged` right after the final block is needed (taken out, the tests still pass: the source's next
state change carries the key as well); that a proof shown by another ed3k source of the same file (they share
`FileValues`) is as good as the prover's; the sizeVotes row "proven by the plugin" has a fake ed3k source say
`sizeProven` as the plugin would, the plugin's own check is in linkWithAnotherSize "a proven size stays";
the exclusions while paused, finishing, verified or moved; that the delay is not longer than 4 min plus the starts
when the trial ends while the program is stopped (the trial starts again with the program).

## Eighth fix round (our reviewer, after 0862668)
Our reviewer rejected 0862668: one High, two Medium and six Low points, and your answer 3 was still owed. All are
done here. Each test fails at the line in brackets with that fix taken out alone; every failing line in this section
and in the two after it was measured again on this tree.

| item | done | test (failing line) |
|---|---|---|
| H-1 High: records kept for the quota only were outside every bound (N2 below) | 10.8 says a file counts for a key and a site while a kept record of it has that publisher and site, and for at least `kind lifetime / 2` from its store time. So a record kept only for that quota (no body, words or signature) still **counts as a record**: in the node's records, its host's and its site's counts, and in the bytes at its reduced size (`RecordStore::toQuota`, `KindStore::expire`: the old size out, the reduced size in). Bounds and why: `maxRecords`, `maxPerHost` and `maxPerSite` count live and kept records alike, so short `expires` cannot recycle a host's room, and cheap keys do not help (the counts are per host and site, not per key); `maxBytes` counts every entry at its size. A renewal of a kept record is a live record for every limit: it replaces an entry that already counted, so it is count-neutral and is checked like any store. **Worst case in bytes**: the entries counted never exceed `maxBytes` plus one record (`toQuota` only lowers the bytes; every store is checked against it, the full-target replacement can pass it by one record). A router: 32 MiB (33,554,432 B) at most, in at most 40,000 entries (a kept keyword record counts about 1,000 B, so about 33,500 of them fill it). An index node: 1 GiB at most, in at most 1,000,000 entries. Not in that figure: the count tables per host and site (at most one key each per entry, under 300 B a key): up to 12 MB at a router and 300 MB at an index node, if every entry came from another host and site | router quotaHoldsNoBody: an expired keyword record counts 1 record at a reduced size, and still refuses another file (801, the reduced size; 799, counted). quotaOnlyRecordsAreBounded, the reviewer's experiment C (records with `expires` a few seconds ahead, a batch after each minute's expiry, 100 cycles; maxRecords = maxPerHost = maxPerSite = 500): never more than 500 held, records = files = kept, bytes counted (830, counted). quotaRenewalWithinTheHostLimit, experiment D (maxPerHost 10, 10 kept records renewed): 10 live records, not 20 (856, counted; 861, counted when it goes). kinds memberQuotaHeld: four expired MEMBER sets are 4 records, 224 B less each (1088, the reduced size; 1086, counted); kindQuotaCountsForTheHost, MEMBER, ALIAS and CLAIM (`overall()` is −1 for them): a host at maxPerHost whose records expired stores nothing more over five cycles until they go after 3.5 days (1057, counted) |
| M-1 Medium: BUSY without `retry_after` gave a single source up | The wait is no longer "no hash values": the 60 s no-values clock does not run while the source waits as told (`m_noValuesSince` stopped at the BUSY, the fail check skips a waiting source), and the source asks again by itself when the wait ends (`askValuesAgain`), the final part first if it is not proven. `retry_after` as 5.6 says: 60 s without one, any value up to 24 h, above 24 h read as 24 h. While it waits, `available()` does not offer the blocks whose values are missing, so the ranges asked for them go back to the engine as "range not available" (no fault), so other sources take them: a source that says "in hours" holds nothing up that others can do. **With one source only** the download waits and the user sees on the source "Hash values busy at this user, asks again in 2 min" (seconds below 120 s, minutes above). The count comes back: halved at a BUSY, doubled after each full answer, up to 32,000 | queue hashBusyWaitsAsTold, one source, the reviewer's experiment A: no `retry_after` (60 s), 3, 59, 60, 61 s and 2 h. The range goes back, the text is shown, nothing is offered while waiting, the source asks again after the wait and not before, first 8, 8, 10, 0 and count 4, 2, 2, 4 (2528, the clock; 2516, nothing offered and the range back; 2527, asks by itself; 2534, the count back up; 2521, up to 24 h; 2529, 60 s without one; 2527, the wait; 2533, the halving). hashBusyLongWaitHoldsNothing: one source says 2 h, the other serves the block (2558) |
| M-2 Medium: the scan budget had no site share and no reserve | The same shape as the other budgets after N1: a host 1,000,000 records looked at a minute (an index node 10,000,000), a site twice that, all hosts 8 times a host's; the last quarter of the overall budget is kept for light hosts (under a 64th of it this minute), one site taking at most a quarter of that reserve. The N3 row's figures, both: one host doing searches that each look at 300,000 records (100,000 files × 3) is refused after about **4** at a router (1,000,000 / 300,000, the 4th still admitted) and after about **34** at an index node | router scanBudgetSiteShare, the reviewer's experiment B (8 hosts of one /24 search until refused): at most 4 of their searches answered, and a search from another site is answered (1743). scanBudgetReserve: 4 sites of 2 hosts use three quarters, a light host of another site is still answered (1781). keywordScanBudget as before (1708) |
| Low 1: `msg_id` when all 256 are used | 4.4: "A sender SHOULD split each HANDSHAKE datagram ... MAY send it whole", and no `msg_id` is reused towards one address within 3 s. So when all 256 were used in the last 3 s, `MsgIds::pick` gives −1 and the message goes whole: nothing is reused and nothing waits | transport msgIdNotReusedWithin3s: the 257th pick within 3 s is −1 (34; 33, the guard). msgIdsOnTheWire: 160 dials to a raw socket, the split messages unmasked; at least 100, all `msg_id`s different (197 split measured). Fails with the id at `ed3k_quic.cpp` set to a constant (75) and with the reviewer's −1 (75) |
| Low 2: 9.2 per family; which addresses count | A new address counts in its family only: a new IPv4 address arms Address moved and starts the maintenance of the (IPv4) table within 5 min; a new IPv6 address does neither (OctoMX runs IPv4 only) but ends the 30 min marks, since 9.5 ends them on a change "in either family". Ignored, exactly: every address of an interface that is not up, not running, a loopback, or of Qt's type Virtual (tun/tap and the like) or Loopback; temporary (privacy) IPv6 addresses; and in every case loopback, unspecified and link-local addresses (169.254/16, fe80::/10) | router localAddressChangeIsASignal: a link-local change alone gives no signal and no maintenance; a new IPv6 address ends the marks but gives no IPv4 signal and no maintenance; a new IPv4 address gives both (2051, link-local; 2058, maintenance per family; 2051, the signal per family; 2066, no signal at all) |
| Low 3: N6, a host escapes the block with new node IDs | The spec says nothing about bad signatures. 10.3 leaves what a source address may send to the node: "Requests per minute accepted per source address and `kind`: local policy", and `BUSY` is "no room on this node, or the sender is over its request rate". So we may. Besides the 10 min block per host and node ID, a host whose stores failed the signature check 3 times in a minute, under any node IDs, has a 16th of a host's share of the checks for 10 min (at least 3 a minute): at a router 23 a minute instead of 375. The bound, plainly: such a host costs at most 23 checks a minute (an index node 234), whatever IDs it uses | router signatureChecksPerHost: after the bad signatures another node at that address is BUSY for its checks, the other host is not (1119, the host share; 1107, the block per node) |
| Low 4: a magnet with `xt=urn:btmh` only still merged the manifest's root | `btmh` counts as a torrent's like `btih` for this rule: the `ed3k:file` link in `xs` stays an opaque source. Ordinary links unchanged | network fileLinks: btmh with `xs` before and after `xt` gives no root, size or name (1085, btmh; 1076, btih) |
| Low 5: N5, the per-kind counter counted requests `admit()` refused | One line moved: the counter is read before and counted after `admit()` | router refusedTakesNoAnswer: 5 requests refused by `admit()` do not use up a per-kind limit of 3 (1848; 1842, the place given back) |
| Low 6: failing lines | every failing line in this section and in "Spec d674522" and "Third audit" was measured again by running the mutation on this tree (N6 and Hello were off before) | |
| Your answer 3 | Built here first as one retry with the most common size; our reviewer rejected that (two hostile sources could move a download with a correct link to a false size for good). Built again: see "Ninth fix round" | see there |

## Spec d674522
The branch now follows Protocol.md at d674522 (2026-12-10; `ed3k_version.h`), the one commit after 6609a35
(Protocol.md only, +11/−7; no vector, extension or proto change).

| § | Change at d674522 | Before | OctoMX |
|---|---|---|---|
| 10.7 | Corroboration: "equal `expires` or bytes; equal bytes for kinds with their own order"; "where §10.8 places records, by its rule 1" | equal `expires` or bytes for every kind | equal bytes for HEAD, HIDDEN, PART, GATE, NAME (`KindStore::corroborates`; your N7). Rule 1 was already what we did (your answer 2) |
| 10.8 | "(12 h *(initial)* for 24 h kinds)" dropped | a stale example | nothing to change: we hold `kind lifetime / 2` of each kind (3.5 d for the 7-day kinds), as you confirmed in answer 1 |
| 12.4 | The global cap SHOULD admit at least 32,000 values a minute | no floor | floor 32,000 for the overall cap and for a host's and a site's share (your H1) |
| 12.4 | `BUSY` for a hash limit SHOULD carry `retry_after`; a downloader SHOULD NOT repeat a refused request unchanged, asks that source again with a lower `count`, the rest from others | nothing said | both built: the uploader says when it would fit; our downloader asks that source again after `retry_after` (60 s without one) for half as many values, and other sources meanwhile |
| 16 (table) | Row "Hash exchange" gains "global cap per minute min 32,000" | | as above |

## Third audit (comment 7596836854)
Every row of your comment, in its order. Each test fails at the line in brackets with that fix taken out alone.

### Section 1: round-2 items you marked not fixed

| item | done | test (failing line) |
|---|---|---|
| r1: `Hello` timeout | 30 s from the end of the handshake (5.5), no longer 40 s from the dial: the timer starts when the connection is ready, or at once for an accepted one (ready already) | router helloWithin30sOfTheHandshake: the handshake completes 1.5 s after the dial; the close with PROTOCOL comes 30 s (scaled) after it (2015) |
| r1: `msg_id` guard | `MsgIds::pick`: a random `msg_id` not used towards that address in the last 3 s (4.4); one list per address, pruned | transport msgIdNotReusedWithin3s: 256 messages within 3 s to one address all differ; 3 s later they are free again (33) |
| r2: 9.2 local address change | `Kad::checkLocalAddresses`: the interface addresses are listed at most every 30 s; a new address in a family (not the first after none) is a local network signal: `Node::localSignal()` (Address moved armed) and the maintenance of every bucket and contact within 5 min | router localAddressChangeIsASignal: the first IPv4 and the first IPv6 address give no signal, a new IPv4 address does, and not before 30 s (2066); per family since the eighth fix round |
| r2: 10.2 per-bucket refresh | Each bucket no lookup touched for 60 min and its own random 0 to 60 min gets a lookup for a random ID in its range, one a maintenance tick. Every lookup marks its target's bucket. The 15 min self-lookups flipping bits 1 to 7 are gone; the first 4 lookups of 9.2 stay. Offline's end and a local signal make every bucket due within 5 min | router bucketRefresh: under 60 min nothing; past 60 min and the spread each bucket once, one a tick (2097) |
| links `sz` ≥ 2⁶³ | 13.2 makes a link valid up to 2⁶⁴ − 1. `ed3kSize` reads up to 2⁶⁴ − 1. A link of 2⁶³ or more is no longer read as invalid `sz`; it is refused with its own reason, "valid, but too large for this client" (sizes are signed 64-bit here; no file system holds 8 EiB). A magnet's `sz` of that size is ignored, not read as 0 | network fileLinks: 2⁶³ and 2⁶⁴ − 1 say "too large", 2⁶³ − 1 is valid, 2⁶⁴ is invalid `sz` (1093) |
| KEYWORD `size > 2⁶²` REJECTED | 10.7 bounds no size: `FileInfo.size` is any uint64, so the record is stored and answered. Our own search results skip a file of 2⁶³ or more (no download of it is possible here) | router sevenDayRecords: a record of 2⁶³ + 5 bytes is STORED (447) |
| §14.4 | not built, as stated: §14 is OPTIONAL | |

### Section 2: your answers

| answer | done |
|---|---|
| 1. kind lifetime / 2 | nothing to change: we hold `kind lifetime / 2` of the kind (3.5 days for the 7-day kinds), as you confirmed |
| 2. corroboration | already rule 1, as you confirmed; "equal bytes" for the kinds with their own order is built (N7 below) |
| 3. another size | built in the eighth fix round (first section) |

### Section 3: new findings

| finding | done | test (failing line) |
|---|---|---|
| H1 High: hash values refused behind an upload limit | **Uploader.** The overall cap stays a quarter of a minute's upload in values. Its floor is now 32,000, one full request (it was 8,000), as d674522 says. A host's and a site's shares (a quarter and a half of it) are floored at 32,000 too, not 4,096. So at the lowest upload limit the settings allow (10 KiB/s, 4,800 values by the quarter rule) a host's full request is answered whenever the minute has room. The overall cap can still be used up by others: then BUSY. A BUSY to a `HashRequest` now carries `retry_after`: the seconds to the next minute for the per-minute caps, or for the 24 h per node and file until enough of the day's count has left. **Downloader.** After BUSY it asks that source again no sooner than `retry_after` (60 s without one), for half as many values, from the first value of the part not in yet, and other sources meanwhile | queue hashValuesFullRequestAtEveryLimit: at 0 (none), 10, 11, 16, 32, 67, 100, 200, 267 and 1,000 KiB/s a 32,000-value request is admitted and its repeat within the minute waits 1 to 60 s (2474, overall floor; 2474, share floor). hashValuesPerMinute: the BUSY says 1 to 60 s (2414). The downloader's test is now hashBusyWaitsAsTold (eighth fix round, M-1): the halving (2533, the halving), the wait (2527, the wait). hashValuesFollowTheUploadLimit: 32,000 at 1 and 32 KiB/s |
| M1 Medium: the held-block budget idles a slot past 30 s | A source with a slot and nothing outstanding for 10 s may always ask one block, beyond the budget. The memory bound, stated honestly: held or asked blocks ≤ max(16, B₀) + 3·S, where B₀ is the blocks outstanding when the wait began (at most 16 a source, 12.2) and S the sources with a slot. That is one block a source every 10 s from the end of the 20 s wait to the 45 s, so 3. Corrected in REVIEW.md: the rows of rounds six and seven saying "its last block came after the 20 s" and "no slot is lost" did not hold for blocks in flight when the wait began | queue heldBudgetKeepsTheSlots, your example in both forms (2 partial sources with 8 outstanding, 4 with 4; a hostile fetcher keeps the hold to 45 s; the fake uploader's takeIdle): no slot is taken and each source goes on asking (2649). heldBlocksBounded now allows 16 + 3 × 2 for its two partial sources (18 measured) |
| M2 Medium: torrent magnets read with the wrong root | `parseMagnet` reads every `xs` after all `xt`. With `xt=urn:btih` an `ed3k:file` link in `xs` is the manifest's (torrent.md 7): it stays an opaque exact source and gives the file no root, size, eD2K hash or name. Without btih the old reading stays (the form we wrote before) | network fileLinks: xs before and after xt=urn:btih: no blake3, the size is `xl`'s, xs kept as given (1076) |
| N1 Medium: a few hosts exhaust the node-wide budgets | A reserve, not a split. The last quarter of the answers, of their bytes and of the signature checks is kept for light hosts: those under a 64th of the bound up to now this minute, one site taking at most a quarter of the reserve. Why not a split among the hosts active in the minute: what heavy hosts took early in the minute cannot be given back when a light one comes later; a reserve keeps room for them without tracking. Your arithmetic after it: hosts at their eighth fill three quarters (6 hosts, not 8); to shut out a light user too also takes the reserve, 16 light hosts in 4 more sites. Router defaults: 12,000 answers (reserve 3,000, a light host under 187), 4 MiB (reserve 1 MiB), 3,000 checks (reserve 750) | router reserveForLightHosts: 8 hosts in 4 sites each store 100 records and search until refused; at most 500 of 640 checks and answers go to them, and a host of a fifth site is still answered and its record checked (1682 answers; 1681 checks) |
| N2 Medium: records held only for the quota keep their whole body | A record kept only for 10.8 keeps its key, site, store time and root (its place) and nothing else: body, words and signature go, and it counted in no total of the node (records, bytes, host, site). **Changed in the eighth fix round (H-1)**: it counts again, as a record and at its reduced size. The KEYWORD store (`RecordStore::toQuota`) and the other kinds kept for the quota (MEMBER, ALIAS, CLAIM: `KindStore::expire`) alike | router quotaHoldsNoBody: an expired keyword record no longer counts in records or bytes, and its key's quota still refuses another file (800). kinds memberQuotaHeld: four expired MEMBER sets count 4 × 224 B less, and still refuse a fifth set (1088, the reduced size) |
| N3 Low-Medium: a keyword search scans the whole target | A cost budget: a keyword search pays for every record it looks at, matching or not. A host may have looked at 1,000,000 records a minute (an index node 10,000,000), all hosts 8 times that; beyond, Error{BUSY}. Measured with 100,000 files × 3 records under one word: one search that matches nothing takes 44.8 ms. 300 of them a minute from one host cost 13.4 s of CPU before; now an index node refuses the host after 34 (1.5 s; 12 s for all hosts together), a router after about 4 (its budget is a tenth). Eighth fix round, M-2: a site share and the light-host reserve added | router keywordScanBudget: past 50 records looked at, the host's third search is BUSY, another host's is answered (1708). keywordScanMeasured (run with MX_ED3K_SCAN_BENCH=1) gives the numbers above |
| N4: the BUSY answer past 600 requests has `responsible = false` | Error{BUSY} for every request of a host past its requests a minute, a Store too (the per-kind limit of 10.3 still answers BUSY per record in a responsible answer) | router answersAtTheLimits (1516); storeFloodSparesOthers and overLimitHostSparesOthers follow |
| N5: `admit()` takes a slot before the refusals | The bad-signature block and the per-kind search refusal now come before `admit()`. A request whose records are MALFORMED at step 3 (after `admit()`, the kinds parse there) gives its place back | router refusedTakesNoAnswer: a per-kind refusal and a MALFORMED MEMBER store count no answer (1842, the place given back) |
| N6: the bad-signature block is per IP address | per host and node ID: one bad signer behind a carrier NAT blocks only itself; what one address can cost stays bounded by its share of the checks | router signatureChecksPerHost: the block is for the host and node ID (1107); since the eighth fix round another node at that address is answered BUSY per record for a while, not refused whole |
| N7: corroboration on equal `expires` for kinds with their own order | equal bytes for HEAD, HIDDEN, PART, GATE, NAME (d674522) | kinds corroborationEveryKind: a HEAD of an equal `expires` and other bytes is OLDER (559) |
| L1: a resumed download over 1 GiB stalls when nobody has the final part's values | The final part's values come first only while a source with a slot has not said NOT_FOUND to that part, and for 30 s at most from the first wait (under the 60 s after which a source with no values is given up); then on under the tentative size (12.3). NOT_FOUND to a HashRequest now marks that part only, so a partial source is still asked for the parts it holds | queue finalPartValuesNowhere: both sources NOT_FOUND for the final part: the other part comes at once; one never answers: after 30 s; no source fails (1405) |
| L2: a late hash Error after the 30 s give-up | taken as that request's late answer: the stream and the slot stay | queue lateHashErrorKeepsTheStream: BUSY at 35 s, the source keeps its one stream (2590) |
| L3: unreadable / readable-again FileStatus too often and to queued peers | as 12.5 lists: at once to a peer with a range of that piece outstanding or being read (12.2); to another slot holder at most once per 5 min (the rest when the 5 min are over); to a queued peer with its 30 min ping | queue haveChangesAsTwelveFiveSays: the reader at once, another slot holder once and then only after 5 min, the queued peer nothing (1862) |
| L4: the first FileRequest sends an empty `have` | left out (absent: not told) | queue lateHashErrorKeepsTheStream: the first FileRequest has no `have` (2588) |
| L5: a BlockRequest for the block being sent, or a duplicate offset | MALFORMED, stream closed (12.2) | queue blockRequestNamesABlockOnce: the block being read, and one block twice in a request (1822) |
| Transport 1: losing handshakes not closed when one completes (4.6) | When one handshake of a dial completes, the dial closes its others still running (CLOSED), so they send no Hello and count in no budget | network dialClosesTheLosingHandshakes: T's direct address is silent, the relay's answer gives its real one; once that completes, no handshake is left running (313) |
| Transport 2a: a relay's `retry_after` kept per dial | kept on the node for (R, T) until it ends, pruned with the other marks; a later dial to T skips R until then | network relayBusyHoldsAcrossDials: BUSY with 600 s; tries 2 and 3 and the next dial (after the 30 min mark ended by a local address change) do not ask R again (340, the BUSY kept per dial; 333 not kept at all) |
| Transport 2b: `m_probeDialled` per try, a PROBE of an old nonce counted | a PROBE counts only with the nonce of the punch running (each relay asked is a punch with its own nonce), before the relay's answer or within 5 s after it; at most one PROBE source dialled per family and punch (9.5 step 4) | network probeWindowPerPunch: a foreign nonce, the punch's own nonce 6 s after the answer, and the first punch's nonce during the second are all ignored; one source dialled per family (369 window; 372 nonce of this punch) |
| Transport 3: the caller's 25 s cut punch try 3 short; an early end set no 30 min mark | A caller is answered at its own timeout, but a dial that is punching goes on until its tries are over, at most 120 s, and then marks T unreachable for 30 min. A later `reach()` for T joins it. Also: a local address change (9.2, built this round) now ends the 30 min marks too, as 9.5 "Address change" says | network punchTriesOutliveTheCaller: the caller gives up after 3 s, the three tries go on, T is marked (404). relayBusyHoldsAcrossDials: the mark ends with a local address change (336) |
| Transport 4: the accepting side's same-opener PING rule | **not done**, for a reason we ask you to accept: OpenSSL 3.5 has no call that sends a PING (or any ack-eliciting frame) on demand, and the only frame we could send, a STREAM frame, is a new exchange to the peer. What we do: of two connections of one opener the newer is used, and the old one is closed by the 5 s rule below as soon as no exchange is open on it; one holding a relay reservation or an open (queued) file stream stays, so does the new one. A live old connection is thus never cut, but the new one is not closed either while the old one is in use. We would build the rule as written once OpenSSL can ping, or a PING-carrying frame is allowed on an exchange | |
| Transport 5: the 5 s loser close on the accepting side | already built for both sides alike: every 2 s the node closes, with CLOSED, a connection that is not the one it uses with that peer (the lower opener ID wins; of one opener the newer), has no exchange open and has not been used for 5 s. Measured from its last use, not from when it lost: a loser that had been idle before it lost can go sooner than 5 s after losing, but only with no exchange open on it, so nothing the peer opened is lost. No new test: the rule is the maintenance step `second ? 5000 : 30000` | |
| Minor: `isxdigit(char)` on bytes ≥ 0x80 | `isxdigit(uchar(...))` | network fileLinks: an escape with a byte above 0x7F is invalid. No mutation proof: the undefined behaviour does not show on glibc |
| Minor: zstd blocks of 128 KiB under a smaller window | a block is at most min(window, 128 KiB) (RFC 8878 3.1.1.2.4), raw, RLE and compressed, and each block's output | vectors zstdVectors: an RLE block of 2,048 under a 1 KiB window is refused, 1,024 taken (292) |
| Minor: the QUIC 20 ms fallback poll can spin | the fallback timer doubles each further round without progress, 20 ms up to 1 s | only reasoned: no test makes a connection that keeps work nobody acts on |

### Our own reviewer's two leftovers on e2aded2

| item | done | test (failing line) |
|---|---|---|
| finalPartFirst resets the part size only on its last line | `cleanup()` resets it after every test | (a test-only change) |
| a source escapes its BadBlock by closing its stream between the proof and the next watch | the proof checks every other source's held blocks at once (`judgeOthers`); the prover's own right after | queue heldBlocksJudgedAtTheProof: a liar sent away right after the proof is still told and avoided (1444) |

### Not done in this round
- Answer 3 was not built in that round; it is now (first section).
- The same-opener PING rule (transport 4, above): not built, for the reason there.
- No mutation proof: `isxdigit` (undefined behaviour that does not show on glibc), the QUIC fallback poll (no test
  keeps work nobody acts on), the reviewer's `cleanup()` reset (test-only).

## Seventh fix round (our reviewer, after 3ad763a)
Our reviewer approved 3ad763a and found one Medium and three Low points, posted to you as known limits; all are
closed here. The authors' head was checked first: still 6609a35. Each test fails at the line in brackets with the
fix taken out alone.

| finding | done | test (failing line without the fix) |
|---|---|---|
| Medium: the hold ends at 30 s, not 45 s, when the only source serving block n−1 is an honest slow fetcher | Two changes. (1) The fetcher of block n−1 is not marked failed at 30 s while its block comes on course to finish within 60 s of the request. Progress means bytes of that block received; nothing else counts. On course means the share of the block received is at least the share of the 60 s gone, so an average of 4,369 B/s for a full 256 KiB block. A block that has not arrived whole by 60 s cannot be on course, so the role lasts 60 s at most. (2) Blocks stay held while any source, failed at it or not, still has block n−1 in flight (asked and not in), up to the same 45 s. Worst cases, as numbers: a partial source asks its first block at most 20 s + one watch period (2 s) + a round trip after the first wait of the download, so about 22 s. The hold lasts at most 45 s from that first wait, now whatever serves block n−1. A hostile fetcher that trickles keeps the role only by sending at least the course: 50 % of the block (128 KiB) by 30 s, 75 % (192 KiB) by 45 s. Then it is failed and another source fetches block n−1. It cannot make the hold last past 45 s. What it gains: the proof is delayed by up to 60 s while it trickles, and after the 45 s the held blocks are checked under the tentative size, the text's rule | queue slowFetcherHoldsTo45s, the reviewer's three runs (an honest fetcher holding block n−1 back, a partial liar with a corrupt block 0). Released at 25 s and at 33 s: only the liar is told and avoided, and the size is proven (33 s row, 1213). Never released: the liar is checked at 45 s under the tentative size, so the source of the values is avoided too, by the text's rule. tricklingFetcher: block n−1 sent over 120 s is off course; another full source fetches it at 30 s, and only the liar is blamed (1267, the minimum rate). Sent over 40 s it is on course: no other source fetches block n−1, the size is proven from it, and only the liar is blamed (1271) |
| Low 1: more than 16 blocks held at once (27 measured) | one budget per download: 16 blocks, held or asked, over all sources. A source with a slot that holds and asks none may take one block beyond it, so its slot is kept. The real bound is 15 + S blocks (S = the sources with a slot that ask), i.e. 4 MiB plus 256 KiB per further source; with the reviewer's setup it is exactly 16 + 7 | queue heldBudgetSourcesOneByOne: the reviewer's setup. One hostile holder; one partial source takes all 16 after the 20 s; seven more get their slots one by one, each takes exactly one block, 23 in all, and no slot is lost (wrong in general, third audit M1: a source whose blocks were all asked before the wait began could stay idle past the uploader's 30 s; fixed there) (1312 one budget, 1321 one block for a source that holds none). heldBlocksBounded now allows 15 + 2 for its two partial sources |
| Low 2: held blocks of a source whose stream ended | dropped when the stream ends (`endStream`), and they leave the budget at once. Why not judge them at the proof: the source's ranges went back to the engine when its stream ended, so a good block would not be delivered; a bad block that is never checked costs nobody anything (it never counts under the tentative size); and the memory and the budget are free at once | queue heldBlocksLeaveWithTheStream: a partial source holding 4 blocks is sent away for 1,800 s and holds none afterwards (1357) |
| Low 3: the over-1-GiB rule (`finalPartFirst`) had no test | a seam `Ed3kSource::setPartBlocksForTests` (default 4,096) replaces the five literals | queue finalPartFirst: parts of 4 blocks, a file of 12 blocks, block n−1 on disk. The final part's values (first = 8) are asked first and answered after 600 ms; until then the second source asks no part-0 values and no part-0 block. Then both finish and the size is proven from disk (1386) |

## Spec 6609a35
The branch now follows Protocol.md at 6609a35 (2026-12-10; `ed3k_version.h`), the three commits after 334c62b
(bba1edf, 7611934, 6609a35). We read the whole diff: Protocol.md, six extension documents, tests/vectors-v1.md, the
vector generator and docs/tribler-comparison.md (informative). None of the normative changes is in a part OctoMX
builds, so no code changed for them; only the commit in `ed3k_version.h` moved. None of them answers one of our
three open questions (the kind lifetime before 2026-12-20; corroboration against 10.8 rule 2; 12.3 "retries with
another size"), and none contradicts an earlier audit item.

| § (document) | Change at 6609a35 | Before | OctoMX |
|---|---|---|---|
| 10.8 Publisher | A dual-stack publisher judges each family's closest set apart: the record counts as stored only when it is stored in every family it ran the lookup in, else it is judged by the families that did not store it, and the other family is stored again too | one judgement over the closest set | not built: OctoMX's client uses IPv4 only (`ed3k_plugin.cpp`, "the only family this client uses"), so it runs one lookup per store and the one judgement is the per-family one |
| 16 (table) | New row: the values of the per-family `key-puzzle` anomaly trigger (ip-diversity.md 7.1) | none | not built: no key puzzle (below) |
| ip-diversity.md 7.1 (draft 0.3) | MAY: per-family routing-table density and churn thresholds (dense site ≥ 5, dense block ≥ 10, shares 40 % / 50 %, 64 churn hosts, store pressure 85 %, hysteresis) that switch on local key-puzzle enforcement for that family | none | not built: it applies only while `key-puzzle` is active in announce mode, which OctoMX does not build; the 2.1 table limits we build (1 / 10 / 20, the 1 h memory of removed host groups) are unchanged |
| key-puzzle.md 4, 6 (draft 0.2) | Enforcement per address family; local anomaly activation; the enforcement date MAY differ per family | one date, both families | not built: the key puzzle is reserved for a network upgrade, not in wire version 1 |
| name.md 6.x | The CSP for a visitor's part drops `'self'` from the fetch directives (`img-src data:; style-src 'unsafe-inline'`), since an opaque origin cannot match it | `img-src 'self' data:; media-src 'self'; style-src 'self' 'unsafe-inline'` | not built: OctoMX serves no name site (it stores `NAME` and `CLAIM` records as a router, unchanged) |
| proxy.md 3 | Non-resumable files a proxy may refuse: from 8 GiB (was 1 GiB) | 1 GiB | not built: OctoMX runs no hoster proxy (it stores `PROXY` records and checks their ads, unchanged) |
| proxy.md 4, 10 | `ProxyAsk.link`: `http` or `https` with that scheme's default port (was: the resolver's expected scheme) | expected scheme only | not built, as above |
| proxy.md 6.x | Seeding a whole blob as an ordinary source: initial on (was off) | off | not built, as above |
| usenet.md 3 | Article check: the CRC is optional (absent is no failure), `crc32` else `pcrc32` on a single-part article, multi-part only with `part=` or `total=` > 1, `=ybegin` field order, malformed `part=`/`total=` as absent | CRC required | not built: no Usenet client (OctoMX checks `ALIAS` records of usenet posts as a router only, unchanged) |
| hops.md 2.3, 2.4 (draft 0.3) | Path streams carry 1,024 B cells, chained wide-block encryption per hop (keyed BLAKE3, `k_h ‖ k_f ‖ k_s` per direction); replaces the ChaCha20 stream layers and the `k_ctrl` control records; a bad cell closes the path | stream XOR plus AEAD control records | not built: OctoMX builds no hop paths (it stores `ANON` and `GATE` records as a router, unchanged) |
| tests/vectors-v1.md, hop keys | `k_ctrl_out`/`k_ctrl_in`, the key streams and the control record are gone; cell keys and three chained cells are new | | not tested: hop cryptography is not built. Every vector our tests check is unchanged: none of the removed values occurs in tst_ed3k_vectors (checked mechanically), and the suite passes against 6609a35 unchanged except for the commit named in its comments |

Counts: 0 changes built with a test that fails without them, 0 built but not testable, 11 not built (9 normative
changes, the table row and the hop vectors).

## Sixth fix round (our reviewer, after b77c809)
Our reviewer approved b77c809 and found one Medium and three Low points; all are closed here. Each test fails at the
line in brackets with the fix taken out alone. This round replaces the last step of the fifth round's R2 rule ("after
the 20 s, blocks are checked under the tentative size").

Corrected in the seventh fix round: two statements in the Medium row below were wrong. The 45 s held only with
two or more sources serving block n−1. With an honest slow fetcher as the only one, marking it failed at 30 s ended
the hold at once. The memory bound was not max(16, sources with a slot): each share was computed when its source
asked, and blocks already held stayed when later sources made the shares smaller (27 blocks measured with sources
arriving one by one). See "Seventh fix round".

| finding | done | test (failing line without the fix) |
|---|---|---|
| Medium: after the 20 s a slow honest fetcher no longer protects the source of the values (12.3 allows it) | After the 20 s wait, while some source can still serve block n−1 (a slot, a stream, ranges asked, not failed at it), blocks are fetched, so every slot has a range outstanding, but they are held unchecked until the size is proven. Then they are checked, so a bad block counts against its sender alone: it gets BadBlock and is not used for 4 h, and the values and their source stay. The fetcher's own block n−1 is never held. Bound in time: 45 s from the first wait of the download (as stated here only with two or more sources serving block n−1; corrected in the seventh round). Bound in memory: 16 blocks (4 MiB) per download, asked ones included, shared equally by the sources with a slot, at least one each, so in all at most max(16, sources with a slot) (wrong as stated: 27 measured; one budget since the seventh round). Why 16: it is one window of one source (16 blocks outstanding). That is enough to keep the slots busy for the 25 s between the end of the wait and the 45 s, and small next to the 4 MiB pieces held for every download anyway. A source whose share is full asks nothing until then: its last block came after the 20 s, so it is idle less than 25 s + 2 s, under the uploader's 30 s, and its slot is kept (wrong, third audit M1: its last block may have been asked before the wait began and come early in it; since then an idle source asks one block after 10 s). The tentative-size rule of 12.3 applies only when no source can serve block n−1 any more (at once) or after the 45 s: then the held blocks are checked under the tentative size. Worst case against hostile holders with slots that never send block n−1, whether they rotate every 30 s or keep coming: 45 s from the first wait and max(16, sources with a slot) × 256 KiB of memory for that download (both corrected in the seventh round); after that it proceeds by the text's rule | queue slowHonestFetcherProtectsTheValues, the reviewer's E2: the honest full source sends its final block late, and the hostile partial source is asked block 0 after the 20 s and sends it corrupt. It is held, then the hostile source alone is told and avoided, and the honest one is not (1068). hostileHoldersNeverSend: two hostile holders with slots never send block n−1. The honest partial source's blocks come at the 45 s (1123), or at once when the hostile holders leave (1122), and its slot is kept. heldBlocksBounded: two hostile holders and two partial sources asked 16 blocks each; at most 16 are asked or held together before the 45 s, each source gets its share, and no slot is lost (1167) |
| L1: the fetcher stays the fetcher when its stream ends normally | a fetcher that no longer serves block n−1 counts as gone: it lost its slot, was sent away (comeBackAfter, its stream ended), or has nothing asked. Another source fetches block n−1 at its next turn (2 s), not after 30 s. That one check covers every way out, so `leaveFinal()` stays in `fail()` and the destructor only | queue fetcherLosesItsSlot: the fetcher's slot is taken back, once staying queued and once sent away for 1,800 s; the other source fetches block n−1, then its block (1200 both) |
| L2: the two `diskProof()` calls not pinned one by one | the call in `askMore` was redundant and is gone. Every block is checked in `takeBlock`, and the disk proof at its top runs before that check. Nothing else needs the proof earlier: with block n−1 on disk nobody waits for it and nothing is fetched for it, and the last part's values come first (L3) | queue resumedWithPartialSources (1031) and finalBlockOnDisk (1251) with the remaining call taken out |
| L3: resumed download over 1 GiB with block n−1 on disk | while the size is not proven and block n−1 is on disk, no block outside the final part is asked, nor its values, before the final part's values are in. Those values are asked first by any source with a slot (one at a time, another after 10 s). The disk proof then runs before the first block is checked | not tested: a file of more than 4,096 blocks needs the fake uploader's copy of the file and the downloader's buffer in memory (2 GiB). Under 1 GiB the final part is the only part, so the rule changes nothing there, and the resumed tests above show it does not get in the way |

## Fifth fix round (our reviewer, after 6c6a95b)
The authors' head was checked first: still 334c62b. Both medium findings were posted to you as known faults. Each
fix below has a test and a mutation proof (the fix taken out alone, the test rebuilt, the one function run: it
failed at the line in brackets). The three questions we posted to you (the kind lifetime before 2026-12-20,
corroboration against rule 2, "another size") wait for your answer; nothing here depends on them. Our reviewer
rejected the first form of R2 (on b9c4f12): a queued full source held partial sources back with no time limit. The
R2 row below describes the rule as it now is.

| finding | done | test (failing line without the fix) |
|---|---|---|
| T (medium) lost wakeup in the QUIC read path | the explanation of the fourth round was wrong: it was not the unpaced fake uploader. A pump calls `SSL_handle_events`, reads and writes the streams, then calls `SSL_handle_events` again to send what they wrote; that second call also takes in datagrams. Data it takes in is acknowledged but no stream reads it, the inbox is empty so nothing schedules a pump, and OpenSSL's next deadline can be half the idle timeout away (about 15 s). The receiver's credit grows only when it reads, so the sender waits too. Any sender can meet it. Fixed as a rule: after the last call of a pump that can take in data, `SSL_poll` (without handling events) asks whether anything is left that no stream acted on: an incoming stream, readable data or an end on a stream that reads, room or an error on a stream with bytes waiting to be written. If so, the next pump runs at once. A pump that found work left and did none 3 times in a row falls back to a 20 ms timer, so nothing spins. The other places that take in data already schedule a pump (a datagram for a dialled connection, the listener of a flow for all its connections); new streams are covered by the incoming-stream check | transport lateDatagrams: a seam (`QuicEndpoint::setLateForTests`) hands every datagram of a ready connection to OpenSSL only in the last `SSL_handle_events` of a pump, so the order is forced every time. 7 transfers of 1 KB to 3 MiB, written in 128 KiB pieces with pauses, each must finish within 3 s. Rows: receiver late, sender late, both late (187 the rule, 187 new streams, 187 readable); queue lateHashAnswer is back to 3 blocks, and also runs 4 and 8 (1606) |
| T, failure rate | before: lateHashAnswer failed 4 of 4 (each transfer waited out OpenSSL's deadline); lateDatagrams "receiver late" failed 3 of 3 and "both late" 3 of 3 (2 of the 7 transfers took about 15 s each). After: lateHashAnswer passed 4 of 4, lateDatagrams passed every run | |
| T, write side | the same pattern exists in principle: acknowledgements or credit that arrive in the last `SSL_handle_events` free room while bytes wait outside OpenSSL. The rule covers it (room on a stream with bytes waiting counts as work left). It could not be made to stall: every datagram that arrives schedules a pump, and OpenSSL keeps a loss timer while sent data is unacknowledged, so a pump always follows. With the seam on the sender (sender late, including single writes of 9 to 20 MiB) the old code never stalled, so the write check has no mutation proof (the mutation passed) | |
| R2 (medium) 12.3, sources without the final block (rule as reworked after the reviewer's High finding on b9c4f12) | Before the size is proven, a source waits only while another source can serve block n−1 right now. Such a source has a slot, an open stream and ranges the engine asked of it, holds block n−1 by its `have`, and has not already been the fetcher of block n−1 for 30 s without bringing it. A queued source, one sent away (comeBackAfter), one with no slot or nothing asked holds nobody back. The wait is bounded per download: at most 20 s after the first time any source with a slot was held back. Neither new holders, nor a change of fetcher, nor fresh node IDs restart it; it starts again only when the program restarts. After that, blocks come under the tentative size as 12.3 allows. A bad block then drops the values and avoids its sender and the sources of the values for 4 h, as the text says. Why 20 s: 12.5 takes away a slot with no range outstanding after 30 s, and a HashRequest or a FileStatus is not a range. So a held source must ask a block well before 30 s from its slot; 20 s plus the 2 s watch and a round trip leave about 8 s. It also covers an honest holder fetching its values (up to 128 KiB) and the final block (256 KiB) at about 20 KB/s. Worst case for a partial source with a slot, with hostile holders that have slots and keep appearing, rotating every 30 s or leaving and coming back with new IDs: its first BlockRequest goes out 20 s + one watch period (2 s) + one round trip after the first hold, so about 22 s, under the 30 s. While held, it keeps its slot that way and is not idle: when nobody else has asked them in the last 10 s, it asks the values of the final part, which any source may give since they are checked against the root. A resumed download with block n−1 on disk holds nobody back at all: the values from any source, and with them the disk copy, prove the size before any block is checked. What an attacker still gains: with slots it can delay a download's first blocks by 20 s, once per download. If no honest holder of block n−1 has a slot, or after the 20 s, a hostile partial source can send a bad block before the proof, and then the honest sources of the values are not used for this file for 4 h. That is the text's own rule. It costs the attacker that node ID for this file for 4 h, and it needs a slot at that downloader within the window | queue noFullSource: the reviewer's case. A full source queued at rank 3 stays connected, and the partial sources with slots are asked at once (in under 5 s; before: never). The partial source's slot is not taken back (875; the mutation counts a queued source with no ranges asked as a holder). hostileHolderHoldsBackAtMost20s: a full source with a slot never sends its block or its values. The partial source asks the values meanwhile (909) and block 0 after 20 s (between 18 and 27 s), and keeps its slot past the uploader's 30 s (910). failedFetcherHoldsNothing: a fetcher without its block after 30 s holds a later partial source back only until then (945). hostileHoldersKeepAppearing: a new hostile holder with a slot every 3 s, the old one goes, and the fetcher changes each time. The partial source is still asked by 29 s (988). resumedWithPartialSources: block n−1 on disk, partial sources only, then with a hostile holder that has a slot. The size is proven from the partial source's values in under 15 s, and nothing is fetched for it (1034, 1031). partialSourceWaitsForTheProof, the earlier R2 case (hostile partial source, honest full source with its final block held back), still holds within the bound (829) |
| one source fetches block n−1 | until the proof, one source that can serve block n−1 fetches it at a time. Another takes over when that source goes, loses its slot, or has not brought it in 30 s; such a source then counts as failed at it and holds nobody back any more. The values of the final part are asked at the same time, from any source with a slot (one at a time, another after 10 s), so the final block no longer waits a round trip for them | queue oneSourceFetchesTheFinalBlock (1059); badFirstBlockSparesHonestSources now has the honest source take over after the liar's bad final block |
| `FileValues.lastBlock` never freed | freed when the engine takes it; while kept it counts in the cache's size (its bytes as values of 32 B) | queue partialSourceWaitsForTheProof (846) |
| sizeProven lost over a restart | a resumed download uses what is verified on disk: the library's partial ranges of the download (`partialRanges`, `read`). When block n−1 is there, nothing is fetched for it and nobody waits for it. Its values come from any source, and with them the disk copy proves the size before any block is checked; if it does not pass, the block is fetched as if not there | queue finalBlockOnDisk (1085); resumedWithPartialSources (1031, above) |
| block n−1 fetched by every source at once | one at a time (above) | (above) |
| T leftovers (reviewer, on b9c4f12) | before the connection is ready, the last call of a pump is now `SSL_do_handshake` itself (its event handling is no longer followed by another `SSL_handle_events`), so data that completes the handshake is seen in the same call and no pump is missed. Reasoned only: the seam cannot force that order (the order no longer exists). `setLateForTests` is documented in the header as for ready connections only (before, the datagrams held are never handed on) | (reasoned) |
| files over 1 GiB | the values of the last part (4096 blocks, 1 GiB) are asked before those of the first part, so the first data block of a streaming download waits for one more round trip and one HashAnswer: up to 4096 × 32 B = 128 KiB with its proof, about 0.15 s at 1 MB/s plus the round trip. Both cannot be asked in the same turn: 12.4 says a `HashRequest` is sent "one at a time". Not changed | |
| `(maxQueue − 1) / 2` = 0 for a queue of 1 or 2 | at least 1 | queue entriesPerHostAndSite (1844) |
| low upload limit: one host takes the whole overall cap | a host takes at most a quarter and a site at most half of the overall hash value cap, never below 4,096 (one `HashRequest` of 1 GiB of file, which our downloader asks) | queue hashValuesPerMinute (1890) |
| `Exchange::m_markEnds` never pruned | ends are dropped once acknowledged (when frames are held or written, and at each barrier check); a dropped mark reads as acknowledged | queue barrierBehindABlock (1979) |
| 12.1 DENIED for any bytes behind the FileRequest | the text: "While a `HashRequest` is unanswered on the stream, an uploader closing the stream with a file-level error MUST answer the pending `HashRequest` first or close with `DENIED`/`MALFORMED` (never bare `NOT_FOUND`/`BUSY`)". It does not allow DENIED in other cases, so now DENIED is sent only when a `HashRequest` has arrived behind the FileRequest. Other frames behind it leave NOT_FOUND or BUSY | queue closingErrorWithAHashRequest: a HashRequest behind it gives DENIED, a BlockRequest behind it gives NOT_FOUND (1766) |

## Fourth fix round (our reviewer, after 6c90917)
The authors' head was checked first: still 334c62b, nothing to follow. Each finding below was posted to you as a
known fault; each now has a fix, a test, and a mutation proof (the fix taken out alone, the test rebuilt, the one
function run: it failed at the line in brackets).

| finding | done | test (failing line without the fix) |
|---|---|---|
| 1 (medium) 12.2 barrier when a turn ends inside a Block | while a Block payload is going out, the `FileStatus` that takes the slot waits in the exchange's held frames behind the rest of the Block; the barrier offset was the stream's written count when it was queued, so before the `FileStatus`. Now the held `FileStatus` gets a mark, and the barrier is the stream offset where it is really written (when the held frames go out); until then every `FileRequest` counts as crossing it | queue barrierBehindABlock: a 256 KiB Block paced at 4 KiB, the turn ends mid-block, a `have` update and a `BlockRequest` cross the `FileStatus`, real stream offsets (1660) |
| 2 (medium) 12.3 only the final block proves the size | the download asks the hash values of the part holding block n−1 and then block n−1 before any other block, so the window in which a bad block counts against nobody is the time of one value answer and one block. The verified final block is kept (one copy per root) and handed to the engine when it asks for it. No change outside src/net/ed3k: the engine's order is untouched; the ed3k source only holds its other blocks back until the final one is in | queue hostileEarlyBlockCountsAgainstItsSender: a source that sends a corrupt block 0 early is asked block n−1 first, so its bad block 0 comes after the size is proved: it is avoided and told (`BadBlock`), the value source is not (799); core engineDownloadsByRoot: the kept final block reaches the engine (159) |
| 2, "retries with another size" | does not apply as written: OctoMX sizes a download once, from the link or record (the size 12.3 prefers), and a source whose `FileStatus.size` differs is not used ("Different size"). So there is no other size to retry: after a failed final block, the values are dropped and fetched again from sources not excluded, under the same size. A source with another size is never mixed in | (the existing 12.3 tests: badFirstBlockSparesHonestSources, wrongDataIsNeverDelivered) |
| 3 10.7 corroboration | as the text, for every kind: a direct `Store` of a record matching one held from a `Store` with `signer` (same publisher, and equal `expires` or equal bytes) is `STORED`: the held record stays and takes this `Store`'s host and site (under the per-host and per-site limits), so the third party's host no longer holds it. One a target (`HEAD`, `HIDDEN`, `GATE`, `NAME`), one a publisher key (`NOTE`, `PART`, `ANON`), the shared kinds (`MEMBER`, `ALIAS`, `CLAIM`), `KEYWORD`. Records stored from a connection (`SOURCE`, `LIVE`, `SUB`, `FRIEND`, `PROXY`, `SVC`) have no `signer` | kinds corroborationEveryKind (552 one a target, 559 one a publisher); router storeRules (688, `KEYWORD` with equal `expires` and another name) |
| 4 "kind lifetime / 2" | the kind's lifetime of the table, 7 days for `KEYWORD`, `MEMBER`, `ALIAS`, `CLAIM`, both for the short-`expires` guard and for how long a file counts for its key and site. The text, read again: 10.3 "Storing nodes accept 7 days at once; publishers sign 24 h until 2026-12-20 00:00 UTC, 7 days from then"; 10.8 rule 2 "not shorter than `min(existing remaining lifetime, kind lifetime / 2)`"; 10.8 "for at least `kind lifetime / 2` (12 h *(initial)* for 24 h kinds) from its store time"; the table: "Record lifetimes: ... keyword, note, member and alias and claim ... 7 days". We read "24 h kinds" as kinds whose lifetime is 24 h, of which the table has none now. Question to you: if the signed 24 h until 2026-12-20 is what is meant, the 12 h are back for 11 days | kinds memberQuotaHeld (1061 guard, 1029 quota); router storeRules (725 guard, 710 quota) |
| 5 expired files held for the quota | count for their key and site only: not toward the files of a level (`FULL`) nor toward `load`; for the shared kinds not toward the groups of a target | router heldForQuotaOnly (768 `FULL`, 767 `load`); kinds memberQuotaHeld (1060 groups) |
| 6 routing requests per site at an index node | ×10 like the node's other bounds: 24,000 a minute at the default 600 a host, so the leaves behind one carrier NAT are answered | router routingSiteBound (1672) |
| 7 the site bound counted refused requests | only requests the host and site bounds let in are counted | router routingSiteBound (1669) |
| 8 hash values over all hosts | 12.4 gives 64,000 per host and 256,000 per site and calls the overall one "a local global cap", so it is ours to set. With an upload limit it follows that limit: a quarter of a minute's upload in 32-byte values, at least 8,000 and at most 2,000,000 a minute; without one, 2,000,000 | queue hashValuesFollowTheUploadLimit (1597) |
| 9 queue size against 64 a site | 12.5 bounds the entries per host (16) and per site (64) and says nothing of the queue's size, which is local. So one site now holds less than half the queue: min(64, (queue − 1) / 2), 49 of 100 | queue entriesPerHostAndSite (1540) |
| 10 9.5 a running dial and the relay's answer | built: one handshake per address; a dial to the answer's address already running starts again when the answer arrives, only while no packet came from T on it (a progressing handshake is never cut) | network dialRestartsOnTheAnswer: T's address silent, the relay answers with it (281) |
| 10 9.2 address moved, symmetric | built: for a `symmetric` node (ports vary) 3 newest reports after a local signal that agree on the address, whatever the ports, move it | network addressMoved (748) |
| 10 9.3 initial reach tests before relays (SHOULD) | built for relays: a node starting as `unknown` takes no relay before its first reach test is over, at most 60 s after the start (a node no one can test still gets relays). Broad lookups are not held: the first lookups are what give it the connections a test is asked over | network relaysAfterTheFirstTest (295; 297 the 60 s) |
| 10 `FileRequest.done` | takes effect when it arrives: slot released without hold, entry dropped, not at the stream's end | queue doneReleasesAtOnce (1427) |

**Read for the first time (11).** Against 334c62b:

| § (document) | Text | OctoMX | Now (test) |
|---|---|---|---|
| bootstrap.md 1, 3 | Fetched node lists: auto-fetch under 10 contacts, at most every 6 h; HTTPS only with the http-source.md §5 address checks, 15 s and 30 s, 3 redirects | [ed3k-12] fetched from the sources the user accepted, see "ed3k-12" above (redirects on the same host only) | yes |
| bootstrap.md 4 | One entry per host address, 2 a site and 8 a block, 50 a list; at most half the dials from one list while a second is expected | already so for one list; OctoMX has no second list in flight | unchanged |
| bootstrap.md 4.1 | Rejoin of an emptied table: 5 min after it was first seen empty, then 15 min doubling up to 6 h while it stays empty; reset at 10 contacts | the seeds every minute while empty | as the text (network rejoinBackoff 326, 331); before the table ever held a contact the seeds are still tried every minute (no fetch stands behind them) |
| service.md | unchanged at 334c62b; required of every `ROUTER`: storing `SVC` | stored with the 5.1 checks and the `PROXY` limits | unchanged |
| 6.4 | the identity key in a key agreement: strict key check, y ≠ ±1, no all-zero shared key | OctoMX converts no identity key (the extensions that do are not built) | does not apply |
| 10.1 | Thai, Lao, Khmer, Myanmar digits are code points of the pairs; the extension after Cf removal; invalid UTF-8 on the wire refused, in local names replaced by U+FFFD; 40 keywords after dropping 2-byte ones | already so: Nd is a word character inside the unspaced ranges; the extension is taken from the normalised name; `PbReader::str` refuses invalid UTF-8; names come in as QString (U+FFFD); `publishKeywords` | unchanged (vectors words) |
| 10.3 | Query bounds inclusive; duration or bitrate 0 fails a minimum above 0; target from the longest word of 3 bytes or more, the first if equally long | already so | unchanged |
| 10.4 Declined stores | MAY ask up to 4 further nodes; a batch uses them | not built (MAY): stores go to the closest set | does not apply |
| keyword-load.md 3 | placed: half of the closest set; full: more than half `FULL`; `REJECTED` stays in the count; stay: again in 10 min or at the next refresh | levels only at the index node, one node: `STORED`/`OLDER` places, `FULL` moves down, the rest stay; Kad at level 0, settled as the text says | unchanged |
| keyword-load.md 4 | popularity: lower median over the closest set, 2 nodes above 1, the shallowest level with a quorum | OctoMX shows no popularity from `sites` | does not apply |
| 12.1 | a stream closed with a file-level error while a `HashRequest` is unanswered: answer it first or `DENIED`/`MALFORMED`, never a bare `NOT_FOUND`/`BUSY` | `NOT_FOUND` when the file was no longer shared; `NOT_FOUND`/`BUSY` to a `FileRequest` with a `HashRequest` behind it | `DENIED` in both (queue closingErrorWithAHashRequest 1458, 1480) |

**Found on the way (transport).** With 3 blocks the test lateHashAnswer stalled. The explanation given here in this
round (only the unpaced fake uploader) was wrong: it was a lost wakeup in the QUIC read path that any sender can meet,
fixed in the fifth fix round (T), where the test is back to 3 blocks.

## Spec 334c62b
The branch now follows Protocol.md at 334c62b (2026-12-10; `ed3k_version.h`), the extension documents and the
vectors of that commit. Nothing in the move is big for OctoMX: the changes that would not talk to a node of the
commit before are in parts OctoMX does not build as a client (hop crypto, multi-author cosignatures, the
hidden-head nonce, rooms, subscriptions, the gateway); of the core, `FileRequest.done` is an optional field with a
fallback, and the rest are stricter checks of wrong input or local rules.

What changed, what OctoMX did, and what it does now (the test in brackets; each change failed its test with the
change taken out again, the list is at the end of this section):

| § (document) | Change at 334c62b | OctoMX before | Now (test) |
|---|---|---|---|
| 4.2 | The peer's raw key in the handshake MUST pass the strict Ed25519 check (canonical point, not of small order) | length only | checked in the TLS verify callback and again when taken (vectors rejectedSignatures) |
| 4.3 | Fragments are reassembled per flow (`obf_id`, `dir`), not per source address | per source address and message id | per flow; the cap per source address stays (transport) |
| 4.3 | Demux step 1: only outbound flows; several sharing an address are each tried | already so (one flow per address and direction) | unchanged |
| 4.4 | A receiver MAY keep a replay cache against active probes | none | not done (MAY) |
| 4.3 | A QUIC stateless reset sent in `DATA` SHOULD be at most 64 bytes | built by OpenSSL | unchanged: OpenSSL 3.5 builds it, the application cannot size it |
| 4.6 | Same opener twice: the accepting side probes the old connection with a QUIC PING and keeps it when it answers within 5 s | the newer is used; the old one closes once it has no exchange for 5 s | unchanged: OpenSSL 3.5 has no PING on demand (Gaps); a live old connection only arises from a peer that breaks the MUST NOT |
| 4.6 | Dial race: the opener closes the losing duplicate with `CLOSED` at once | closed after 5 s without exchanges | closed at once (router dialRaceClosesTheLater) |
| 4.1 | A wrong node ID SHOULD abort inside TLS | `WRONG_PEER` after the handshake | unchanged (the text allows it) |
| 5 | More than 8 `Error{MALFORMED}` a minute answered on one connection: close it with `PROTOCOL` | none | done (router malformedCloses) |
| 5.3 | zstd: a frame content size over 1 MiB is refused, nothing allocated from it | already so | unchanged |
| 8.2 | New IPv6 ranges that are not global: 2001:20::/28, 2001:30::/28; `fe80::/10` never in a wire endpoint | not listed | refused (vectors addresses) |
| 9.2 | `open` stays until a later test ends it (two tests in a row asked, no `PROBE`) | worked out again at every test | kept (network openStaysOpen) |
| 9.2 | "Retention while quiet": the endpoint adopted last stays when its reports age out | dropped after 60 min | kept until another leads, offline, or moved after a signal (network quietKeepsEndpoint) |
| 9.2 | "Address moved" after a local signal: the 3 newest reports all after the signal | any 3 newest | after the signal (network addressMoved) |
| 9.2 | An `open` node's test with a prober asked and no `PROBE`: the second test after 5 min | 1 min | 5 min (router failedReachTestComesBackSoon) |
| 9.3 | `ReachTest` with only one of `target_ep` and `nonce`: `Error{MALFORMED}` | handled as a forward | `MALFORMED` before anything else (router reachTestHalfTarget) |
| 9.3 | B: at most 4 tests a minute per forwarder A host | 20, our own review's bound | 4 as the text; plus 15 per asking site (brief item 4) (router proberFlood, proberAskingSiteBound) |
| 9.4 | A `Reserve` on a second connection from the same peer is checked against every limit; at least 6 per block | the second connection skipped all limits | only the room of its own slot is not counted again; max(6, slots/2) per block (router relayLimitsOnEveryConnection) |
| 9.4 | A relay is listed only after its `Hello` showed `nat = 1` | any `RELAY` | `nat = 1` required (no test: OctoMX nodes never send `RELAY` without `nat = 1`) |
| 9.5 | A punch try asks every listed relay in turn, a new nonce each; at most 1 `PROBE` source dialled per punch | the first relay only; every `PROBE` source | as the text (network holePunching, with a relay that declines) |
| 10.2 | A contact that dialled in is verified by an outbound dial before it is inserted | inserted from the inbound `Hello` | verified by our own dial (router routingTable) |
| 10.2 | Refresh only over outbound connections, each contact after a random 0 to 60 min spread | inbound counted, no spread | outbound, spread (router refreshSpread) |
| 10.2, ip-diversity 2.1 | Contacts trimmed by re-bucketing after an own address change get no 1 h block | blocked 1 h | not blocked (router routingTable) |
| 10.4, ip-diversity 2.2 | The closest set holds only `ROUTER` nodes with `nat = 1` that answered `responsible`; limits per address family | any node that answered | filtered (router closestSetOfRouters); one family (IPv4 only) |
| 10.4 | Routing ID of a symmetric leaf: last adopted endpoint, then the first observed | already so | unchanged |
| 10.4 | Storing many source records: `want = 0`, entry 0 of `results` ignored, nothing more than 2 h fresh | already so | unchanged |
| 10.4 | Store times not persisted: first deadlines spread over the first 4 h, no burst at start | all due at once | spread (network startSpread); store times are not persisted (records are not kept over a restart) |
| 10.3 | An unknown `StoreResult` reads as `REJECTED` | read as its number | `REJECTED` (router answersOfARouter) |
| 10.3 | `SOURCE`: a record of a wrong byte length, or from an observed address that is not acceptable, is `REJECTED` per record | the whole request `MALFORMED` | per record (router answersOfARouter, answersAtTheLimits) |
| 10.3 | A renewal that leaves out `http`, `links` or `file_names` keeps the stored ones | the name replaced by the empty one | kept (router storeRules); OctoMX stores only the name of these |
| 10.7 | The 1 KiB of a signed record holds on the wire too, `key` not counted | written form only | both (kinds signedSizeOnTheWire) |
| 10.7 | The record held from a `Store` with `signer`, later in a direct `Store`: `STORED`, its site counted | `OLDER` | as the text (router storeRules, kinds memberRules) |
| 10.8 (alias, file-set, name) | 3 kept per file, set, claim tuple or zone by `H("ed3k v1 keep", salt ‖ target ‖ group ‖ site)`, lowest kept; a shorter time left than min(victim's, lifetime/2) never takes a place; a record not kept still `STORED`, its site counted; with `signer` a would-be replacement `REJECTED` | the least fresh gave its place | as the text for `KEYWORD`, `MEMBER`, `ALIAS`, `CLAIM`; limits checked also for a record not kept (router storeRules, kinds memberRules) |
| 10.8 | A file counts for its key and site at least lifetime/2 from its store, also when it expired | until it expired | kept that long, not answered (router storeRules, kinds memberQuotaHeld) |
| 7.1 | A file of size 0 only with the root of no bytes | any root | records and links refused otherwise (router storeRules, network fileLinks) |
| 10.1 | Words: Thai digits, the extension after Cf removal, invalid UTF-8 replaced, 40 keywords at most | already so | vector row "joiner in ext" added (vectors) |
| 10.3 | Query `ext`/`exts`, inclusive bounds; `spill` "strictly less" | already so | unchanged |
| 12.2 | After the `FileStatus` that took the slot, only a `FileRequest` received after that `FileStatus` was acknowledged ends the barrier | any `FileRequest` | as the text; one that came earlier is followed by a ping (queue barrierAfterTheAck) |
| 12.3 | Only the final block, at its exact counter and length, proves the size; before, a bad block counts against nobody | any verified block proved it | the final block, fetched first since the fourth fix round (queue hostileEarlyBlockCountsAgainstItsSender, which replaced onlyTheFinalBlockProvesTheSize; network wrongDataIsNeverDelivered) |
| 12.3 | Compressed bytes answering `raw = true` are a protocol fault | (no change needed) | does not apply: OctoMX never asks `raw` and never compresses |
| 12.4 | Hash values a minute: 64,000 per host, 256,000 per site, a local global cap; `BUSY` beyond | per node ID and file only | added, global 2,000,000 a minute (queue hashValuesPerMinute) |
| 12.5 | `FileRequest.done` (12): the slot released without hold, the queue entry dropped; also when the last `have` shows the complete file. A downloader that no longer wants the file SHOULD send it | 30 s hold, the place kept 30 min | both sides (queue doneReleasesAtOnce, downloaderSaysDone) |
| 12.5 | Queue entries at most 16 per host and 64 per site; `BUSY` beyond | 100 in all | added (queue entriesPerHostAndSite) |
| 12.5 | After a `FileStatus` with `recheck` above 0 an uploader MAY keep the stream up to 30 s to answer a pipelined `HashRequest` | OctoMX always sends `recheck` 0 | does not apply |
| 14.4 | eD2K: one corrupt block does not mark the (`root`, `ed2k`) pair false | 14 is not built | does not apply |
| 15 | Links: an invalid percent escape, a value that is no UTF-8, a `#fragment` make the link invalid; `dn` made safe before it names a file | accepted | invalid; `/`, `\`, control characters and `..` replaced (network fileLinks) |
| friend.md 4 | `FRIEND` per target: 4 a host, 8 a site | 8, 16 | 4, 8 (kinds friendRules) |
| proxy.md 9 | `PROXY`: 4 a host and 8 a site per target, 64 a host and 256 a site over all targets; a full target: of the sites holding most, the lowest `H(page, salt ‖ site)` gives its oldest record, then the lower node ID; no `source` → `MALFORMED`; `signer` ignored | per target only; the least fresh of the first such site | as the text; `MALFORMED` and `signer` already so (kinds proxyRules) |
| alias.md 3 | Records, sites and limits per claim tuple (`root`, `rel`, `entry`, `password`): 2 tuples a key, 8 a site, 64 a target, 3 records a tuple; order ties by `H(page, salt ‖ root ‖ rel ‖ entry ‖ password)` | per root | per tuple (kinds aliasTuples) |
| name.md 3.2, 4.2 | `NAME` order: rank, seq, the lower canonical `Name`, the later `expires`, the lower body. `CLAIM`: refused zones count for the 2 a key and 8 a site with the held ones | seq, then the body; held zones only | as the text (kinds nameChecks, claimRules) |
| mail.md | Each record lives 8 days from its own arrival; `mail_epoch` changes when one goes | all ended 8 days after the first | per record (kinds mailRules) |
| hops.md 4.3 | `GATE`: `issued` at most an hour ahead, ties by the lower body; an `ANON` search returns `anon` records only | no bound; with the sources | as the text (kinds gateRules, anonRules) |
| keyword-load.md | Candidate offers to further nodes | OctoMX has no candidate slots | does not apply |


**Our own additions against the new text.** The 256 records of a Store, BUSY for every record over the rate, and
kind NONE as routing are what 10.3 now says; the host and site shares of the answer budget are local policy. One
differs: we had bounded the reach tests a B forwards to 20 a minute per forwarder A host; 9.3 now says 4. We follow
the text (4).

**Bounds added with it.** Routing answers have a bound per site next to the one per host: 4 hosts' worth, 2,400 a
minute at the default 600, counted only for requests the host bound let in. An honest node sends a router a few
requests a minute, so a site of many honest nodes stays well below it; one site has to run 4 hosts at their limit to
reach it. Reach tests have a bound per asking site, 15 a minute, next to the 4 per forwarder host and the 15 per
target site.

**Mutation proofs (62).** Each change below was undone alone, the test built again, and it failed (test function in
brackets):
- router: routing site bound (routingSiteBound); closest set of routers (closestSetOfRouters); dialled-in verified
  (routingTable); re-bucketing not blocked (routingTable); malformed closes (malformedCloses); asking site 15
  (proberAskingSiteBound); forwarder host 4 (proberFlood); half target malformed (reachTestHalfTarget); relay limits
  every connection (relayLimitsOnEveryConnection); second test after 5 min (failedReachTestComesBackSoon); dial race
  (dialRaceClosesTheLater); unknown StoreResult (answersOfARouter); source lengths per record (answersAtTheLimits);
  size 0 record (storeRules); renewal keeps name (storeRules); keyword keep rank (storeRules); keyword short expires
  (storeRules); keyword corroboration (storeRules); keyword quota held (storeRules); keyword signer rejected
  (storeRules); spread on answer (refreshSpread); spread on insert (refreshSpread).
- network: address moved after signal (addressMoved); retention while quiet (quietKeepsEndpoint); open stays
  (openStaysOpen); punch asks every relay (holePunching); start spread (startSpread); link percent escape
  (fileLinks); link utf8 (fileLinks); link dn dots (fileLinks); link dn separators (fileLinks); link size 0
  (fileLinks); link fragment (fileLinks).
- vectors: fe80 never (addresses); ORCHIDv2 DRIP (addresses); strict peer key (rejectedSignatures).
- kinds: signed size on the wire (signedSizeOnTheWire); proxy over all targets (proxyRules); proxy site tie
  (proxyRules); alias claim tuple (aliasTuples); alias tuple tie (aliasTuples); claim refused zones count
  (claimRules); kinds keep rank (memberRules); kinds short expires (memberRules); kinds corroboration (memberRules);
  kinds quota held (memberQuotaHeld); mail epoch per record (mailRules); friend 4 and 8 (friendRules); gate issued
  ahead (gateRules); gate tie lower body (gateRules); name lower Name first (nameChecks); limits for a record not
  kept (aliasTuples); anon search alone (anonRules).
- queue: done releases (doneReleasesAtOnce); complete have releases (doneReleasesAtOnce); entries per host
  (entriesPerHostAndSite); entries per site (entriesPerHostAndSite); hash values a minute (hashValuesPerMinute);
  barrier after the ack (barrierAfterTheAck); downloader says done (downloaderSaysDone); final block proves size
  (onlyTheFinalBlockProvesTheSize, now hostileEarlyBlockCountsAgainstItsSender).
- transport: fragments per flow (datagramVectors).

**Without a mutation proof** (built as the text says; a test could not tell the change from the old code):
- a relay listed only after `nat = 1` (OctoMX nodes never send `RELAY` without it);
- the relay floor of 6 a block (the test node's 16 slots give 8, above the floor);
- the acceptable check on a SOURCE's observed address (the named test network takes loopback as acceptable);
- at most 1 PROBE source a punch;
- the strict key inside the TLS callback (the check itself is proved through the function, vectors
  rejectedSignatures; the callback calls it);
- the refresh of outbound entries only, and `worked()` counting only for a dialled contact.

## Second audit (spec of 2026-12-09)
The branch then followed Protocol.md of 2026-12-09 (since moved to 334c62b, see the section above). The vectors test reads the vectors of
that commit, the zstd section included. Every fix has a test that failed with the fix taken out again (the source
edited back, the test rebuilt, the one function run; the line of that run in brackets).

### Your answers, and what OctoMX does now
1. Declined kinds: a ROUTER stores every kind of version 1 by default, and declines a whole kind only by operator
   configuration. OctoMX now stores NOTE and all the extension kinds (3 to 18) as a ROUTER, each checked and bounded
   as its document says (`ed3k_kinds.cpp`). A whole kind is declined only through the hidden setting
   `ed3k/declineKinds` (kind numbers, empty by default); no shipped default declines anything. The parts of these
   kinds that a storing node cannot check are listed below.
2. Links: OctoMX writes only `ed3k:file?b3=&sz=` for plain files: no magnet with `xt=urn:blake3` and no `xs`. It
   still reads both old forms. A torrent's magnet is unchanged. The context menus of search, transfers and shared
   files have "Copy ed3k Link".
3. Store verdicts: a SOURCE store waits for the next refresh once a responsible node answered other than BUSY or
   DECLINED (STORED, OLDER, REJECTED), or 4 distinct nodes declined it; otherwise it is tried again in 10 min. A
   KEYWORD store counts STORED, OLDER and FULL; REJECTED (a per-address or per-publisher limit) counts with DECLINED
   toward the 4 distinct declining nodes, as keyword-load.md 3 and 10.8 say, so fewer than 4 of them mean 10 min.
4. SlotOffer: answered at once with a FileRequest on that exchange; a download that cannot take the slot yet
   parks the exchange for at most 10 s.
5. A link without `sz` is invalid (as OctoMX already read it).

### Items, fixes and tests
| item | done | test (failing line without the fix) |
|---|---|---|
| A1 every kind stored | NOTE, HEAD, MEMBER, HIDDEN, LIVE, PART, SUB, FRIEND, ANON, GATE, ALIAS, NAME, CLAIM, MAIL, PROXY, SVC at a ROUTER: grammar and sizes, the target where it can be computed, signatures last, the order of 10.7 and each document, per-target bounds (FULL with spill for the kind's lifetime), per host and site over all targets, the store's shared record and byte totals (BUSY), the paging salt; an index node without ROUTER keeps SOURCE and KEYWORD only | tst_ed3k_kinds (25 functions, each check of the list in the status file broken once and failing), declinedByConfiguration, tst_ed3k_router answersOfARouter, tst_ed3k_core everySettingHasItsEffect |
| A2 links | `ed3k:file` written, magnets of plain files without `xt=urn:blake3`/`xs`, old forms read | tst_ed3k_network fileLinks (695) |
| A3 store verdicts | SOURCE: settled by any answer but BUSY and DECLINED; KEYWORD: REJECTED counts as declining (fix round, 3); 4 distinct declining nodes: next refresh; else 10 min | tst_ed3k_router declinedStores (349) |
| A4 SlotOffer | FileRequest at once, park 10 s | tst_ed3k_queue offerAfterTheSourceWentAway (339, 345), answeredOfferWaitsTenSeconds (469) |
| bug 1 frames inside a Block | while a Block's payload is out, every other frame of that exchange waits; a stream ended mid-block writes the rest of the block first | controlFramesWaitForTheBlock, both rows (785, 799; a HashAnswer of 288 KiB on a sparse 2.4 GiB file: 827) |
| bug 2 late HashAnswer | used if it verifies, else dropped; never blamed | lateHashAnswer (1033, 1038) |
| bug 3 keyword search CPU | name words, extension and codec worked out once at store; a search compares | tst_ed3k_router searchUsesStoredWords (1108) |
| bug 4 lost reachability | the second test without PROBE drops the PROBE evidence and the unasked connections older than the first failed test | lostReachabilityDespiteOldUnasked (958) |
| bug 5 answer budget | only answers about records count; contacts only and not-responsible answers never do | answersAtTheLimits (1155) |
| bug 6 global caps | a site holding records adds one only while it holds less than 1/16 of the room left, in records and bytes (n sites fill at most n/(16+n)) | siteShare (1028, 1034) |
| bug 7 unreadable piece | every peer of that file gets FileStatus and loses its wants of the piece; told again when it is readable after 10 min; the 45 s start when the read starts, also for a held slot | unreadablePiecesToldToAll (966, 969, 973, 983) |
| bug 8 size proof forgotten | the values and size proof of the 32 files used last outlive their sources (at most 262,144 values) | tst_ed3k_network valuesOutliveSources (117, 131) |
| bug 9 prober choice | B excluded only when it is the asker or at the asker's host; a B we are connected to is fine | lostReachabilityDespiteOldUnasked (958) |
| bug 10, per-host 600 | a Store over it gets BUSY per record, compressed and counted in the answer budget (fix round, 2); others Error{BUSY} | answersAtTheLimits (1155), storeFloodSparesOthers (1283) |
| bug 10, parse before budget | records offered by all hosts bounded too: 30,000 a minute (index node 300,000), then BUSY per record; a host adds only what it was still allowed (fix round, 1) | answersAtTheLimits (1155), storeFloodSparesOthers (1268) |
| bug 10, relays4 not n x 22 | already refused: PeerRec does not parse, the request is MALFORMED (no change) | answersAtTheLimits |
| bug 10, KEYWORD results | one result per record in field order, other kinds REJECTED, 256 over all fields | answersAtTheLimits (1155) |
| bug 10, ROUTER before adoption | ROUTER only with an adopted endpoint | routingTable (1554) |
| bug 10, re-bucketing | see C2 | |
| bug 10, index node items | levels reset when another index node is used; the source batch to the one index node logged in to; a store walks no table under 10 contacts (bootstrap 4.1), it asks the index node alone | storeHoldAndOneIndexNode (1211, 1228, 1240) |
| bug 10, Punch at a closed router | UNSUPPORTED (no relay service); a held slot is still served; NOT_FOUND only from a relay | relaySlotsAndClosedRouter (222) |
| bug 10, Hello port | a ROUTER contact's endpoint: observed address, Hello's ep4 port; no ep4, no contact; one that dialled us only when that port is the observed one (fix round, 5) | routingTable (1602) |
| bug 10, test nonces | dropped at ok=false | lostReachabilityDespiteOldUnasked (958) |
| bug 10, slot hold | the hold does not count as idle | lateStreamInTheHold (1035) |
| bug 10, sentAt | kept 10 min | unreadablePiecesToldToAll (987) |
| bug 10, 24 h counts | sliding by the hour | slidingDay (1061) |
| C 7 days | KEYWORD, NOTE, MEMBER, ALIAS, CLAIM stored up to 7 days (and 1 h); the publisher signs 24 h before the switch, 7 days from 2026-12-20, and stores again 2 h before the end; spill lasts the kind's lifetime after a FULL | sevenDayRecords (262, 272, 292, 302), loadSpillAndBounds (602), tst_ed3k_kinds noteLimits (364) |
| C1 KadAnswer verifies | a Hello verifies no table contact | routingTable (1554) |
| C2 re-bucketing | on a new own routing ID every entry is placed again oldest first; misfits removed (identity churn rule), every contact looked at within 5 min; while no endpoint is adopted the table keeps the last one's order | routingTable (1554) |
| C3 coexistence with eD2K (14.2, 14.4) | not done, see below | |
| zstd checksum | the low 4 bytes of XXH64 compared, not only its length | tst_ed3k_vectors zstdVectors (277) |

### Fix round (our own reviewer, after e49788b)
| finding | done | test (failing line without the fix) |
|---|---|---|
| 1 Store of very many empty records | Spec 10.3 of 2026-12-09 (unchanged at 334c62b): "every record after the 256th is REJECTED, yet still counts as held ... answered per record, not Error{MALFORMED}", so such a Store is not MALFORMED here. Instead: the per-host and all-hosts record bounds count at most 256 records of a Store, and the bound over all hosts only what the host was still allowed (one host can no longer fill it for the others); every record gets its result (the ones past the items read of a field included, REJECTED; before, they read STORED); an answer about records goes compressed where that is smaller (5.3; this client now writes RLE and raw zstd blocks), so 200,000 equal results take some 30 bytes; it is counted in the answer budget by its bytes on the wire | storeFloodSparesOthers (1268 r* over all hosts; 1260 compression; 1257 KEYWORD, 1276 MEMBER results for every record), tst_ed3k_vectors zstdRunsWritten (298) |
| 2 BUSY answers of a host over 600 requests | per record, as 10.3 says, compressed and counted against the answer budget; one that does not fit what is left is Error{BUSY} | storeFloodSparesOthers (1283) |
| 3 KEYWORD and REJECTED | keyword-load.md 3: REJECTED is ignored for the outcome and counts with DECLINED toward the 4 distinct nodes; SOURCE unchanged (any node would answer REJECTED, so it settles) | declinedStores (349) |
| 4 remembered sites | the sites of each MEMBER set, ALIAS root and CLAIM zone (up to 255 a group) and the refused CLAIM zones count in the store's bytes (64 a site, 96 a group) from when they are kept until they end; a new one only within maxBytes | tst_ed3k_kinds rememberedSitesCounted (824) |
| 5 Hello port of one that dialled us | taken only when it is the observed port; else the contact waits until we have dialled it | routingTable (1602) |
| 6 two tests in a row | "the first of the two" is the earlier of the last two failed tests, so at a third failure the unasked connections before the second one count no more | lostReachabilityDespiteOldUnasked (1021) |
| 7a a store to a full CLAIM target | not cached: the weakest zone is chosen over at most 64 zones, each with up to 192 records and 255 sites, so some 30,000 comparisons, and only for a valid CLAIM store that passed the per-host, per-kind and record bounds. Site counts end with time, so a cache would have to follow every expiry; the bound is small enough without it | |
| 7b rest of a Block at the end of a stream | written at once as before, now counted: traffic, file bytes and the slot's turn | tst_ed3k_queue controlFramesWaitForTheBlock (942 file bytes, 943 traffic) |
| 7c a comment | closeDialledForTests returns how many it closed | |
| 8 section 14 | cited as 14.2 (our hash; "Costs" allow a non-derived one) and 14.4 (one peer over ed3k only, matched by its derived hash); we do not match peers, why, and what is planned: below | |
| 9 ed3k off | Load Incomplete offers the link of before ed3k (a BLAKE3 root beside other hashes changes nothing), the ed3k:file link only for a download known by its root alone, which had none; the API never returns a magnet without `xt`; "Copy ed3k Link" in the download, search and shared menus and ed3k among a new search tab's networks only while ed3k is on | tst_engine_remove keptLinksAsBefore (525), tst_api_downloads windowDownloadsAndChanges (939), tst_qa1_behaviour ed3kItemsOnlyWhileOn (303, 304, 305), tst_uib_shared unshareFileFromMenu (162) |

### Second fix round (our reviewer, after 93701ed)
| finding | done | test (failing line without the fix) |
|---|---|---|
| N1 a host past its requests filled what this node answers all hosts | the BUSY answer of a host past maxPerHost counts against that host's own bytes only, never m_load or its bytes (Error{BUSY} once those are used up); on every other path a host has at most an eighth of the answers a minute (maxAnswers / 8) and a site (IPv4 /24, IPv6 /48) a quarter of the answers and of the answer bytes, never less than one host's share; checked before the work | tst_ed3k_router overLimitHostSparesOthers (1315: 15,000 one-record Stores of one host, then another host's search), answerSharesPerHostAndSite (1340 host, 1342 site), siteSharesOfBytesAndChecks (1391 bytes) |
| N2 a Store applied, then Error{BUSY} | whether an answer fits is asked once, before the work; a Store that was applied is always answered with its results (the next one is refused before any work) | appliedStoreAnswered (1536) |
| N3 a displaced CLAIM zone and the 64 refused zones | the same trim as on a refusal (trimRefused), the zone just displaced kept | tst_ed3k_kinds displacedZonesTrimmed (1150) |
| N4 r* per host, not per site | a site has a quarter of the records offered a minute by all hosts (never less than one host's bound); only what the host and then its site were still allowed counts further up. The signature checks likewise: a site a quarter of maxVerifies, never less than a host | siteShareOfRecords (1520), siteSharesOfBytesAndChecks (1371 checks) |
| N5 accept() wrote the old stream's Block rest uncounted | counted as finishBlock counts (countWritten: traffic, file bytes, the slot) | tst_ed3k_queue switchingFilesFinishesTheBlock (980) |

### Third fix round (our reviewer, after ed9ec8d)
| finding | done | test (failing line without the fix) |
|---|---|---|
| M1 kind NONE with a search or a store counted before the checks | 10.3 step 3 of 2026-12-09 (unchanged at 334c62b): "`kind = NONE` with `search` or `store` → contacts only", so such a request is routing and never an answer about records. An answer now counts only once admit() let it in: admit() is the one place that checks what the node, the host and its site may still have and takes the answer's place in the minute; send() adds the bytes of an admitted answer and nothing else counts, so no path can count an answer the checks did not see | tst_ed3k_router kindNoneIsRouting (1427: 20 hosts of one site, 100 kind-NONE searches each, then another site's search) |
| L1 sender limits answered Error{BUSY} | a sender over its share (host or site) gets BUSY for every record of a Store (10.3, 10.8 "sender over its request rate"), in the answer a responsible node gives: contacts, `load`, `spill`; a search Error{BUSY}. The node as a whole out of room (all answers, all bytes) stays Error{BUSY}. Such BUSY answers, and those of a host past its requests, count against that host's own allowance only (Error{BUSY} once it is used up) | senderLimitsBusyPerRecord (1463) |
| L2 the bytes of an applied Store may pass the bounds | accepted: the fit is asked before the work, and the answer of a Store that was applied is always sent, so the bounds can be passed by that one answer; the next request is refused before any work | |
| L3 PROBEs per target site | 15 a minute per target site (/24, /48), within the 60 in all | proberSiteBound (704) |
| L4 a site's floor | every site share is at least two hosts' (answers, answer bytes, records, signature checks), so at the budget floor (256 KiB a minute) a site has 128 KiB and a host 64 KiB. These shares and bounds are local policy (10.3), not protocol | siteFloorTwoHosts (1484) |

Review of the merged kinds code (before it went in): the spill of these kinds now lasts the kind's lifetime as for
KEYWORD (`noteLimits` 364), and a refused CLAIM zone remembers at most 255 sites (only so many count;
`claimRules` 1108). Everything they hold is counted in the store's records and bytes and the per host and site
bounds; checks that cost CPU (signatures, up to 6 for a joint HEAD) each pass the store's signature budget.

### What a storing node cannot check
- The targets of NOTE, MEMBER, ANON, LIVE, SUB, FRIEND and MAIL: hashes of data the node never sees.
- What MEMBER, ALIAS and CLAIM claim (that a set exists, that an alias matches the root, that a zone owns a name):
  site counts, and the readers, decide.
- FRIEND, MAIL and HIDDEN contents: sealed.
- Readers' rules: the PART set rules, the NAME floor and revocations.

### 14, coexistence with eD2K (OPTIONAL)
Section 14 is OPTIONAL, for a client speaking both protocols. OctoMX speaks both, through two separate plugins,
and ([ed3k-12]) does 14.1, the dial of eD2K peers with a derived hash and the derived hash of a new profile
("ed3k-12" above), not 14.4:
- 14.2, our own user hash: OctoMX does not derive its eD2K user hash from its ed3k node ID. 14.2 "Costs" allows a
  non-derived hash ("A client that must not be recognised as ed3k node on eD2K keeps a non-derived user hash"),
  and lists what deriving costs: credits at other peers are lost once, and the two identities become linkable, so
  the user should be told first. [ed3k-12] A profile made from 6.02 on, with ed3k on, takes the derived hash
  (nothing to lose yet); an existing profile keeps its hash, see "ed3k-12" above.
- 14.4, one peer over both networks: its MUST is that a peer reachable over both protocols is used over ed3k only,
  matched by the peer's derived user hash (14.2) against its node ID. OctoMX does not match peers: the download
  engine cannot tell which eD2K source is which ed3k node, so it may use one peer over eD2K and ed3k at the same
  time, for the same file. That costs the peer two connections and two queue places; no data is wrong, every
  block is checked under its own hash.
- Planned, not built: recognising a peer's derived hash is small and safe (a pure check of the two bytes of 14.2
  on the user hash an eD2K source already carries). Preferring ed3k then needs one hook of the download engine:
  before it dials an eD2K source whose hash is derived, it asks the ed3k plugin whether a node whose ID starts
  with those 12 bytes is connected or holds a queue place or slot, and if so does not dial it.

## Not done
- IPv6 (the socket is IPv4 only); serving partly downloaded files; source exchange between peers; 14.4 and the
  derived hash of an existing profile (above); publishing or searching the kinds beyond SOURCE and KEYWORD (a router stores them for
  others); the optional extensions as a client; credits, market and the hoster proxy of the draft.
- Records are not kept over a restart; the level of a file at an index node starts at 0 again after one.
- The operating system is not told that OctoMX opens `ed3k:` links (opened from the command line, pasted or typed
  they work).
- Not seen live: an upload to another client, a punch through a real router, publishing.
- Of spec 334c62b: the QUIC PING to the old connection of a same opener (OpenSSL 3.5 has no PING on demand), the
  replay cache against probes (MAY), the size of a stateless reset (built by OpenSSL), store deadlines over a restart
  (nothing of the publisher's state is kept; the first deadlines of a start are spread over 4 h instead).

## Your review, item by item
Spec read for every item: Protocol.md (checked again for the second audit, 2026-12-09), extensions/ip-diversity.md,
extensions/bootstrap.md, extensions/torrent.md (section 7, links), proto/ed3k.proto. Every fix has a test that failed
with the fix taken out again (the file edited back, built, the one test run); the line it failed at in that run is in brackets.

| review item | done | test (failing line without the fix) |
|---|---|---|
| bug 1: recheck, BUSY retry_after, SlotOffer | recheck 0 stays, 1800 to 14400 comes back then (1..1799 read as 1800), BUSY waits retry_after (0 = 60 s, above 24 h = 24 h); a SlotOffer is answered with a FileRequest on its exchange, NOT_FOUND when nothing more is wanted, DENIED when not queued (second audit: answered at once, parked at most 10 s) | tst_ed3k_queue comesBackAtRecheck (222), busyRetryAfter (253), slotOffer (277) |
| bug 2: 4 h rule lost | the avoid list lives in the plugin (SourceHub), not in the file's values, and is kept in `ed3k/avoid.txt` (wall clock) | avoidedSourceIsRemembered (364, after a restart; that the engine deleting the source no longer matters follows from where the list lives) |
| bug 3: a bad first block | before a block passed: size and values dropped, nothing counted, the sender and every source of the values avoided 4 h; blocks that arrived meanwhile wait for values, not judged against none | badFirstBlockSparesHonestSources (409 honest source blamed, 404 value source not avoided) |
| bug 6: one stream per download | one file stream per uploader: the downloads at one uploader take turns; a stream with nothing asked for 5 s gives the uploader to a download waiting for it | oneStreamPerUploader (318), tst_ed3k_network publishSearchDownload (83) |
| bug 7: uploader loses places | a lost connection, ping timeout or refusal keeps the place 30 min after the loss; a slot holder whose stream closes keeps the slot 30 s | uploaderKeepsPlaces (447 place, 452 slot) |
| bug 8: post-quantum group | X25519 only (`SSL_CTX_set1_groups_list`) | tst_ed3k_transport connectAndTransfer (90, the group was X25519MLKEM768) |
| 12.3 compressed blocks, raw=true | BlockRequest.raw no longer set; a Block with `plain` is decoded (zstd profile of 5.3), a wrong length or dictionary is a protocol fault | compressedBlocks (741) |
| 12 ratio rule | below 20 KiB/s upload limit, file bytes in at most 3, 4 or 5 times the limit | ratioRule (776) |
| 10.2 offline, sleep, refresh, bare connect | offline after 2 min without a connection or datagram while attempts at 4 sites failed (nothing counts then, the failures since the last sign are void); a resume from sleep (timer more than 2 min late) voids earlier failures; a second failure with no sign of the network since the first is held; afterwards every bucket and contact is looked at within 5 min; refresh sends a KadRequest; only a KadAnswer resets the count, an Error neither counts nor resets | tst_ed3k_network offlineAndSleep (297, 304, 313), maintenanceAsks (374) |
| 9.2 address moved | within 10 min after a local signal (end of offline, resume from sleep), the 3 newest reports from 3 sites naming one new endpoint move the adopted one | addressMoved (618) |
| 4.6 256 open per site | 64 per host and 256 per site, closed BUSY | openConnectionsPerSite (633) |
| 11 per-site bound over all targets (bug 4, index side) | records counted per publisher host and site over all targets and kinds (beyond: REJECTED), all records together (beyond: BUSY); bounds are local policy: 20,000 per host, 50,000 per site, 1,000,000 in all. Done here since it was a MUST in Step 1's list; the other index items (bugs 5, 10, 11's index items, 10.8) wait for Step 2 | indexBoundOverAllTargets (411, 414) |
| links | `ed3k:file` read strictly (13.2: scheme in any case, kind and names case-sensitive, b3 base32 with the padding and spare-bit rules, sz decimal without sign or leading zero, repeated b3/sz/dn/ed2k invalid) and written as the template; plain files get no magnet (second audit: the `xs` and `xt=urn:blake3:` forms are no longer written); `xt=urn:blake3:`, `xs`, `b3=` and `sz=` in magnets are read; a search hit's link is the `ed3k:file` link; the link is taken wherever magnet and ed2k links are (download request, search box, paste, open with, macOS URL event) | fileLinks (447 without the dispatch, 469 without the spare-bit check) |
| bug 9 IPv6 | the socket is IPv4 only: the plugin refuses a socket of another family, datagrams from IPv6 addresses are not read, so the IPv6 paths of Punch and of the reach classes cannot run | ipv4Only (595) |
| bug 11, client items | store verdicts: a store is judged over answers other than BUSY and DECLINED, REJECTED and OLDER count (source: stored, keyword: 20 h), BUSY alone again in 10 min, a batch target answered REJECTED or OLDER needs no lookup of its own; one index node asked beside the walk, its contacts filtered as any answer; a keyword with more than 256 files goes in several Stores; a Peer with an endpoint or relay that is not acceptable is dropped whole (10.3, the checks of `sources` in a KadAnswer); a node link with two `ep` of one family is invalid; a node list with `nodes6` not n x 34 B or a signature of algorithm 0 is refused; a contact removed for a Hello without ROUTER keeps other node IDs of its host out 1 h; before an endpoint is adopted the routing ID is that of the endpoint the first router dialled saw | storeVerdicts (411, 406), peersTableAndParts (426, 465, 472), nodeList (268, 269), links (673); the routing ID before adoption has no test (a loopback test node adopts its address at once) |
| bug 11, index items | done in Step 2, see below | |
| bug 11, word splitting and Qt's Unicode tables | not changed: the words match Python on Unicode 15.1 here (vectors); a Qt with older tables would differ, noted | |
| bug 12, transfer | uploader: an unreadable block, or one not read within 45 s, clears its piece from `have` (FileStatus at once), its ranges are no longer outstanding, the stream stays, read again after 10 min; the block being read counts as outstanding; more than 16 ranges DENIED, also above 64 in one request; BadBlock only for a block sent to that peer on that stream in the last 10 min, once per block and hour, 16 per peer and day, read and hashed off the main thread, never answered. Downloader: HashRequest 30 s, no further HashRequest on that stream after a timeout, NOT_FOUND or BUSY; only block bytes are progress, own throttle time not counted | uploaderReadsAndBadBlocks (594, 609, 617, 626, 635), hashesAndStall (663, 674, 689) |
| bug 13, transport | an exchange ending inside a frame header closes the connection PROTOCOL, a body longer than the bytes left after half-close is answered MALFORMED; a zstd frame naming a dictionary is UNSUPPORTED; Hello.agent cut to 64 bytes of whole characters; ReachTest: as A up to 3 routers, 3 s each; as asker the sites take turns, a test that asked no prober is retried after 30 s doubling to 60 min, a new address or local signal tests again at once | cutFrames (523), tst_ed3k_vectors frames (319, 334), reachTests (427, 429, 432, 436) |
| "Never sets ROUTER", prober B, router relay | done in Step 2, see below | |
| §10.8 load/spill, going down a level on FULL | done in Step 2, see below | |

Review points that did not match the spec were not changed as written; they were asked of the authors, and their
answers are in "Second audit (spec of 2026-12-09)" at the top.

## Router mode and the index node items
Every fix has a test that failed with it taken out (line of that run in brackets). Tests: tests/ed3k/tst_ed3k_router.cpp
unless named.

| item | done | test |
|---|---|---|
| 2 ROUTER | set in Hello only while the setting is on and the node is open (see below); a router keeps records of every kind of version 1 (second audit) and answers lookups for the targets it is responsible for | relaySlotsAndClosedRouter (222), publishAndSearchAtARouter (276), tst_ed3k_core everySettingHasItsEffect (87) |
| 9.4 router relay | a router serves 16 leaves, one slot per leaf ID, 2 per host and 4 per site; full: BUSY (retry 60) and RELAY cleared in Hello until a slot is free; punching goes through it | routerRole (145), relaySlotsAndClosedRouter (222) |
| 9.3 prober B | a router sends one PROBE to the endpoint A names, 2 per target address a minute, 60 in all; not a router (or lost reachability): ok=false | routerRole (111, 118, 149) |
| 10.3 responsibility | fewer than K=10 table contacts closer to the target than the own routing ID; a leaf and a closed router are responsible for nothing | responsibility (259), routerRole (149) |
| bug 11 index items, 10.3 order | level above 15: a KEYWORD search is answered as not responsible, a KEYWORD store REJECTED, other kinds ignore the level; over the rate per host and kind a store gets BUSY per record and a search Error BUSY; per host 600 a minute; the counters end per key and minute, many hosts wipe nothing; `ext` empty with `exts` set never matches a name without extension | answersOfARouter (268, 322, 331), rateCounter (646), loadSpillAndBounds (602) |
| 10.3 declining | second audit: a whole kind only by the operator setting `ed3k/declineKinds` (DECLINED for each record, MALFORMED with none); by default every kind is stored | answersOfARouter, tst_ed3k_kinds declinedByConfiguration |
| bug 5 paging | records ordered by H("ed3k v1 page", salt, root, publisher key), sources by H(.., salt, node ID), a random salt per node replaced every 24 h | pagingBySalt (366, 390) |
| bug 10 store rules (10.8) | a Store with signer never replaces another publisher of another site (REJECTED); a renewal from a new site or host counts there and is REJECTED at that limit, the held record stays | storeRules (408, 417, 425) |
| bug 4 per-site bound | done in Step 1 for the index node, now also with the router's bounds and a byte bound (BUSY) | loadSpillAndBounds (602), tst_ed3k_network indexBoundOverAllTargets |
| 10.8 load and spill | `load` = files x 100 / level size in every KEYWORD answer (also contacts only); a new file at a full level gets FULL, a held one is renewed; `spill` while a FULL was answered within the kind's record lifetime (7 days keyword since the second audit, 5 h source) | answersOfARouter (411), loadSpillAndBounds (602) |
| 11 with keyword-load.md 3, 4: levels | the publisher stores on Kad at level 0, and at the index node by a level per file and keyword: a refresh tries one level up first, STORED or OLDER place it, FULL moves it down (up to 15), BUSY, REJECTED and DECLINED leave it; a search follows `spill` from an index node to the next level | levelsAtTheIndexNode (513, 526) |
| own load | caps of records, bytes and answers a minute, listed below | answersOfARouter (411), loadSpillAndBounds (602) |

Load limits (local policy; 10.8 and 11 leave the numbers to the node):
- a router: 40,000 records, 32 MiB of records as they take the heap, 1,000 records per publisher host, 2,500 per
  site; an index node: 1,000,000, 1 GiB, 20,000 and 50,000. Per target: 8 hosts and 32 sites per file's sources,
  10,000 sources, 1000 files per key, 2000 per site, 3 records per file, level size 100,000. Second audit: a site
  holding records adds one only while it holds less than 1/16 of the room left (records and bytes); the other kinds'
  own bounds are in `ed3k_kinds.h`.
- answers: 600 requests a minute per host (then Error BUSY 60; a Store BUSY per record), 300 a minute per host and kind and 600 records a
  minute per host and 30,000 records a minute from all hosts (index node 300,000) (stores: BUSY per record,
  searches: Error BUSY), 3,000 signature checks a minute in all (index
  node 6,000 records per host, 30,000 checks), 12,000 answers a minute (index node 120,000); record answers take at
  most a fifth of the user's upload limit a minute (at least 256 KiB; no limit: 4 MiB, an index node half of the
  limit or 256 MiB), one host an eighth of that (at least 64 KiB); then Error BUSY 30. Answers with contacts only
  are never refused for it, and count in none of it.
- relays: 16 leaves (9.4 asks at least 1, SHOULD 8), 2 per host, 4 per site; PROBEs as B: 20 reach tests a minute
  per asking host, 2 PROBEs per target address per minute, 60 a minute in all.

ROUTER: set in Hello while the setting is on and the node's NAT class is open (9.2: PROBEs from two sites or two
connections nobody asked for; in a named test network a private address counts as open). When it is lost, new
connections see no ROUTER and no RELAY, the node is responsible for nothing, refuses Relay as UNSUPPORTED and answers a
reach test as B with ok=false; held relay slots stay with their connections. The setting "Act as an ed3k router" is on
by default, on the ed3k settings page with a tool tip, in the settings registry test, and restarts the node when
changed.

Spec notes and limits of Step 2:
- (second audit) NOTE and the kinds of the extensions are stored at a ROUTER; an index node that is no router
  answers them as not responsible.
- records are not kept over a restart; an index node does not keep sources past their lifetime.
- keyword-load.md 3 at the index node only (Kad has level 0): the level per file and keyword lives while OctoMX runs;
  after a restart a file starts at level 0 again and moves down at the first FULL.
- a search follows `spill` only on an index node connection (CapIndex), one level per answer, up to 15.
- word splitting depends on Qt's Unicode tables (noted in Step 1).

