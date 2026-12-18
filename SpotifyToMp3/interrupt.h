#pragma once

#include "errors.h"

namespace interrupt
{

// Handle Ctrl+C and Ctrl+Break through the Windows console control handler. While a deferGuard is
// alive the first press only sets requested(), so the current track can be cleaned up; otherwise,
// or on a second press, the process exits at once.
// Returns STM_ERR_GENERIC if the handler could not be installed (Ctrl+C then ends the process).
STM_ERROR install();

bool requested();

class deferGuard
{
public:
	deferGuard();
	~deferGuard();

	deferGuard(const deferGuard&) = delete;
	deferGuard& operator=(const deferGuard&) = delete;
};

}
