#pragma once

#include <string>
#include <vector>

#include <portaudio.h>

#include "errors.h"

class streamReader
{
public:
	// A PortAudio device that can record
	struct INPUT_DEVICE {
		PaDeviceIndex index = paNoDevice;
		std::string name;
		std::string hostApi;	// MME, Windows DirectSound, Windows WASAPI, Windows WDM-KS, ...
		int maxInputChannels = 0;
		double defaultSampleRate = 0;
	};

	streamReader() = default;
	~streamReader();

	streamReader(const streamReader&) = delete;
	streamReader& operator=(const streamReader&) = delete;

	// Initialize PortAudio. Returns STM_ERR_AUDIO on failure.
	STM_ERROR init();

	// List every device with at least one input channel, in PortAudio order.
	// Returns STM_ERR_AUDIO if PortAudio is not initialized.
	STM_ERROR listInputDevices(std::vector<INPUT_DEVICE>& out) const;

	// Find the first input device whose name contains `deviceName`.
	// Returns STM_ERR_NOT_FOUND if none matches, after logging the available input devices.
	STM_ERROR findDevice(const std::string& deviceName, PaDeviceIndex& out) const;

	// The matching rule findDevice() uses
	static bool nameMatches(const std::string& deviceName, const std::string& query);

private:
	bool initialized = false;
};
