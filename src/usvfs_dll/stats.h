#pragma once
// Per-hook counters, off unless the file usvfs_stats.enable sits next to usvfs_x64.dll /
// usvfs_x86.dll (the MO2 folder). When on, a hooked process writes every 5 s, below
// <that folder>\logs\usvfs-stats\, <exe>-<pid>.txt (totals per hook) and <exe>-<pid>.csv
// (cumulative values per hook and per snapshot, to tell launch from save load).
//
// For each hook: calls made from outside any hook and their total time (what the hooked
// program waits), time spent in the real calls of those, calls made from inside another
// hook (kernel32 -> ntdll), and for the file hooks that report it: rerouted calls, failed
// calls, failures that are a missing file or folder outside the VFS, and calls answered
// without asking the disk (missing.h). The outcome a hook made from inside another one
// reports is counted for the outermost hook when that one reports none (the ANSI
// attribute hooks, which leave the work to the ntdll ones).
#include <atomic>
#include <cstdint>

namespace usvfs::stats
{

struct Slot
{
  const char* name = nullptr;
  std::atomic<uint64_t> calls{0};
  std::atomic<uint64_t> ticks{0};
  std::atomic<uint64_t> realTicks{0};
  std::atomic<uint64_t> nested{0};
  std::atomic<uint64_t> rerouted{0};
  std::atomic<uint64_t> failed{0};
  std::atomic<uint64_t> missing{0};
  std::atomic<uint64_t> answered{0};
  std::atomic<uint64_t> nestedTicks{0};
};

extern bool g_enabled;

// the slot of a hook, by function name; never null (an overflow slot past the table size)
Slot* slot(const char* name);

uint64_t now();

// times one hook call; only the outermost hook of a thread counts time
class HookTimer
{
public:
  // countCall false: a second block of the same hook call (HOOK_START_AGAIN)
  explicit HookTimer(Slot* s, bool countCall = true) : m_countCall(countCall)
  {
    if (g_enabled) {
      begin(s);
    }
  }
  ~HookTimer()
  {
    if (m_slot != nullptr) {
      end();
    }
  }
  HookTimer(const HookTimer&)            = delete;
  HookTimer& operator=(const HookTimer&) = delete;

private:
  void begin(Slot* s);
  void end();

  Slot* m_slot      = nullptr;
  Slot* m_previous  = nullptr;
  uint64_t m_start  = 0;
  bool m_outermost  = false;
  bool m_countCall  = true;
};

// times a part of a hook, as a row of its own named "phase:..." (not in the total)
class Phase
{
public:
  explicit Phase(Slot* s) : m_slot(g_enabled ? s : nullptr), m_start(m_slot ? now() : 0) {}
  ~Phase()
  {
    if (m_slot != nullptr) {
      m_slot->ticks += now() - m_start;
      ++m_slot->calls;
    }
  }
  Phase(const Phase&)            = delete;
  Phase& operator=(const Phase&) = delete;

private:
  Slot* m_slot;
  uint64_t m_start;
};

// counts one event as a call of the row "count:<name>"
#define USVFS_COUNT(name)                                                               \
  do {                                                                                  \
    if (usvfs::stats::g_enabled) {                                                      \
      static usvfs::stats::Slot* const usvfsCountSlot =                                 \
          usvfs::stats::slot("count:" name);                                            \
      ++usvfsCountSlot->calls;                                                          \
    }                                                                                   \
  } while (false)

// times the rest of the enclosing block as the phase row "phase:<name>"
#define USVFS_PHASE(var, name)                                                          \
  static usvfs::stats::Slot* const var##Slot = usvfs::stats::slot("phase:" name);       \
  usvfs::stats::Phase var(var##Slot)

// time of a real call made by the current hook (PRE_REALCALL / POST_REALCALL)
inline uint64_t realBegin()
{
  return g_enabled ? now() : 0;
}
void realEnd(uint64_t start);

// outcome of the current hook's call: rerouted, NTSTATUS of the result
void noteStatus(bool rerouted, long status);
// outcome for a Win32 hook: rerouted, succeeded, Win32 error when it failed
void noteWin32(bool rerouted, bool succeeded, unsigned long error);
// the current call was answered without its real call
void noteAnswered();

// the path the current call names, for <exe>-<pid>.paths.tsv (calls and time per hook,
// outcome and path): the first path noted during the outermost hook call is kept
void notePathImpl(const wchar_t* path, size_t length);
void notePathAImpl(const char* path);
inline void notePath(const wchar_t* path)
{
  if (g_enabled && path != nullptr) {
    size_t length = 0;
    while (path[length] != L'\0') {
      ++length;
    }
    notePathImpl(path, length);
  }
}
inline void notePath(const wchar_t* path, size_t length)
{
  if (g_enabled && path != nullptr) {
    notePathImpl(path, length);
  }
}
inline void notePathA(const char* path)
{
  if (g_enabled && path != nullptr) {
    notePathAImpl(path);
  }
}
// why the current call was not answered from the tree (missing.h), a static string
void noteReasonImpl(const char* reason);
inline void noteReason(const char* reason)
{
  if (g_enabled) {
    noteReasonImpl(reason);
  }
}

// checks for the trigger file and starts the writer; called once hooks are installed
void start(void* dllModule);
// writes the files now (process exit)
void flush();

}  // namespace usvfs::stats
