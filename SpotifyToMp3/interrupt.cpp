#include "interrupt.h"

#include <atomic>
#include <csignal>
#include <cstdlib>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

#include "console.h"
#include "logger.h"

namespace {

// Exit code for "stopped by Ctrl+C", as shells use (128 + SIGINT)
constexpr int interruptedExitCode = 130;

std::atomic<int> deferDepth{ 0 };
std::atomic<bool> stopRequested{ false };

// STM_OK until the first stop request; then that request's reason
std::atomic<int> firstStopReason{ STM_OK };

void recordStopReason(STM_ERROR reason)
{
	int expected = STM_OK;
	firstStopReason.compare_exchange_strong(expected, static_cast<int>(reason));
}

void exitNow(int code)
{
	console::restore();
	std::_Exit(code);
}

// Windows calls this on a thread of its own, not inside a signal, so it may lock and allocate
// (the logger does both). Returning TRUE tells Windows the event was handled.
BOOL WINAPI onConsoleCtrl(DWORD type)
{
	if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) {
		// Closing the window, logoff or shutdown: let Windows end the process as usual
		return FALSE;
	}

	recordStopReason(STM_ERR_INTERRUPTED);
	if (deferDepth.load() > 0 && !stopRequested.exchange(true)) {
		logger::raw("\n");
		logger::warn("Stopping after cleaning up the current track... (press Ctrl+C again to quit immediately)");

		return TRUE;
	}

	logger::raw("\n");
	logger::info("Caught exit signal");
	exitNow(interruptedExitCode);

	return TRUE;
}

void onAbort(int /*signal*/)
{
	exitNow(EXIT_FAILURE);
}

}

STM_ERROR interrupt::install()
{
	std::signal(SIGABRT, onAbort);

	if (!SetConsoleCtrlHandler(onConsoleCtrl, TRUE)) {
		logger::warn("Could not install the Ctrl+C handler (", GetLastError(),
			"); Ctrl+C will stop the app without cleaning up the current track");

		return STM_ERR_GENERIC;
	}

	return STM_OK;
}

bool interrupt::requested()
{
	return stopRequested.load();
}

void interrupt::requestStop(STM_ERROR reason)
{
	recordStopReason(reason == STM_OK ? STM_ERR_GENERIC : reason);
	stopRequested = true;
}

STM_ERROR interrupt::stopReason()
{
	return static_cast<STM_ERROR>(firstStopReason.load());
}

interrupt::deferGuard::deferGuard()
{
	deferDepth.fetch_add(1);
}

interrupt::deferGuard::~deferGuard()
{
	deferDepth.fetch_sub(1);
}
