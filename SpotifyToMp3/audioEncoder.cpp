#include "audioEncoder.h"

#include <cctype>
#include <new>
#include <stdint.h>

#include "flacEncoder.h"
#include "logger.h"
#include "mp3Encoder.h"

audioEncoder::audioEncoder() :
	firstError(STM_OK)
{
}

audioEncoder::~audioEncoder()
{
}

void audioEncoder::recordError(STM_ERROR err)
{
	int expected = STM_OK;
	firstError.compare_exchange_strong(expected, static_cast<int>(err));
}

STM_ERROR audioEncoder::takeError()
{
	return static_cast<STM_ERROR>(firstError.exchange(STM_OK));
}

STM_ERROR parseOutputFormat(const std::string& name, OutputFormat& out)
{
	std::string lower = name;
	for (std::string::iterator i = lower.begin(); i != lower.end(); ++i) {
		*i = static_cast<char>(std::tolower(static_cast<uint8_t>(*i)));
	}

	if (lower == "mp3") {
		out = OutputFormat::Mp3;

		return STM_OK;
	}

	if (lower == "flac") {
		out = OutputFormat::Flac;

		return STM_OK;
	}

	logger::error("Unknown outputFormat: ", name, " (use mp3 or flac)");

	return STM_ERR_CONFIG;
}

const OutputFormat allOutputFormats[] = { OutputFormat::Mp3, OutputFormat::Flac };
const size_t allOutputFormatCount = sizeof(allOutputFormats) / sizeof(allOutputFormats[0]);

const char* outputFormatExtension(OutputFormat format)
{
	switch (format) {
	case OutputFormat::Flac:
		return ".flac";
	case OutputFormat::Mp3:
	default:
		return ".mp3";
	}
}

const char* outputFormatName(OutputFormat format)
{
	switch (format) {
	case OutputFormat::Flac:
		return "FLAC";
	case OutputFormat::Mp3:
	default:
		return "MP3";
	}
}

STM_ERROR createEncoder(OutputFormat format, const EncoderSettings& settings, std::unique_ptr<audioEncoder>& out)
{
	switch (format) {
	case OutputFormat::Mp3:
		out.reset(new (std::nothrow) mp3Encoder(settings.mp3BitrateKbps));
		break;
	case OutputFormat::Flac:
		out.reset(new (std::nothrow) flacEncoder(settings.flacCompressionLevel, settings.flacBitsPerSample));
		break;
	default:
		logger::error("Unsupported output format");

		return STM_ERR_INVALID_ARG;
	}

	if (!out) {
		logger::error("Out of memory creating the ", outputFormatName(format), " encoder");

		return STM_ERR_GENERIC;
	}

	return STM_OK;
}
