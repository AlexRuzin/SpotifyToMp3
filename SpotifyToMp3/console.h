#pragma once

#include <string>

#include "errors.h"

// UTF-8 console I/O. Spotify returns UTF-8 (emoji, accented names, ...), so the console
// must be switched from its default code page (e.g. 437) or the text comes out garbled.
namespace console
{

// Switch console output to UTF-8, remembering the previous code page
void initUtf8();

// Put back the code page that was active before initUtf8(). Safe to call more than once,
// and from a signal handler.
void restore();

// Read one line of user input as UTF-8, without the line ending.
// Typed text is read as UTF-16 from the console and converted, so non-ASCII search terms work.
// When stdin is redirected, the input is read as-is and assumed to be UTF-8.
// Returns STM_ERR_INPUT if input is closed (end of file, Ctrl+Z, or Ctrl+C).
STM_ERROR readLine(std::string& out);

}
