#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <stdint.h>
#include <string>
#include <thread>
#include <vector>

#include <rapidjson/document.h>

#include "errors.h"

class spotify
{
public:
	struct TRACK {
		std::string		id;
		std::string		artistName;
		std::string		trackName;
		uint32_t	duration = 0; // ms
		std::string		album;
		uint32_t	year = 0;
		uint32_t	trackNumber = 0;
		std::string		genre;
	};

	struct PLAYLIST {
		std::string playlistName;
		std::string owner;
		std::string id;
		std::string URI;
		std::string snapshotId;	// changes whenever the playlist is edited
		uint32_t numOfTracks = 0;
	};

	// Called with the new refresh token whenever Spotify issues one (login, or a rotated token on refresh).
	// Runs while API calls are blocked, so it must not call back into this class.
	typedef std::function<void(const std::string&)> RefreshTokenCallback;

	// accessRefreshRate is in minutes. No client secret: login uses the Authorization Code flow with PKCE
	spotify(std::string clientId, uint32_t accessRefreshRate);
	spotify(std::string clientId, std::string refreshToken, uint32_t accessRefreshRate);
	~spotify();

	// True if `id` looks like a Spotify ID: 22 characters of base62 (0-9, a-z, A-Z)
	static bool isValidId(const std::string& id);

	// Accept a playlist ID, a "spotify:playlist:<id>" URI or an "https://open.spotify.com/playlist/<id>?si=..."
	// link, and return the bare ID. Returns STM_ERR_INVALID_ARG if no valid ID is found.
	static STM_ERROR parsePlaylistId(const std::string& input, std::string& outId);

	spotify(const spotify&) = delete;
	spotify& operator=(const spotify&) = delete;

	// Set before startAccessTokenRefresh() / exchangeAuthorizationCode(); not thread-safe once refreshing has started
	void setRefreshTokenCallback(RefreshTokenCallback callback);

	// Obtain an access token from the refresh token, then refresh it periodically in the background.
	// Returns STM_ERR_AUTH if there is no refresh token or Spotify rejected it (revoked / expired).
	STM_ERROR startAccessTokenRefresh();

	// Exchange an authorization code (from the browser login) for an access token and refresh token.
	// codeVerifier is the PKCE verifier that oauth::requestAuthorizationCode() returned with the code.
	STM_ERROR exchangeAuthorizationCode(const std::string& code, const std::string& redirectUri,
		const std::string& codeVerifier);

	// Resume playback on the primary device
	STM_ERROR cmdResumePlayback();

	// Start playback of a specific track on the primary device
	STM_ERROR cmdResumePlaybackTrack(const std::string& trackId);

	// Pause playback on the primary device. Playback that already stopped counts as paused.
	// Returns STM_ERR_API if Spotify refuses for another reason
	STM_ERROR cmdPausePlayback();

	// Fetch details for a single playlist
	STM_ERROR getPlaylistDetails(const std::string& playlistId, PLAYLIST& out);

	// Search for playlists matching a query string
	STM_ERROR returnAllPlaylists(const std::string& playlistQueryString, std::vector<PLAYLIST>& out);

	// Search for a playlist by exact name and owner; stores the result as the target playlist.
	// Returns STM_ERR_NOT_FOUND if no playlist matches.
	STM_ERROR searchPlaylist(const std::string& playlist, const std::string& owner);

	// Enumerate all tracks in a playlist into the track list, replacing the previous list
	STM_ERROR enumTracksPlaylist(const std::string& playlistId, uint32_t numOfTracks);

	// Select the Spotify Connect device to play on. Returns STM_ERR_NOT_FOUND if it is not available.
	STM_ERROR setPrimaryDevice(const std::string& deviceName);

	const std::vector<TRACK>& getTrackList() const
	{
		return trackList;
	}

	const std::string& getTargetPlaylistId() const
	{
		return targetPlaylistId;
	}

	// Block all API calls (including background token refresh) while the returned lock is held
	std::unique_lock<std::mutex> holdApi()
	{
		return std::unique_lock<std::mutex>(apiSync);
	}

	// A Spotify Connect device (a Spotify app that can play, e.g. on this PC)
	struct SDEVICE {
		std::string id;
		std::string name;
		std::string type;
		bool isActive = false;
		bool isPrivateSession = false;
		bool isRestricted = false;
		uint32_t volumePercent = 0;
	};

	// List the Spotify Connect devices that are online right now
	STM_ERROR getDeviceList(std::vector<SDEVICE>& out);

private:

	const std::string clientId;
	std::string refreshToken;	// guarded by apiSync; Spotify may rotate it on refresh
	RefreshTokenCallback refreshTokenCallback;
	const uint32_t accessTokenRefreshRate;

	std::string accessToken;
	std::string primaryDeviceId;
	std::string targetPlaylistId;
	std::vector<TRACK> trackList;

	// Serializes all API calls
	std::mutex apiSync;

	// Background token refresh
	std::thread refreshThread;
	std::mutex stopMutex;
	std::condition_variable stopCv;
	bool stopRequested = false;

	// Generate an access token from the refresh token
	STM_ERROR authRefreshToken();

	// Store a refresh token from a token response and notify the callback if it changed.
	// The caller must hold apiSync.
	void updateRefreshToken(const std::string& newToken);
	void refreshTokenLoop();

	// Perform an HTTP request and store the response body in `response`.
	// Returns STM_ERR_NETWORK on transport errors. The caller must hold apiSync.
	STM_ERROR request(const std::string& verb, const std::string& url,
		const std::vector<std::string>& headers, const std::string* body, std::string& response);

	// Same as request(), but HTTP error responses are not logged: `httpStatus` gets the status code
	// (0 if no response arrived) so the caller can handle expected errors itself. The caller must hold apiSync.
	STM_ERROR requestWithStatus(const std::string& verb, const std::string& url,
		const std::vector<std::string>& headers, const std::string* body, std::string& response, uint32_t& httpStatus);

	// Same as request(), with the bearer token attached. Returns STM_ERR_AUTH without a token.
	STM_ERROR authedRequest(const std::string& verb, const std::string& url,
		const std::string* body, std::string& response);

	// Authenticated GET whose response is parsed as JSON. The caller must hold apiSync.
	STM_ERROR getJson(const std::string& url, rapidjson::Document& doc);

	// "?device_id=<primary device, URL-encoded>". Returns STM_ERR_INVALID_ARG if no device is selected.
	STM_ERROR deviceQuery(std::string& out) const;
};
