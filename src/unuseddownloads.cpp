#include "unuseddownloads.h"

#include <windows.h>

#include <archive.h>

#include <cwctype>

namespace unuseddownloads
{

namespace
{

  std::wstring lower(std::wstring s)
  {
    if (!s.empty()) {
      CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    }
    return s;
  }

  // the files below a mod folder, relative to it
  void walk(const std::wstring& folder, const std::wstring& relative, ModFiles& out,
            bool top)
  {
    WIN32_FIND_DATAW data;
    const std::wstring pattern = folder + L"\\*";
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
      return;
    }
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring lowerName = lower(name);
      const std::wstring path = relative.empty() ? lowerName : relative + L"\\" + lowerName;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
          continue;
        }
        if (top) {
          out.topFolders.insert(lowerName);
        }
        walk(folder + L"\\" + name, path, out, false);
      } else {
        if (top) {
          out.topFiles.insert(lowerName);
        }
        out.paths.insert(path);
      }
    } while (FindNextFileW(h, &data));
    FindClose(h);
  }

  // the files below a folder that is not a mod: every end of their relative paths
  void walkOther(const std::wstring& folder, const std::vector<std::wstring>& relative,
                 const std::unordered_set<std::wstring>& skipped, ModFiles& out)
  {
    WIN32_FIND_DATAW data;
    const std::wstring pattern = folder + L"\\*";
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
      return;
    }
    do {
      const std::wstring name = data.cFileName;
      if (name == L"." || name == L"..") {
        continue;
      }
      const std::wstring lowerName = lower(name);
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (relative.empty() && skipped.contains(lowerName))) {
          continue;
        }
        std::vector<std::wstring> below = relative;
        below.push_back(lowerName);
        walkOther(folder + L"\\" + name, below, skipped, out);
      } else {
        std::wstring end = lowerName;
        out.otherEnds.insert(end);
        for (auto it = relative.rbegin(); it != relative.rend(); ++it) {
          end = *it + L"\\" + end;
          out.otherEnds.insert(end);
        }
      }
    } while (FindNextFileW(h, &data));
    FindClose(h);
  }

  std::vector<std::wstring> components(const std::wstring& path)
  {
    std::vector<std::wstring> parts;
    std::wstring part;
    for (const wchar_t c : path) {
      if (c == L'\\' || c == L'/') {
        if (!part.empty()) {
          parts.push_back(lower(part));
          part.clear();
        }
      } else {
        part += c;
      }
    }
    if (!part.empty()) {
      parts.push_back(lower(part));
    }
    return parts;
  }

}  // namespace

ModFiles readModFiles(const std::vector<std::wstring>& modFolders,
                      const std::vector<std::wstring>& otherFolders,
                      const std::unordered_set<std::wstring>& skipped)
{
  ModFiles out;
  out.paths.reserve(1 << 20);
  for (const std::wstring& folder : modFolders) {
    walk(folder, L"", out, true);
  }
  for (const std::wstring& folder : otherFolders) {
    walkOther(folder, {}, skipped, out);
  }
  // every mod folder has one, it says nothing of what the archive installed
  out.topFiles.erase(L"meta.ini");
  out.paths.erase(L"meta.ini");
  return out;
}

std::optional<bool> archiveInUse(Archive& archive, const std::wstring& archivePath,
                                 const ModFiles& mods)
{
  // a password asked for is not given: the archive is left as it is
  if (!archive.open(archivePath, [] {
        return std::wstring();
      })) {
    return std::nullopt;
  }

  bool inUse    = false;
  bool anyFiles = false;
  for (const FileData* entry : archive.getFileList()) {
    if (entry == nullptr || entry->isDirectory()) {
      continue;
    }
    anyFiles = true;
    const std::vector<std::wstring> parts = components(entry->getArchiveFilePath());
    if (parts.empty()) {
      continue;
    }
    // the data folder of the archive may sit below other folders (a FOMOD's options,
    // "Data\"): any component naming a top folder of the mods, or a last component
    // naming a top file of the mods, can start the installed path
    for (size_t i = 0; i < parts.size() && !inUse; ++i) {
      const bool last = i + 1 == parts.size();
      if (last ? !mods.topFiles.contains(parts[i]) : !mods.topFolders.contains(parts[i])) {
        continue;
      }
      std::wstring path = parts[i];
      for (size_t j = i + 1; j < parts.size(); ++j) {
        path += L"\\";
        path += parts[j];
      }
      inUse = mods.paths.contains(path);
    }
    // outside the mods, any end of the path will do
    if (!inUse && !mods.otherEnds.empty()) {
      std::wstring end;
      for (auto it = parts.rbegin(); it != parts.rend() && !inUse; ++it) {
        end = end.empty() ? *it : *it + L"\\" + end;
        inUse = mods.otherEnds.contains(end);
      }
    }
    if (inUse) {
      break;
    }
  }
  archive.close();

  // an archive without files is left as it is too
  if (!anyFiles) {
    return std::nullopt;
  }
  return inUse;
}

}  // namespace unuseddownloads
