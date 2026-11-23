#include "console.h"

#include <atomic>
#include <climits>
#include <iostream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

#include "logger.h"

namespace {

// 0 = initUtf8() has not changed anything
std::atomic<UINT> originalOutputCp{ 0 };

STM_ERROR wideToUtf8(const std::wstring& in, std::string& out)
{
	out.clear();
	if (in.empty()) {
		return STM_OK;
	}

	if (in.size() > static_cast<size_t>(INT_MAX)) {
		return STM_ERR_INVALID_ARG;
	}

	const int srcLen = static_cast<int>(in.size());
	const int len = WideCharToMultiByte(CP_UTF8, 0, in.data(), srcLen, nullptr, 0, nullptr, nullptr);
	if (len <= 0) {
		logger::error("Failed to convert console input to UTF-8: ", GetLastError());

		return STM_ERR_INPUT;
	}

	out.resize(static_cast<size_t>(len));
	if (WideCharToMultiByte(CP_UTF8, 0, in.data(), srcLen, &out[0], len, nullptr, nullptr) != len) {
		logger::error("Failed to convert console input to UTF-8: ", GetLastError());

		return STM_ERR_INPUT;
	}

	return STM_OK;
}

// Read a line from a real console window as UTF-16
STM_ERROR readConsoleLineW(HANDLE in, std::wstring& out)
{
	out.clear();
	wchar_t buf[256];
	for (;;) {
		DWORD read = 0;
		if (!ReadConsoleW(in, buf, sizeof(buf) / sizeof(buf[0]), &read, nullptr)) {
			return STM_ERR_INPUT;
		}

		// Ctrl+C makes ReadConsoleW return with nothing read
		if (read == 0) {
			return STM_ERR_INPUT;
		}

		out.append(buf, read);
		if (!out.empty() && out[out.size() - 1] == L'\n') {
			break;
		}
	}

	while (!out.empty() && (out[out.size() - 1] == L'\n' || out[out.size() - 1] == L'\r')) {
		out.erase(out.size() - 1);
	}

	// A line starting with Ctrl+Z means end of input, as with std::cin
	if (!out.empty() && out[0] == L'\x1A') {
		return STM_ERR_INPUT;
	}

	return STM_OK;
}

}

void console::initUtf8()
{
	const UINT current = GetConsoleOutputCP();
	if (current == 0 || current == CP_UTF8) {
		return;
	}

	if (!SetConsoleOutputCP(CP_UTF8)) {
		logger::warn("Could not switch the console to UTF-8; non-ASCII text may look garbled");

		return;
	}

	originalOutputCp = current;
}

void console::restore()
{
	const UINT original = originalOutputCp.exchange(0);
	if (original != 0) {
		SetConsoleOutputCP(original);
	}
}

STM_ERROR console::readLine(std::string& out)
{
	out.clear();

	const HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
	DWORD mode = 0;
	if (in == INVALID_HANDLE_VALUE || in == nullptr || !GetConsoleMode(in, &mode)) {
		// Not a console (piped or redirected input)
		if (!std::getline(std::cin, out)) {
			return STM_ERR_INPUT;
		}

		if (!out.empty() && out[out.size() - 1] == '\r') {
			out.erase(out.size() - 1);
		}

		return STM_OK;
	}

	std::wstring wide;
	const STM_ERROR err = readConsoleLineW(in, wide);
	if (err != STM_OK) {
		return err;
	}

	return wideToUtf8(wide, out);
}
