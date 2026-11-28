#include "flacEncoder.h"

#include <cstdlib>
#include <stdint.h>
#include <string>

#include "logger.h"
#include "shared.h"

namespace {

const char* const commentText = "https://github.com/AlexRuzin/SpotifyToMp3";

// Room reserved after the tags, so they can be edited later without rewriting the file
constexpr uint32_t paddingBytes = 1024;

// Append NAME=value to a Vorbis comment block; empty values are skipped
STM_ERROR addComment(FLAC__StreamMetadata* block, const char* name, const std::string& value)
{
	if (value.empty()) {
		return STM_OK;
	}

	FLAC__StreamMetadata_VorbisComment_Entry entry;
	if (!FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&entry, name, value.c_str())) {
		logger::error("Could not build FLAC tag ", name);

		return STM_ERR_ENCODER;
	}

	// copy=true: the block keeps its own copy, so this entry is always ours to free
	const FLAC__bool added = FLAC__metadata_object_vorbiscomment_append_comment(block, entry, true);
	std::free(entry.entry);
	if (!added) {
		logger::error("Could not add FLAC tag ", name);

		return STM_ERR_ENCODER;
	}

	return STM_OK;
}

std::FILE* openForWriting(const std::filesystem::path& path)
{
	std::FILE* f = nullptr;
#ifdef _WIN32
	// Wide-character open so Unicode file names work; "w+b" because libFLAC seeks back to update the header
	if (_wfopen_s(&f, path.c_str(), L"w+b") != 0) {
		return nullptr;
	}
#else
	f = std::fopen(path.c_str(), "w+b");
#endif

	return f;
}

}

flacEncoder::flacEncoder(uint32_t compressionLevel, uint32_t bitsPerSample) :
	compressionLevel(compressionLevel),
	bitsPerSample(bitsPerSample)
{
}

flacEncoder::~flacEncoder()
{
	close();
}

STM_ERROR flacEncoder::open(const std::filesystem::path& path, const AudioFormat& format, const TrackTags& tags)
{
	close();

	if (format.channels < 1 || format.channels > maxChannels || format.sampleRate <= 0) {
		logger::error("FLAC recording supports 1 or 2 channels; got ", format.channels, " at ", format.sampleRate, " Hz");

		return STM_ERR_INVALID_ARG;
	}

	if (bitsPerSample != 16 && bitsPerSample != 24) {
		logger::error("FLAC bits per sample must be 16 or 24, got ", bitsPerSample);

		return STM_ERR_INVALID_ARG;
	}

	if (compressionLevel > 8) {
		logger::error("FLAC compression level must be 0-8, got ", compressionLevel);

		return STM_ERR_INVALID_ARG;
	}

	channels = format.channels;

	file = openForWriting(path);
	if (!file) {
		logger::error("Failed to open output file: ", shared::pathToUtf8(path));

		return STM_ERR_IO;
	}

	encoder = FLAC__stream_encoder_new();
	if (!encoder) {
		logger::error("Failed to create FLAC encoder");
		close();

		return STM_ERR_ENCODER;
	}

	STM_ERROR err = buildMetadata(tags);
	if (err != STM_OK) {
		close();

		return err;
	}

	const bool configured =
		FLAC__stream_encoder_set_verify(encoder, false) &&
		FLAC__stream_encoder_set_compression_level(encoder, compressionLevel) &&
		FLAC__stream_encoder_set_channels(encoder, static_cast<uint32_t>(channels)) &&
		FLAC__stream_encoder_set_bits_per_sample(encoder, bitsPerSample) &&
		FLAC__stream_encoder_set_sample_rate(encoder, static_cast<uint32_t>(format.sampleRate)) &&
		FLAC__stream_encoder_set_metadata(encoder, metadata, metadataBlockCount);
	if (!configured) {
		logger::error("Failed to configure FLAC encoder");
		close();

		return STM_ERR_ENCODER;
	}

	const FLAC__StreamEncoderInitStatus status = FLAC__stream_encoder_init_stream(encoder,
		&flacEncoder::writeCallback, &flacEncoder::seekCallback, &flacEncoder::tellCallback, nullptr, this);
	if (status != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
		logger::error("Failed to start FLAC encoder: ", FLAC__StreamEncoderInitStatusString[status]);
		close();

		return STM_ERR_ENCODER;
	}

	return STM_OK;
}

void flacEncoder::encode(const int32_t* const* planes, int frames)
{
	if (!encoder || frames <= 0) {
		return;
	}

	// Full-scale 32-bit input: keep the top bitsPerSample bits
	const int shift = 32 - static_cast<int>(bitsPerSample);
	const size_t count = static_cast<size_t>(frames);
	const FLAC__int32* channelData[maxChannels] = { nullptr, nullptr };
	for (int c = 0; c < channels; c++) {
		std::vector<FLAC__int32>& dst = scaled[c];
		if (dst.size() < count) {
			dst.resize(count);
		}

		const int32_t* src = planes[c];
		for (size_t i = 0; i < count; i++) {
			dst[i] = static_cast<FLAC__int32>(src[i] >> shift);
		}

		channelData[c] = dst.data();
	}

	if (!FLAC__stream_encoder_process(encoder, channelData, static_cast<uint32_t>(frames))) {
		recordError(STM_ERR_ENCODER);
	}
}

STM_ERROR flacEncoder::close()
{
	if (encoder) {
		// finish() flushes the last frames and seeks back to fill in the stream header.
		// It is a no-op if the encoder was never initialized.
		const FLAC__StreamEncoderState state = FLAC__stream_encoder_get_state(encoder);
		if (!FLAC__stream_encoder_finish(encoder) && state == FLAC__STREAM_ENCODER_OK) {
			logger::error("Failed to finalize FLAC file: ",
				FLAC__StreamEncoderStateString[FLAC__stream_encoder_get_state(encoder)]);
			recordError(STM_ERR_ENCODER);
		}

		FLAC__stream_encoder_delete(encoder);
		encoder = nullptr;
	}

	freeMetadata();

	if (file) {
		if (std::fclose(file) != 0) {
			recordError(STM_ERR_IO);
		}

		file = nullptr;
	}

	return takeError();
}

STM_ERROR flacEncoder::buildMetadata(const TrackTags& tags)
{
	freeMetadata();

	metadata[0] = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
	metadata[1] = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PADDING);
	if (!metadata[0] || !metadata[1]) {
		logger::error("Failed to allocate FLAC metadata");

		return STM_ERR_ENCODER;
	}

	metadata[1]->length = paddingBytes;

	// Vorbis comments are UTF-8, so Spotify's text goes in unchanged
	STM_ERROR err = addComment(metadata[0], "TITLE", tags.title);
	if (err == STM_OK) {
		err = addComment(metadata[0], "ARTIST", tags.artist);
	}

	if (err == STM_OK) {
		err = addComment(metadata[0], "ALBUM", tags.album);
	}

	if (err == STM_OK && tags.year) {
		err = addComment(metadata[0], "DATE", std::to_string(tags.year));
	}

	if (err == STM_OK) {
		err = addComment(metadata[0], "COMMENT", commentText);
	}

	return err;
}

void flacEncoder::freeMetadata()
{
	for (uint32_t i = 0; i < metadataBlockCount; i++) {
		if (metadata[i]) {
			FLAC__metadata_object_delete(metadata[i]);
			metadata[i] = nullptr;
		}
	}
}

FLAC__StreamEncoderWriteStatus flacEncoder::writeCallback(const FLAC__StreamEncoder* /*enc*/, const FLAC__byte buffer[],
	size_t bytes, uint32_t /*samples*/, uint32_t /*currentFrame*/, void* clientData)
{
	flacEncoder* self = static_cast<flacEncoder*>(clientData);
	if (std::fwrite(buffer, 1, bytes, self->file) != bytes) {
		self->recordError(STM_ERR_IO);

		return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
	}

	return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

FLAC__StreamEncoderSeekStatus flacEncoder::seekCallback(const FLAC__StreamEncoder* /*enc*/,
	FLAC__uint64 absoluteByteOffset, void* clientData)
{
	flacEncoder* self = static_cast<flacEncoder*>(clientData);
#ifdef _WIN32
	const int rc = _fseeki64(self->file, static_cast<__int64>(absoluteByteOffset), SEEK_SET);
#else
	const int rc = fseeko(self->file, static_cast<off_t>(absoluteByteOffset), SEEK_SET);
#endif

	return rc == 0 ? FLAC__STREAM_ENCODER_SEEK_STATUS_OK : FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
}

FLAC__StreamEncoderTellStatus flacEncoder::tellCallback(const FLAC__StreamEncoder* /*enc*/,
	FLAC__uint64* absoluteByteOffset, void* clientData)
{
	flacEncoder* self = static_cast<flacEncoder*>(clientData);
#ifdef _WIN32
	const __int64 pos = _ftelli64(self->file);
#else
	const off_t pos = ftello(self->file);
#endif
	if (pos < 0) {
		return FLAC__STREAM_ENCODER_TELL_STATUS_ERROR;
	}

	*absoluteByteOffset = static_cast<FLAC__uint64>(pos);

	return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}
