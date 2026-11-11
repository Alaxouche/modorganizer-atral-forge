#include "treegeneration.h"

#include <string>

namespace usvfs::shared
{

void attachTreeGeneration(const char* instanceName)
{
  if (g_TreeGeneration != nullptr || instanceName == nullptr) {
    return;
  }

  std::wstring name = L"usvfs_treegen_";
  for (const char* c = instanceName; *c != '\0'; ++c) {
    // instance names are plain ASCII; anything else would not make a valid name
    name += (*c == '\\') ? L'_' : static_cast<wchar_t>(static_cast<unsigned char>(*c));
  }

  // kept open for the life of the process, so the block lives as long as a process of
  // the instance does
  HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                      4096, name.c_str());
  if (mapping == nullptr) {
    return;
  }

  void* view = MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(LONG64));
  if (view == nullptr) {
    CloseHandle(mapping);
    return;
  }

  g_TreeGeneration = static_cast<volatile LONG64*>(view);
}

}  // namespace usvfs::shared
