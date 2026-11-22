#pragma once

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <string>
#include <vector>

#include <lame/lame.h>
#include <portaudio.h>

#include "errors.h"
#include "logger.h"

struct Id3Tags {
	std::string artist;
	std::string title;
	std::string album;
	unsigned int year = 0;
};

// Encodes PCM samples to an MP3 file using LAME.
class mp3Encoder {
public:
	mp3Encoder() = default;

	~mp3Encoder()
	{
		close();
	}

	mp3Encoder(const mp3Encoder&) = delete;
	mp3Encoder& operator=(const mp3Encoder&) = delete;

	// Create the output file and configure LAME.
	// Returns STM_ERR_IO if the file cannot be created, STM_ERR_ENCODER if LAME fails.
	STM_ERROR open(int sampleRate, int channels, int bitrateKbps, const std::string& fileName, const Id3Tags& tags)
	{
		close();

		out.open(fileName, std::ios::binary | std::ios::trunc);
		if (!out) {
			logger::error("Failed to open output file: ", fileName);

			return STM_ERR_IO;
		}

		lameFlags = lame_init();
		if (!lameFlags) {
			logger::error("Failed to initialize LAME");
			close();

			return STM_ERR_ENCODER;
		}

		buf.resize(1024 * 128);

		lame_set_in_samplerate(lameFlags, sampleRate);
		lame_set_out_samplerate(lameFlags, sampleRate);
		lame_set_num_channels(lameFlags, channels);
		lame_set_brate(lameFlags, bitrateKbps);

		// Tags must be set before lame_init_params() so that LAME writes them
		// into the stream (ID3v2 at the start, ID3v1 on flush).
		id3tag_init(lameFlags);
		id3tag_set_title(lameFlags, tags.title.c_str());
		id3tag_set_artist(lameFlags, tags.artist.c_str());
		id3tag_set_album(lameFlags, tags.album.c_str());
		if (tags.year) {
			id3tag_set_year(lameFlags, std::to_string(tags.year).c_str());
		}

		id3tag_set_comment(lameFlags, "https://github.com/AlexRuzin/SpotifyToMp3");

		if (lame_init_params(lameFlags) < 0) {
			logger::error("Invalid LAME encoder parameters");

			// Not initialized, so release without flushing
			lame_close(lameFlags);
			lameFlags = nullptr;
			close();

			return STM_ERR_ENCODER;
		}

		return STM_OK;
	}

	bool isOpen() const
	{
		return lameFlags != nullptr;
	}

	// Flush remaining audio to the file and release LAME. Safe to call more than once.
	void close()
	{
		if (lameFlags) {
			flush();
			lame_close(lameFlags);
			lameFlags = nullptr;
		}

		if (out.is_open()) {
			out.close();
		}
	}

	void encode(const int32_t* left, const int32_t* right, int samples)
	{
		write(lame_encode_buffer_int(lameFlags, left, right, samples, outBuf(), outBufSize()));
	}

	void encode(const int16_t* left, const int16_t* right, int samples)
	{
		write(lame_encode_buffer(lameFlags, left, right, samples, outBuf(), outBufSize()));
	}

private:
	std::ofstream out;
	std::vector<unsigned char> buf;
	lame_global_flags* lameFlags = nullptr;

	void flush()
	{
		write(lame_encode_flush(lameFlags, outBuf(), outBufSize()));
		out.flush();
	}

	unsigned char* outBuf()
	{
		return buf.data();
	}

	int outBufSize() const
	{
		return static_cast<int>(buf.size());
	}

	void write(int bytes)
	{
		if (bytes > 0) {
			out.write(reinterpret_cast<const char*>(buf.data()), bytes);
		}
	}
};

// Records from a PortAudio input device straight into an MP3 file.
class recordToMp3 {
public:
	static constexpr int bitrateKbps = 320;

	recordToMp3(const std::string& filename, PaDeviceIndex device, const Id3Tags& tags) :
		filename(filename),
		device(device),
		tags(tags)
	{
	}

	~recordToMp3()
	{
		close();
	}

	recordToMp3(const recordToMp3&) = delete;
	recordToMp3& operator=(const recordToMp3&) = delete;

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

		// LAME supports mono or stereo only
		channels = std::min(info->maxInputChannels, 2);
		if (channels < 1) {
			logger::error("Device has no input channels: ", info->name);

			return STM_ERR_AUDIO;
		}

		PaStreamParameters params{};
		params.device = device;
		params.channelCount = channels;
		params.sampleFormat = paInt32 | paNonInterleaved;
		params.suggestedLatency = info->defaultLowInputLatency;
		params.hostApiSpecificStreamInfo = nullptr;

		const int sampleRate = static_cast<int>(info->defaultSampleRate);
		const STM_ERROR encErr = encoder.open(sampleRate, channels, bitrateKbps, filename, tags);
		if (encErr != STM_OK) {
			return encErr;
		}

		PaError err = Pa_OpenStream(&stream, &params, nullptr, info->defaultSampleRate,
			paFramesPerBufferUnspecified, paNoFlag, &recordToMp3::paCallback, this);
		if (err != paNoError) {
			stream = nullptr;
			logger::error("Error opening PA stream: ", Pa_GetErrorText(err));
			close();

			return STM_ERR_AUDIO;
		}

		err = Pa_StartStream(stream);
		if (err != paNoError) {
			logger::error("Error starting PA stream: ", Pa_GetErrorText(err));
			close();

			return STM_ERR_AUDIO;
		}

		return STM_OK;
	}

	// Stop recording and finalize the MP3 file. Safe to call more than once.
	void close()
	{
		if (stream) {
			Pa_StopStream(stream);
			Pa_CloseStream(stream);
			stream = nullptr;
		}

		encoder.close();
	}

private:
	const std::string filename;
	const PaDeviceIndex device;
	const Id3Tags tags;

	int channels = 0;
	PaStream* stream = nullptr;
	mp3Encoder encoder;

	static int paCallback(const void* input, void* /*output*/,
		unsigned long frameCount, const PaStreamCallbackTimeInfo* /*timeInfo*/,
		PaStreamCallbackFlags /*statusFlags*/, void* userData)
	{
		recordToMp3* self = static_cast<recordToMp3*>(userData);
		if (input) {
			const int32_t* const* planes = static_cast<const int32_t* const*>(input);
			const int32_t* left = planes[0];
			const int32_t* right = self->channels > 1 ? planes[1] : planes[0];
			self->encoder.encode(left, right, static_cast<int>(frameCount));
		}

		return paContinue;
	}
};
