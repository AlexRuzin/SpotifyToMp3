#include "mp3Encoder.h"

#include <string>

#include "logger.h"
#include "shared.h"

namespace {

const char* const commentText = "https://github.com/AlexRuzin/SpotifyToMp3";

// Initial output buffer; grown in encode() if a block needs more
constexpr size_t initialBufferBytes = 1024 * 128;

// UTF-16 text the way LAME wants it: byte order mark first, null-terminated
std::vector<unsigned short> toLameUtf16(const std::string& utf8)
{
	const std::wstring wide = shared::utf8ToWide(utf8);

	std::vector<unsigned short> out;
	out.reserve(wide.size() + 2);
	out.push_back(0xFEFF);
	for (std::wstring::const_iterator i = wide.begin(); i != wide.end(); ++i) {
		out.push_back(static_cast<unsigned short>(*i));
	}

	out.push_back(0);

	return out;
}

// Set an ID3v2 text frame (TIT2, TPE1, ...) as UTF-16. A tag that cannot be set is logged, not fatal.
void setTextFrame(lame_global_flags* flags, const char* frameId, const std::string& utf8)
{
	if (utf8.empty()) {
		return;
	}

	const std::vector<unsigned short> text = toLameUtf16(utf8);
	const int rc = id3tag_set_textinfo_utf16(flags, frameId, text.data());
	if (rc != 0) {
		logger::warn("Could not set ID3 ", frameId, " tag (", rc, ")");
	}
}

}

mp3Encoder::mp3Encoder(int bitrateKbps) :
	bitrateKbps(bitrateKbps)
{
}

mp3Encoder::~mp3Encoder()
{
	close();
}

STM_ERROR mp3Encoder::open(const std::filesystem::path& file, const AudioFormat& format, const TrackTags& tags)
{
	close();

	if (format.channels < 1 || format.channels > 2 || format.sampleRate <= 0) {
		logger::error("MP3 supports 1 or 2 channels; got ", format.channels, " at ", format.sampleRate, " Hz");

		return STM_ERR_INVALID_ARG;
	}

	channels = format.channels;

	// Opening by path (not std::string) uses the wide-character API on Windows, so Unicode names work
	out.open(file, std::ios::binary | std::ios::trunc);
	if (!out) {
		logger::error("Failed to open output file: ", shared::pathToUtf8(file));

		return STM_ERR_IO;
	}

	lameFlags = lame_init();
	if (!lameFlags) {
		logger::error("Failed to initialize LAME");
		close();

		return STM_ERR_ENCODER;
	}

	buf.resize(initialBufferBytes);

	lame_set_in_samplerate(lameFlags, format.sampleRate);
	lame_set_out_samplerate(lameFlags, format.sampleRate);
	lame_set_num_channels(lameFlags, channels);
	lame_set_brate(lameFlags, bitrateKbps);

	// Tags must be set before lame_init_params() so that LAME writes them at the start of the stream.
	// ID3v1 can only hold Latin-1, so write ID3v2 only, with UTF-16 text frames.
	id3tag_init(lameFlags);
	id3tag_v2_only(lameFlags);
	setTextFrame(lameFlags, "TIT2", tags.title);
	setTextFrame(lameFlags, "TPE1", tags.artist);
	setTextFrame(lameFlags, "TALB", tags.album);
	if (tags.year) {
		id3tag_set_year(lameFlags, std::to_string(tags.year).c_str());
	}

	id3tag_set_comment(lameFlags, commentText);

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

void mp3Encoder::encode(const int32_t* const* planes, int frames)
{
	if (!lameFlags || frames <= 0) {
		return;
	}

	// LAME's worst case for one block: 1.25 * samples + 7200 bytes
	const size_t needed = static_cast<size_t>(frames) * 5 / 4 + 7200;
	if (buf.size() < needed) {
		buf.resize(needed);
	}

	const int32_t* left = planes[0];
	const int32_t* right = channels > 1 ? planes[1] : planes[0];
	write(lame_encode_buffer_int(lameFlags, left, right, frames, buf.data(), static_cast<int>(buf.size())));
}

STM_ERROR mp3Encoder::close()
{
	if (lameFlags) {
		write(lame_encode_flush(lameFlags, buf.data(), static_cast<int>(buf.size())));
		lame_close(lameFlags);
		lameFlags = nullptr;
	}

	if (out.is_open()) {
		out.flush();
		if (!out) {
			recordError(STM_ERR_IO);
		}

		out.close();
	}

	return takeError();
}

void mp3Encoder::write(int bytes)
{
	if (bytes < 0) {
		recordError(STM_ERR_ENCODER);

		return;
	}

	if (bytes > 0) {
		out.write(reinterpret_cast<const char*>(buf.data()), bytes);
		if (!out) {
			recordError(STM_ERR_IO);
		}
	}
}
