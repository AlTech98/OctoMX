// SPDX-License-Identifier: GPL-3.0-or-later
// [rev-aich-615] A line by line port of eMule 0.50a's AICH tree (SHAHashSet.cpp: CAICHHashTree FindHash,
// FindExistingHash, ReCalculateHash, VerifyHashTree, SetHash, CreatePartRecoveryData, WriteHash,
// WriteLowestLevelHashs; CAICHRecoveryHashSet CreatePartRecoveryData and ReadRecoveryData), written by the reviewer
// from the reference and sharing nothing with mxhash or tests/hash/aich_recovery_check.h. Used to check OctoMX's
// OP_AICHANSWER byte for byte against what eMule would send and to read it the way eMule reads it.
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QCryptographicHash>
#include <QtCore/QtEndian>

#include <memory>
#include <stdexcept>

namespace emuleref {

constexpr quint64 PARTSIZE = 9728000, EMBLOCKSIZE = 184320, OLD_MAX_EMULE_FILE_SIZE = 4290048000ULL;

// CSafeMemFile: throws when reading past the end
struct MemFile {
    QByteArray d;
    qsizetype pos = 0;
    quint16 readU16() { need(2); const quint16 v = qFromLittleEndian<quint16>(d.constData() + pos); pos += 2; return v; }
    quint32 readU32() { need(4); const quint32 v = qFromLittleEndian<quint32>(d.constData() + pos); pos += 4; return v; }
    QByteArray readHash() { need(20); const QByteArray h = d.mid(pos, 20); pos += 20; return h; }
    void writeU16(quint16 v) { char b[2]; qToLittleEndian(v, b); d.append(b, 2); }
    void writeU32(quint32 v) { char b[4]; qToLittleEndian(v, b); d.append(b, 4); }
    void writeHash(const QByteArray &h) { d.append(h); }
    qsizetype length() const { return d.size(); }
    void need(qsizetype n) const { if (pos + n > d.size()) throw std::runtime_error("read past end"); }
};

inline QByteArray sha1Pair(const QByteArray &a, const QByteArray &b)
{
    QCryptographicHash h(QCryptographicHash::Sha1);
    h.addData(a);
    h.addData(b);
    return h.result();
}

struct Tree {
    quint64 m_nDataSize;
    bool m_bIsLeftBranch;
    bool m_bBaseSize;   // true: PARTSIZE
    std::unique_ptr<Tree> m_pLeftTree, m_pRightTree;
    bool m_bHashValid = false;
    QByteArray m_Hash;

    Tree(quint64 nDataSize, bool bLeftBranch, quint64 nBaseSize)
        : m_nDataSize(nDataSize), m_bIsLeftBranch(bLeftBranch), m_bBaseSize(nBaseSize >= PARTSIZE) {}
    quint64 GetBaseSize() const { return m_bBaseSize ? PARTSIZE : EMBLOCKSIZE; }
    quint64 nLeftOf() const
    {
        const quint64 nBlocks = m_nDataSize / GetBaseSize() + ((m_nDataSize % GetBaseSize() != 0) ? 1 : 0);
        return (((m_bIsLeftBranch) ? nBlocks + 1 : nBlocks) / 2) * GetBaseSize();
    }

    Tree *FindHash(quint64 nStartPos, quint64 nSize, quint8 *nLevel)
    {
        (*nLevel)++;
        if (*nLevel > 22) return nullptr;
        if (nStartPos + nSize > m_nDataSize) return nullptr;
        if (nSize > m_nDataSize) return nullptr;
        if (nStartPos == 0 && nSize == m_nDataSize) return this;
        if (m_nDataSize <= GetBaseSize()) return nullptr;
        const quint64 nLeft = nLeftOf(), nRight = m_nDataSize - nLeft;
        if (nStartPos < nLeft) {
            if (nStartPos + nSize > nLeft) return nullptr;
            if (!m_pLeftTree) m_pLeftTree = std::make_unique<Tree>(nLeft, true, (nLeft <= PARTSIZE) ? EMBLOCKSIZE : PARTSIZE);
            return m_pLeftTree->FindHash(nStartPos, nSize, nLevel);
        }
        nStartPos -= nLeft;
        if (nStartPos + nSize > nRight) return nullptr;
        if (!m_pRightTree) m_pRightTree = std::make_unique<Tree>(nRight, false, (nRight <= PARTSIZE) ? EMBLOCKSIZE : PARTSIZE);
        return m_pRightTree->FindHash(nStartPos, nSize, nLevel);
    }
    Tree *FindHash(quint64 s, quint64 n) { quint8 l = 0; return FindHash(s, n, &l); }

    const Tree *FindExistingHash(quint64 nStartPos, quint64 nSize, quint8 *nLevel) const
    {
        (*nLevel)++;
        if (*nLevel > 22) return nullptr;
        if (nStartPos + nSize > m_nDataSize) return nullptr;
        if (nSize > m_nDataSize) return nullptr;
        if (nStartPos == 0 && nSize == m_nDataSize) return m_bHashValid ? this : nullptr;
        if (m_nDataSize <= GetBaseSize()) return nullptr;
        const quint64 nLeft = nLeftOf(), nRight = m_nDataSize - nLeft;
        if (nStartPos < nLeft) {
            if (nStartPos + nSize > nLeft) return nullptr;
            if (!m_pLeftTree || !m_pLeftTree->m_bHashValid) return nullptr;
            return m_pLeftTree->FindExistingHash(nStartPos, nSize, nLevel);
        }
        nStartPos -= nLeft;
        if (nStartPos + nSize > nRight) return nullptr;
        if (!m_pRightTree || !m_pRightTree->m_bHashValid) return nullptr;
        return m_pRightTree->FindExistingHash(nStartPos, nSize, nLevel);
    }
    const Tree *FindExistingHash(quint64 s, quint64 n) const { quint8 l = 0; return FindExistingHash(s, n, &l); }

    bool ReCalculateHash(bool bDontReplace)
    {
        if (m_pLeftTree && m_pRightTree) {
            if (!m_pLeftTree->ReCalculateHash(bDontReplace) || !m_pRightTree->ReCalculateHash(bDontReplace)) return false;
            if (bDontReplace && m_bHashValid) return true;
            if (m_pRightTree->m_bHashValid && m_pLeftTree->m_bHashValid) {
                m_Hash = sha1Pair(m_pLeftTree->m_Hash, m_pRightTree->m_Hash);
                m_bHashValid = true;
                return true;
            }
            return m_bHashValid;
        }
        return true;
    }

    bool VerifyHashTree(bool bDeleteBadTrees)
    {
        if (!m_bHashValid) {
            if (bDeleteBadTrees) { m_pLeftTree.reset(); m_pRightTree.reset(); }
            return false;
        }
        if (m_pLeftTree && !m_pLeftTree->m_bHashValid) m_pLeftTree->ReCalculateHash(true);
        if (m_pRightTree && !m_pRightTree->m_bHashValid) m_pRightTree->ReCalculateHash(true);
        const bool r = m_pRightTree && m_pRightTree->m_bHashValid, l = m_pLeftTree && m_pLeftTree->m_bHashValid;
        if (r ^ l) {
            if (bDeleteBadTrees) { m_pLeftTree.reset(); m_pRightTree.reset(); }
            return false;
        }
        if (r && l) {
            if (m_Hash != sha1Pair(m_pLeftTree->m_Hash, m_pRightTree->m_Hash)) {
                if (bDeleteBadTrees) { m_pLeftTree.reset(); m_pRightTree.reset(); }
                return false;
            }
            return m_pLeftTree->VerifyHashTree(bDeleteBadTrees) && m_pRightTree->VerifyHashTree(bDeleteBadTrees);
        }
        if (bDeleteBadTrees) {
            if (m_pLeftTree && !m_pLeftTree->m_bHashValid) m_pLeftTree.reset();
            if (m_pRightTree && !m_pRightTree->m_bHashValid) m_pRightTree.reset();
        }
        return true;
    }

    bool SetHash(MemFile *in, quint32 wHashIdent, qint8 nLevel = -1, bool bAllowOverwrite = true)
    {
        if (nLevel == -1) {
            quint8 i;
            for (i = 0; i != 32 && (wHashIdent & 0x80000000u) == 0; i++) wHashIdent <<= 1;
            if (i > 31) return false;
            nLevel = qint8(31 - i);
        }
        if (nLevel == 0) {
            if (m_bHashValid && !bAllowOverwrite) { in->readHash(); return true; }
            m_Hash = in->readHash();
            m_bHashValid = true;
            return true;
        }
        if (m_nDataSize <= GetBaseSize()) return false;
        wHashIdent <<= 1;
        nLevel--;
        const quint64 nLeft = nLeftOf(), nRight = m_nDataSize - nLeft;
        if ((wHashIdent & 0x80000000u) > 0) {
            if (!m_pLeftTree) m_pLeftTree = std::make_unique<Tree>(nLeft, true, (nLeft <= PARTSIZE) ? EMBLOCKSIZE : PARTSIZE);
            return m_pLeftTree->SetHash(in, wHashIdent, nLevel);
        }
        if (!m_pRightTree) m_pRightTree = std::make_unique<Tree>(nRight, false, (nRight <= PARTSIZE) ? EMBLOCKSIZE : PARTSIZE);
        return m_pRightTree->SetHash(in, wHashIdent, nLevel);
    }

    // ---- the writer side
    void WriteHash(MemFile *out, quint32 wHashIdent, bool b32BitIdent) const
    {
        wHashIdent <<= 1;
        wHashIdent |= m_bIsLeftBranch ? 1 : 0;
        if (!b32BitIdent) {
            if (wHashIdent > 0xFFFF) throw std::runtime_error("16-bit ident overflow");
            out->writeU16(quint16(wHashIdent));
        } else {
            out->writeU32(wHashIdent);
        }
        out->writeHash(m_Hash);
    }
    bool WriteLowestLevelHashs(MemFile *out, quint32 wHashIdent, bool bNoIdent, bool b32BitIdent) const
    {
        wHashIdent <<= 1;
        wHashIdent |= m_bIsLeftBranch ? 1 : 0;
        if (!m_pLeftTree && !m_pRightTree) {
            if (m_nDataSize <= GetBaseSize() && m_bHashValid) {
                if (!bNoIdent && !b32BitIdent) {
                    if (wHashIdent > 0xFFFF) throw std::runtime_error("16-bit ident overflow");
                    out->writeU16(quint16(wHashIdent));
                } else if (!bNoIdent && b32BitIdent) {
                    out->writeU32(wHashIdent);
                }
                out->writeHash(m_Hash);
                return true;
            }
            return false;
        }
        if (!m_pLeftTree || !m_pRightTree) return false;
        return m_pLeftTree->WriteLowestLevelHashs(out, wHashIdent, bNoIdent, b32BitIdent)
               && m_pRightTree->WriteLowestLevelHashs(out, wHashIdent, bNoIdent, b32BitIdent);
    }
    bool CreatePartRecoveryData(quint64 nStartPos, quint64 nSize, MemFile *out, quint32 wHashIdent, bool b32BitIdent)
    {
        if (nStartPos + nSize > m_nDataSize) return false;
        if (nSize > m_nDataSize) return false;
        if (nStartPos == 0 && nSize == m_nDataSize) return WriteLowestLevelHashs(out, wHashIdent, false, b32BitIdent);
        if (m_nDataSize <= GetBaseSize()) return false;
        wHashIdent <<= 1;
        wHashIdent |= m_bIsLeftBranch ? 1 : 0;
        const quint64 nLeft = nLeftOf(), nRight = m_nDataSize - nLeft;
        if (!m_pLeftTree || !m_pRightTree) return false;
        if (nStartPos < nLeft) {
            if (nStartPos + nSize > nLeft || !m_pRightTree->m_bHashValid) return false;
            m_pRightTree->WriteHash(out, wHashIdent, b32BitIdent);
            return m_pLeftTree->CreatePartRecoveryData(nStartPos, nSize, out, wHashIdent, b32BitIdent);
        }
        nStartPos -= nLeft;
        if (nStartPos + nSize > nRight || !m_pLeftTree->m_bHashValid) return false;
        m_pLeftTree->WriteHash(out, wHashIdent, b32BitIdent);
        return m_pRightTree->CreatePartRecoveryData(nStartPos, nSize, out, wHashIdent, b32BitIdent);
    }
};

// CAICHRecoveryHashSet with its file size set (SetFileSize)
struct HashSet {
    quint64 fileSize;
    Tree tree;
    explicit HashSet(quint64 size) : fileSize(size), tree(size, true, size <= PARTSIZE ? EMBLOCKSIZE : PARTSIZE) {}

    // the complete tree of a file from the hashes of all its blocks (blockHash(partIndex, blockIndex)), as
    // CKnownFile::CreateFromFile builds it, then ReCalculateHash
    template <typename F> bool build(F blockHash)
    {
        const quint64 parts = (fileSize + PARTSIZE - 1) / PARTSIZE;
        for (quint64 p = 0; p < parts; ++p) {
            const quint64 ps = qMin(PARTSIZE, fileSize - p * PARTSIZE);
            Tree *part = tree.FindHash(p * PARTSIZE, ps);
            if (!part) return false;
            for (quint64 b = 0; b * EMBLOCKSIZE < ps; ++b) {
                Tree *leaf = part->FindHash(b * EMBLOCKSIZE, qMin(EMBLOCKSIZE, ps - b * EMBLOCKSIZE));
                if (!leaf || leaf->GetBaseSize() != EMBLOCKSIZE) return false;
                leaf->m_Hash = blockHash(p, b);
                leaf->m_bHashValid = true;
            }
        }
        return tree.ReCalculateHash(false) && tree.m_bHashValid;
    }
    QByteArray partHash(quint64 p) const
    {
        const Tree *t = tree.FindExistingHash(p * PARTSIZE, qMin(PARTSIZE, fileSize - p * PARTSIZE));
        return t ? t->m_Hash : QByteArray();
    }

    // CAICHRecoveryHashSet::CreatePartRecoveryData (the part after <hash16><part u16><root>)
    bool CreatePartRecoveryData(quint64 nPartStartPos, MemFile *out)
    {
        if (tree.m_nDataSize <= EMBLOCKSIZE) return false;
        quint8 nLevel = 0;
        const quint32 nPartSize = quint32(qMin(PARTSIZE, fileSize - nPartStartPos));
        tree.FindHash(nPartStartPos, nPartSize, &nLevel);
        const quint16 nHashsToWrite = quint16((nLevel - 1) + nPartSize / EMBLOCKSIZE + ((nPartSize % EMBLOCKSIZE != 0) ? 1 : 0));
        const bool b32 = fileSize > OLD_MAX_EMULE_FILE_SIZE;
        if (b32) out->writeU16(0);
        out->writeU16(nHashsToWrite);
        const qsizetype check = out->length();
        bool ok = tree.CreatePartRecoveryData(nPartStartPos, nPartSize, out, 0, b32);
        if (ok && qsizetype(nHashsToWrite) * (20 + (b32 ? 4 : 2)) != out->length() - check) ok = false;
        if (!b32) out->writeU16(0);
        return ok;
    }

    // CAICHRecoveryHashSet::ReadRecoveryData on a downloader's set that holds only the trusted master hash
    bool ReadRecoveryData(quint64 nPartStartPos, MemFile *in, QString *why)
    {
        try {
            quint8 nLevel = 0;
            const quint32 nPartSize = quint32(qMin(PARTSIZE, fileSize - nPartStartPos));
            tree.FindHash(nPartStartPos, nPartSize, &nLevel);
            const quint16 nHashsToRead = quint16((nLevel - 1) + nPartSize / EMBLOCKSIZE + ((nPartSize % EMBLOCKSIZE != 0) ? 1 : 0));
            quint16 nHashsAvailable = in->readU16();
            if (in->length() - in->pos < qsizetype(nHashsToRead) * (20 + 2) || (nHashsToRead != nHashsAvailable && nHashsAvailable != 0)) {
                *why = QStringLiteral("datasize/amounts invalid (1): to read %1, available %2").arg(nHashsToRead).arg(nHashsAvailable);
                return false;
            }
            for (quint32 i = 0; i != nHashsAvailable; i++) {
                const quint16 id = in->readU16();
                if (id == 1 || !tree.SetHash(in, id, -1, false)) { tree.VerifyHashTree(true); *why = QStringLiteral("SetHash (1) ident %1").arg(id); return false; }
            }
            if (nHashsAvailable == 0 && in->length() - in->pos >= 2) {
                nHashsAvailable = in->readU16();
                if (in->length() - in->pos < qsizetype(nHashsToRead) * (20 + 4) || (nHashsToRead != nHashsAvailable && nHashsAvailable != 0)) {
                    *why = QStringLiteral("datasize/amounts invalid (2): to read %1, available %2").arg(nHashsToRead).arg(nHashsAvailable);
                    return false;
                }
                for (quint32 i = 0; i != nHashsToRead; i++) {
                    const quint32 id = in->readU32();
                    if (id == 1 || id > 0x400000 || !tree.SetHash(in, id, -1, false)) {
                        tree.VerifyHashTree(true);
                        *why = QStringLiteral("SetHash (2) ident %1").arg(id);
                        return false;
                    }
                }
            } else if (in->length() - in->pos >= 2) {
                in->readU16();
            }
            if (nHashsAvailable == 0) { *why = QStringLiteral("no hashes"); return false; }
            if (!tree.VerifyHashTree(true)) { *why = QStringLiteral("VerifyHashTree failed"); return false; }
            for (quint32 nPartPos = 0; nPartPos < nPartSize; nPartPos += quint32(EMBLOCKSIZE)) {
                const Tree *t = tree.FindExistingHash(nPartStartPos + nPartPos, qMin<quint64>(EMBLOCKSIZE, nPartSize - nPartPos));
                if (!t || !t->m_bHashValid) { *why = QStringLiteral("block at %1 missing").arg(nPartPos); return false; }
            }
            return true;
        } catch (const std::exception &e) {
            *why = QString::fromLatin1(e.what());
            return false;
        }
    }
};

// CUpDownClient::ProcessAICHAnswer as a downloader that asked (hash, part) and trusts `master`: true = the recovery
// data was read and verified (AICHRecoveryDataAvailable would follow); *leaves = the part's block hashes it now holds
inline bool processAichAnswer(const QByteArray &packet, const QByteArray &askedHash, quint16 askedPart, const QByteArray &master,
                              quint64 fileSize, QString *why, QList<QByteArray> *leaves = nullptr)
{
    if (packet.size() <= 16) { *why = QStringLiteral("not available"); return false; }
    MemFile data{packet, 0};
    try {
        const QByteArray hash = data.d.mid(0, 16);
        data.pos = 16;
        const quint16 part = data.readU16();
        if (hash != askedHash || part != askedPart) { *why = QStringLiteral("requested values differ"); return false; }
        const QByteArray mh = data.readHash();
        if (mh != master) { *why = QStringLiteral("masterhash differs"); return false; }
    } catch (const std::exception &e) {
        *why = QString::fromLatin1(e.what());
        return false;
    }
    HashSet set(fileSize);
    set.tree.m_Hash = master;   // SetMasterHash(..., AICH_TRUSTED)
    set.tree.m_bHashValid = true;
    const quint64 start = quint64(askedPart) * PARTSIZE;
    if (!set.ReadRecoveryData(start, &data, why)) return false;
    if (leaves) {
        leaves->clear();
        const quint64 ps = qMin(PARTSIZE, fileSize - start);
        for (quint64 o = 0; o < ps; o += EMBLOCKSIZE) leaves->append(set.tree.FindExistingHash(start + o, qMin(EMBLOCKSIZE, ps - o))->m_Hash);
    }
    return true;
}

} // namespace emuleref
