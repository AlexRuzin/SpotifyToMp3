#pragma once

// C-style error codes returned by every function in the project that can fail.
// STM_OK is zero, so callers can write `if (err != STM_OK)`.
typedef enum {
	STM_OK = 0,
	STM_ERR_GENERIC = -1,
	STM_ERR_INVALID_ARG = -2,	// bad parameter, or called in the wrong state
	STM_ERR_NOT_FOUND = -3,		// playlist, device, file, ... does not exist
	STM_ERR_IO = -4,			// file system / file write failure
	STM_ERR_NETWORK = -5,		// HTTP transport failure (CURL)
	STM_ERR_JSON = -6,			// malformed or unexpected JSON response
	STM_ERR_API = -7,			// Spotify returned an error response
	STM_ERR_AUTH = -8,			// missing or invalid access / refresh token
	STM_ERR_AUDIO = -9,			// PortAudio failure
	STM_ERR_ENCODER = -10,		// LAME or libFLAC failure
	STM_ERR_CONFIG = -11,		// config file missing or invalid
	STM_ERR_INPUT = -12,			// console input closed
	STM_ERR_TIMEOUT = -13,		// gave up waiting (e.g. for the browser login)
	STM_ERR_INTERRUPTED = -14	// stopped by the user (Ctrl+C)
} STM_ERROR;

inline const char* stmErrorString(STM_ERROR err)
{
	switch (err) {
	case STM_OK:
		return "OK";
	case STM_ERR_GENERIC:
		return "generic error";
	case STM_ERR_INVALID_ARG:
		return "invalid argument";
	case STM_ERR_NOT_FOUND:
		return "not found";
	case STM_ERR_IO:
		return "I/O error";
	case STM_ERR_NETWORK:
		return "network error";
	case STM_ERR_JSON:
		return "invalid JSON";
	case STM_ERR_API:
		return "Spotify API error";
	case STM_ERR_AUTH:
		return "authentication error";
	case STM_ERR_AUDIO:
		return "audio device error";
	case STM_ERR_ENCODER:
		return "MP3 encoder error";
	case STM_ERR_CONFIG:
		return "configuration error";
	case STM_ERR_INPUT:
		return "input closed";
	case STM_ERR_TIMEOUT:
		return "timed out";
	case STM_ERR_INTERRUPTED:
		return "interrupted";
	default:
		return "unknown error";
	}
}
