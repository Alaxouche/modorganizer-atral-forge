#include "missing.h"

#include <algorithm>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>

#include <stringcast.h>
#include <stringutils.h>
#include <treegeneration.h>

#include "../hookcallcontext.h"
#include "../maptracker.h"
#include "../stats.h"
#include "dirlisting.h"

namespace ush = usvfs::shared;

namespace usvfs::missing
{

namespace
{

  ULONGLONG keepFor()
  {
    static const ULONGLONG ms = [] {
      wchar_t buffer[32];
      const DWORD length =
          GetEnvironmentVariableW(L"USVFS_MISSING_TTL_MS", buffer, ARRAYSIZE(buffer));
      if (length > 0 && length < ARRAYSIZE(buffer)) {
        return static_cast<ULONGLONG>(_wtoi64(buffer));
      }
      return 30000ULL;
    }();
    return ms;
  }

  // what the disk says of a directory of the tree
  struct Checked
  {
    bool missing;             // its own path is not on the disk
    bool sourceIsDirectory;   // the directory it is rerouted to is
    bool sourceChecked;       // sourceIsDirectory was asked
    uint64_t changes;
    LONG64 generation;
    ULONGLONG time;
  };

  std::shared_mutex g_Mutex;
  std::unordered_map<std::wstring, Checked> g_Checked;

  // the attributes of a path on the disk itself, no hook rerouting it
  NTSTATUS diskAttributes(const std::wstring& path, ULONG& attributes)
  {
    std::wstring nt = LR"(\??\)" + path;
    if (nt.size() * sizeof(wchar_t) >= 0xFFFF) {
      return STATUS_OBJECT_NAME_INVALID;
    }
    UNICODE_STRING name;
    name.Buffer        = nt.data();
    name.Length        = static_cast<USHORT>(nt.size() * sizeof(wchar_t));
    name.MaximumLength = name.Length;
    OBJECT_ATTRIBUTES objectAttributes{};
    objectAttributes.Length     = sizeof(objectAttributes);
    objectAttributes.ObjectName = &name;
    objectAttributes.Attributes = 0x40;  // OBJ_CASE_INSENSITIVE
    FILE_BASIC_INFORMATION info{};
    NTSTATUS status;
    {
      FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
      status = ::NtQueryAttributesFile(&objectAttributes, &info);
    }
    attributes = info.FileAttributes;
    return status;
  }

  bool isMissingStatus(NTSTATUS status)
  {
    return status == STATUS_OBJECT_NAME_NOT_FOUND || status == STATUS_OBJECT_PATH_NOT_FOUND;
  }

  // a component the disk would look up as a plain name; Windows drops the spaces and
  // dots that end a name in some calls and not in others, and searches match them
  // loosely
  bool plainName(std::wstring_view name)
  {
    if (name.empty() || name.back() == L' ' || name.back() == L'.') {
      return false;
    }
    for (const wchar_t c : name) {
      if (c < 32 || c == L'*' || c == L'?' || c == L'<' || c == L'>' || c == L'"' ||
          c == L'|' || c == L':' || c == L'/') {
        return false;
      }
    }
    return true;
  }

  // source null: a path the tree does not have, whose source is not asked
  Checked check(const std::wstring& path, const std::wstring* source)
  {
    Checked result{};
    ULONG attributes = 0;
    result.missing   = isMissingStatus(diskAttributes(path, attributes));
    if (result.missing && source != nullptr) {
      result.sourceChecked     = true;
      result.sourceIsDirectory = diskAttributes(*source, attributes) >= 0 &&
                                 (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    return result;
  }

  // what the disk says of a path, asked again once the process has changed a file, the
  // tree has changed or the time to keep it has passed
  Checked checked(const std::wstring& path, const std::wstring* source, ULONGLONG ttl)
  {
    const std::wstring key  = ush::to_upper(std::wstring(path));
    const uint64_t changes  = usvfs::listing::changeCount();
    const LONG64 generation = ush::treeGeneration();
    const ULONGLONG now     = GetTickCount64();
    {
      std::shared_lock lock(g_Mutex);
      const auto iter = g_Checked.find(key);
      if (iter == g_Checked.end()) {
        USVFS_COUNT("missing.new");
      } else if (iter->second.changes != changes) {
        USVFS_COUNT("missing.changed");
      } else if (iter->second.generation != generation) {
        USVFS_COUNT("missing.tree");
      } else if (now - iter->second.time > ttl) {
        USVFS_COUNT("missing.expired");
      } else if (source != nullptr && iter->second.missing && !iter->second.sourceChecked) {
        USVFS_COUNT("missing.nosource");
      } else {
        USVFS_COUNT("missing.hit");
        return iter->second;
      }
    }
    Checked fresh    = check(path, source);
    fresh.changes    = changes;
    fresh.generation = generation;
    fresh.time       = now;
    {
      std::unique_lock lock(g_Mutex);
      if (g_Checked.size() >= 16384) {
        USVFS_COUNT("missing.cleared");
        g_Checked.clear();
      }
      g_Checked[key] = fresh;
    }
    return fresh;
  }

}  // namespace

Known lookup(const HookContext::ConstPtr& context, std::wstring_view plainPath)
{
  Known known;
  const ULONGLONG ttl = keepFor();
  if (ttl == 0) {
    usvfs::stats::noteReason("ttl-off");
    return known;
  }

  // the tree has the path in UTF-8, and the first missing component is found there
  const std::string utf8 = ush::string_cast<std::string>(
      plainPath.data(), ush::CodePage::UTF8, plainPath.size());
  size_t missingStart = 0;
  const auto node =
      context->redirectionTable()->findDeepestUtf8(utf8, missingStart);
  if (node.get() == nullptr || missingStart == 0) {
    usvfs::stats::noteReason(node.get() == nullptr ? "in-tree-or-no-root" : "outside-tree");
    return known;
  }

  // the rest of the path, from the first component the tree does not have: names the
  // disk would look up as they are
  const std::wstring rest = ush::string_cast<std::wstring>(
      utf8.c_str() + missingStart, ush::CodePage::UTF8, utf8.size() - missingStart);
  if (rest.empty()) {
    usvfs::stats::noteReason("empty-rest");
    return known;
  }
  size_t components = 1;
  for (size_t start = 0;;) {
    const size_t end = rest.find(L'\\', start);
    if (!plainName(std::wstring_view(rest).substr(
            start, end == std::wstring::npos ? std::wstring::npos : end - start))) {
      usvfs::stats::noteReason("not-plain-name");
      return known;
    }
    if (end == std::wstring::npos) {
      break;
    }
    ++components;
    start = end + 1;
  }

  // the directory of the tree, as the caller named it
  std::wstring directory = ush::string_cast<std::wstring>(
      utf8.c_str(), ush::CodePage::UTF8, missingStart);
  while (directory.size() > 3 && directory.back() == L'\\') {
    directory.pop_back();
  }
  if (directory.size() <= 3) {
    // a drive: always on the disk
    usvfs::stats::noteReason("drive");
    return known;
  }

  std::wstring source;
  if (!node->data().linkTarget.empty()) {
    source = ush::string_cast<std::wstring>(node->data().linkTarget.c_str(),
                                            ush::CodePage::UTF8);
    std::replace(source.begin(), source.end(), L'/', L'\\');
    while (source.size() > 3 && source.back() == L'\\') {
      source.pop_back();
    }
  } else {
    source = directory;
  }

  const Checked found = checked(directory, &source, ttl);

  if (!found.missing) {
    // The directory is on the disk, so the disk is asked for the path under it. When
    // the first name below it is not on the disk either and more names follow, the
    // path is below a missing folder there too (the game's own folder asked for
    // Interface\..., which only its data folder has).
    if (components >= 2) {
      const std::wstring below = directory + L'\\' + rest.substr(0, rest.find(L'\\'));
      if (checked(below, nullptr, ttl).missing) {
        known.belowMissing = true;
        return known;
      }
    }
    usvfs::stats::noteReason("dir-on-disk");
    return known;
  }
  known.belowMissing = true;
  if (components == 1) {
    known.parentInTree            = true;
    known.parentSourceIsDirectory = found.sourceIsDirectory;
    known.parentSource            = std::move(source);
  }
  return known;
}

bool directoryAbsent(std::wstring_view plainPath)
{
  const ULONGLONG ttl = keepFor();
  // a directory opened to be searched is named with a backslash at the end
  while (plainPath.size() > 3 && plainPath.back() == L'\\') {
    plainPath.remove_suffix(1);
  }
  if (ttl == 0 || !RerouteW::isPlainDrivePath(plainPath)) {
    return false;
  }
  // from the folder below the drive down: the first that is missing settles it
  for (size_t end = plainPath.find(L'\\', 3);; end = plainPath.find(L'\\', end + 1)) {
    const std::wstring prefix(plainPath.substr(0, end));
    if (prefix.size() <= 3) {
      return false;
    }
    if (checked(prefix, nullptr, ttl).missing) {
      return true;
    }
    if (end == std::wstring_view::npos) {
      return false;
    }
  }
}

Known lookupNt(const HookContext::ConstPtr& context, std::wstring_view ntPath)
{
  if (ntPath.size() < 4 || ntPath.substr(0, 4) != LR"(\??\)") {
    usvfs::stats::noteReason("not-dos-nt-path");
    return Known();
  }
  ntPath.remove_prefix(4);
  if (!RerouteW::isPlainDrivePath(ntPath)) {
    usvfs::stats::noteReason("not-plain-path");
    return Known();
  }
  return lookup(context, ntPath);
}

}  // namespace usvfs::missing
