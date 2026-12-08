#include "pointlessfiles.h"
#include <ifiletree.h>
#include <mutex>
#include <set>

using namespace MOBase;

namespace pointlessfiles
{

QStringList defaultPatterns()
{
  // only names no game reads: Skyrim reads Interface\credits.txt, so credits and the
  // other common words are matched at the root of the mod only
  return {"readme*.{txt,md,rtf,pdf,htm,html,url}",
          "read me*.{txt,md,rtf,pdf,htm,html}",
          "read_me*.{txt,md,rtf,pdf,htm,html}",
          "*{_, ,-}readme.{txt,md,rtf,pdf,htm,html}",
          "readme",
          "license*.{txt,md,rtf,pdf,htm,html}",
          "licence*.{txt,md,rtf,pdf,htm,html}",
          "*{_,-}{license,licence}.{txt,md}",
          "license",
          "licence",
          "copying",
          "copying.{txt,md}",
          "changelog*.{txt,md,rtf,pdf,htm,html}",
          "*.url",
          "thumbs.db",
          "desktop.ini",
          ".ds_store",
          "/copyright*.{txt,md}",
          "/change log*.{txt,md}",
          "/changes.{txt,md}",
          "/credits*.{txt,md,rtf,pdf}",
          "/authors.{txt,md}",
          "/notice",
          "/notice*.{txt,md}",
          "/third*party*.{txt,md,htm,html}",
          "docs/",
          "doc/",
          "documentation/",
          "readme/",
          "readmes/",
          "license/",
          "licenses/",
          "licences/",
          "third_party/",
          "thirdparty/",
          "third-party/",
          "3rdparty/",
          "screenshots/",
          ".git/",
          ".github/",
          "__macosx/"};
}

namespace
{

// "a{b,c}d" -> "abd", "acd"; nested braces are not supported
QStringList expandBraces(const QString& pattern)
{
  const auto open = pattern.indexOf('{');
  if (open < 0) {
    return {pattern};
  }
  const auto close = pattern.indexOf('}', open);
  if (close < 0) {
    return {pattern};
  }

  const QString head = pattern.left(open);
  const QString tail = pattern.mid(close + 1);
  QStringList out;
  for (const QString& choice :
       pattern.mid(open + 1, close - open - 1).split(',', Qt::KeepEmptyParts)) {
    for (const QString& rest : expandBraces(tail)) {
      out.append(head + choice + rest);
    }
  }
  return out;
}

QString wildcardToRegex(const QString& wildcard)
{
  QString re;
  for (const QChar c : wildcard) {
    if (c == '*') {
      re += ".*";
    } else if (c == '?') {
      re += '.';
    } else {
      re += QRegularExpression::escape(QString(c));
    }
  }
  return re;
}

QRegularExpression build(const QStringList& alternatives)
{
  if (alternatives.isEmpty()) {
    return {};
  }
  QRegularExpression re("^(?:" + alternatives.join('|') + ")$",
                        QRegularExpression::CaseInsensitiveOption);
  re.optimize();
  return re;
}

bool matches(const QRegularExpression& re, QStringView s)
{
  return !re.pattern().isEmpty() && re.isValid() && re.matchView(s).hasMatch();
}

}  // namespace

Matcher::Matcher(const QStringList& patterns)
{
  QStringList anyFile, rootFile, rootFolder;

  for (QString p : patterns) {
    p = p.trimmed().replace('\\', '/');
    if (p.isEmpty()) {
      continue;
    }

    QStringList* target = &anyFile;
    if (p.endsWith('/')) {
      p.chop(1);
      target = &rootFolder;
    } else if (p.startsWith('/')) {
      p.remove(0, 1);
      target = &rootFile;
    }

    // a folder inside a file pattern would never match a file name
    if (p.isEmpty() || p.contains('/')) {
      continue;
    }

    for (const QString& one : expandBraces(p)) {
      target->append(wildcardToRegex(one));
    }
  }

  m_anyFile    = build(anyFile);
  m_rootFile   = build(rootFile);
  m_rootFolder = build(rootFolder);
}

bool Matcher::empty() const
{
  return m_anyFile.pattern().isEmpty() && m_rootFile.pattern().isEmpty() &&
         m_rootFolder.pattern().isEmpty();
}

bool Matcher::matchesFile(QStringView relativePath) const
{
  while (!relativePath.isEmpty() &&
         (relativePath.front() == '/' || relativePath.front() == '\\')) {
    relativePath = relativePath.mid(1);
  }

  qsizetype slash = -1;
  for (qsizetype i = relativePath.size() - 1; i >= 0; --i) {
    if (relativePath[i] == '/' || relativePath[i] == '\\') {
      slash = i;
      break;
    }
  }

  const QStringView name = relativePath.mid(slash + 1);
  if (matches(m_anyFile, name)) {
    return true;
  }

  if (slash < 0) {
    return matches(m_rootFile, name);
  }

  // a file inside a matching root folder
  qsizetype first = 0;
  while (first < relativePath.size() && relativePath[first] != '/' &&
         relativePath[first] != '\\') {
    ++first;
  }
  return matches(m_rootFolder, relativePath.left(first));
}

bool Matcher::matchesRootFolder(QStringView name) const
{
  return matches(m_rootFolder, name);
}

const Matcher& current(const QStringList& patterns)
{
  static std::mutex mutex;
  static QStringList built;
  static std::unique_ptr<Matcher> matcher;

  std::scoped_lock lock(mutex);
  if (!matcher || built != patterns) {
    // the previous matcher may be in use on another thread: it is kept alive
    static std::vector<std::unique_ptr<Matcher>> old;
    if (matcher) {
      old.push_back(std::move(matcher));
    }
    matcher = std::make_unique<Matcher>(patterns);
    built   = patterns;
  }
  return *matcher;
}

namespace
{

// files of the tree, below the given entry
std::size_t countFiles(const std::shared_ptr<const IFileTree>& tree)
{
  std::size_t n = 0;
  for (const auto& e : *tree) {
    n += e->isDir() ? countFiles(e->astree()) : 1;
  }
  return n;
}

// collects the entries to remove; returns the files that stay
std::size_t collect(const std::shared_ptr<IFileTree>& root,
                    const std::shared_ptr<IFileTree>& tree, const Matcher& m,
                    std::vector<std::shared_ptr<FileTreeEntry>>& out)
{
  std::size_t kept = 0;
  for (const auto& e : *tree) {
    if (e->isDir()) {
      if (tree == root && m.matchesRootFolder(e->name())) {
        out.push_back(e);
      } else {
        kept += collect(root, e->astree(), m, out);
      }
    } else if (m.matchesFile(e->pathFrom(root, "/"))) {
      out.push_back(e);
    } else {
      ++kept;
    }
  }
  return kept;
}

// removes the folders left without anything in them
void removeEmpty(const std::shared_ptr<IFileTree>& tree,
                 const std::set<const IFileTree*>& touched)
{
  tree->removeIf([&](const std::shared_ptr<FileTreeEntry>& e) {
    if (!e->isDir()) {
      return false;
    }
    removeEmpty(e->astree(), touched);
    return e->astree()->empty() && touched.contains(e->astree().get());
  });
}

}  // namespace

QStringList prune(const std::shared_ptr<IFileTree>& tree, const Matcher& m)
{
  QStringList removed;
  if (!tree || m.empty()) {
    return removed;
  }

  std::vector<std::shared_ptr<FileTreeEntry>> entries;
  if (collect(tree, tree, m, entries) == 0 || entries.empty()) {
    // a mod made of documents only is installed as it is
    return removed;
  }

  std::set<const IFileTree*> touched;
  for (const auto& e : entries) {
    removed.append(e->pathFrom(tree, "/") + (e->isDir() ? "/" : ""));

    // the folders above it may be left empty
    for (auto p = e->parent(); p && p != tree; p = p->parent()) {
      touched.insert(p.get());
    }
    e->detach();
  }

  removeEmpty(tree, touched);
  return removed;
}

}  // namespace pointlessfiles
