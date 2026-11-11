#pragma once

#include <windows.h>

namespace usvfs::shared
{

// A counter that every process of a VFS instance shares, raised whenever the tree of the
// instance changes. A process that keeps something it worked out from the tree, such as
// a directory listing, keeps the counter along with it and knows it is still current
// while the counter has not moved. The counter is a 64-bit integer at the start of a
// small named shared memory block, the same for the 32-bit and the 64-bit DLL.
inline volatile LONG64* g_TreeGeneration = nullptr;

// maps the counter of the given instance; called once by the hook context
void attachTreeGeneration(const char* instanceName);

inline void bumpTreeGeneration()
{
  if (volatile LONG64* counter = g_TreeGeneration) {
    InterlockedIncrement64(counter);
  }
}

inline LONG64 treeGeneration()
{
  volatile LONG64* counter = g_TreeGeneration;
  return counter != nullptr ? InterlockedCompareExchange64(counter, 0, 0) : 0;
}

}  // namespace usvfs::shared
