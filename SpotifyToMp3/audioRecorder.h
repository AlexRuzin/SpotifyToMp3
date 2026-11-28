#pragma once

#include <algorithm>
#include <stdint.h>
#include <filesystem>
#include <memory>

#include <portaudio.h>

#include "audioEncoder.h"
#include "errors.h"
#include "logger.h"
#include "shared.h"

// Records from a PortAudio input device straight into an output file, in any OutputFormat
class audioRecorder {
public:
	audioRecorder(const std::filesystem::path& filename, PaDeviceIndex device, const TrackTags& tags,
		OutputFormat format, const EncoderSettings& settings) :
		filename(filename),
		device(device),
		tags(tags),
		format(format),
		settings(settings)
	{
	}

	~audioRecorder()
	{
		close();
	}

	audioRecorder(const audioRecorder&) = delete;
	audioRecorder& operator=(const audioRecorder&) = delete;

	// Open the input device and start encoding incoming audio.
	STM_ERROR start()
	{
		if (filename.empty()) {
			logger::error("filename cannot be empty");

			return STM_ERR_INVALID_ARG;
		}

		const PaDeviceInfo* info = Pa_GetDeviceInfo(device);
		if (!info) {
			logger::error("Invalid PortAudio device");

			return STM_ERR_AUDIO;
		}

		// Both encoders take mono or stereo
		const int channels = std::min(info->maxInputChannels, 2);
		if (channels < 1) {
			logger::error("Device has no input channels: ", info->name);

			return STM_ERR_AUDIO;
		}

		STM_ERROR err = createEncoder(format, settings, encoder);
		if (err != STM_OK) {
			return err;
		}

		AudioFormat audioFormat;
		audioFormat.sampleRate = static_cast<int>(info->defaultSampleRate);
		audioFormat.channels = channels;
		err = encoder->open(filename, audioFormat, tags);
		if (err != STM_OK) {
			encoder.reset();

			return err;
		}

		PaStreamParameters params{};
		params.device = device;
		params.channelCount = channels;
		params.sampleFormat = paInt32 | paNonInterleaved;
		params.suggestedLatency = info->defaultLowInputLatency;
		params.hostApiSpecificStreamInfo = nullptr;

		PaError paErr = Pa_OpenStream(&stream, &params, nullptr, info->defaultSampleRate,
			paFramesPerBufferUnspecified, paNoFlag, &audioRecorder::paCallback, this);
		if (paErr != paNoError) {
			stream = nullptr;
			logger::error("Error opening PA stream: ", Pa_GetErrorText(paErr));
			close();

			return STM_ERR_AUDIO;
		}

		paErr = Pa_StartStream(stream);
		if (paErr != paNoError) {
			logger::error("Error starting PA stream: ", Pa_GetErrorText(paErr));
			close();

			return STM_ERR_AUDIO;
		}

		return STM_OK;
	}

	// Stop recording and finalize the file. Safe to call more than once.
	// Returns any error from encoding or finalizing.
	STM_ERROR close()
	{
		if (stream) {
			Pa_StopStream(stream);
			Pa_CloseStream(stream);
			stream = nullptr;
		}

		if (!encoder) {
			return STM_OK;
		}

		const STM_ERROR err = encoder->close();
		encoder.reset();
		if (err != STM_OK) {
			logger::error("Error while writing ", shared::pathToUtf8(filename), ": ", stmErrorString(err));
		}

		return err;
	}

private:
	const std::filesystem::path filename;
	const PaDeviceIndex device;
	const TrackTags tags;
	const OutputFormat format;
	const EncoderSettings settings;

	PaStream* stream = nullptr;
	std::unique_ptr<audioEncoder> encoder;

	static int paCallback(const void* input, void* /*output*/,
		unsigned long frameCount, const PaStreamCallbackTimeInfo* /*timeInfo*/,
		PaStreamCallbackFlags /*statusFlags*/, void* userData)
	{
		audioRecorder* self = static_cast<audioRecorder*>(userData);
		if (input && self->encoder) {
			// paNonInterleaved: `input` is an array of per-channel sample pointers
			const int32_t* const* planes = static_cast<const int32_t* const*>(input);
			self->encoder->encode(planes, static_cast<int>(frameCount));
		}

		return paContinue;
	}
};
