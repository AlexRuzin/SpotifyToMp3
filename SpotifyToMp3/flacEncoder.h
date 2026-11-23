#pragma once

#include <cstdio>
#include <vector>

#include <FLAC/metadata.h>
#include <FLAC/stream_encoder.h>

#include "audioEncoder.h"

// Lossless FLAC via libFLAC, tagged with Vorbis comments (UTF-8)
class flacEncoder : public audioEncoder
{
public:
	// compressionLevel: 0 (fastest) to 8 (smallest). bitsPerSample: 16 or 24.
	flacEncoder(unsigned int compressionLevel, unsigned int bitsPerSample);
	~flacEncoder() override;

	STM_ERROR open(const std::filesystem::path& file, const AudioFormat& format, const TrackTags& tags) override;
	void encode(const int32_t* const* planes, int frames) override;
	STM_ERROR close() override;

private:
	static constexpr int maxChannels = 2;
	static constexpr unsigned int metadataBlockCount = 2;	// Vorbis comment + padding

	const unsigned int compressionLevel;
	const unsigned int bitsPerSample;

	int channels = 0;
	std::FILE* file = nullptr;
	FLAC__StreamEncoder* encoder = nullptr;
	FLAC__StreamMetadata* metadata[metadataBlockCount] = { nullptr, nullptr };

	// Samples reduced from 32-bit to bitsPerSample, one buffer per channel
	std::vector<FLAC__int32> scaled[maxChannels];

	STM_ERROR buildMetadata(const TrackTags& tags);
	void freeMetadata();

	// libFLAC I/O callbacks; clientData is the flacEncoder
	static FLAC__StreamEncoderWriteStatus writeCallback(const FLAC__StreamEncoder* enc, const FLAC__byte buffer[],
		size_t bytes, uint32_t samples, uint32_t currentFrame, void* clientData);
	static FLAC__StreamEncoderSeekStatus seekCallback(const FLAC__StreamEncoder* enc,
		FLAC__uint64 absoluteByteOffset, void* clientData);
	static FLAC__StreamEncoderTellStatus tellCallback(const FLAC__StreamEncoder* enc,
		FLAC__uint64* absoluteByteOffset, void* clientData);
};
