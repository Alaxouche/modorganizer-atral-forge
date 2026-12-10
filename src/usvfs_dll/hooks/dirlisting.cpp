#include "dirlisting.h"
#include "shortnames.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/replace.hpp>
#include <boost/filesystem.hpp>

#include <stringcast.h>
#include <stringutils.h>
#include <treegeneration.h>

#include "../hookcallcontext.h"
#include "../hookcontext.h"
#include "missing.h"
#include "../stats.h"

namespace ush = usvfs::shared;

namespace usvfs::listing
{

namespace
{

  // ---------------------------------------------------------------------------
  // maps keyed by handle, split in shards so threads rarely wait on each other

  template <class Value>
  class HandleMap
  {
  public:
    void put(HANDLE handle, Value value)
    {
      Shard& s = shard(handle);
      std::unique_lock lock(s.mutex);
      s.map[handle] = std::move(value);
    }

    std::optional<Value> get(HANDLE handle) const
    {
      const Shard& s = shard(handle);
      std::shared_lock lock(s.mutex);
      const auto iter = s.map.find(handle);
      if (iter == s.map.end()) {
        return std::nullopt;
      }
      return iter->second;
    }

    bool erase(HANDLE handle)
    {
      Shard& s = shard(handle);
      {
        std::shared_lock lock(s.mutex);
        if (s.map.find(handle) == s.map.end()) {
          return false;
        }
      }
      std::unique_lock lock(s.mutex);
      return s.map.erase(handle) > 0;
    }

  private:
    static constexpr size_t ShardCount = 64;

    struct Shard
    {
      mutable std::shared_mutex mutex;
      std::unordered_map<HANDLE, Value> map;
    };

    Shard& shard(HANDLE handle)
    {
      return m_Shards[(reinterpret_cast<uintptr_t>(handle) >> 2) % ShardCount];
    }

    const Shard& shard(HANDLE handle) const
    {
      return m_Shards[(reinterpret_cast<uintptr_t>(handle) >> 2) % ShardCount];
    }

    Shard m_Shards[ShardCount];
  };

  // ---------------------------------------------------------------------------
  // where the fields of a directory record are, per information class

  struct Layout
  {
    ULONG nameOffset;        // the name follows the fixed part
    ULONG nameLengthOffset;  // in bytes
    int attributesOffset = -1;
    int shortLengthOffset = -1;
    int shortNameOffset   = -1;
  };

  template <class Record>
  Layout layoutOf()
  {
    Layout layout{static_cast<ULONG>(offsetof(Record, FileName)),
                  static_cast<ULONG>(offsetof(Record, FileNameLength))};
    if constexpr (requires(Record r) { r.FileAttributes; }) {
      layout.attributesOffset = static_cast<int>(offsetof(Record, FileAttributes));
    }
    if constexpr (requires(Record r) { r.ShortName; }) {
      layout.shortLengthOffset = static_cast<int>(offsetof(Record, ShortNameLength));
      layout.shortNameOffset   = static_cast<int>(offsetof(Record, ShortName));
    }
    return layout;
  }

  std::optional<Layout> layoutFor(FILE_INFORMATION_CLASS fileInformationClass)
  {
    switch (fileInformationClass) {
    case FileDirectoryInformation:
      return layoutOf<FILE_DIRECTORY_INFORMATION>();
    case FileFullDirectoryInformation:
      return layoutOf<FILE_FULL_DIR_INFORMATION>();
    case FileBothDirectoryInformation:
      return layoutOf<FILE_BOTH_DIR_INFORMATION>();
    case FileNamesInformation:
      return layoutOf<FILE_NAMES_INFORMATION>();
    case FileIdBothDirectoryInformation:
      return layoutOf<FILE_ID_BOTH_DIR_INFORMATION>();
    case FileIdFullDirectoryInformation:
      return layoutOf<FILE_ID_FULL_DIR_INFORMATION>();
    case FileIdExtdDirectoryInformation:
      return layoutOf<FILE_ID_EXTD_DIR_INFORMATION>();
    case FileIdExtdBothDirectoryInformation:
      return layoutOf<FILE_ID_EXTD_BOTH_DIR_INFORMATION>();
    case FileId64ExtdDirectoryInformation:
      return layoutOf<FILE_ID_64_EXTD_DIR_INFORMATION>();
    case FileId64ExtdBothDirectoryInformation:
      return layoutOf<FILE_ID_64_EXTD_BOTH_DIR_INFORMATION>();
    case FileIdAllExtdDirectoryInformation:
      return layoutOf<FILE_ID_ALL_EXTD_DIR_INFORMATION>();
    case FileIdAllExtdBothDirectoryInformation:
      return layoutOf<FILE_ID_ALL_EXTD_BOTH_DIR_INFORMATION>();
    default:
      return std::nullopt;
    }
  }

  ULONG readULong(const std::byte* p)
  {
    ULONG value;
    std::memcpy(&value, p, sizeof(value));
    return value;
  }

  void writeULong(std::byte* p, ULONG value) { std::memcpy(p, &value, sizeof(value)); }

  std::wstring_view recordName(const std::byte* record, const Layout& layout)
  {
    const ULONG bytes = readULong(record + layout.nameLengthOffset);
    return {reinterpret_cast<const wchar_t*>(record + layout.nameOffset),
            bytes / sizeof(wchar_t)};
  }

  std::wstring upper(std::wstring_view s) { return ush::to_upper(std::wstring(s)); }

  // ---------------------------------------------------------------------------
  // a listing, the records one after the other without padding

  struct Listing
  {
    std::vector<std::byte> data;
    std::vector<std::pair<size_t, size_t>> records;  // offset and size in data

    void add(const std::byte* record, size_t size)
    {
      records.emplace_back(data.size(), size);
      data.insert(data.end(), record, record + size);
    }
  };

  // the state of a handle being listed
  struct HandleState
  {
    std::mutex mutex;
    std::shared_ptr<const Listing> listing;  // null: the directory is not virtual
    size_t next = 0;
  };

  HandleMap<std::wstring> g_SearchPaths;
  HandleMap<std::shared_ptr<HandleState>> g_States;
  HandleMap<bool> g_Writable;

  std::atomic<uint64_t> g_Changes{0};

  // ---------------------------------------------------------------------------
  // listings kept for the next handles of a directory

  struct Kept
  {
    std::shared_ptr<const Listing> listing;  // null: not virtual
    uint64_t changes;
    LONG64 generation;
    ULONGLONG time;
  };

  std::shared_mutex g_KeptMutex;
  std::unordered_map<std::wstring, Kept> g_Kept;

  ULONGLONG keepFor()
  {
    static const ULONGLONG ms = [] {
      wchar_t buffer[32];
      const DWORD length =
          GetEnvironmentVariableW(L"USVFS_DIRCACHE_TTL_MS", buffer, ARRAYSIZE(buffer));
      if (length > 0 && length < ARRAYSIZE(buffer)) {
        return static_cast<ULONGLONG>(_wtoi64(buffer));
      }
      return 30000ULL;
    }();
    return ms;
  }

  std::optional<std::shared_ptr<const Listing>> findKept(const std::wstring& key)
  {
    std::shared_lock lock(g_KeptMutex);
    const auto iter = g_Kept.find(key);
    if (iter == g_Kept.end()) {
      return std::nullopt;
    }
    const Kept& kept = iter->second;
    if (kept.changes != g_Changes.load() || kept.generation != ush::treeGeneration() ||
        GetTickCount64() - kept.time > keepFor()) {
      return std::nullopt;
    }
    return kept.listing;
  }

  void keep(const std::wstring& key, const std::shared_ptr<const Listing>& listing,
            uint64_t changes, LONG64 generation)
  {
    std::unique_lock lock(g_KeptMutex);
    if (g_Kept.size() >= 4096) {
      g_Kept.clear();
    }
    g_Kept[key] = Kept{listing, changes, generation, GetTickCount64()};
  }

  // ---------------------------------------------------------------------------
  // reading directories

  // reads all the records of an open directory, calling onRecord for each
  template <class OnRecord>
  NTSTATUS readAll(HANDLE handle, FILE_INFORMATION_CLASS fileInformationClass,
                   PUNICODE_STRING pattern, bool restart, const Layout& layout,
                   OnRecord&& onRecord)
  {
    std::vector<std::byte> buffer(64 * 1024);
    bool first      = true;
    NTSTATUS status = STATUS_SUCCESS;
    for (;;) {
      IO_STATUS_BLOCK iosb{};
      status = ::NtQueryDirectoryFile(handle, nullptr, nullptr, nullptr, &iosb,
                                      buffer.data(), static_cast<ULONG>(buffer.size()),
                                      fileInformationClass, FALSE,
                                      first ? pattern : nullptr,
                                      first && restart ? TRUE : FALSE);
      if (status == STATUS_BUFFER_OVERFLOW && iosb.Information == 0 &&
          buffer.size() < 1024 * 1024) {
        buffer.resize(buffer.size() * 2);
        continue;
      }
      first = false;
      if (status != STATUS_SUCCESS || iosb.Information == 0) {
        break;
      }

      size_t offset = 0;
      for (;;) {
        const std::byte* record = buffer.data() + offset;
        const ULONG next        = readULong(record);
        const size_t size =
            layout.nameOffset + readULong(record + layout.nameLengthOffset);
        onRecord(record, size);
        if (next == 0) {
          break;
        }
        offset += next;
        if (offset >= iosb.Information) {
          break;
        }
      }
    }
    return status;
  }

  HANDLE openDirectory(const std::wstring& path)
  {
    std::wstring ntPath = path;
    std::replace(ntPath.begin(), ntPath.end(), L'/', L'\\');
    while (ntPath.size() > 3 && ntPath.back() == L'\\') {
      ntPath.pop_back();
    }
    if (!ush::startswith(ntPath.c_str(), LR"(\??\)")) {
      if (ush::startswith(ntPath.c_str(), LR"(\\?\)")) {
        ntPath[1] = L'?';
      } else if (ush::startswith(ntPath.c_str(), LR"(\\)")) {
        ntPath = LR"(\??\UNC\)" + ntPath.substr(2);
      } else {
        ntPath = LR"(\??\)" + ntPath;
      }
    }

    UNICODE_STRING name;
    name.Buffer        = ntPath.data();
    name.Length        = static_cast<USHORT>(ntPath.size() * sizeof(wchar_t));
    name.MaximumLength = name.Length;

    OBJECT_ATTRIBUTES attributes{};
    attributes.Length     = sizeof(attributes);
    attributes.ObjectName = &name;
    attributes.Attributes = 0x40;  // OBJ_CASE_INSENSITIVE

    HANDLE handle = INVALID_HANDLE_VALUE;
    IO_STATUS_BLOCK iosb{};
    const NTSTATUS status = ::NtOpenFile(
        &handle, FILE_LIST_DIRECTORY | SYNCHRONIZE, &attributes, &iosb,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        FILE_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_FOR_BACKUP_INTENT);
    return status == STATUS_SUCCESS ? handle : INVALID_HANDLE_VALUE;
  }

  // an entry the tree maps into the listed directory from elsewhere
  struct VirtualEntry
  {
    std::wstring name;        // its name in the listed directory
    std::wstring sourceDir;   // the directory it really is in
    std::wstring sourceName;  // its name there
    std::optional<std::vector<std::byte>> record;
  };

  // the entries of the tree to read from one source directory
  struct SourceDirectory
  {
    std::wstring path;
    // upper-case name in the source directory -> entries
    std::unordered_map<std::wstring, std::vector<size_t>> wanted;
  };

  // whether an open directory handle is the directory at this path (C:\a\b): the file
  // system gives the path of the handle without its drive
  bool sameDirectory(HANDLE handle, const std::wstring& path)
  {
    if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') {
      return false;
    }
    alignas(ULONG) std::byte buffer[sizeof(ULONG) + 2048 * sizeof(wchar_t)];
    IO_STATUS_BLOCK iosb{};
    NTSTATUS status;
    {
      FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
      status = ::NtQueryInformationFile(handle, &iosb, buffer, sizeof(buffer),
                                        FileNameInformation);
    }
    if (status != STATUS_SUCCESS) {
      return false;
    }
    const ULONG length = readULong(buffer);
    if (length > sizeof(buffer) - sizeof(ULONG)) {
      return false;
    }
    std::wstring_view name(reinterpret_cast<const wchar_t*>(buffer + sizeof(ULONG)),
                           length / sizeof(wchar_t));
    while (name.size() > 1 && name.back() == L'\\') {
      name.remove_suffix(1);
    }
    const std::wstring_view expected = std::wstring_view(path).substr(2);
    return name.size() == expected.size() &&
           _wcsnicmp(name.data(), expected.data(), name.size()) == 0;
  }

  // the record of an entry, from the record of its file as its source directory lists it
  void fillEntry(VirtualEntry& entry, const std::byte* record, const Layout& layout)
  {
    if (entry.record) {
      return;
    }
    // the fixed part as read, then the name it has in the listed directory
    std::vector<std::byte> out(layout.nameOffset + entry.name.size() * sizeof(wchar_t));
    std::memcpy(out.data(), record, layout.nameOffset);
    std::memcpy(out.data() + layout.nameOffset, entry.name.data(),
                entry.name.size() * sizeof(wchar_t));
    writeULong(out.data() + layout.nameLengthOffset,
               static_cast<ULONG>(entry.name.size() * sizeof(wchar_t)));
    // An 8.3 name is an alias the file system made for the source directory, and
    // nothing in the listed one: keep it out. Listings without one are what NTFS gives
    // for files that have none, and making one up through GetShortPathNameW is slow,
    // under Wine most of all.
    if (layout.shortLengthOffset >= 0) {
      std::memset(out.data() + layout.shortLengthOffset, 0,
                  layout.shortNameOffset - layout.shortLengthOffset + 12 * sizeof(wchar_t));
    }
    writeULong(out.data(), 0);
    entry.record = std::move(out);
  }

  // reads one source directory and fills the records of the entries wanted from it
  void readSource(const SourceDirectory& source, std::vector<VirtualEntry>& entries,
                  FILE_INFORMATION_CLASS fileInformationClass, const Layout& layout)
  {
    const HANDLE handle = openDirectory(source.path);
    if (handle == INVALID_HANDLE_VALUE) {
      return;
    }

    // A single entry wanted from a directory is asked for by its name, which the file
    // system finds in its index instead of reading the whole directory; the root of
    // a mod often gives one file to a listing that matches a pattern.
    std::wstring single;
    UNICODE_STRING singleName{};
    PUNICODE_STRING filter = nullptr;
    if (source.wanted.size() == 1) {
      const VirtualEntry& entry = entries[source.wanted.begin()->second.front()];
      if (entry.sourceName.find_first_of(L"*?<>\"") == std::wstring::npos) {
        single                   = entry.sourceName;
        singleName.Buffer        = single.data();
        singleName.Length        = static_cast<USHORT>(single.size() * sizeof(wchar_t));
        singleName.MaximumLength = singleName.Length;
        filter                   = &singleName;
      }
    }

    readAll(handle, fileInformationClass, filter, true, layout,
            [&](const std::byte* record, size_t size) {
              const auto iter = source.wanted.find(upper(recordName(record, layout)));
              if (iter == source.wanted.end()) {
                return;
              }
              for (const size_t index : iter->second) {
                fillEntry(entries[index], record, layout);
              }
            });

    ::NtClose(handle);
  }

  // source directories shared out between threads; each source fills only the records
  // of its own entries, so no two threads write the same entry
  struct SourceWork
  {
    const std::vector<SourceDirectory>* sources;
    std::vector<VirtualEntry>* entries;
    FILE_INFORMATION_CLASS fileInformationClass;
    const Layout* layout;
    std::atomic<size_t> next{0};
    std::atomic<unsigned> helpersLeft{0};
    HANDLE helpersDone = nullptr;
  };

  void readSourcesOf(SourceWork& work)
  {
    // the reads are the DLL's own: no hook of this thread may reroute them
    FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
    for (size_t i = work.next++; i < work.sources->size(); i = work.next++) {
      readSource((*work.sources)[i], *work.entries, work.fileInformationClass,
                 *work.layout);
    }
  }

  void CALLBACK readSourcesCallback(PTP_CALLBACK_INSTANCE, PVOID context)
  {
    SourceWork& work = *static_cast<SourceWork*>(context);
    readSourcesOf(work);
    if (--work.helpersLeft == 0) {
      SetEvent(work.helpersDone);
    }
  }

  // reads the source directories, on threads of the process pool too when there are
  // many, as in the root of a game's data folder that every mod adds to
  void readSources(const std::vector<SourceDirectory>& sources,
                   std::vector<VirtualEntry>& entries,
                   FILE_INFORMATION_CLASS fileInformationClass, const Layout& layout)
  {
    static const unsigned threadCount = [] {
      SYSTEM_INFO info;
      GetSystemInfo(&info);
      return std::clamp<unsigned>(info.dwNumberOfProcessors, 1, 8);
    }();

    SourceWork work;
    work.sources              = &sources;
    work.entries              = &entries;
    work.fileInformationClass = fileInformationClass;
    work.layout               = &layout;

    unsigned helpers = 0;
    if (sources.size() >= 32 && threadCount > 1) {
      work.helpersDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
      if (work.helpersDone != nullptr) {
        work.helpersLeft = threadCount - 1;
        for (unsigned i = 0; i + 1 < threadCount; ++i) {
          if (TrySubmitThreadpoolCallback(readSourcesCallback, &work, nullptr)) {
            ++helpers;
          }
        }
        // the helpers that could not be started will never count down
        for (unsigned i = helpers; i + 1 < threadCount; ++i) {
          if (--work.helpersLeft == 0) {
            SetEvent(work.helpersDone);
          }
        }
      }
    }

    readSourcesOf(work);

    if (work.helpersDone != nullptr) {
      if (helpers > 0) {
        WaitForSingleObject(work.helpersDone, INFINITE);
      }
      CloseHandle(work.helpersDone);
    }
  }

  // ---------------------------------------------------------------------------
  // making a listing

  std::wstring treePath(const std::wstring& dirPath)
  {
    const wchar_t* p = dirPath.c_str();
    if (ush::startswith(p, LR"(\\?\)") || ush::startswith(p, LR"(\??\)")) {
      p += 4;
    }
    std::wstring path = p;
    usvfs::shortnames::expand(path);
    return path;
  }

  std::string treePattern(PUNICODE_STRING fileName)
  {
    if (fileName == nullptr || fileName->Buffer == nullptr || fileName->Length == 0) {
      return "*.*";
    }
    std::string pattern = ush::string_cast<std::string>(
        fileName->Buffer, ush::CodePage::UTF8, fileName->Length / sizeof(wchar_t));
    boost::replace_all(pattern, "\"", ".");
    return pattern;
  }

  bool endsWithNoCase(std::wstring_view s, std::wstring_view suffix)
  {
    return s.size() >= suffix.size() &&
           _wcsnicmp(s.data() + s.size() - suffix.size(), suffix.data(),
                     suffix.size()) == 0;
  }

  // the skip lists of the instance, which MO2 gives in UTF-8, as wide strings
  std::vector<std::wstring> widen(const std::vector<std::string>& list)
  {
    std::vector<std::wstring> out;
    out.reserve(list.size());
    for (const std::string& s : list) {
      out.push_back(ush::string_cast<std::wstring>(s, ush::CodePage::UTF8));
    }
    return out;
  }

  bool isSkipped(std::wstring_view name, bool directory,
                 const std::vector<std::wstring>& skipSuffixes,
                 const std::vector<std::wstring>& skipDirectories)
  {
    if (directory) {
      for (const std::wstring& skip : skipDirectories) {
        if (name.size() == skip.size() && endsWithNoCase(name, skip)) {
          return true;
        }
      }
    } else {
      for (const std::wstring& skip : skipSuffixes) {
        if (endsWithNoCase(name, skip)) {
          return true;
        }
      }
    }
    return false;
  }

  // Makes the listing of a directory, or returns null when it has nothing virtual: the
  // caller then lists it natively.
  std::shared_ptr<const Listing> makeListing(HANDLE fileHandle, const std::wstring& dirPath,
                                             bool hasSearchPath,
                                             FILE_INFORMATION_CLASS fileInformationClass,
                                             const Layout& layout,
                                             PUNICODE_STRING fileName, bool restart)
  {
    std::vector<VirtualEntry> entries;
    bool fromMod = false;
    std::wstring ownSource;  // the source directory of a directory of a mod
    std::vector<std::wstring> skipSuffixes, skipDirectories;

    {
      const auto context = usvfs::HookContext::readAccess(__FUNCTION__);
      USVFS_PHASE(treePhase, "list.tree");
      // a drive-letter path is looked up without boost (findNodeUtf8 finds the same node)
      const std::wstring lookupPath = treePath(dirPath);
      const bool plain = lookupPath.size() >= 3 && iswalpha(lookupPath[0]) &&
                         lookupPath[1] == L':' && lookupPath[2] == L'\\' &&
                         lookupPath.find(L"..") == std::wstring::npos;
      const auto node =
          plain ? context->redirectionTable()->findNodeUtf8(ush::string_cast<std::string>(
                      lookupPath.c_str(), ush::CodePage::UTF8, lookupPath.size()))
                : context->redirectionTable()->findNode(boost::filesystem::path(lookupPath));
      if (node.get() == nullptr) {
        return nullptr;
      }

      // a directory of a mod rather than of the game: its own entries come from the
      // source the tree links it to
      fromMod = !node->hasFlag(ush::FLAG_DUMMY) && !node->data().linkTarget.empty();
      if (fromMod) {
        ownSource = ush::string_cast<std::wstring>(node->data().linkTarget.c_str(),
                                                   ush::CodePage::UTF8);
        std::replace(ownSource.begin(), ownSource.end(), L'/', L'\\');
        while (ownSource.size() > 3 && ownSource.back() == L'\\') {
          ownSource.pop_back();
        }
      }

      for (const auto& subNode : node->find(treePattern(fileName))) {
        if ((subNode->data().linkTarget.length() == 0 && !subNode->isDirectory()) ||
            subNode->hasFlag(ush::FLAG_DUMMY)) {
          continue;
        }

        VirtualEntry entry;
        entry.name = ush::string_cast<std::wstring>(subNode->name(), ush::CodePage::UTF8);

        std::wstring source =
            subNode->data().linkTarget.length() > 0
                ? ush::string_cast<std::wstring>(subNode->data().linkTarget.c_str(),
                                                 ush::CodePage::UTF8)
                : subNode->path().wstring();
        std::replace(source.begin(), source.end(), L'/', L'\\');
        while (source.size() > 3 && source.back() == L'\\') {
          source.pop_back();
        }
        const size_t slash = source.find_last_of(L'\\');
        if (slash == std::wstring::npos) {
          continue;
        }
        entry.sourceDir  = source.substr(0, slash);
        entry.sourceName = source.substr(slash + 1);
        entries.push_back(std::move(entry));
      }

      if (entries.empty() && !fromMod) {
        return nullptr;
      }

      if (fromMod) {
        skipSuffixes    = widen(context->skipFileSuffixes());
        skipDirectories = widen(context->skipDirectories());
      }
    }

    auto listing = std::make_shared<Listing>();

    std::unordered_set<std::wstring> taken;
    taken.reserve(entries.size() * 2);
    for (const VirtualEntry& entry : entries) {
      taken.insert(upper(entry.name));
    }

    // The directory itself first, without the names the tree maps from elsewhere. A
    // handle opened to search the directory was rerouted to a source directory of the
    // tree; for its own entries the directory is what the create hook would open by its
    // own path: the directory itself where it really exists (the game's data folder),
    // the same source otherwise.
    //
    // A name without wildcards that the tree has: what the directory itself has under
    // that name is left out for the tree's entry, so the directory need not be read. A
    // pattern with a tilde is read as before, as it can match the 8.3 alias of another
    // name.
    bool exactInTree = false;
    if (!entries.empty() && fileName != nullptr && fileName->Buffer != nullptr &&
        fileName->Length > 0) {
      const std::wstring_view pattern(fileName->Buffer, fileName->Length / sizeof(wchar_t));
      exactInTree = pattern.find_first_of(L"*?<>\"~") == std::wstring_view::npos;
    }

    HANDLE realHandle = fileHandle;
    HANDLE ownHandle  = INVALID_HANDLE_VALUE;
    // A directory below one the disk does not have (missing.h) is not on the disk
    // either: no need to ask.
    bool absent = false;
    if (hasSearchPath && !exactInTree) {
      USVFS_PHASE(absentPhase, "list.absent");
      absent = usvfs::missing::directoryAbsent(treePath(dirPath));
    }
    if (hasSearchPath && !exactInTree && !absent) {
      USVFS_PHASE(attrPhase, "list.attr");
      FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
      const DWORD attributes = GetFileAttributesW(dirPath.c_str());
      if (attributes != INVALID_FILE_ATTRIBUTES &&
          (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        ownHandle = openDirectory(dirPath);
        if (ownHandle != INVALID_HANDLE_VALUE) {
          realHandle = ownHandle;
          restart    = true;
          fromMod    = false;
        }
      }
    }

    // The handle of a directory of a mod has the source directory of the tree open, and
    // most of the entries of the tree come from there: they are taken from this read
    // instead of reading that directory again. The handle is checked to be that
    // directory.
    std::unordered_map<std::wstring, std::vector<size_t>> ownWanted;
    bool same = false;
    if (fromMod && !exactInTree && realHandle == fileHandle && !entries.empty()) {
      USVFS_PHASE(samePhase, "list.samedir");
      same = sameDirectory(fileHandle, ownSource);
    }
    if (same) {
      const std::wstring ownKey = upper(ownSource);
      for (size_t i = 0; i < entries.size(); ++i) {
        if (upper(entries[i].sourceDir) == ownKey) {
          ownWanted[upper(entries[i].sourceName)].push_back(i);
        }
      }
    }

    // the source of a mod directory has files the tree leaves out
    if (!exactInTree) {
      USVFS_PHASE(ownPhase, "list.own");
      readAll(realHandle, fileInformationClass, fileName, restart, layout,
              [&](const std::byte* record, size_t size) {
                const std::wstring_view name = recordName(record, layout);
                if (fromMod && name != L"." && name != L"..") {
                  const bool directory =
                      layout.attributesOffset >= 0 &&
                      (readULong(record + layout.attributesOffset) &
                       FILE_ATTRIBUTE_DIRECTORY) != 0;
                  if (isSkipped(name, directory, skipSuffixes, skipDirectories)) {
                    return;
                  }
                }
                const std::wstring key = upper(name);
                if (!taken.insert(key).second) {
                  if (!ownWanted.empty()) {
                    const auto iter = ownWanted.find(key);
                    if (iter != ownWanted.end()) {
                      for (const size_t index : iter->second) {
                        fillEntry(entries[index], record, layout);
                      }
                    }
                  }
                  return;
                }
                listing->add(record, size);
              });
    }
    if (ownHandle != INVALID_HANDLE_VALUE) {
      FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
      ::NtClose(ownHandle);
    }

    // then the entries of the tree, read from their source directories, each once
    std::vector<SourceDirectory> sources;
    {
      std::unordered_map<std::wstring, size_t> byPath;
      for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].record) {
          // read with the directory itself
          continue;
        }
        const std::wstring key = upper(entries[i].sourceDir);
        auto [iter, inserted]  = byPath.try_emplace(key, sources.size());
        if (inserted) {
          sources.push_back(SourceDirectory{entries[i].sourceDir, {}});
        }
        sources[iter->second].wanted[upper(entries[i].sourceName)].push_back(i);
      }
    }

    {
      FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
      USVFS_PHASE(sourcesPhase, "list.sources");
      readSources(sources, entries, fileInformationClass, layout);
    }

    for (const VirtualEntry& entry : entries) {
      if (entry.record) {
        listing->add(entry.record->data(), entry.record->size());
      }
    }

    return listing;
  }

  // copies the next records of a listing into the caller's buffer
  NTSTATUS fill(HandleState& state, PIO_STATUS_BLOCK ioStatusBlock, PVOID buffer,
                ULONG length, bool returnSingleEntry, bool firstQuery)
  {
    const Listing& listing = *state.listing;
    auto* out              = static_cast<std::byte*>(buffer);

    if (state.next >= listing.records.size()) {
      ioStatusBlock->Information = 0;
      return firstQuery ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES;
    }

    size_t used          = 0;
    std::byte* lastStart = nullptr;
    while (state.next < listing.records.size()) {
      const auto [offset, size] = listing.records[state.next];
      const size_t start        = (used + 7) & ~static_cast<size_t>(7);
      if (start + size > length) {
        if (lastStart == nullptr) {
          // not even one record fits: what fits of it, as the file systems do
          const size_t part = std::min<size_t>(size, length);
          std::memcpy(out, listing.data.data() + offset, part);
          if (part >= sizeof(ULONG)) {
            writeULong(out, 0);
          }
          ioStatusBlock->Information = part;
          return STATUS_BUFFER_OVERFLOW;
        }
        break;
      }
      if (lastStart != nullptr) {
        writeULong(lastStart, static_cast<ULONG>(out + start - lastStart));
      }
      std::memcpy(out + start, listing.data.data() + offset, size);
      writeULong(out + start, 0);
      lastStart = out + start;
      used      = start + size;
      ++state.next;
      if (returnSingleEntry) {
        break;
      }
    }

    ioStatusBlock->Information = used;
    return STATUS_SUCCESS;
  }

}  // namespace

void rememberSearchPath(HANDLE handle, const std::wstring& path)
{
  g_SearchPaths.put(handle, path);
}

bool searchPath(HANDLE handle, std::wstring& path)
{
  if (auto found = g_SearchPaths.get(handle)) {
    path = std::move(*found);
    return true;
  }
  return false;
}

void noteWritableHandle(HANDLE handle)
{
  g_Writable.put(handle, true);
  USVFS_COUNT("changes.opened");
  usvfs::stats::noteReason("opened-writable");
  ++g_Changes;
}

void noteChange()
{
  USVFS_COUNT("changes.noted");
  ++g_Changes;
}

uint64_t changeCount()
{
  return g_Changes.load();
}

void forgetHandle(HANDLE handle)
{
  g_SearchPaths.erase(handle);
  g_States.erase(handle);
  if (g_Writable.erase(handle)) {
    // what was written shows in listings from now on
    USVFS_COUNT("changes.closed");
    ++g_Changes;
  }
}

bool query(HANDLE fileHandle, const std::wstring& dirPath, bool hasSearchPath,
           PIO_STATUS_BLOCK ioStatusBlock, PVOID fileInformation, ULONG length,
           FILE_INFORMATION_CLASS fileInformationClass, bool returnSingleEntry,
           PUNICODE_STRING fileName, bool restartScan, NTSTATUS& result)
{
  const std::optional<Layout> layout = layoutFor(fileInformationClass);
  if (!layout || dirPath.empty()) {
    return false;
  }

  std::shared_ptr<HandleState> state;
  if (!restartScan) {
    if (auto found = g_States.get(fileHandle)) {
      state = *found;
    }
  }

  bool firstQuery = false;
  if (!state) {
    firstQuery = true;
    state      = std::make_shared<HandleState>();

    const bool useKept = keepFor() > 0;
    std::wstring key;
    if (useKept) {
      key = upper(treePath(dirPath));
      key += L'|';
      key += std::to_wstring(static_cast<int>(fileInformationClass));
      key += L'|';
      if (fileName != nullptr && fileName->Buffer != nullptr) {
        key += upper(std::wstring_view(fileName->Buffer, fileName->Length / sizeof(wchar_t)));
      } else {
        key += L"*";
      }
      key += hasSearchPath ? L"|s" : L"|n";
    }

    std::optional<std::shared_ptr<const Listing>> kept;
    if (useKept) {
      kept = findKept(key);
    }

    if (kept) {
      USVFS_COUNT("listing.kept");
      state->listing = *kept;
    } else {
      const uint64_t changes   = g_Changes.load();
      const LONG64 generation  = ush::treeGeneration();
      USVFS_PHASE(makePhase, "list.make");
      state->listing = makeListing(fileHandle, dirPath, hasSearchPath,
                                   fileInformationClass, *layout, fileName, restartScan);
      if (useKept) {
        keep(key, state->listing, changes, generation);
      }
      if (state->listing == nullptr) {
        // the native listing of this handle may have been read while looking: start
        // the caller's own over
        restartScan = true;
      }
    }

    g_States.put(fileHandle, state);
  }

  if (state->listing == nullptr) {
    // nothing virtual here: the real directory as it is
    IO_STATUS_BLOCK iosb{};
    result = ::NtQueryDirectoryFile(fileHandle, nullptr, nullptr, nullptr, &iosb,
                                    fileInformation, length, fileInformationClass,
                                    returnSingleEntry ? TRUE : FALSE, fileName,
                                    restartScan ? TRUE : FALSE);
    ioStatusBlock->Status      = iosb.Status;
    ioStatusBlock->Information = iosb.Information;
    return true;
  }

  std::lock_guard lock(state->mutex);
  result                = fill(*state, ioStatusBlock, fileInformation, length,
                               returnSingleEntry, firstQuery);
  ioStatusBlock->Status = result;
  return true;
}

}  // namespace usvfs::listing
