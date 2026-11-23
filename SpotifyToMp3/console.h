#pragma once

#include <string>

#include "errors.h"

namespace console
{

// Switch console output to UTF-8, remembering the previous code page
void initUtf8();

void restore();

STM_ERROR readLine(std::string& out);

}
