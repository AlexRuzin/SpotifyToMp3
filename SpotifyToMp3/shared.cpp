#include "shared.h"

#include <algorithm>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

STM_ERROR shared::removeDirectoryRecursive(const std::string& dir)
{
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return STM_ERR_NOT_FOUND;
    }

    fs::remove_all(dir, ec);

    return ec ? STM_ERR_IO : STM_OK;
}

STM_ERROR shared::createDirectory(const std::string& dir)
{
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
        return STM_OK;
    }

    if (fs::exists(dir, ec)) {
        return STM_ERR_IO;
    }

    fs::create_directory(dir, ec);

    return ec ? STM_ERR_IO : STM_OK;
}

std::string shared::sanitizeFilename(std::string name)
{
    static const std::string illegalChars = "\\/:*?\"<>|";

    name.erase(std::remove_if(name.begin(), name.end(),
        [](char c) { return illegalChars.find(c) != std::string::npos; }),
        name.end());

    return name;
}
