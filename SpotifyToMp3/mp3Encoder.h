#pragma once

#include <fstream>
#include <stdint.h>
#include <vector>

#include <lame/lame.h>

#include "audioEncoder.h"

// CBR MP3 via LAME, tagged with UTF-16 ID3v2 frames so any Unicode text survives
class mp3Encoder : public audioEncoder
{
public:
	explicit mp3Encoder(int bitrateKbps);
	~mp3Encoder() override;

	STM_ERROR open(const std::filesystem::path& file, const AudioFormat& format, const TrackTags& tags) override;
	void encode(const int32_t* const* planes, int frames) override;
	STM_ERROR close() override;

private:
	const int bitrateKbps;
	int channels = 0;
	std::ofstream out;
	std::vector<uint8_t> buf;
	lame_global_flags* lameFlags = nullptr;

	// Write `bytes` of encoded output from buf; a negative count is a LAME error
	void write(int bytes);
};
