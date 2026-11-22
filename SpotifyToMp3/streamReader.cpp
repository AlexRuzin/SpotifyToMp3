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

STM_ERROR streamReader::findDevice(const std::string& deviceName, PaDeviceIndex& out) const
{
	out = paNoDevice;

	const PaDeviceIndex deviceCount = Pa_GetDeviceCount();
	for (PaDeviceIndex i = 0; i < deviceCount; i++) {
		const PaDeviceInfo* info = Pa_GetDeviceInfo(i);
		if (info && std::string(info->name).find(deviceName) != std::string::npos) {
			out = i;

			return STM_OK;
		}
	}

	return STM_ERR_NOT_FOUND;
}
