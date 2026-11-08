#ifndef PLUGINNAMEINDEX_H
#define PLUGINNAMEINDEX_H

#include <ifiletree.h>

#include <QHash>
#include <QString>
#include <map>

// The plugin names as a map that ignores case, like MOBase::FileNameComparator does,
// with an index of the names exactly as they were inserted on the side.
//
// The game plugins sort the whole list by calling priority(name) in their
// comparator, so a list of 3600 plugins is looked up about 90,000 times per file
// written, each lookup a dozen case-insensitive comparisons. The names they pass come
// from pluginNames(), with the case they were stored with, so the exact index answers
// almost all of them; anything it does not know goes to the map as before, which keeps
// the answers the same.
template <class T>
class PluginNameIndex : public std::map<QString, T, MOBase::FileNameComparator>
{
  using Base = std::map<QString, T, MOBase::FileNameComparator>;

public:
  using typename Base::const_iterator;
  using typename Base::iterator;

  PluginNameIndex() = default;

  // the exact index points into this map, so a copy or a move starts without it
  PluginNameIndex(const PluginNameIndex& other) : Base(other) {}
  PluginNameIndex(PluginNameIndex&& other) noexcept : Base(std::move(other))
  {
    other.m_Exact.clear();
  }
  PluginNameIndex& operator=(const PluginNameIndex& other)
  {
    m_Exact.clear();
    Base::operator=(other);
    return *this;
  }
  PluginNameIndex& operator=(PluginNameIndex&& other) noexcept
  {
    m_Exact.clear();
    other.m_Exact.clear();
    Base::operator=(std::move(other));
    return *this;
  }

  iterator find(const QString& name)
  {
    if (const auto it = m_Exact.constFind(name); it != m_Exact.cend()) {
      return *it;
    }
    return Base::find(name);
  }

  const_iterator find(const QString& name) const
  {
    if (const auto it = m_Exact.constFind(name); it != m_Exact.cend()) {
      return const_iterator(*it);
    }
    return Base::find(name);
  }

  bool contains(const QString& name) const { return find(name) != this->end(); }

  T& operator[](const QString& name)
  {
    auto it = Base::try_emplace(name).first;
    m_Exact.insert(name, it);
    return it->second;
  }

  void clear()
  {
    m_Exact.clear();
    Base::clear();
  }

  iterator erase(const_iterator pos)
  {
    // entries of other names may point to it; the map still answers for them
    m_Exact.clear();
    return Base::erase(pos);
  }

  typename Base::size_type erase(const QString& name)
  {
    m_Exact.clear();
    return Base::erase(name);
  }

private:
  QHash<QString, iterator> m_Exact;
};

#endif  // PLUGINNAMEINDEX_H
