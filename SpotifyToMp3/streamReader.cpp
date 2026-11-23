#include "streamReader.h"

#include "logger.h"

STM_ERROR streamReader::init()
{
	if (initialized) {
		return STM_OK;
	}

	const PaError err = Pa_Initialize();
	if (err != paNoError) {
		logger::error("Failed to initialize PortAudio: ", Pa_GetErrorText(err));

		return STM_ERR_AUDIO;
	}

	initialized = true;

	return STM_OK;
}

streamReader::~streamReader()
{
	if (initialized) {
		Pa_Terminate();
	}
}

STM_ERROR streamReader::listInputDevices(std::vector<INPUT_DEVICE>& out) const
{
	out.clear();
	if (!initialized) {
		logger::error("PortAudio is not initialized");

		return STM_ERR_AUDIO;
	}

	const PaDeviceIndex deviceCount = Pa_GetDeviceCount();
	if (deviceCount < 0) {
		logger::error("Failed to enumerate audio devices: ", Pa_GetErrorText(deviceCount));

		return STM_ERR_AUDIO;
	}

	for (PaDeviceIndex i = 0; i < deviceCount; i++) {
		const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
		if (!info || info->maxInputChannels < 1) {
			continue;
		}

		INPUT_DEVICE dev;
		dev.index = i;
		dev.name = info->name ? info->name : "";
		const PaHostApiInfo* host = Pa_GetHostApiInfo(info->hostApi);
		dev.hostApi = (host && host->name) ? host->name : "unknown";
		dev.maxInputChannels = info->maxInputChannels;
		dev.defaultSampleRate = info->defaultSampleRate;
		out.push_back(dev);
	}

	return STM_OK;
}

bool streamReader::nameMatches(const std::string& deviceName, const std::string& query)
{
	return !query.empty() && deviceName.find(query) != std::string::npos;
}

STM_ERROR streamReader::findDevice(const std::string& deviceName, PaDeviceIndex& out) const
{
	out = paNoDevice;

	std::vector<INPUT_DEVICE> devices;
	const STM_ERROR err = listInputDevices(devices);
	if (err != STM_OK) {
		return err;
	}

	// Input devices only: an output with a similar name (e.g. "CABLE Input") cannot be recorded from
	for (std::vector<INPUT_DEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		if (nameMatches(i->name, deviceName)) {
			out = i->index;

			return STM_OK;
		}
	}

	logger::error("No input device name contains \"", deviceName, "\"");
	logger::info("Available input devices (run with --list-devices for details):");
	for (std::vector<INPUT_DEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		logger::print("    ", i->name, " (", i->hostApi, ")");
	}

	return STM_ERR_NOT_FOUND;
}
