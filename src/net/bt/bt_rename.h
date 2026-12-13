// SPDX-License-Identifier: GPL-3.0-or-later
// [iss-12] Renaming the files of a torrent on the disk (issue #43). Private to mxnet_bt.
//
// libtorrent keeps the torrent as it is (info-hash, metadata, pieces: what peers and trackers see) and maps
// file index -> path on the disk (torrent_handle::rename_file, add_torrent_params::renamed_files, the
// "mapped_files" of the resume data). torrent_handle::torrent_file() and torrent_info::layout() keep the
// torrent's own paths: every path on the disk is taken through these helpers with Record::names.
//
// A rename of several files (the top folder of a torrent of several files) is one file after the other,
// all or nothing (Worker::renameFiles, bt_rename.cpp): Record::namesTo is on the disk before the first file
// is touched, Record::names follows each file, a file that cannot be renamed undoes the ones before it.
// applyNames() at every add (restart, crash, I2P switch, a torrent added again) takes each file under the
// name it is found under, so no state of a stop loses data; a rename that a stop cut is finished afterwards.
#pragma once

#include <QtCore/QMap>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <libtorrent/add_torrent_params.hpp>
#include <libtorrent/file_storage.hpp>

#include "mx/plugin.h"

namespace mx {
namespace bt {

struct Record;

// The path of file i relative to the save folder, as libtorrent forms it (native separators): the renamed
// one, else the torrent's own
QString filePathOf(const lt::file_storage &fs, const QMap<int, QString> &names, int i);
// ... and on the disk below `save`
std::string diskPath(const lt::file_storage &fs, const QMap<int, QString> &names, lt::file_index_t i, const std::string &save);
// The name shown for the torrent: the top folder of a torrent of several files, the file of a torrent of one
QString shownName(const lt::file_storage &fs, const QMap<int, QString> &names);
// A snapshot of a renamed torrent: name = shownName(), origName = its own name, each renamed file's path where it is
// and its own path in origPaths (TorrentSnapshot::origName, origPaths). Nothing renamed: unchanged
void noteNamesIn(TorrentSnapshot &s, const lt::file_storage &fs, const QString &ownName, const QMap<int, QString> &names);
// '/' separators, no "./", no trailing '/'
QString cleanRel(const QString &path);
// [iss-12] what the engine is told when files of a torrent got free names (told: "a.bin" as "a (2).bin", ...;
// empty: nothing)
QString namesNotice(const QStringList &told);
// [iss-12] names (index -> path in the torrent, '/') shown in a snapshot as the worker shows them (origPaths kept)
void namesOnSnapshot(TorrentSnapshot &s, const QMap<int, QString> &names);
// The names a torrent is added with (atp.renamed_files), from rec.names, rec.namesTo and the resume data's
// own mapping: each file under the name it is found under on the disk (the new one first). Without metadata
// rec.names as they are. *rest: the files a rename that a stop cut still has to rename (index -> new path).
// true = rec changed (namesTo is cleared, names may follow the disk): the caller writes the record.
bool applyNames(lt::add_torrent_params &atp, Record &rec, QMap<int, QString> *rest);
// Folders that a rename left empty (the old folders of the renamed files, up to but not including the save
// folder) are removed; a folder that holds anything stays
void pruneEmptyDirs(const QString &save, const QStringList &oldRelPaths);

} // namespace bt
} // namespace mx
