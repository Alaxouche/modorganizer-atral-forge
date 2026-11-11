#include "ini_cache.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace usvfs::ini_cache
{
namespace
{

  constexpr LONGLONG kFreshness    = 2LL * 10000000LL;  // 2 s, in 100 ns units
  constexpr LONGLONG kMaxFileBytes = 4LL << 20;
  constexpr size_t kMaxTotalBytes  = size_t(64) << 20;

  std::atomic<std::uint64_t> g_answered{0}, g_passed{0}, g_fileReads{0};

  // NtQueryFullAttributesFile and its structures, under names of their own so that this
  // file builds alone (tests/inicheck.cpp) and next to usvfs' ntdll declarations
  struct NtString
  {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR Buffer;
  };
  struct NtObjectAttributes
  {
    ULONG Length;
    HANDLE RootDirectory;
    NtString* ObjectName;
    ULONG Attributes;
    PVOID SecurityDescriptor;
    PVOID SecurityQualityOfService;
  };
  struct NtNetworkOpenInformation
  {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG FileAttributes;
  };
  using QueryFullAttributes = LONG(NTAPI*)(NtObjectAttributes*,
                                           NtNetworkOpenInformation*);
  constexpr ULONG kObjCaseInsensitive = 0x40;

  struct Stamp
  {
    LONGLONG write  = 0;
    LONGLONG change = 0;
    LONGLONG size   = 0;
    bool operator==(const Stamp& o) const
    {
      return write == o.write && change == o.change && size == o.size;
    }
  };

  // value of a key: offset and length in the file's text
  struct Span
  {
    std::uint32_t offset;
    std::uint32_t length;
  };

  struct IniFile
  {
    Stamp stamp;
    bool usable = false;
    std::string text;
    // folded section name -> folded key name -> value
    std::unordered_map<std::string, std::unordered_map<std::string, Span>> sections;
  };

  bool isBlank(char c) { return c == ' ' || c == '\t'; }

  char foldAscii(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

  std::string folded(std::string_view s)
  {
    std::string r(s);
    for (char& c : r)
      c = foldAscii(c);
    return r;
  }

  void trim(const std::string& t, size_t& b, size_t& e)
  {
    while (b < e && isBlank(t[b]))
      ++b;
    while (e > b && isBlank(t[e - 1]))
      --e;
  }

  // Indexes the file as Windows reads it; false when it holds something this cache does
  // not answer for (see the header).
  bool parse(IniFile& file)
  {
    const std::string& t = file.text;
    const size_t n       = t.size();
    if (n > 0xFFFFFFFFull)
      return false;
    for (const char ch : t) {
      const auto c = static_cast<unsigned char>(ch);
      if (c < 0x20 && c != '\t' && c != '\r' && c != '\n')
        return false;  // NUL (UTF-16), form feed, ctrl-Z...: Windows' handling unknown
    }
    std::unordered_map<std::string, Span>* section = nullptr;
    size_t i = 0;
    while (i < n) {
      size_t end = t.find_first_of("\r\n", i);
      if (end == std::string::npos)
        end = n;
      size_t b = i;
      while (b < end && isBlank(t[b]))
        ++b;
      if (b < end && t[b] != ';') {
        if (t[b] == '[') {
          size_t close = t.find(']', b + 1);
          if (close == std::string::npos || close > end) {
            close = end;
          } else if (std::memchr(t.data() + close + 1, ']', end - close - 1)) {
            return false;  // which ']' ends the name is unknown
          }
          size_t nb = b + 1, ne = close;
          trim(t, nb, ne);
          auto [it, inserted] =
              file.sections.try_emplace(folded(std::string_view(t).substr(nb, ne - nb)));
          section = inserted ? &it->second : nullptr;  // a later one is not read
        } else if (section) {
          const size_t eq = t.find('=', b);
          if (eq != std::string::npos && eq < end) {
            size_t kb = b, ke = eq, vb = eq + 1, ve = end;
            trim(t, kb, ke);
            trim(t, vb, ve);
            if (ke > kb) {
              if (ve - vb >= 2 && (t[vb] == '"' || t[vb] == '\'') && t[ve - 1] == t[vb]) {
                ++vb;
                --ve;
              }
              section->try_emplace(folded(std::string_view(t).substr(kb, ke - kb)),
                                   Span{std::uint32_t(vb), std::uint32_t(ve - vb)});
            }
          }
        }
      }
      i = end + 1;
    }
    return true;
  }

  // section and key names this cache answers for, folded
  template <class Char>
  bool requestName(const Char* name, std::string& out)
  {
    if (!name || !name[0])
      return false;
    out.clear();
    for (const Char* p = name; *p; ++p) {
      const Char c = *p;
      if (c < 0x20 || c > 0x7E || c == '[' || c == ']' || c == '=' || c == ';')
        return false;
      out.push_back(foldAscii(static_cast<char>(c)));
    }
    return !isBlank(out.front()) && !isBlank(out.back());
  }

  bool enabled()
  {
    static const bool value = [] {
      wchar_t buffer[8];
      const DWORD n = ::GetEnvironmentVariableW(L"USVFS_INICACHE", buffer, 8);
      if (n == 1 && buffer[0] == L'0')
        return false;
      CPINFO info;
      return ::GetCPInfo(CP_ACP, &info) && info.MaxCharSize == 1;
    }();
    return value;
  }

  QueryFullAttributes queryFullAttributes()
  {
    static const auto fn = reinterpret_cast<QueryFullAttributes>(
        ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), "NtQueryFullAttributesFile"));
    return fn;
  }

  // the INI file names Windows maps to the registry (win.ini, system.ini...)
  bool mappedToRegistry(std::wstring_view fileName)
  {
    static const std::unordered_set<std::wstring> names = [] {
      std::unordered_set<std::wstring> result;
      HKEY key;
      if (::RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                          L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\IniFileMapping",
                          0, KEY_READ, &key) == ERROR_SUCCESS) {
        wchar_t name[256];
        for (DWORD i = 0;; ++i) {
          DWORD length = 256;
          if (::RegEnumKeyExW(key, i, name, &length, nullptr, nullptr, nullptr,
                              nullptr) != ERROR_SUCCESS)
            break;
          ::CharLowerBuffW(name, length);
          result.emplace(name, length);
        }
        ::RegCloseKey(key);
      }
      return result;
    }();
    std::wstring lower(fileName);
    ::CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
    return names.count(lower) != 0;
  }

  // the full path of an absolute drive or UNC path, or empty
  std::wstring fullPath(const std::wstring& path)
  {
    const bool drive = path.size() > 3 && path[1] == L':' &&
                       (path[2] == L'\\' || path[2] == L'/') &&
                       ((path[0] >= L'A' && path[0] <= L'Z') ||
                        (path[0] >= L'a' && path[0] <= L'z'));
    const bool unc = path.size() > 2 && (path[0] == L'\\' || path[0] == L'/') &&
                     (path[1] == L'\\' || path[1] == L'/') && path[2] != L'?' &&
                     path[2] != L'.';
    if (!drive && !unc)
      return {};
    wchar_t buffer[MAX_PATH];
    const DWORD n = ::GetFullPathNameW(path.c_str(), MAX_PATH, buffer, nullptr);
    if (n == 0 || n >= MAX_PATH)
      return {};
    return std::wstring(buffer, n);
  }

  bool stampOf(const std::wstring& full, Stamp& stamp)
  {
    const QueryFullAttributes query = queryFullAttributes();
    if (!query)
      return false;
    std::wstring nt = (full[0] == L'\\') ? L"\\??\\UNC" + full.substr(1) : L"\\??\\" + full;
    if (nt.size() * sizeof(wchar_t) >= 0xFFFF)
      return false;
    NtString name{USHORT(nt.size() * sizeof(wchar_t)), USHORT(nt.size() * sizeof(wchar_t)),
                  nt.data()};
    NtObjectAttributes attributes{sizeof(NtObjectAttributes), nullptr, &name,
                                  kObjCaseInsensitive, nullptr, nullptr};
    NtNetworkOpenInformation info{};
    if (query(&attributes, &info) < 0 ||
        (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
      return false;
    stamp.write  = info.LastWriteTime.QuadPart;
    stamp.change = info.ChangeTime.QuadPart;
    stamp.size   = info.EndOfFile.QuadPart;
    return true;
  }

  bool fresh(const Stamp& stamp)
  {
    FILETIME now;
    ::GetSystemTimeAsFileTime(&now);
    const LONGLONG current = (LONGLONG(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const LONGLONG latest  = stamp.write > stamp.change ? stamp.write : stamp.change;
    return latest > current - kFreshness;
  }

  bool readText(const std::wstring& full, LONGLONG size, std::string& text)
  {
    HANDLE h = ::CreateFileW(full.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE)
      return false;
    text.resize(static_cast<size_t>(size));
    DWORD read  = 0;
    const BOOL ok = size == 0 || ::ReadFile(h, text.data(), DWORD(size), &read, nullptr);
    char extra;
    DWORD more = 0;
    // a file that grew since its size was asked is not taken
    const BOOL atEnd = ::ReadFile(h, &extra, 1, &more, nullptr);
    ::CloseHandle(h);
    return ok && read == DWORD(size) && atEnd && more == 0;
  }

  class Cache
  {
  public:
    std::shared_ptr<const IniFile> get(const std::wstring& path)
    {
      const std::wstring full = fullPath(path);
      if (full.empty())
        return nullptr;
      const size_t slash = full.find_last_of(L"\\/");
      if (mappedToRegistry(std::wstring_view(full).substr(slash + 1)))
        return nullptr;
      Stamp stamp;
      if (!stampOf(full, stamp) || fresh(stamp))
        return nullptr;

      std::wstring key(full);
      ::CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
      {
        std::shared_lock lock(m_mutex);
        auto it = m_files.find(key);
        if (it != m_files.end() && it->second->stamp == stamp)
          return it->second->usable ? it->second : nullptr;
      }

      auto file   = std::make_shared<IniFile>();
      file->stamp = stamp;
      if (stamp.size <= kMaxFileBytes) {
        if (!readText(full, stamp.size, file->text))
          return nullptr;
        Stamp after;
        if (!stampOf(full, after) || !(after == stamp))
          return nullptr;  // changed while read
        file->usable = parse(*file);
        if (!file->usable) {
          file->text.clear();
          file->sections.clear();
        }
        ++g_fileReads;
      }
      {
        std::unique_lock lock(m_mutex);
        auto& slot = m_files[key];
        if (slot)
          m_bytes -= slot->text.size();
        if (m_bytes + file->text.size() > kMaxTotalBytes) {
          m_files.clear();
          m_bytes = 0;
          m_files[key] = file;
        } else {
          slot = file;
        }
        m_bytes += file->text.size();
      }
      return file->usable ? file : nullptr;
    }

  private:
    std::shared_mutex m_mutex;
    std::unordered_map<std::wstring, std::shared_ptr<const IniFile>> m_files;
    size_t m_bytes = 0;
  };

  Cache& cache = *new Cache;  // never destroyed: hooks may run during process exit

  // the value of the key, or nullptr when the section or the key is not in the file
  const Span* find(const IniFile& file, const std::string& section, const std::string& key)
  {
    auto s = file.sections.find(section);
    if (s == file.sections.end())
      return nullptr;
    auto k = s->second.find(key);
    return k == s->second.end() ? nullptr : &k->second;
  }

  template <class Char>
  size_t defaultLength(const Char* value)
  {
    if (!value)
      return 0;
    size_t n = 0;
    while (value[n])
      ++n;
    while (n > 0 && value[n - 1] == Char(' '))
      --n;
    return n;
  }

}  // namespace

std::optional<DWORD> getStringA(LPCSTR section, LPCSTR key, LPCSTR defaultValue,
                                LPSTR out, DWORD size, const std::wstring& path)
{
  std::string s, k;
  if (!enabled() || !out || size == 0 || !requestName(section, s) ||
      !requestName(key, k)) {
    ++g_passed;
    return std::nullopt;
  }
  const auto file = cache.get(path);
  if (!file) {
    ++g_passed;
    return std::nullopt;
  }
  if (const Span* value = find(*file, s, k)) {
    if (value->length + 1 >= size) {  // Windows says ERROR_MORE_DATA when it just fits
      ++g_passed;
      return std::nullopt;
    }
    std::memcpy(out, file->text.data() + value->offset, value->length);
    out[value->length] = '\0';
    ++g_answered;
    ::SetLastError(ERROR_SUCCESS);
    return value->length;
  }
  const size_t n = defaultLength(defaultValue);
  if (n + 1 >= size) {
    ++g_passed;
    return std::nullopt;
  }
  if (n)
    std::memcpy(out, defaultValue, n);
  out[n] = '\0';
  ++g_answered;
  ::SetLastError(ERROR_FILE_NOT_FOUND);
  return static_cast<DWORD>(n);
}

std::optional<DWORD> getStringW(LPCWSTR section, LPCWSTR key, LPCWSTR defaultValue,
                                LPWSTR out, DWORD size, const std::wstring& path)
{
  std::string s, k;
  if (!enabled() || !out || size == 0 || !requestName(section, s) ||
      !requestName(key, k)) {
    ++g_passed;
    return std::nullopt;
  }
  const auto file = cache.get(path);
  if (!file) {
    ++g_passed;
    return std::nullopt;
  }
  if (const Span* value = find(*file, s, k)) {
    int n = 0;
    if (value->length > 0) {
      n = ::MultiByteToWideChar(CP_ACP, 0, file->text.data() + value->offset,
                                int(value->length), nullptr, 0);
      if (n <= 0) {
        ++g_passed;
        return std::nullopt;
      }
    }
    if (DWORD(n) + 1 >= size) {  // Windows says ERROR_MORE_DATA when it just fits
      ++g_passed;
      return std::nullopt;
    }
    if (n > 0)
      ::MultiByteToWideChar(CP_ACP, 0, file->text.data() + value->offset,
                            int(value->length), out, n);
    out[n] = L'\0';
    ++g_answered;
    ::SetLastError(ERROR_SUCCESS);
    return static_cast<DWORD>(n);
  }
  const size_t n = defaultLength(defaultValue);
  if (n + 1 >= size) {
    ++g_passed;
    return std::nullopt;
  }
  if (n)
    std::memcpy(out, defaultValue, n * sizeof(wchar_t));
  out[n] = L'\0';
  ++g_answered;
  ::SetLastError(ERROR_FILE_NOT_FOUND);
  return static_cast<DWORD>(n);
}

Stats stats()
{
  return {g_answered.load(), g_passed.load(), g_fileReads.load()};
}

}  // namespace usvfs::ini_cache
