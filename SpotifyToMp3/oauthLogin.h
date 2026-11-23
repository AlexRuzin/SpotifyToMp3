#pragma once

#include <filesystem>
#include <string>

#include "errors.h"

// Spotify OAuth2 Authorization Code login through the user's browser.
// A small HTTP listener on 127.0.0.1 catches the redirect, so the Spotify app's
// Redirect URI must be set to exactly redirectUri(port) in the developer dashboard.
namespace oauth
{

constexpr unsigned short defaultRedirectPort = 8888;

// Default time to wait for the user to finish logging in
constexpr unsigned int defaultLoginTimeoutSeconds = 180;

// True if a config value holds something real: not empty, not the "unknown" default,
// and not a "<...>" placeholder copied from the sample config.
bool isValueSet(const std::string& value);

// "http://127.0.0.1:<port>/callback"
std::string redirectUri(unsigned short port);

// Open the Spotify login page in the browser and wait for the redirect.
// On success, outCode holds the authorization code to pass to spotify::exchangeAuthorizationCode().
// Returns STM_ERR_NETWORK if the listener cannot be started (e.g. port in use), STM_ERR_AUTH if
// the user denied access or the response failed validation, STM_ERR_TIMEOUT if nobody logged in.
STM_ERROR requestAuthorizationCode(const std::string& clientId, unsigned short port,
	unsigned int timeoutSeconds, std::string& outCode);

// Set refreshToken= in the [api] section of the ini file (adding the key if it is missing),
// leaving every other line untouched. An empty token clears the value.
// Writes a temp file and renames it over the original.
STM_ERROR saveRefreshToken(const std::filesystem::path& configPath, const std::string& refreshToken);

}
