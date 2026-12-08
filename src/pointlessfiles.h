#ifndef MODORGANIZER_POINTLESSFILES_INCLUDED
#define MODORGANIZER_POINTLESSFILES_INCLUDED

// Files a mod ships that the game never reads: readmes, licenses, changelogs,
// documentation folders. They are left out when a mod is installed and are not
// counted as conflicts, both optional (Settings > General).
//
// A pattern is a wildcard, case insensitive, with {a,b} alternatives:
//   "name"   a file name, in any folder of the mod
//   "/name"  a file at the root of the mod only
//   "name/"  a folder at the root of the mod, with everything in it

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <memory>

namespace MOBase
{
class IFileTree;
}

namespace pointlessfiles
{

QStringList defaultPatterns();

class Matcher
{
public:
  Matcher() = default;
  explicit Matcher(const QStringList& patterns);

  bool empty() const;

  // path relative to the root of the mod, either separator
  bool matchesFile(QStringView relativePath) const;

  // name of a folder at the root of the mod
  bool matchesRootFolder(QStringView name) const;

private:
  QRegularExpression m_anyFile;
  QRegularExpression m_rootFile;
  QRegularExpression m_rootFolder;
};

// the matcher for the current settings; built again when the patterns change
const Matcher& current(const QStringList& patterns);

// removes the matching files and folders from an installation tree, and the folders
// they leave empty; nothing is removed when it would leave the tree without a file.
// Returns the paths removed.
QStringList prune(const std::shared_ptr<MOBase::IFileTree>& tree, const Matcher& m);

}  // namespace pointlessfiles

#endif  // MODORGANIZER_POINTLESSFILES_INCLUDED
