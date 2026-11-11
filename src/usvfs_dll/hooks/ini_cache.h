#pragma once

#include <windows.h>

#include <cstdint>
#include <optional>
#include <string>

// Answers GetPrivateProfileString for one section and one key from a parsed copy of the
// file. Windows opens, reads and scans the whole file again for every key it is asked:
// about 100 us a key, so a program reading 60,000 keys one by one (Community Shaders
// over an ENB's weather files) waits 6 s. The copy is used while the file's write time,
// change time and size are the ones it was read with, asked to the file system on every
// call (one system call, about 3 us), so a change made by any process is seen; a file
// changed less than 2 s ago is not cached at all, which covers two changes within the
// clock's resolution.
//
// Only the plain case is answered: a section and a key that are non-empty printable
// ASCII without surrounding blanks, an absolute path, a file of single-byte text without
// control characters other than tab, CR and LF, a single-byte ANSI code page, a buffer
// with room left after the answer and its terminating null (when it just fits, Windows
// sets ERROR_MORE_DATA though nothing is cut), and a file that IniFileMapping does not redirect to the
// registry. Anything else returns std::nullopt and goes to Windows, as do lists of
// sections or keys. The answers follow what Windows 11 does (tests/inicheck.cpp checks
// every key of every INI of an instance against it):
// - a line is ended by CR or LF; blanks (space, tab) before its first character are
//   skipped; a line starting with ';' is a comment ('#' is not);
// - '[' starts a section: its name runs to the first ']' or the end of the line, without
//   surrounding blanks, and what follows the ']' is ignored; only the first section of
//   a name is read, later ones are skipped whole;
// - a key is the text before the first '=', without surrounding blanks; a line without
//   '=' is not a key; the first key of a name in the section wins;
// - the value is the text after the '=', without surrounding blanks, then without the
//   quotes ('...' or "...") that enclose it when its first and last characters are the
//   same quote; names compare with ASCII case folding, other bytes exactly;
// - found: the value, last error 0. Not found: the default (empty if NULL) without its
//   trailing spaces, last error ERROR_FILE_NOT_FOUND.
// USVFS_INICACHE=0 turns it off.
namespace usvfs::ini_cache
{

std::optional<DWORD> getStringA(LPCSTR section, LPCSTR key, LPCSTR defaultValue,
                                LPSTR out, DWORD size, const std::wstring& path);
std::optional<DWORD> getStringW(LPCWSTR section, LPCWSTR key, LPCWSTR defaultValue,
                                LPWSTR out, DWORD size, const std::wstring& path);

struct Stats
{
  std::uint64_t answered;   // calls answered from a copy
  std::uint64_t passed;     // calls left to Windows
  std::uint64_t fileReads;  // files read and parsed
};
Stats stats();

}  // namespace usvfs::ini_cache
