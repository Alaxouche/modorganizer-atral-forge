#ifndef MODORGANIZER_UNUSEDDOWNLOADS_INCLUDED
#define MODORGANIZER_UNUSEDDOWNLOADS_INCLUDED

#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

class Archive;

// Tells the downloads marked installed that nothing installed comes from any more. A mod
// merged from several archives used to remember only the last one (InstallationManager
// never kept the others), so "no mod names this archive" is not enough: an archive counts
// as still in use when one of its files is in a mod folder at the same path below the
// data folder. Sizes are not compared, since lists often optimize textures and meshes.
// Standard library only, so that a command line check can build it too.
namespace unuseddownloads
{

struct ModFiles
{
  // every file of every mod, lower case, relative to the mod folder, '\' separated
  std::unordered_set<std::wstring> paths;
  // the names, lower case, of the folders at the top of the mod folders ("textures")
  std::unordered_set<std::wstring> topFolders;
  // the names, lower case, of the files at the top of the mod folders ("mod.esp")
  std::unordered_set<std::wstring> topFiles;
  // for the files outside the mods (MO2's own folder: plugins, tools, the game folder),
  // every end of their paths ("x.dll", "plugins\x.dll"...), lower case: where such an
  // archive was unpacked is not known
  std::unordered_set<std::wstring> otherEnds;
};

// walks the given mod folders, then the other folders (without their top sub folders
// named in skipped, lower case)
ModFiles readModFiles(const std::vector<std::wstring>& modFolders,
                      const std::vector<std::wstring>& otherFolders = {},
                      const std::unordered_set<std::wstring>& skipped = {});

// true when a file of the archive is in a mod, false when none is, nothing when the
// archive cannot be read (it is then left as it is)
std::optional<bool> archiveInUse(Archive& archive, const std::wstring& archivePath,
                                 const ModFiles& mods);

}  // namespace unuseddownloads

#endif  // MODORGANIZER_UNUSEDDOWNLOADS_INCLUDED
