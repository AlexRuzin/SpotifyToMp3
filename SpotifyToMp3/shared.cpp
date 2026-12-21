#include "shared.h"

#include <algorithm>
#include <climits>
#include <filesystem>
#include <stdint.h>
#include <system_error>

#include <curl/curl.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#endif

#include "logger.h"

namespace fs = std::filesystem;

STM_ERROR shared::removeDirectoryRecursive(const fs::path& dir)
{
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return STM_ERR_NOT_FOUND;
    }

    fs::remove_all(dir, ec);

    return ec ? STM_ERR_IO : STM_OK;
}

STM_ERROR shared::createDirectory(const fs::path& dir)
{
    std::error_code ec;
    if (fs::is_directory(dir, ec)) {
        return STM_OK;
    }

    if (fs::exists(dir, ec)) {
        return STM_ERR_IO;
    }

    fs::create_directories(dir, ec);

    return ec ? STM_ERR_IO : STM_OK;
}

namespace {

bool isForbiddenFilenameByte(char c)
{
    static const std::string illegalChars = "\\/:*?\"<>|";
    const uint8_t b = static_cast<uint8_t>(c);

    // Bytes of multi-byte UTF-8 characters are all >= 0x80, so this never cuts a character apart
    return b < 0x20 || b == 0x7F || illegalChars.find(c) != std::string::npos;
}

// Remove trailing spaces and dots, which Windows silently drops from file names
void trimFilenameEnd(std::string& name)
{
    while (!name.empty() && (name[name.size() - 1] == ' ' || name[name.size() - 1] == '.')) {
        name.erase(name.size() - 1);
    }
}

// Byte length of the UTF-8 sequence starting with `lead`, as MultiByteToWideChar would read it.
// A stray continuation byte or invalid lead byte counts as one byte (it becomes one U+FFFD)
size_t utf8SequenceLength(uint8_t lead)
{
    if (lead >= 0xC2 && lead <= 0xDF) {
        return 2;
    }

    if (lead >= 0xE0 && lead <= 0xEF) {
        return 3;
    }

    if (lead >= 0xF0 && lead <= 0xF4) {
        return 4;
    }

    return 1;
}

}

std::string shared::sanitizeFilename(std::string name)
{
    name.erase(std::remove_if(name.begin(), name.end(), isForbiddenFilenameByte), name.end());

    size_t start = 0;
    while (start < name.size() && name[start] == ' ') {
        start++;
    }

    name.erase(0, start);
    trimFilenameEnd(name);

    // Cut at a character boundary once the UTF-16 length would pass the limit.
    // 4-byte UTF-8 characters (emoji, ...) take two UTF-16 units
    size_t units = 0;
    size_t pos = 0;
    while (pos < name.size()) {
        const size_t length = (std::min)(utf8SequenceLength(static_cast<uint8_t>(name[pos])), name.size() - pos);
        const size_t charUnits = length == 4 ? 2 : 1;
        if (units + charUnits > maxFilenameUnits) {
            name.erase(pos);
            trimFilenameEnd(name);
            break;
        }

        units += charUnits;
        pos += length;
    }

    if (name.empty()) {
        name = "_";
    }

    return name;
}

STM_ERROR shared::urlEncode(const std::string& value, std::string& out)
{
    out.clear();
    if (value.size() > static_cast<size_t>(INT_MAX)) {
        logger::error("urlEncode: input too long");

        return STM_ERR_INVALID_ARG;
    }

    // The handle argument has been ignored since curl 7.82
    char* escaped = curl_easy_escape(nullptr, value.c_str(), static_cast<int>(value.size()));
    if (!escaped) {
        logger::error("curl_easy_escape failed");

        return STM_ERR_GENERIC;
    }

    out = escaped;
    curl_free(escaped);

    return STM_OK;
}

STM_ERROR shared::urlDecode(const std::string& value, std::string& out)
{
    out.clear();
    if (value.size() > static_cast<size_t>(INT_MAX)) {
        logger::error("urlDecode: input too long");

        return STM_ERR_INVALID_ARG;
    }

    // curl does not treat '+' as a space; a literal '+' arrives as %2B, so this is safe
    std::string spaced = value;
    std::replace(spaced.begin(), spaced.end(), '+', ' ');

    int outLength = 0;
    char* unescaped = curl_easy_unescape(nullptr, spaced.c_str(), static_cast<int>(spaced.size()), &outLength);
    if (!unescaped) {
        logger::error("curl_easy_unescape failed");

        return STM_ERR_GENERIC;
    }

    out.assign(unescaped, static_cast<size_t>(outLength));
    curl_free(unescaped);

    return STM_OK;
}

STM_ERROR shared::buildQuery(const QueryParams& params, std::string& out)
{
    out.clear();
    for (QueryParams::const_iterator i = params.begin(); i != params.end(); ++i) {
        std::string key;
        STM_ERROR err = urlEncode(i->first, key);
        if (err != STM_OK) {
            return err;
        }

        std::string value;
        err = urlEncode(i->second, value);
        if (err != STM_OK) {
            return err;
        }

        if (!out.empty()) {
            out += '&';
        }

        out += key + "=" + value;
    }

    return STM_OK;
}

std::wstring shared::utf8ToWide(const std::string& utf8)
{
#ifdef _WIN32
    if (utf8.empty() || utf8.size() > static_cast<size_t>(INT_MAX)) {
        return std::wstring();
    }

    // Without MB_ERR_INVALID_CHARS, invalid sequences become U+FFFD instead of failing
    const int srcLen = static_cast<int>(utf8.size());
    const int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, nullptr, 0);
    if (len <= 0) {
        return std::wstring();
    }

    std::wstring wide(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), srcLen, &wide[0], len);

    return wide;
#else
    // Same result as MultiByteToWideChar(CP_UTF8): UTF-16 code units, U+FFFD for invalid input
    std::wstring out;
    out.reserve(utf8.size());
    size_t i = 0;
    while (i < utf8.size()) {
        const uint8_t c = static_cast<uint8_t>(utf8[i]);
        uint32_t cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        }
        else if (c >= 0xC2 && c <= 0xF4) {
            const size_t need = c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4);
            uint32_t value = c & (need == 2 ? 0x1F : (need == 3 ? 0x0F : 0x07));
            size_t k = 1;
            while (k < need && i + k < utf8.size() && (static_cast<uint8_t>(utf8[i + k]) & 0xC0) == 0x80) {
                value = (value << 6) | (static_cast<uint8_t>(utf8[i + k]) & 0x3F);
                k++;
            }

            const bool overlong = (need == 3 && value < 0x800) || (need == 4 && value < 0x10000);
            const bool surrogate = value >= 0xD800 && value <= 0xDFFF;
            if (k == need && !overlong && !surrogate && value <= 0x10FFFF) {
                cp = value;
            }

            len = k;
        }

        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += static_cast<wchar_t>(0xD800 + (cp >> 10));
            out += static_cast<wchar_t>(0xDC00 + (cp & 0x3FF));
        }
        else {
            out += static_cast<wchar_t>(cp);
        }

        i += len;
    }

    return out;
#endif
}

fs::path shared::utf8ToPath(const std::string& utf8)
{
#ifdef _WIN32
    return fs::path(utf8ToWide(utf8));
#else
    return fs::path(utf8);
#endif
}

std::string shared::pathToUtf8(const fs::path& path)
{
#ifdef _WIN32
    const std::wstring& wide = path.native();
    if (wide.empty() || wide.size() > static_cast<size_t>(INT_MAX)) {
        return std::string();
    }

    const int srcLen = static_cast<int>(wide.size());
    const int len = WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, nullptr, 0, nullptr, nullptr);
    if (len <= 0) {
        return std::string();
    }

    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), srcLen, &out[0], len, nullptr, nullptr);

    return out;
#else
    return path.native();
#endif
}
