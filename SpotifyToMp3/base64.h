//https://stackoverflow.com/questions/180947/base64-decode-snippet-in-c
#pragma once

#include <cstddef>
#include <stdint.h>
#include <string>
#include <vector>

std::string base64_encode(const uint8_t* buf, size_t bufLen);
std::vector<uint8_t> base64_decode(const std::string& encoded);
