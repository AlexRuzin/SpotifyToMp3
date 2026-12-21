#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <stdint.h>
#include <thread>
#include <vector>

#include <portaudio.h>

#include "audioEncoder.h"
#include "errors.h"

// Records from a PortAudio input device into an output file, in any OutputFormat.
//
// The PortAudio callback runs on a real-time audio thread, so it only copies samples into a
// lock-free ring buffer. A writer thread drains the buffer and does the encoding and file I/O,
// so a slow disk or a busy CPU no longer causes audible dropouts. Input overflows reported by
// the device and audio dropped because the buffer was full are counted and logged by close().
class audioRecorder {
public:
	audioRecorder(const std::filesystem::path& filename, PaDeviceIndex device, const TrackTags& tags,
		OutputFormat format, const EncoderSettings& settings);
	~audioRecorder();

	audioRecorder(const audioRecorder&) = delete;
	audioRecorder& operator=(const audioRecorder&) = delete;

	STM_ERROR start();

	// Stop recording, write out everything still buffered and finalize the file. Safe to call more
	// than once. Returns any error from encoding or finalizing.
	STM_ERROR close();

private:
	const std::filesystem::path filename;
	const PaDeviceIndex device;
	const TrackTags tags;
	const OutputFormat format;
	const EncoderSettings settings;

	PaStream* stream = nullptr;
	std::unique_ptr<audioEncoder> encoder;
	int channels = 0;

	// Single-producer (audio callback) / single-consumer (writer thread) ring of interleaved frames.
	// The positions count frames since start() and only ever grow; index = position % ringFrames.
	std::vector<int32_t> ring;
	size_t ringFrames = 0;
	std::atomic<size_t> writePos{ 0 };
	std::atomic<size_t> readPos{ 0 };

	std::thread writer;
	std::atomic<bool> stopWriter{ false };

	std::atomic<uint32_t> overflowCount{ 0 };	// callbacks where the device flagged an input overflow
	std::atomic<uint64_t> droppedFrames{ 0 };	// frames lost because the ring buffer was full

	// Writer-thread scratch space: one de-interleaved plane per channel
	std::vector<int32_t> planes[2];

	static int paCallback(const void* input, void* output, unsigned long frameCount,
		const PaStreamCallbackTimeInfo* timeInfo, PaStreamCallbackFlags statusFlags, void* userData);

	void writerLoop();

	// Encode every frame currently in the ring. Runs on the writer thread.
	void drainRing();

	void stopStream();
};
