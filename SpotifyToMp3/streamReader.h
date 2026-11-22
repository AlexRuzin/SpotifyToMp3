#pragma once

#include <string>

#include <portaudio.h>

#include "errors.h"

class streamReader
{
public:
	streamReader() = default;
	~streamReader();

	streamReader(const streamReader&) = delete;
	streamReader& operator=(const streamReader&) = delete;

	// Initialize PortAudio. Returns STM_ERR_AUDIO on failure.
	STM_ERROR init();

	// Find the first device whose name contains `deviceName`.
	// Returns STM_ERR_NOT_FOUND if none matches.
	STM_ERROR findDevice(const std::string& deviceName, PaDeviceIndex& out) const;

private:
	bool initialized = false;
};
