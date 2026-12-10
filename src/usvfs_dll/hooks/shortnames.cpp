#include "shortnames.h"

#include "../hookcallcontext.h"

#include <algorithm>
#include <cwctype>

namespace usvfs::shortnames
{

namespace
{
  bool isSeparator(wchar_t c)
  {
    return c == L'\\' || c == L'/';
  }

  bool isAlias(std::wstring_view component)
  {
    if (component.size() < 3 || component.size() > 12) {
      return false;
    }
    const size_t tilde = component.find(L'~');
    return tilde != std::wstring_view::npos && tilde > 0 && tilde < 8 &&
           tilde + 1 < component.size() && std::iswdigit(component[tilde + 1]);
  }

  // end of the last component that is an alias, npos when there is none
  size_t lastAliasEnd(std::wstring_view path)
  {
    size_t end   = std::wstring_view::npos;
    size_t start = 0;
    for (size_t i = 0; i <= path.size(); ++i) {
      if (i == path.size() || isSeparator(path[i])) {
        if (isAlias(path.substr(start, i - start))) {
          end = i;
        }
        start = i + 1;
      }
    }
    return end;
  }
}  // namespace

bool hasAlias(std::wstring_view path)
{
  return path.find(L'~') != std::wstring_view::npos &&
         lastAliasEnd(path) != std::wstring_view::npos;
}

bool expand(std::wstring& path)
{
  if (path.find(L'~') == std::wstring::npos) {
    return false;
  }
  if (path.size() < 3 || !std::iswalpha(path[0]) || path[1] != L':' ||
      !isSeparator(path[2])) {
    return false;
  }
  const size_t aliasEnd = lastAliasEnd(path);
  if (aliasEnd == std::wstring::npos) {
    return false;
  }

  // with the \\?\ prefix, for a path longer than MAX_PATH
  std::wstring prefix = LR"(\\?\)" + path.substr(0, aliasEnd);
  std::replace(prefix.begin(), prefix.end(), L'/', L'\\');
  std::wstring longPrefix(prefix.size() + 64, L'\0');
  const DWORD lastError = ::GetLastError();
  DWORD length          = 0;
  {
    FunctionGroupLock lock(MutExHookGroup::ALL_GROUPS);
    length = ::GetLongPathNameW(prefix.c_str(), longPrefix.data(),
                                static_cast<DWORD>(longPrefix.size()));
    if (length >= longPrefix.size()) {
      longPrefix.resize(length);
      length = ::GetLongPathNameW(prefix.c_str(), longPrefix.data(),
                                  static_cast<DWORD>(longPrefix.size()));
    }
  }
  ::SetLastError(lastError);
  if (length == 0 || length >= longPrefix.size() ||
      longPrefix.compare(0, 4, LR"(\\?\)") != 0) {
    return false;
  }
  longPrefix.resize(length);

  std::wstring expanded = longPrefix.substr(4) + path.substr(aliasEnd);
  if (expanded == path) {
    return false;
  }
  path = std::move(expanded);
  return true;
}

}  // namespace usvfs::shortnames
