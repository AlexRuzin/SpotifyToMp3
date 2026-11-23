#pragma once

#include <string>

#include "errors.h"

// Refresh token storage in Windows Credential Manager. The token is kept as a generic
// credential, encrypted by Windows and readable only by the current Windows user.
// It shows up under Control Panel -> Credential Manager -> Windows Credentials.
namespace tokenStore
{

// Credential name for a Spotify app: "SpotifyToMp3/<clientId>".
// Refresh tokens belong to one client ID, so each app gets its own entry.
std::string credentialName(const std::string& clientId);

// Read the stored refresh token. Returns STM_ERR_NOT_FOUND if none is stored for this client ID.
STM_ERROR readRefreshToken(const std::string& clientId, std::string& out);

// Create or replace the stored refresh token
STM_ERROR writeRefreshToken(const std::string& clientId, const std::string& token);

}
