#include "audioRecorder.h"

#include <algorithm>
#include <chrono>

#include "logger.h"
#include "shared.h"

namespace {

// Audio the ring buffer can hold while the writer is busy, in seconds
constexpr uint32_t ringSeconds = 10;

// How often the writer thread wakes up to drain the ring. The callback must not wake it directly:
// signalling a condition variable can block, which is not allowed on the real-time audio thread
constexpr uint32_t writerPollMs = 10;

// Largest block handed to the encoder at once, in frames
constexpr size_t maxEncodeFrames = 8192;

}

audioRecorder::audioRecorder(const std::filesystem::path& filename, PaDeviceIndex device, const TrackTags& tags,
	OutputFormat format, const EncoderSettings& settings) :
	filename(filename),
	device(device),
	tags(tags),
	format(format),
	settings(settings)
{
}

audioRecorder::~audioRecorder()
{
	close();
}

STM_ERROR audioRecorder::start()
{
	if (filename.empty()) {
		logger::error("filename cannot be empty");

		return STM_ERR_INVALID_ARG;
	}

	if (stream || encoder) {
		logger::error("Recording already started");

		return STM_ERR_INVALID_ARG;
	}

	const PaDeviceInfo* info = Pa_GetDeviceInfo(device);
	if (!info) {
		logger::error("Invalid PortAudio device");

		return STM_ERR_AUDIO;
	}

	// Both encoders take mono or stereo
	channels = std::min(info->maxInputChannels, 2);
	if (channels < 1) {
		logger::error("Device has no input channels: ", info->name);

		return STM_ERR_AUDIO;
	}

	const int sampleRate = static_cast<int>(info->defaultSampleRate);
	if (sampleRate <= 0) {
		logger::error("Device reports no sample rate: ", info->name);

		return STM_ERR_AUDIO;
	}

	STM_ERROR err = createEncoder(format, settings, encoder);
	if (err != STM_OK) {
		return err;
	}

	AudioFormat audioFormat;
	audioFormat.sampleRate = sampleRate;
	audioFormat.channels = channels;
	err = encoder->open(filename, audioFormat, tags);
	if (err != STM_OK) {
		encoder.reset();

		return err;
	}

	// All allocation happens here, never on the audio thread
	ringFrames = static_cast<size_t>(sampleRate) * ringSeconds;
	ring.assign(ringFrames * static_cast<size_t>(channels), 0);
	for (int c = 0; c < channels; c++) {
		planes[c].assign(maxEncodeFrames, 0);
	}

	writePos = 0;
	readPos = 0;
	overflowCount = 0;
	droppedFrames = 0;
	stopWriter = false;
	writer = std::thread(&audioRecorder::writerLoop, this);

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

void audioRecorder::stopStream()
{
	if (stream) {
		Pa_StopStream(stream);
		Pa_CloseStream(stream);
		stream = nullptr;
	}
}

STM_ERROR audioRecorder::close()
{
	// Stop the device first, so the callback no longer writes to the ring
	stopStream();

	// The writer drains whatever is left before it exits
	if (writer.joinable()) {
		stopWriter = true;
		writer.join();
	}

	if (!encoder) {
		return STM_OK;
	}

	const uint32_t overflows = overflowCount.exchange(0);
	if (overflows > 0) {
		logger::warn("The audio device reported ", overflows, " input overflow",
			overflows == 1 ? "" : "s", " while recording ", shared::pathToUtf8(filename),
			"; the recording may have short gaps");
	}

	const uint64_t dropped = droppedFrames.exchange(0);
	if (dropped > 0) {
		logger::warn("Dropped ", dropped, " frames because writing could not keep up while recording ",
			shared::pathToUtf8(filename), "; the recording has gaps");
	}

	const STM_ERROR err = encoder->close();
	encoder.reset();
	if (err != STM_OK) {
		logger::error("Error while writing ", shared::pathToUtf8(filename), ": ", stmErrorString(err));
	}

	return err;
}

int audioRecorder::paCallback(const void* input, void* /*output*/, unsigned long frameCount,
	const PaStreamCallbackTimeInfo* /*timeInfo*/, PaStreamCallbackFlags statusFlags, void* userData)
{
	// Real-time audio thread: no locks, allocation, logging or I/O in here
	audioRecorder* self = static_cast<audioRecorder*>(userData);
	if ((statusFlags & paInputOverflow) != 0) {
		self->overflowCount.fetch_add(1, std::memory_order_relaxed);
	}

	if (!input || frameCount == 0) {
		return paContinue;
	}

	const size_t write = self->writePos.load(std::memory_order_relaxed);
	const size_t read = self->readPos.load(std::memory_order_acquire);
	const size_t space = self->ringFrames - (write - read);
	const size_t frames = std::min(static_cast<size_t>(frameCount), space);
	if (frames < frameCount) {
		self->droppedFrames.fetch_add(frameCount - frames, std::memory_order_relaxed);
	}

	// paNonInterleaved: `input` is an array of per-channel sample pointers
	const int32_t* const* src = static_cast<const int32_t* const*>(input);
	const size_t channels = static_cast<size_t>(self->channels);
	for (size_t i = 0; i < frames; i++) {
		int32_t* dst = &self->ring[((write + i) % self->ringFrames) * channels];
		for (size_t c = 0; c < channels; c++) {
			dst[c] = src[c][i];
		}
	}

	self->writePos.store(write + frames, std::memory_order_release);

	return paContinue;
}

void audioRecorder::drainRing()
{
	const size_t channels = static_cast<size_t>(this->channels);
	for (;;) {
		const size_t read = readPos.load(std::memory_order_relaxed);
		const size_t write = writePos.load(std::memory_order_acquire);
		const size_t available = write - read;
		if (available == 0) {
			return;
		}

		const size_t frames = std::min(available, maxEncodeFrames);
		for (size_t i = 0; i < frames; i++) {
			const int32_t* src = &ring[((read + i) % ringFrames) * channels];
			for (size_t c = 0; c < channels; c++) {
				planes[c][i] = src[c];
			}
		}

		readPos.store(read + frames, std::memory_order_release);

		const int32_t* planePointers[2] = { planes[0].data(), channels > 1 ? planes[1].data() : planes[0].data() };
		encoder->encode(planePointers, static_cast<int>(frames));
	}
}

void audioRecorder::writerLoop()
{
	while (!stopWriter.load()) {
		drainRing();
		std::this_thread::sleep_for(std::chrono::milliseconds(writerPollMs));
	}

	// The stream is stopped before stopWriter is set, so this picks up the last of the audio
	drainRing();
}
