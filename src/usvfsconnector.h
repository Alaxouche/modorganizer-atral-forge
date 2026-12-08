/*
Copyright (C) 2015 Sebastian Herbord. All rights reserved.

This file is part of Mod Organizer.

Mod Organizer is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

Mod Organizer is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Mod Organizer.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef USVFSCONNECTOR_H
#define USVFSCONNECTOR_H

#include "envdump.h"
#include "executableinfo.h"
#include <QDebug>
#include <QFile>
#include <QFutureWatcher>
#include <QList>
#include <QString>
#include <QThread>
#include <QTimer>
#include <atomic>
#include <chrono>
#include <exception>
#include <memory>
#include <utility>
#include <vector>
#include <filemapping.h>
#include <log.h>
#include <usvfsparameters.h>

class LogWorker : public QThread
{

  Q_OBJECT

public:
  LogWorker();
  ~LogWorker();

public slots:

  void process();
  void exit();

signals:

  void outputLog(const QString& message);
  void finished();

private:
  std::string m_Buffer;
  bool m_QuitRequested;
  QFile m_LogFile;
};

class UsvfsConnectorException : public std::exception
{

public:
  UsvfsConnectorException(const QString& text)
      : std::exception(), m_Message(text.toLocal8Bit())
  {}

  virtual const char* what() const throw() { return m_Message.constData(); }

private:
  QByteArray m_Message;
};

class UsvfsConnector : public QObject
{

  Q_OBJECT

public:
  UsvfsConnector();
  ~UsvfsConnector();

  // fileCounts, the path of each origin of the directory structure and how many files
  // it has, sizes the tree before it is linked
  void updateMapping(
      const MappingType& mapping,
      const std::vector<std::pair<std::wstring, size_t>>* fileCounts = nullptr);

  void updateParams(MOBase::log::Levels logLevel, env::CoreDumpTypes coreDumpType,
                    const QString& crashDumpsPath, std::chrono::seconds spawnDelay,
                    QString executableBlacklist, const QStringList& skipFileSuffixes,
                    const QStringList& skipDirectories);

  void updateForcedLibraries(
      const QList<MOBase::ExecutableForcedLoadSetting>& forcedLibraries);

private:
  LogWorker m_LogWorker;
  QThread m_WorkerThread;

  // Building the VFS walks every mapped folder and takes seconds with thousands of mods.
  // What it was built from is kept so the next launch can reuse it: the mapping, and
  // the write time of every folder walked, which changes when an entry is added,
  // removed or renamed in it. The overwrite mapping and the ones after it also keep
  // the names in their folders: when they only gained entries, relinking them on top of
  // the tree gives the same result as a new build, since they come last.
  struct MappedFolder
  {
    std::wstring path;
    FILETIME writeTime;
    size_t mapping;
    std::vector<std::wstring> names;  // tail mappings only, sorted, lower case
  };

  enum class Reuse
  {
    None,
    All,
    Tail
  };

  bool m_HasLastMapping = false;
  MappingType m_LastMapping;
  std::vector<MappedFolder> m_LastFolders;
  size_t m_TailStart = 0;

  // a tree built by another MO2 sharing the instance name cannot be told apart; the
  // process list is read on a pool thread (CreateToolhelp32Snapshot took up to 5 s on
  // the UI thread on a loaded machine)
  QTimer m_OtherInstanceCheck;
  QFutureWatcher<bool> m_OtherInstanceResult;

  void forgetLastMapping();
  Reuse howToReuse(const MappingType& mapping);
  // Walks a mapping. With listing, also lists what a directory mapping holds as
  // usvfsVirtualLinkDirectoryListing takes it, and sets isListed when every folder of it
  // could be read.
  static std::vector<MappedFolder> walkMapping(const std::wstring& source,
                                               bool isDirectory, size_t index,
                                               bool keepNames,
                                               std::wstring* listing = nullptr,
                                               bool* isListed        = nullptr);
  void recordFolders(const MappingType& mapping, size_t from);

  // What the walk of a build hands to the linking, mapping by mapping.
  struct WalkResults
  {
    std::unique_ptr<std::atomic<bool>[]> done;
    // bumped and notified as each mapping is done
    std::atomic<size_t> finished{0};
    std::vector<std::wstring> listings;
    // whether listings[i] holds all of mapping i
    std::vector<char> isListed;
    // what listings[i] holds: entries, and the characters of their full source paths
    std::vector<size_t> entries;
    std::vector<size_t> chars;
    // the mapping before which the tree was reserved, or -1
    std::ptrdiff_t reservedAt = -1;
    // time spent by the linking thread in usvfs, and waiting for the walkers
    std::chrono::steady_clock::duration linkTime{};
    std::chrono::steady_clock::duration waitTime{};
  };

  // `walked`, if given, waits for each mapping to be walked before linking it, and links
  // the ones listed from their listing
  void linkMappings(const MappingType& mapping, size_t from, bool showProgress,
                    WalkResults* walked = nullptr);
  static std::string dumpTree();
};

CrashDumpsType crashDumpsType(int type);

std::vector<HANDLE> getRunningUSVFSProcesses();

#endif  // USVFSCONNECTOR_H
