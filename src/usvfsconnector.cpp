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

#include "usvfsconnector.h"
#include "envmodule.h"
#include "multiprocess.h"
#include "organizercore.h"
#include "settings.h"
#include "shared/util.h"
#include "thread_utils.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QProgressDialog>
#include <QTemporaryFile>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <format>
#include <iomanip>
#include <iterator>
#include <memory>
#include <qstandardpaths.h>
#include <scopeguard.h>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <usvfs.h>

#include <tlhelp32.h>

static const char SHMID[] = "mod_organizer_instance";
using namespace MOBase;

namespace
{
bool otherInstanceRunning();
}

std::string to_hex(void* bufferIn, size_t bufferSize)
{
  unsigned char* buffer = static_cast<unsigned char*>(bufferIn);
  std::ostringstream temp;
  temp << std::hex;
  for (size_t i = 0; i < bufferSize; ++i) {
    temp << std::setfill('0') << std::setw(2) << (unsigned int)buffer[i];
    if ((i % 16) == 15) {
      temp << "\n";
    } else {
      temp << " ";
    }
  }
  return temp.str();
}

LogWorker::LogWorker()
    : m_Buffer(1024, '\0'), m_QuitRequested(false),
      m_LogFile(
          qApp->property("dataPath").toString() +
          QString("/logs/usvfs-%1.log")
              .arg(QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd_hh-mm-ss")))
{
  m_LogFile.open(QIODevice::WriteOnly);
  log::debug("usvfs log messages are written to {}", m_LogFile.fileName());
}

LogWorker::~LogWorker() {}

void LogWorker::process()
{
  MOShared::SetThisThreadName("LogWorker");

  int noLogCycles = 0;
  while (!m_QuitRequested) {
    if (usvfsGetLogMessages(&m_Buffer[0], m_Buffer.size(), false)) {
      m_LogFile.write(m_Buffer.c_str());
      m_LogFile.write("\n");
      m_LogFile.flush();
      noLogCycles = 0;
    } else {
      QThread::msleep(std::min(40, noLogCycles) * 5);
      ++noLogCycles;
    }
  }
  emit finished();
}

void LogWorker::exit()
{
  m_QuitRequested = true;
}

LogLevel toUsvfsLogLevel(log::Levels level)
{
  switch (level) {
  case log::Info:
    return LogLevel::Info;
  case log::Warning:
    return LogLevel::Warning;
  case log::Error:
    return LogLevel::Error;
  case log::Debug:  // fall-through
  default:
    return LogLevel::Debug;
  }
}

CrashDumpsType toUsvfsCrashDumpsType(env::CoreDumpTypes type)
{
  switch (type) {
  case env::CoreDumpTypes::None:
    return CrashDumpsType::None;

  case env::CoreDumpTypes::Data:
    return CrashDumpsType::Data;

  case env::CoreDumpTypes::Full:
    return CrashDumpsType::Full;

  case env::CoreDumpTypes::Mini:
  default:
    return CrashDumpsType::Mini;
  }
}

UsvfsConnector::UsvfsConnector()
{
  using namespace std::chrono;

  const auto& s = Settings::instance();

  const LogLevel logLevel = toUsvfsLogLevel(s.diagnostics().logLevel());
  const auto dumpType     = toUsvfsCrashDumpsType(s.diagnostics().coreDumpType());
  const auto delay        = duration_cast<milliseconds>(s.diagnostics().spawnDelay());
  std::string dumpPath =
      MOShared::ToString(OrganizerCore::getGlobalCoreDumpPath(), true);

  usvfsParameters* params = usvfsCreateParameters();

  // one VFS per installation: a Mod Organizer of another folder (another game)
  // running a program at the same time must not share or replace this one
  const std::string instanceName =
      std::string(SHMID) + "_" + MOMultiProcess::installationId().toStdString();
  usvfsSetInstanceName(params, instanceName.c_str());
  usvfsSetDebugMode(params, false);
  usvfsSetLogLevel(params, logLevel);
  usvfsSetCrashDumpType(params, dumpType);
  usvfsSetCrashDumpPath(params, dumpPath.c_str());
  usvfsSetProcessDelay(params, delay.count());

  usvfsInitLogging(false);

  log::debug("initializing usvfs:\n"
             " . instance: {}\n"
             " . log: {}\n"
             " . dump: {} ({})",
             instanceName, usvfsLogLevelToString(logLevel), dumpPath.c_str(),
             usvfsCrashDumpTypeToString(dumpType));

  usvfsCreateVFS(params);
  usvfsFreeParameters(params);

  usvfsClearExecutableBlacklist();
  for (auto exec : s.executablesBlacklist().split(";")) {
    std::wstring buf = exec.toStdWString();
    usvfsBlacklistExecutable(buf.data());
  }

  usvfsClearSkipFileSuffixes();
  for (auto& suffix : s.skipFileSuffixes()) {
    if (suffix.isEmpty()) {
      continue;
    }
    std::wstring buf = suffix.toStdWString();
    usvfsAddSkipFileSuffix(buf.data());
  }

  usvfsClearSkipDirectories();
  for (auto& dir : s.skipDirectories()) {
    std::wstring buf = dir.toStdWString();
    usvfsAddSkipDirectory(buf.data());
  }

  usvfsClearLibraryForceLoads();

  m_OtherInstanceCheck.setInterval(2000);
  connect(&m_OtherInstanceCheck, &QTimer::timeout, this, [this] {
    if (m_HasLastMapping && !m_OtherInstanceResult.isRunning()) {
      m_OtherInstanceResult.setFuture(QtConcurrent::run(&otherInstanceRunning));
    }
  });
  connect(&m_OtherInstanceResult, &QFutureWatcher<bool>::finished, this, [this] {
    // said once, when it makes the next launch rebuild
    if (m_HasLastMapping && m_OtherInstanceResult.result()) {
      log::info("another Mod Organizer is running: the next launch rebuilds the VFS");
      forgetLastMapping();
    }
  });

  m_LogWorker.moveToThread(&m_WorkerThread);

  connect(&m_WorkerThread, SIGNAL(started()), &m_LogWorker, SLOT(process()));
  connect(&m_LogWorker, SIGNAL(finished()), &m_WorkerThread, SLOT(quit()));

  m_WorkerThread.start(QThread::LowestPriority);
}

UsvfsConnector::~UsvfsConnector()
{
  usvfsDisconnectVFS();
  m_LogWorker.exit();
  m_WorkerThread.quit();
  m_WorkerThread.wait();
}

namespace
{

bool sameMapping(const MappingType& a, const MappingType& b)
{
  return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                    [](const Mapping& x, const Mapping& y) {
                      return x.isDirectory == y.isDirectory &&
                             x.createTarget == y.createTarget &&
                             x.source.compare(y.source, Qt::CaseInsensitive) == 0 &&
                             x.destination.compare(y.destination,
                                                   Qt::CaseInsensitive) == 0;
                    });
}

// what differs between two mappings, for the log: their sizes and the first entry that
// is not the same
QString mappingChange(const MappingType& now, const MappingType& last)
{
  QString text = QString("%1 mappings, %2 before").arg(now.size()).arg(last.size());
  const size_t common = std::min(now.size(), last.size());
  for (size_t i = 0; i < common; ++i) {
    const Mapping& a = now[i];
    const Mapping& b = last[i];
    if (a.isDirectory != b.isDirectory || a.createTarget != b.createTarget ||
        a.source.compare(b.source, Qt::CaseInsensitive) != 0 ||
        a.destination.compare(b.destination, Qt::CaseInsensitive) != 0) {
      return text + QString("; the first to differ is #%1, %2 -> %3, which was %4 -> %5")
                        .arg(i)
                        .arg(a.source, a.destination, b.source, b.destination);
    }
  }
  return text;
}

bool sameTime(const FILETIME& a, const FILETIME& b)
{
  return a.dwLowDateTime == b.dwLowDateTime && a.dwHighDateTime == b.dwHighDateTime;
}

std::wstring lowerCase(const wchar_t* s)
{
  std::wstring r(s);
  CharLowerBuffW(r.data(), static_cast<DWORD>(r.size()));
  return r;
}

// the entries of a folder, without . and ..; calls f(name, data) for each
template <class F>
bool forEachEntry(const std::wstring& folder, F&& f)
{
  WIN32_FIND_DATAW data;
  HANDLE h = FindFirstFileExW((folder + L"\\*").c_str(), FindExInfoBasic, &data,
                              FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
  if (h == INVALID_HANDLE_VALUE) {
    return GetLastError() == ERROR_FILE_NOT_FOUND;
  }

  do {
    if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0) {
      f(data);
    }
  } while (FindNextFileW(h, &data));

  FindClose(h);
  return true;
}

std::vector<std::wstring> sortedNames(const std::wstring& folder)
{
  std::vector<std::wstring> names;
  forEachEntry(folder, [&](const WIN32_FIND_DATAW& data) {
    names.push_back(lowerCase(data.cFileName));
  });
  std::sort(names.begin(), names.end());
  return names;
}

// usvfsVirtualLinkDirectoryListing, which only the usvfs builds that link a directory
// from a listing have; MO2_VFS_NO_LISTING links everything from the disk, as before
using LinkDirectoryListing = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, unsigned int, LPCWSTR);

LinkDirectoryListing linkDirectoryListing()
{
  static const LinkDirectoryListing f = [] {
    if (qEnvironmentVariableIsSet("MO2_VFS_NO_LISTING")) {
      return LinkDirectoryListing(nullptr);
    }
    return reinterpret_cast<LinkDirectoryListing>(GetProcAddress(
        GetModuleHandleW(L"usvfs_x64.dll"), "usvfsVirtualLinkDirectoryListing"));
  }();
  return f;
}

// usvfsVirtualLinkReserve, which only the usvfs builds that can size the tree up front
// have; MO2_VFS_NO_RESERVE leaves the tree to grow by doubling, as before
using LinkReserve = BOOL(WINAPI*)(size_t, size_t);

LinkReserve linkReserve()
{
  static const LinkReserve f = [] {
    if (qEnvironmentVariableIsSet("MO2_VFS_NO_RESERVE")) {
      return LinkReserve(nullptr);
    }
    return reinterpret_cast<LinkReserve>(
        GetProcAddress(GetModuleHandleW(L"usvfs_x64.dll"), "usvfsVirtualLinkReserve"));
  }();
  return f;
}

bool otherInstanceRunning()
{
  // for tests on a copy with its own instance name, next to a real MO2
  static const bool ignore = qEnvironmentVariableIsSet("MO2_VFS_REUSE_IGNORE_OTHERS");
  if (ignore) {
    return false;
  }

  const DWORD self = GetCurrentProcessId();
  HANDLE snapshot  = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return true;
  }

  // only a Mod Organizer of this folder shares this VFS instance name; one
  // that cannot be inspected counts as running
  wchar_t ownPath[MAX_PATH * 4] = {};
  DWORD ownSize                 = static_cast<DWORD>(std::size(ownPath));
  const bool haveOwn =
      QueryFullProcessImageNameW(GetCurrentProcess(), 0, ownPath, &ownSize) != FALSE;

  bool found = false;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  for (BOOL more = Process32FirstW(snapshot, &entry); more && !found;
       more      = Process32NextW(snapshot, &entry)) {
    if (entry.th32ProcessID == self ||
        _wcsicmp(entry.szExeFile, L"ModOrganizer.exe") != 0) {
      continue;
    }

    found = true;
    if (!haveOwn) {
      continue;
    }

    HANDLE process =
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
    if (process == nullptr) {
      continue;
    }

    wchar_t path[MAX_PATH * 4] = {};
    DWORD size                 = static_cast<DWORD>(std::size(path));
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
      found = _wcsicmp(path, ownPath) == 0;
    }
    CloseHandle(process);
  }

  CloseHandle(snapshot);
  return found;
}

}  // namespace

void UsvfsConnector::forgetLastMapping()
{
  m_HasLastMapping = false;
  m_LastMapping.clear();
  m_LastFolders.clear();
  m_OtherInstanceCheck.stop();
}

// The time of a folder is read before its entries are listed, so a change made while
// it is walked shows up as a change the next time.
std::vector<UsvfsConnector::MappedFolder>
UsvfsConnector::walkMapping(const std::wstring& source, bool isDirectory,
                            size_t index, bool keepNames, std::wstring* listing,
                            bool* isListed)
{
  std::vector<MappedFolder> folders;
  if (isListed != nullptr) {
    *isListed = false;
  }

  WIN32_FILE_ATTRIBUTE_DATA attributes;
  if (!GetFileAttributesExW(source.c_str(), GetFileExInfoStandard, &attributes)) {
    // nothing there yet: something appearing there is a change
    folders.push_back({source, FILETIME{}, index, {}});
    return folders;
  }

  if (!isDirectory) {
    folders.push_back({source, attributes.ftLastWriteTime, index, {}});
    return folders;
  }

  // The time of a folder is asked to the folder itself: the copy the listing of its
  // parent gives can lag behind on NTFS, and the check reads the folder itself.
  std::vector<std::wstring> pending{source};

  while (!pending.empty()) {
    std::wstring folder = std::move(pending.back());
    pending.pop_back();

    MappedFolder recorded{folder, FILETIME{}, index, {}};
    if (folder == source) {
      recorded.writeTime = attributes.ftLastWriteTime;
    } else if (WIN32_FILE_ATTRIBUTE_DATA a; GetFileAttributesExW(
                   folder.c_str(), GetFileExInfoStandard, &a)) {
      recorded.writeTime = a.ftLastWriteTime;
    }

    // the path of the folder relative to the source, as the listing gives it
    const std::wstring prefix =
        listing == nullptr || folder.size() <= source.size()
            ? std::wstring()
            : folder.substr(source.size() + 1) + L"\\";

    const bool isRead = forEachEntry(folder, [&](const WIN32_FIND_DATAW& data) {
      const bool isFolder = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
      if (isFolder) {
        pending.push_back(folder + L"\\" + data.cFileName);
      }
      if (keepNames) {
        recorded.names.push_back(lowerCase(data.cFileName));
      }
      if (listing != nullptr) {
        listing->append(prefix);
        listing->append(data.cFileName);
        if (isFolder) {
          listing->push_back(L'\\');
        }
        listing->push_back(L'\0');
      }
    });
    if (!isRead) {
      // a folder that could not be read, as one too deep for MAX_PATH: usvfs reads the
      // whole mapping itself
      listing = nullptr;
    }
    std::sort(recorded.names.begin(), recorded.names.end());
    folders.push_back(std::move(recorded));
  }

  if (listing != nullptr && isListed != nullptr) {
    listing->push_back(L'\0');
    *isListed = true;
  }

  return folders;
}

void UsvfsConnector::recordFolders(const MappingType& mapping, size_t from)
{
  std::erase_if(m_LastFolders, [from](const MappedFolder& f) {
    return f.mapping >= from;
  });

  for (size_t i = from; i < mapping.size(); ++i) {
    auto folders =
        walkMapping(QDir::toNativeSeparators(mapping[i].source).toStdWString(),
                    mapping[i].isDirectory, i, i >= m_TailStart);
    std::move(folders.begin(), folders.end(), std::back_inserter(m_LastFolders));
  }
}

UsvfsConnector::Reuse UsvfsConnector::howToReuse(const MappingType& mapping)
{
  // the reason of every rebuild is logged at info: a rebuild costs seconds a reuse saves
  if (!m_HasLastMapping) {
    log::info("no VFS to reuse (first launch, or another Mod Organizer ran), building it");
    return Reuse::None;
  }

  if (!sameMapping(mapping, m_LastMapping)) {
    log::info("the mapping changed, rebuilding the VFS: {}",
              mappingChange(mapping, m_LastMapping));
    return Reuse::None;
  }

  if (otherInstanceRunning()) {
    log::info("another Mod Organizer is running, rebuilding the VFS");
    return Reuse::None;
  }

  // the folders are checked on several threads: one after the other, the 50,000 folders
  // of a large setup took 370 ms of each launch
  enum FolderState : char
  {
    Same,
    Changed,
    Gone
  };
  std::vector<char> states(m_LastFolders.size(), Same);
  if (!m_LastFolders.empty()) {
    const std::size_t threads =
        std::clamp<std::size_t>(Settings::instance().refreshThreadCount(), 1, 16);
    const std::size_t chunk = (m_LastFolders.size() + threads - 1) / threads;
    std::vector<std::thread> workers;
    for (std::size_t first = 0; first < m_LastFolders.size(); first += chunk) {
      workers.push_back(MOShared::startSafeThread([this, &states, first, chunk] {
        const std::size_t last = std::min(first + chunk, m_LastFolders.size());
        for (std::size_t i = first; i < last; ++i) {
          const MappedFolder& folder = m_LastFolders[i];
          WIN32_FILE_ATTRIBUTE_DATA attributes;
          const bool exists = GetFileAttributesExW(folder.path.c_str(),
                                                   GetFileExInfoStandard, &attributes);
          if (exists ? sameTime(attributes.ftLastWriteTime, folder.writeTime)
                     : sameTime(FILETIME{}, folder.writeTime)) {
            // the same time, or still missing
            continue;
          }
          states[i] = exists ? Changed : Gone;
        }
      }));
    }
    for (std::thread& worker : workers) {
      worker.join();
    }
  }

  bool changed = false;
  for (std::size_t i = 0; i < m_LastFolders.size(); ++i) {
    const MappedFolder& folder = m_LastFolders[i];
    if (states[i] == Same) {
      continue;
    }
    const bool exists = states[i] == Changed;

    if (folder.mapping < m_TailStart || !exists) {
      log::info("{} {}, rebuilding the VFS", QString::fromStdWString(folder.path),
                exists ? "changed" : "is gone");
      return Reuse::None;
    }

    // a tail folder can only have gained entries
    const std::vector<std::wstring> now = sortedNames(folder.path);
    if (!std::includes(now.begin(), now.end(), folder.names.begin(),
                       folder.names.end())) {
      log::info("entries were removed from {}, rebuilding the VFS",
                QString::fromStdWString(folder.path));
      return Reuse::None;
    }

    changed = true;
  }

  return changed ? Reuse::Tail : Reuse::All;
}

void UsvfsConnector::linkMappings(const MappingType& mapping, size_t from,
                                  bool showProgress, WalkResults* walked)
{
  std::unique_ptr<QProgressDialog> progress;
  if (showProgress) {
    progress = std::make_unique<QProgressDialog>(qApp->activeWindow());
    progress->setLabelText(tr("Preparing vfs"));
    progress->setMaximum(static_cast<int>(mapping.size() - from));
    progress->show();
  }

  // the window is kept alive every 50 ms rather than every 10 mappings: ten large
  // mods, or a wait for the walk, held it up to a second
  QElapsedTimer sinceEvents;
  sinceEvents.start();
  const auto keepAlive = [&sinceEvents] {
    if (sinceEvents.elapsed() >= 50) {
      QCoreApplication::processEvents();
      sinceEvents.restart();
    }
  };

  int value = 0;
  for (size_t i = from; i < mapping.size(); ++i) {
    const Mapping& map = mapping[i];

    if (progress) {
      if (progress->wasCanceled()) {
        usvfsClearVirtualMappings();
        forgetLastMapping();
        throw UsvfsConnectorException("VFS mapping canceled by user");
      }
      progress->setValue(value);
    }
    ++value;
    keepAlive();

    // Once every mapping is walked, the tree is given the room what is left to link
    // needs: usvfs otherwise doubles it, copying it whole, each time it is full, and
    // the last doublings of a large setup took a third of the linking.
    if (walked != nullptr && walked->reservedAt < 0 && linkReserve() != nullptr &&
        walked->finished.load() == mapping.size()) {
      size_t entries = 0, chars = 0;
      for (size_t j = i; j < mapping.size(); ++j) {
        entries += walked->entries[j];
        chars += walked->chars[j];
      }
      linkReserve()(entries, chars);
      walked->reservedAt = static_cast<std::ptrdiff_t>(i);
    }

    // the folders of a mapping are noted before it is linked
    if (walked != nullptr && !walked->done[i].load()) {
      const auto waitStart = std::chrono::steady_clock::now();
      while (!walked->done[i].load()) {
        keepAlive();
        // a short wait, so that the window is not left for long
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      walked->waitTime += std::chrono::steady_clock::now() - waitStart;
    }
    const auto linkStart = std::chrono::steady_clock::now();
    ON_BLOCK_EXIT([&] {
      if (walked != nullptr) {
        walked->linkTime += std::chrono::steady_clock::now() - linkStart;
      }
    });

    const unsigned int flags =
        (map.createTarget ? LINKFLAG_CREATETARGET : 0) | LINKFLAG_RECURSIVE;
    if (map.isDirectory && walked != nullptr && walked->isListed[i] &&
        linkDirectoryListing() != nullptr) {
      // what the walk read, rather than usvfs reading it all again
      linkDirectoryListing()(map.source.toStdWString().c_str(),
                             map.destination.toStdWString().c_str(), flags,
                             walked->listings[i].c_str());
      std::wstring().swap(walked->listings[i]);
    } else if (map.isDirectory) {
      usvfsVirtualLinkDirectoryStatic(map.source.toStdWString().c_str(),
                                      map.destination.toStdWString().c_str(), flags);
    } else {
      usvfsVirtualLinkFile(map.source.toStdWString().c_str(),
                           map.destination.toStdWString().c_str(), 0);
    }
  }
}

std::string UsvfsConnector::dumpTree()
{
  // only the check of a reused tree needs it, and the import library has only what the
  // official exe uses
  using CreateVFSDump = BOOL(WINAPI*)(LPSTR, size_t*);
  const auto createDump = reinterpret_cast<CreateVFSDump>(
      GetProcAddress(GetModuleHandleW(L"usvfs_x64.dll"), "usvfsCreateVFSDump"));
  if (createDump == nullptr) {
    return {};
  }

  size_t size = 0;
  createDump(nullptr, &size);
  std::string dump(size + 1, '\0');
  size = dump.size();
  createDump(dump.data(), &size);
  dump.resize(strnlen(dump.data(), dump.size()));
  return dump;
}

void UsvfsConnector::updateMapping(
    const MappingType& mapping,
    const std::vector<std::pair<std::wstring, size_t>>* fileCounts)
{
  const auto start = std::chrono::high_resolution_clock::now();
  const auto msSinceStart = [&start] {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::high_resolution_clock::now() - start)
        .count();
  };

  static const bool verify = qEnvironmentVariableIsSet("MO2_VERIFY_VFS_REUSE");

  // the overwrite mapping and everything after it make the tail
  const QString overwrite =
      QDir::toNativeSeparators(Settings::instance().paths().overwrite());
  size_t tailStart = mapping.size();
  for (size_t i = 0; i < mapping.size(); ++i) {
    if (mapping[i].source.compare(overwrite, Qt::CaseInsensitive) == 0) {
      tailStart = i;
      break;
    }
  }

  Reuse reuse = Reuse::None;
  if (m_HasLastMapping && tailStart != m_TailStart) {
    log::info("overwrite moved in the mapping (#{} to #{}), rebuilding the VFS", m_TailStart,
              tailStart);
  } else {
    reuse = howToReuse(mapping);
  }

  if (reuse != Reuse::None) {
    if (reuse == Reuse::Tail) {
      // noted first, as for a full build
      recordFolders(mapping, m_TailStart);
      linkMappings(mapping, m_TailStart, false);
    }

    log::info("VFS reused{} in {} ms",
              reuse == Reuse::Tail ? ", overwrite relinked" : "", msSinceStart());

    if (!verify) {
      return;
    }

    const std::string reused = dumpTree();
    forgetLastMapping();
    updateMapping(mapping);
    if (dumpTree() != reused) {
      log::error("vfs reuse: the reused tree differs from a new one");
    } else {
      log::info("vfs reuse: the reused tree is the same as a new one");
    }
    return;
  }

  log::debug("Updating VFS mappings...");

  forgetLastMapping();
  m_TailStart = tailStart;

  // The folders are noted on other threads while usvfs links; linking a mapping waits
  // until its folders are noted, so a change made meanwhile shows up as a change the
  // next time. The walk also lists what each directory mapping holds, which usvfs then
  // links from rather than reading the disk again, when its DLL can.
  std::vector<std::wstring> sources;
  sources.reserve(mapping.size());
  for (const Mapping& map : mapping) {
    sources.push_back(QDir::toNativeSeparators(map.source).toStdWString());
  }

  std::vector<std::vector<MappedFolder>> walked(mapping.size());
  WalkResults results;
  results.done = std::make_unique<std::atomic<bool>[]>(mapping.size());
  results.listings.resize(mapping.size());
  results.isListed.assign(mapping.size(), 0);
  results.entries.assign(mapping.size(), 0);
  results.chars.assign(mapping.size(), 0);
  const bool wantListings = linkDirectoryListing() != nullptr;

  std::atomic<size_t> next      = 0;
  std::atomic<bool> stopWalking = false;
  const unsigned walkerCount    = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
  std::vector<std::thread> walkers;
  for (unsigned w = 0; w < walkerCount; ++w) {
    walkers.emplace_back([&] {
      for (size_t i = next++; i < mapping.size() && !stopWalking; i = next++) {
        bool isListed = false;
        walked[i]     = walkMapping(sources[i], mapping[i].isDirectory, i,
                                    i >= tailStart,
                                    wantListings ? &results.listings[i] : nullptr,
                                    &isListed);
        results.isListed[i] = isListed;
        if (isListed) {
          const std::wstring& listing = results.listings[i];
          for (size_t at = 0; at < listing.size() && listing[at] != L'\0';
               at = listing.find(L'\0', at) + 1) {
            const size_t end = listing.find(L'\0', at);
            ++results.entries[i];
            results.chars[i] += sources[i].size() + 1 + (end - at);
          }
        }
        results.done[i].store(true);
        ++results.finished;
      }
    });
  }

  // the threads use locals: they must be done before leaving, also on a cancel
  ON_BLOCK_EXIT([&]() {
    stopWalking = true;
    for (std::thread& walker : walkers) {
      if (walker.joinable()) {
        walker.join();
      }
    }
  });

  usvfsClearVirtualMappings();

  // The tree is sized before linking from the files the directory structure counts in
  // each mapped folder: the walk only ends with the linking, too late for it. About one
  // folder for eight files, and 64 characters for a path below its mod folder.
  if (fileCounts != nullptr && linkReserve() != nullptr) {
    const auto key = [](std::wstring path) {
      std::replace(path.begin(), path.end(), L'/', L'\\');
      while (!path.empty() && path.back() == L'\\') {
        path.pop_back();
      }
      return lowerCase(path.c_str());
    };

    std::unordered_map<std::wstring, size_t> counts;
    counts.reserve(fileCounts->size());
    for (const auto& [path, count] : *fileCounts) {
      counts.emplace(key(path), count);
    }

    size_t entries = 0, chars = 0;
    for (size_t i = 0; i < mapping.size(); ++i) {
      if (!mapping[i].isDirectory) {
        continue;
      }
      const auto it = counts.find(key(sources[i]));
      if (it != counts.end()) {
        const size_t n = it->second + it->second / 8;
        entries += n;
        chars += n * (sources[i].size() + 1 + 64);
      }
    }

    if (entries > 0) {
      linkReserve()(entries, chars);
      results.reservedAt = 0;
      log::debug("VFS tree reserved for {} entries, {} characters", entries, chars);
    }
  }

  linkMappings(mapping, 0, true, &results);

  for (std::thread& walker : walkers) {
    walker.join();
  }
  for (auto& folders : walked) {
    std::move(folders.begin(), folders.end(), std::back_inserter(m_LastFolders));
  }

  m_LastMapping    = mapping;
  m_HasLastMapping = true;

  m_OtherInstanceCheck.start();

  const auto listed = std::count(results.isListed.begin(), results.isListed.end(), 1);
  using std::chrono::duration_cast;
  using std::chrono::milliseconds;
  log::info("VFS built from {} mappings ({} from listings) and {} folders in {} ms "
            "(linking {} ms, waiting for the walk {} ms, tree reserved {})",
            mapping.size(), listed, m_LastFolders.size(), msSinceStart(),
            duration_cast<milliseconds>(results.linkTime).count(),
            duration_cast<milliseconds>(results.waitTime).count(),
            results.reservedAt < 0
                ? std::string("never")
                : std::format("before mapping #{}", results.reservedAt));

  // checks only: links everything from the disk again and compares the trees
  static const bool verifyListing = qEnvironmentVariableIsSet("MO2_VERIFY_VFS_LISTING");
  if (verifyListing && listed > 0) {
    const std::string fromListings = dumpTree();
    usvfsClearVirtualMappings();
    linkMappings(mapping, 0, false);
    if (dumpTree() != fromListings) {
      log::error("vfs listing: the tree built from the listings differs from one "
                 "built from the disk");
    } else {
      log::info("vfs listing: the tree built from the listings is the same as one "
                "built from the disk");
    }
  }
}

void UsvfsConnector::updateParams(MOBase::log::Levels logLevel,
                                  env::CoreDumpTypes coreDumpType,
                                  const QString& crashDumpsPath,
                                  std::chrono::seconds spawnDelay,
                                  QString executableBlacklist,
                                  const QStringList& skipFileSuffixes,
                                  const QStringList& skipDirectories)
{
  using namespace std::chrono;

  // skipped suffixes and folders change what a build links
  forgetLastMapping();

  usvfsParameters* p = usvfsCreateParameters();

  usvfsSetDebugMode(p, FALSE);
  usvfsSetLogLevel(p, toUsvfsLogLevel(logLevel));
  usvfsSetCrashDumpType(p, toUsvfsCrashDumpsType(coreDumpType));
  usvfsSetCrashDumpPath(p, crashDumpsPath.toStdString().c_str());
  usvfsSetProcessDelay(p, duration_cast<milliseconds>(spawnDelay).count());

  usvfsUpdateParameters(p);
  usvfsFreeParameters(p);

  usvfsClearExecutableBlacklist();
  for (auto exec : executableBlacklist.split(";")) {
    std::wstring buf = exec.toStdWString();
    usvfsBlacklistExecutable(buf.data());
  }

  usvfsClearSkipFileSuffixes();
  for (auto& suffix : skipFileSuffixes) {
    if (suffix.isEmpty()) {
      continue;
    }
    std::wstring buf = suffix.toStdWString();
    usvfsAddSkipFileSuffix(buf.data());
  }

  usvfsClearSkipDirectories();
  for (auto& dir : skipDirectories) {
    std::wstring buf = dir.toStdWString();
    usvfsAddSkipDirectory(buf.data());
  }
}

void UsvfsConnector::updateForcedLibraries(
    const QList<MOBase::ExecutableForcedLoadSetting>& forcedLibraries)
{
  usvfsClearLibraryForceLoads();
  for (auto setting : forcedLibraries) {
    if (setting.enabled()) {
      usvfsForceLoadLibrary(setting.process().toStdWString().data(),
                            setting.library().toStdWString().data());
    }
  }
}

std::vector<HANDLE> getRunningUSVFSProcesses()
{
  std::vector<DWORD> pids;

  {
    size_t count  = 0;
    DWORD* buffer = nullptr;
    if (!::usvfsGetVFSProcessList2(&count, &buffer)) {
      log::error("failed to get usvfs process list");
      return {};
    }

    if (buffer) {
      pids.assign(buffer, buffer + count);
      std::free(buffer);
    }
  }

  const auto thisPid = GetCurrentProcessId();
  std::vector<HANDLE> v;

  const auto rights =
      PROCESS_QUERY_LIMITED_INFORMATION |     // exit code, image name, etc.
      SYNCHRONIZE |                           // wait functions
      PROCESS_SET_QUOTA | PROCESS_TERMINATE;  // add to job

  for (auto&& pid : pids) {
    if (pid == thisPid) {
      continue;  // obviously don't wait for MO process
    }

    HANDLE handle = ::OpenProcess(rights, FALSE, pid);

    if (handle == INVALID_HANDLE_VALUE) {
      const auto e = GetLastError();

      log::warn("failed to open usvfs process {}: {}", pid, formatSystemMessage(e));

      continue;
    }

    v.push_back(handle);
  }

  return v;
}
