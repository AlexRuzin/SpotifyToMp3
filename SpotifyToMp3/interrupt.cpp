#include "interrupt.h"

#include <atomic>
#include <csignal>
#include <cstdlib>

#include "console.h"
#include "logger.h"

namespace {

// Exit code for "stopped by Ctrl+C", as shells use (128 + SIGINT)
constexpr int interruptedExitCode = 130;

std::atomic<int> deferDepth{ 0 };
std::atomic<bool> stopRequested{ false };

void exitNow(int code)
{
	console::restore();
	std::_Exit(code);
}

void onInterrupt(int /*signal*/)
{
	std::signal(SIGINT, onInterrupt);

	if (deferDepth.load() > 0 && !stopRequested.exchange(true)) {
		logger::raw("\n");
		logger::warn("Stopping after cleaning up the current track... (press Ctrl+C again to quit immediately)");

		return;
	}

	logger::raw("\n");
	logger::info("Caught exit signal");
	exitNow(interruptedExitCode);
}

void onAbort(int /*signal*/)
{
	exitNow(EXIT_FAILURE);
}

}

void interrupt::install()
{
	std::signal(SIGINT, onInterrupt);
	std::signal(SIGABRT, onAbort);
}

bool interrupt::requested()
{
	return stopRequested.load();
}

interrupt::deferGuard::deferGuard()
{
	deferDepth.fetch_add(1);
}

interrupt::deferGuard::~deferGuard()
{
	deferDepth.fetch_sub(1);
}
