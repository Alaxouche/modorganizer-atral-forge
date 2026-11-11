#include "contextlock.h"

namespace usvfs
{

namespace
{
  // what the current thread holds; there is one hook context per process
  struct Held
  {
    int shared    = 0;  // nested shared holds
    int exclusive = 0;  // nested exclusive holds
    // whether the SRW lock itself is held, and how
    bool srwShared    = false;
    bool srwExclusive = false;
  };

  thread_local Held t_Held;
}  // namespace

void ContextLock::lockShared()
{
  Held& held = t_Held;
  if (!held.srwShared && !held.srwExclusive) {
    AcquireSRWLockShared(&m_Lock);
    held.srwShared = true;
  }
  ++held.shared;
}

void ContextLock::unlockShared()
{
  Held& held = t_Held;
  if (held.shared == 0) {
    return;
  }
  --held.shared;
  if (held.shared == 0 && held.exclusive == 0 && held.srwShared) {
    ReleaseSRWLockShared(&m_Lock);
    held.srwShared = false;
  }
}

void ContextLock::lockExclusive()
{
  Held& held = t_Held;
  if (!held.srwExclusive) {
    if (held.srwShared) {
      // an SRW lock cannot be upgraded: let go of the shared hold first
      ReleaseSRWLockShared(&m_Lock);
      held.srwShared = false;
    }
    AcquireSRWLockExclusive(&m_Lock);
    held.srwExclusive = true;
  }
  ++held.exclusive;
}

void ContextLock::unlockExclusive()
{
  Held& held = t_Held;
  if (held.exclusive == 0) {
    return;
  }
  --held.exclusive;
  if (held.exclusive == 0 && held.srwExclusive) {
    ReleaseSRWLockExclusive(&m_Lock);
    held.srwExclusive = false;
    if (held.shared > 0) {
      // shared holds taken before, or during, the exclusive one are still open
      AcquireSRWLockShared(&m_Lock);
      held.srwShared = true;
    }
  }
}

}  // namespace usvfs
