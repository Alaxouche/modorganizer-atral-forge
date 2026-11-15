#include "stats.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace usvfs::stats
{

bool g_enabled = false;

namespace
{

constexpr size_t kSlots = 160;
Slot g_slots[kSlots + 1];  // the last one takes every name past the table
size_t g_used = 0;
SRWLOCK g_registerLock = SRWLOCK_INIT;

thread_local Slot* t_current = nullptr;
thread_local Slot* t_outer   = nullptr;
thread_local int t_depth     = 0;
thread_local bool t_writer   = false;

// the outcome of the outermost hook of the thread, or failing that the last one a hook
// inside it reported
struct Outcome
{
  bool set      = false;
  bool rerouted = false;
  bool failed   = false;
  bool missing  = false;
};
thread_local Outcome t_outerOutcome;
thread_local Outcome t_innerOutcome;

void apply(Slot* s, const Outcome& o)
{
  if (o.rerouted) {
    ++s->rerouted;
  }
  if (o.failed) {
    ++s->failed;
  }
  if (o.missing) {
    ++s->missing;
  }
}

void note(const Outcome& o)
{
  if (!g_enabled || t_current == nullptr || t_depth == 0) {
    return;
  }
  if (t_depth == 1) {
    t_outerOutcome = o;
  } else {
    t_innerOutcome = o;
  }
}

uint64_t g_frequency = 1;
uint64_t g_started   = 0;
std::wstring g_base;  // <folder>\<exe>-<pid>, without extension
SRWLOCK g_writeLock = SRWLOCK_INIT;
unsigned g_snapshot = 0;

bool isMissing(long status)
{
  const auto s = static_cast<unsigned long>(status);
  return s == 0xC0000034UL || s == 0xC000003AUL || s == 0xC000000FUL;
}

double micros(uint64_t ticks)
{
  return static_cast<double>(ticks) * 1e6 / static_cast<double>(g_frequency);
}

void writeFile(const std::wstring& path, const std::string& text, bool append)
{
  HANDLE h = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                         append ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return;
  }
  DWORD written = 0;
  WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
  CloseHandle(h);
}

void write()
{
  AcquireSRWLockExclusive(&g_writeLock);
  const double elapsed = micros(now() - g_started) / 1e6;
  const size_t used    = std::min(g_used, kSlots) + 1;

  struct Row
  {
    const Slot* slot;
    uint64_t calls, ticks, real, nested, rerouted, failed, missing, answered;
  };
  std::vector<Row> rows;
  for (size_t i = 0; i < used; ++i) {
    const Slot& s = g_slots[i];
    if (s.name == nullptr) {
      continue;
    }
    Row r{&s,
          s.calls.load(),
          s.ticks.load(),
          s.realTicks.load(),
          s.nested.load(),
          s.rerouted.load(),
          s.failed.load(),
          s.missing.load(),
          s.answered.load()};
    if (r.calls + r.nested > 0) {
      rows.push_back(r);
    }
  }
  std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
    return a.ticks > b.ticks;
  });

  char line[512];
  std::string text;
  std::snprintf(line, sizeof(line),
                "usvfs hook counters, %.1f s after the hooks were installed, snapshot %u\n"
                "time = what the program waited in the hook (outermost hooks only), real = of which in the real "
                "call\n\n%-48s %10s %12s %12s %9s %10s %10s %10s %10s\n",
                elapsed, g_snapshot, "hook", "calls", "time ms", "real ms", "us/call", "nested", "rerouted",
                "failed", "missing", "answered");
  text += line;
  uint64_t totalTicks = 0;
  for (const auto& r : rows) {
    totalTicks += r.ticks;
    std::snprintf(line, sizeof(line), "%-48s %10llu %12.1f %12.1f %9.2f %10llu %10llu %10llu %10llu\n",
                  r.slot->name, r.calls, micros(r.ticks) / 1000, micros(r.real) / 1000,
                  r.calls ? micros(r.ticks) / r.calls : 0.0, r.nested, r.rerouted, r.failed, r.missing);
    text += line;
  }
  std::snprintf(line, sizeof(line), "\ntotal time in hooks: %.1f ms\n", micros(totalTicks) / 1000);
  text += line;
  writeFile(g_base + L".txt", text, false);

  std::string csv;
  if (g_snapshot == 0) {
    csv += "snapshot,elapsed_s,hook,calls,time_us,real_us,nested,rerouted,failed,missing\n";
  }
  for (const auto& r : rows) {
    std::snprintf(line, sizeof(line), "%u,%.1f,%s,%llu,%.0f,%.0f,%llu,%llu,%llu,%llu\n", g_snapshot, elapsed,
                  r.slot->name, r.calls, micros(r.ticks), micros(r.real), r.nested, r.rerouted, r.failed,
                  r.missing);
    csv += line;
  }
  writeFile(g_base + L".csv", csv, true);
  ++g_snapshot;
  ReleaseSRWLockExclusive(&g_writeLock);
}

}  // namespace

uint64_t now()
{
  LARGE_INTEGER v;
  QueryPerformanceCounter(&v);
  return static_cast<uint64_t>(v.QuadPart);
}

Slot* slot(const char* name)
{
  AcquireSRWLockExclusive(&g_registerLock);
  Slot* result = &g_slots[kSlots];
  for (size_t i = 0; i < g_used; ++i) {
    if (std::strcmp(g_slots[i].name, name) == 0) {
      result = &g_slots[i];
      break;
    }
  }
  if (result == &g_slots[kSlots]) {
    if (g_used < kSlots) {
      result       = &g_slots[g_used++];
      result->name = name;
    } else {
      result->name = "(other hooks)";
    }
  }
  ReleaseSRWLockExclusive(&g_registerLock);
  return result;
}

void HookTimer::begin(Slot* s)
{
  if (t_writer) {
    return;
  }
  m_slot      = s;
  m_previous  = t_current;
  t_current   = s;
  m_outermost = t_depth++ == 0;
  if (m_outermost) {
    t_outer        = s;
    t_outerOutcome = Outcome();
    t_innerOutcome = Outcome();
    m_start        = now();
  }
}

void HookTimer::end()
{
  if (m_outermost) {
    m_slot->ticks += now() - m_start;
    if (m_countCall) {
      ++m_slot->calls;
    }
    apply(m_slot, t_outerOutcome.set ? t_outerOutcome : t_innerOutcome);
    t_outer = nullptr;
  } else if (m_countCall) {
    ++m_slot->nested;
  }
  --t_depth;
  t_current = m_previous;
}

void realEnd(uint64_t start)
{
  if (start != 0 && t_current != nullptr && t_depth == 1) {
    t_current->realTicks += now() - start;
  }
}

void noteStatus(bool rerouted, long status)
{
  Outcome o;
  o.set      = true;
  o.rerouted = rerouted;
  o.failed   = status < 0;
  o.missing  = status < 0 && !rerouted && isMissing(status);
  note(o);
}

void noteWin32(bool rerouted, bool succeeded, unsigned long error)
{
  Outcome o;
  o.set      = true;
  o.rerouted = rerouted;
  o.failed   = !succeeded;
  o.missing  = !succeeded && !rerouted &&
              (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
  note(o);
}

void noteAnswered()
{
  if (g_enabled && t_outer != nullptr) {
    ++t_outer->answered;
  }
}

void start(void* dllModule)
{
  if (g_enabled) {
    return;
  }
  wchar_t dll[MAX_PATH * 2] = {};
  if (GetModuleFileNameW(static_cast<HMODULE>(dllModule), dll, MAX_PATH * 2) == 0) {
    return;
  }
  std::wstring folder = dll;
  folder.resize(folder.find_last_of(L"\\/"));
  if (GetFileAttributesW((folder + L"\\usvfs_stats.enable").c_str()) == INVALID_FILE_ATTRIBUTES) {
    return;
  }

  wchar_t exe[MAX_PATH * 2] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
  std::wstring exeName = exe;
  exeName              = exeName.substr(exeName.find_last_of(L"\\/") + 1);
  const std::wstring out = folder + L"\\logs\\usvfs-stats";
  CreateDirectoryW((folder + L"\\logs").c_str(), nullptr);
  CreateDirectoryW(out.c_str(), nullptr);
  g_base = out + L"\\" + exeName + L"-" + std::to_wstring(GetCurrentProcessId());

  LARGE_INTEGER f;
  QueryPerformanceFrequency(&f);
  g_frequency = static_cast<uint64_t>(f.QuadPart);
  g_started   = now();
  g_enabled   = true;

  std::thread([] {
    t_writer = true;
    for (;;) {
      Sleep(5000);
      write();
    }
  }).detach();
}

void flush()
{
  if (!g_enabled) {
    return;
  }
  const bool wasWriter = t_writer;
  t_writer             = true;
  write();
  t_writer = wasWriter;
}

}  // namespace usvfs::stats
