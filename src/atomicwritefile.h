#ifndef ATOMICWRITEFILE_H
#define ATOMICWRITEFILE_H

#include <QBuffer>
#include <QByteArray>
#include <QCryptographicHash>
#include <QFile>
#include <QSaveFile>
#include <QString>

#include <log.h>

// Writes a file in one step, as SafeWriteFile is used: the contents are written through
// operator->, then commit() replaces the file.
//
// SafeWriteFile (uibase 2.5.2) deleted the file first, then moved a temporary file from
// %TEMP% over it without checking the result: on a full disk, or with another volume
// for %TEMP%, the move could fail after the delete and the mod list was lost (issues
// #1651, #2311, #2445). Here the contents are kept in memory and written with QSaveFile,
// to a temporary file next to the target that replaces it only once it is complete, so
// a failure leaves the old file as it was.
class AtomicWriteFile
{
public:
  explicit AtomicWriteFile(const QString& fileName) : m_FileName(fileName)
  {
    m_Buffer.open(QIODevice::WriteOnly);
  }

  QBuffer* operator->() { return &m_Buffer; }

  // writes the file; false, with the error logged, when it could not be written, in
  // which case the old file is unchanged
  bool commit()
  {
    const QByteArray& data = m_Buffer.data();

    QSaveFile file(m_FileName);
    if (!file.open(QIODevice::WriteOnly)) {
      MOBase::log::error("cannot write '{}': {}", m_FileName, file.errorString());
      return false;
    }

    if (file.write(data) != data.size()) {
      MOBase::log::error("cannot write '{}': {}", m_FileName, file.errorString());
      file.cancelWriting();
      return false;
    }

    if (!file.commit()) {
      MOBase::log::error("cannot replace '{}': {}", m_FileName, file.errorString());
      return false;
    }

    return true;
  }

  // writes the file when its contents differ from the ones hashed in `hash`, or when
  // the file is missing; `hash` is updated once the file is written
  bool commitIfDifferent(QByteArray& hash)
  {
    const QByteArray newHash = this->hash();
    if (newHash == hash && QFile::exists(m_FileName)) {
      return true;
    }

    if (!commit()) {
      return false;
    }

    hash = newHash;
    return true;
  }

  // same hash as SafeWriteFile::hash()
  QByteArray hash() const
  {
    return QCryptographicHash::hash(m_Buffer.data(), QCryptographicHash::Md5);
  }

private:
  QString m_FileName;
  QBuffer m_Buffer;
};

#endif  // ATOMICWRITEFILE_H
