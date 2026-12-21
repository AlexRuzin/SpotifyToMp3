#pragma once

#include "errors.h"

namespace interrupt
{

// Handle Ctrl+C and Ctrl+Break through the Windows console control handler. While a deferGuard is
// alive the first press only sets requested(), so the current track can be cleaned up; otherwise,
// or on a second press, the process exits at once.
// Returns STM_ERR_GENERIC if the handler could not be installed (Ctrl+C then ends the process).
STM_ERROR install();

// True once a stop was requested, by Ctrl+C or by requestStop()
bool requested();

// Ask the app to stop as if Ctrl+C had been pressed once: the current track is cleaned up and the
// app winds down, but the process is never ended from here. `reason` is what main() reports;
// only the first request's reason is kept. Callable from any thread.
void requestStop(STM_ERROR reason);

// Why the app is stopping: the reason given to requestStop(), STM_ERR_INTERRUPTED for Ctrl+C,
// or STM_OK if no stop was requested
STM_ERROR stopReason();

class deferGuard
{
public:
	deferGuard();
	~deferGuard();

	deferGuard(const deferGuard&) = delete;
	deferGuard& operator=(const deferGuard&) = delete;
};

}
