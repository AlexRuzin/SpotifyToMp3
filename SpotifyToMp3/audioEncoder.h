#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

#include "errors.h"

// Metadata written into the output file. All text is UTF-8.
struct TrackTags {
	std::string artist;
	std::string title;
	std::string album;
	unsigned int year = 0;
};

// Output formats, selected with outputFormat= in config.ini
enum class OutputFormat {
	Mp3,
	Flac
};

// Parameters of the recorded stream
struct AudioFormat {
	int sampleRate = 0;
	int channels = 0;	// 1 or 2
};

// Per-format encoder settings
struct EncoderSettings {
	int mp3BitrateKbps = 320;
	unsigned int flacCompressionLevel = 5;	// 0 (fastest) to 8 (smallest)
	unsigned int flacBitsPerSample = 24;	// 16 or 24
};

// Base class for output encoders.
//
// Samples arrive as non-interleaved, full-scale 32-bit PCM (PortAudio paInt32 | paNonInterleaved):
// planes[c][i] is sample i of channel c, for c < AudioFormat::channels.
//
// To add a format: derive from this class, then add it to OutputFormat, parseOutputFormat(),
// outputFormatExtension() and createEncoder() in audioEncoder.cpp.
class audioEncoder
{
public:
	audioEncoder();
	virtual ~audioEncoder();

	audioEncoder(const audioEncoder&) = delete;
	audioEncoder& operator=(const audioEncoder&) = delete;

	// Create the output file and prepare to encode.
	// Returns STM_ERR_IO if the file cannot be created, STM_ERR_ENCODER if the encoder fails,
	// STM_ERR_INVALID_ARG for unsupported formats.
	virtual STM_ERROR open(const std::filesystem::path& file, const AudioFormat& format, const TrackTags& tags) = 0;

	// Encode one block of samples. Runs on the audio thread, so it cannot return an error:
	// failures are recorded with recordError() and reported by close().
	virtual void encode(const int32_t* const* planes, int frames) = 0;

	// Flush remaining audio and finalize the file. Safe to call more than once.
	// Returns the first error since open(), from either encode() or finalizing.
	virtual STM_ERROR close() = 0;

protected:
	// Remember an error from encode(); only the first one is kept
	void recordError(STM_ERROR err);

	// Return the remembered error and clear it
	STM_ERROR takeError();

private:
	std::atomic<int> firstError;
};

// Parse an outputFormat= value ("mp3" or "flac", case-insensitive).
// Returns STM_ERR_CONFIG for anything else.
STM_ERROR parseOutputFormat(const std::string& name, OutputFormat& out);

// File extension including the dot, e.g. ".mp3"
const char* outputFormatExtension(OutputFormat format);

// Display name, e.g. "MP3"
const char* outputFormatName(OutputFormat format);

// Create the encoder for a format
STM_ERROR createEncoder(OutputFormat format, const EncoderSettings& settings, std::unique_ptr<audioEncoder>& out);
