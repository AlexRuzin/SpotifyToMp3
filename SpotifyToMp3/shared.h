#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "errors.h"

namespace shared
{

// Recursively remove a directory.
// Returns STM_ERR_NOT_FOUND if it does not exist or is not a directory, STM_ERR_IO on failure.
STM_ERROR removeDirectoryRecursive(const std::filesystem::path& dir);

// Create a directory, including any missing parent directories. Succeeds if it already exists.
// Returns STM_ERR_IO if it could not be created or the path is not a directory.
STM_ERROR createDirectory(const std::filesystem::path& dir);

// Convert UTF-8 to UTF-16 (wchar_t on Windows). Never fails: invalid UTF-8 becomes U+FFFD.
std::wstring utf8ToWide(const std::string& utf8);

// Build a path from UTF-8 text (Spotify names, etc.). Never fails: invalid UTF-8 becomes U+FFFD.
// Constructing a path straight from std::string would use the legacy ANSI code page on Windows,
// which garbles or drops emoji and most non-Latin characters.
std::filesystem::path utf8ToPath(const std::string& utf8);

// Path as UTF-8 text, for logging. Never fails or throws, unlike path::string() on MSVC.
std::string pathToUtf8(const std::filesystem::path& path);

// Longest name sanitizeFilename() returns, in UTF-16 code units. Windows allows 255 per path
// component; this leaves room for an extension plus ".part" (".flac.part" is 10).
constexpr size_t maxFilenameUnits = 200;

// Make UTF-8 text usable as a Windows file or folder name: remove \ / : * ? " < > | and control
// characters, trim leading spaces and trailing spaces and dots (Windows drops those), and cut it to
// maxFilenameUnits without splitting a character. Never returns an empty string ("_" instead).
std::string sanitizeFilename(std::string name);

typedef std::vector<std::pair<std::string, std::string> > QueryParams;

// Percent-encode everything except unreserved characters (RFC 3986), using libcurl.
// Returns STM_ERR_INVALID_ARG if the input is too long, STM_ERR_GENERIC if libcurl fails.
STM_ERROR urlEncode(const std::string& value, std::string& out);

// Decode %XX escapes, and '+' as a space (form encoding), using libcurl.
// Returns STM_ERR_INVALID_ARG if the input is too long, STM_ERR_GENERIC if libcurl fails.
STM_ERROR urlDecode(const std::string& value, std::string& out);

// Build "k1=v1&k2=v2" with every key and value URL-encoded
STM_ERROR buildQuery(const QueryParams& params, std::string& out);

}
