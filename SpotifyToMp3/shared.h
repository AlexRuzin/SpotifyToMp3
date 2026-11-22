#pragma once

#include <string>

#include "errors.h"

namespace shared
{

// Recursively remove a directory.
// Returns STM_ERR_NOT_FOUND if it does not exist or is not a directory, STM_ERR_IO on failure.
STM_ERROR removeDirectoryRecursive(const std::string& dir);

// Create a directory. Succeeds if the directory already exists.
// Returns STM_ERR_IO if it could not be created or the path is not a directory.
STM_ERROR createDirectory(const std::string& dir);

// Strip characters that are not allowed in Windows file names.
std::string sanitizeFilename(std::string name);

}
