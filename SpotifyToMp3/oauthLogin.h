#pragma once

#include <filesystem>
#include <stdint.h>
#include <string>

#include "errors.h"

// Spotify OAuth2 Authorization Code login through the user's browser.
// A small HTTP listener on 127.0.0.1 catches the redirect, so the Spotify app's
// Redirect URI must be set to exactly redirectUri(port) in the developer dashboard.
namespace oauth
{

constexpr uint16_t defaultRedirectPort = 8888;

// Default time to wait for the user to finish logging in
constexpr uint32_t defaultLoginTimeoutSeconds = 180;

// True if a config value holds something real: not empty, not the "unknown" default,
// and not a "<...>" placeholder copied from the sample config.
bool isValueSet(const std::string& value);

// "http://127.0.0.1:<port>/callback"
std::string redirectUri(uint16_t port);

// Open the Spotify login page in the browser and wait for the redirect. Uses PKCE (RFC 7636), so no
// client secret is involved. On success, outCode holds the authorization code and outCodeVerifier the
// PKCE verifier; pass both to spotify::exchangeAuthorizationCode().
// Redirects whose state does not match this login are answered and ignored, and waiting continues.
// Returns STM_ERR_NETWORK if the listener cannot be started (e.g. port in use), STM_ERR_AUTH if
// the user denied access or the response had no code, STM_ERR_TIMEOUT if nobody logged in.
STM_ERROR requestAuthorizationCode(const std::string& clientId, uint16_t port,
	uint32_t timeoutSeconds, std::string& outCode, std::string& outCodeVerifier);

// Set refreshToken= in the [api] section of the ini file (adding the key if it is missing),
// leaving every other line untouched. An empty token clears the value.
// Writes a temp file and renames it over the original.
STM_ERROR saveRefreshToken(const std::filesystem::path& configPath, const std::string& refreshToken);

}
