#ifndef PROXYUTILS_H
#define PROXYUTILS_H

#include <type_traits>

#include <QElapsedTimer>
#include <iplugin.h>
#include <log.h>

#include "organizerproxy.h"

namespace MOShared
{

// logs the callbacks of a plugin that take 100 ms or more: a few of those on launch or
// after a game are seconds of frozen UI, and nothing else says which plugin it was
class SlowCallbackLog
{
public:
  explicit SlowCallbackLog(OrganizerProxy* proxy) : m_Proxy(proxy) { m_Timer.start(); }

  ~SlowCallbackLog()
  {
    if (const qint64 ms = m_Timer.elapsed(); ms >= 100) {
      MOBase::log::info("a callback of plugin '{}' took {} ms",
                        m_Proxy->plugin()->name(), ms);
    }
  }

private:
  OrganizerProxy* m_Proxy;
  QElapsedTimer m_Timer;
};

template <class Fn, class T = int>
auto callIfPluginActive(OrganizerProxy* proxy, Fn&& callback, T defaultReturn = T{})
{
  return [fn = std::forward<Fn>(callback), proxy, defaultReturn](auto&&... args) {
    if (proxy->isPluginEnabled(proxy->plugin())) {
      const SlowCallbackLog timing(proxy);
      return fn(std::forward<decltype(args)>(args)...);
    } else {
      if constexpr (!std::is_same_v<
                        std::invoke_result_t<std::decay_t<Fn>, decltype(args)...>,
                        void>) {
        return defaultReturn;
      }
    }
  };
}

// We need to connect to the organizer.
template <class Signal, class T = int>
auto callSignalIfPluginActive(OrganizerProxy* proxy, const Signal& signal,
                              T defaultReturn = T{})
{
  return callIfPluginActive(
      proxy,
      [&signal](auto&&... args) {
        return signal(std::forward<decltype(args)>(args)...);
      },
      defaultReturn);
}

template <class Signal, class T = int>
auto callSignalAlways(const Signal& signal)
{
  return [&signal](auto&&... args) {
    return signal(std::forward<decltype(args)>(args)...);
  };
}

}  // namespace MOShared

#endif
