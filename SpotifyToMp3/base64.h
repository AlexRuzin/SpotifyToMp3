//https://stackoverflow.com/questions/180947/base64-decode-snippet-in-c
#pragma once

#include <cstddef>
#include <string>
#include <vector>

typedef unsigned char BYTE;

std::string base64_encode(const BYTE* buf, size_t bufLen);
std::vector<BYTE> base64_decode(const std::string& encoded);
