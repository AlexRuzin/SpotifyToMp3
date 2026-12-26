#pragma once

#include <atomic>
#include <stdint.h>
#include <filesystem>
#include <memory>
#include <string>

#include "errors.h"

// Metadata written into the output file. All text is UTF-8.
struct TrackTags {
	std::string artist;
	std::string title;
	std::string album;
	uint32_t year = 0;
};

enum class OutputFormat {
	Mp3,
	Flac
};

struct AudioFormat {
	int sampleRate = 0;
	int channels = 0;	// 1 or 2
};

struct EncoderSettings {
	int mp3BitrateKbps = 320;
	uint32_t flacCompressionLevel = 5;	// 0 (fastest) to 8 (smallest)
	uint32_t flacBitsPerSample = 24;	// 16 or 24
};

class audioEncoder
{
public:
	audioEncoder();
	virtual ~audioEncoder();

	audioEncoder(const audioEncoder&) = delete;
	audioEncoder& operator=(const audioEncoder&) = delete;

	virtual STM_ERROR open(const std::filesystem::path& file, const AudioFormat& format, const TrackTags& tags) = 0;
	virtual void encode(const int32_t* const* planes, int frames) = 0;
	virtual STM_ERROR close() = 0;

protected:
	void recordError(STM_ERROR err);
	STM_ERROR takeError();

private:
	std::atomic<int> firstError;
};

STM_ERROR parseOutputFormat(const std::string& name, OutputFormat& out);

extern const OutputFormat allOutputFormats[];
extern const size_t allOutputFormatCount;

const char* outputFormatExtension(OutputFormat format);

const char* outputFormatName(OutputFormat format);

STM_ERROR createEncoder(OutputFormat format, const EncoderSettings& settings, std::unique_ptr<audioEncoder>& out);
