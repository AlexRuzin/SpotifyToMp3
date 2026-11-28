#include "base64.h"

#include <cctype>
#include <stdint.h>

namespace {

const std::string base64_chars =
	"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
	"abcdefghijklmnopqrstuvwxyz"
	"0123456789+/";

bool is_base64(uint8_t c)
{
	return std::isalnum(c) || c == '+' || c == '/';
}

// Split 3 input bytes into 4 sextets
void bytesToSextets(const uint8_t in[3], uint8_t out[4])
{
	out[0] = (in[0] & 0xfc) >> 2;
	out[1] = ((in[0] & 0x03) << 4) + ((in[1] & 0xf0) >> 4);
	out[2] = ((in[1] & 0x0f) << 2) + ((in[2] & 0xc0) >> 6);
	out[3] = in[2] & 0x3f;
}

// Join 4 sextets into 3 output bytes
void sextetsToBytes(const uint8_t in[4], uint8_t out[3])
{
	out[0] = (in[0] << 2) + ((in[1] & 0x30) >> 4);
	out[1] = ((in[1] & 0x0f) << 4) + ((in[2] & 0x3c) >> 2);
	out[2] = ((in[2] & 0x03) << 6) + in[3];
}

}

std::string base64_encode(const uint8_t* buf, size_t bufLen)
{
	std::string ret;
	ret.reserve(((bufLen + 2) / 3) * 4);

	uint8_t in[3];
	uint8_t out[4];
	size_t i = 0;

	while (bufLen--) {
		in[i++] = *(buf++);
		if (i == 3) {
			bytesToSextets(in, out);
			for (size_t j = 0; j < 4; j++) {
				ret += base64_chars[out[j]];
			}

			i = 0;
		}
	}

	if (i) {
		for (size_t j = i; j < 3; j++) {
			in[j] = '\0';
		}

		bytesToSextets(in, out);
		for (size_t j = 0; j < i + 1; j++) {
			ret += base64_chars[out[j]];
		}

		while (i++ < 3) {
			ret += '=';
		}
	}

	return ret;
}

std::vector<uint8_t> base64_decode(const std::string& encoded)
{
	std::vector<uint8_t> ret;
	uint8_t in[4];
	uint8_t out[3];
	size_t i = 0;

	for (std::string::const_iterator it = encoded.begin(); it != encoded.end(); ++it) {
		const uint8_t c = static_cast<uint8_t>(*it);
		if (c == '=' || !is_base64(c)) {
			break;
		}

		in[i++] = static_cast<uint8_t>(base64_chars.find(*it));
		if (i == 4) {
			sextetsToBytes(in, out);
			ret.insert(ret.end(), out, out + 3);
			i = 0;
		}
	}

	if (i) {
		for (size_t j = i; j < 4; j++) {
			in[j] = 0;
		}

		sextetsToBytes(in, out);
		ret.insert(ret.end(), out, out + (i - 1));
	}

	return ret;
}
