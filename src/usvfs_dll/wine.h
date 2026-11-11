#pragma once

#include <windows.h>

namespace usvfs
{

// whether the process runs under Wine (Proton included), whose ntdll exports its version
inline bool runningUnderWine()
{
  static const bool wine =
      GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
  return wine;
}

}  // namespace usvfs
