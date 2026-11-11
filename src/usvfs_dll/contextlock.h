#pragma once

#include <windows.h>

namespace usvfs
{

// The lock of the hook context. Readers share it, so the threads of a process no
// longer run their file calls one at a time; a writer has it alone. A thread may take
// it again while it holds it, in either mode: hooks call functions that are hooked too.
//
// A thread that holds it shared and asks for it exclusively gives up its shared hold
// while it waits, and takes it back when the exclusive hold ends.
class ContextLock
{
public:
  void lockShared();
  void unlockShared();
  void lockExclusive();
  void unlockExclusive();

private:
  SRWLOCK m_Lock = SRWLOCK_INIT;
};

}  // namespace usvfs
