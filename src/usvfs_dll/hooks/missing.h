#pragma once

#include <string>
#include <string_view>

#include "../hookcontext.h"

// Paths the tree does not have, under a directory the tree has but the disk does not.
//
// A game asks for many files that are in no mod: a texture variant, a loose file before
// its archive. When the path is not in the tree, the hooks ask the disk for it at its
// own path, which fails because the directory that holds it exists only in the VFS (no
// "textures" folder in the game's real Data folder). The answer is known without asking:
// the disk says "path not found" for anything below a directory it does not have. The
// same holds under a directory of the tree that is on the disk, when the first name
// below it is in neither and more names follow (the game asks for Interface\... in its
// own folder before its data folder). Such a directory is checked on the disk once, then
// remembered while the process has changed no file, the tree of the instance has not
// changed and USVFS_MISSING_TTL_MS (30 s by default, 0 turns this off) has not passed.
namespace usvfs::missing
{

struct Known
{
  // the path is below a directory that is not on the disk (one of the tree, or the
  // first name below one that is on it): the disk answers STATUS_OBJECT_PATH_NOT_FOUND
  bool belowMissing = false;
  // and that directory is the path's parent
  bool parentInTree = false;
  // the directory the tree reroutes that parent to is a directory on the disk
  bool parentSourceIsDirectory = false;
  // that directory, when parentInTree
  std::wstring parentSource;
};

// For a plain drive-letter path ("C:\a\b", see RerouteW::isPlainDrivePath) that the
// tree does not have. Nothing is known for a name with characters that no file name can
// have (wildcards, streams).
Known lookup(const HookContext::ConstPtr& context, std::wstring_view plainPath);

// the same for an NT path ("\??\C:\a\b"); other forms are not looked up
Known lookupNt(const HookContext::ConstPtr& context, std::wstring_view ntPath);

// Whether a plain drive-letter directory path is known not to be on the disk: it, or a
// directory above it, was checked missing (checked here when not known), as above.
// False when not known or the answers are off.
bool directoryAbsent(std::wstring_view plainPath);

}  // namespace usvfs::missing
