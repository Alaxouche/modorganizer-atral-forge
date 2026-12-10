#pragma once

#include <string>
#include <string_view>

// 8.3 aliases ("PROGRA~1") in the paths the hooks look up.
//
// The tree knows each folder by its long name only, so a path that reaches the game
// folder through an alias of one of its parents ("C:\GAMES~1\Skyrim\Data\...") missed
// it and went to the disk as it was. Such paths are rare: most programs never see an
// alias, and those that do mostly get it from GetShortPathNameW or an old API.
namespace usvfs::shortnames
{

// True when a component of the path has the form of an 8.3 alias: at most 12
// characters, with a '~' followed by a digit in its first 8.
bool hasAlias(std::wstring_view path);

// Replaces the aliases in a drive path ("C:\...", no prefix) by the long names the disk
// has for them: the part of the path up to its last alias goes through
// GetLongPathNameW, with the hooks passing every call through. Aliases are those of the
// disk; an entry only the VFS has gets none, and a path that names one stays as it is,
// as does a path whose aliased part is not on the disk. Returns true when the path
// changed.
bool expand(std::wstring& path);

}  // namespace usvfs::shortnames
