#pragma once

#include <condition_variable>
#include <mutex>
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
		unsigned int	duration = 0; // ms
		std::string		album;
		unsigned int	year = 0;
		unsigned int	trackNumber = 0;
		std::string		genre;
	};

	struct PLAYLIST {
		std::string playlistName;
		std::string owner;
		std::string id;
		std::string URI;
		unsigned int numOfTracks = 0;
	};

	// accessRefreshRate is in minutes
	spotify(std::string clientId, std::string clientSecret, unsigned int accessRefreshRate);
	spotify(std::string clientId, std::string clientSecret, std::string refreshToken, unsigned int accessRefreshRate);
	~spotify();

	spotify(const spotify&) = delete;
	spotify& operator=(const spotify&) = delete;

	// Obtain an access token from the refresh token, then refresh it periodically in the background
	STM_ERROR startAccessTokenRefresh();

	// Obtain access token (client_credentials, obsolete)
	STM_ERROR obtainAccessToken();

	// Resume playback on the primary device
	STM_ERROR cmdResumePlayback();

	// Start playback of a specific track on the primary device
	STM_ERROR cmdResumePlaybackTrack(const std::string& trackId);

	// Pause playback on the primary device
	STM_ERROR cmdPausePlayback();

	// Fetch details for a single playlist
	STM_ERROR getPlaylistDetails(const std::string& playlistId, PLAYLIST& out);

	// Search for playlists matching a query string
	STM_ERROR returnAllPlaylists(const std::string& playlistQueryString, std::vector<PLAYLIST>& out);

	// Search for a playlist by exact name and owner; stores the result as the target playlist.
	// Returns STM_ERR_NOT_FOUND if no playlist matches.
	STM_ERROR searchPlaylist(const std::string& playlist, const std::string& owner);

	// Enumerate all tracks in a playlist into the track list
	STM_ERROR enumTracksPlaylist(const std::string& playlistId, unsigned int numOfTracks);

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

private:
	struct SDEVICE {
		std::string id;
		std::string name;
		std::string type;
		bool isActive = false;
		bool isPrivateSession = false;
		bool isRestricted = false;
		unsigned int volumePercent = 0;
	};

	const std::string clientId;
	const std::string clientSecret;
	const std::string refreshToken;
	const unsigned int accessTokenRefreshRate;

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
	void refreshTokenLoop();

	STM_ERROR getDeviceList(std::vector<SDEVICE>& out);

	// Perform an HTTP request and store the response body in `response`.
	// Returns STM_ERR_NETWORK on transport errors. The caller must hold apiSync.
	STM_ERROR request(const std::string& verb, const std::string& url,
		const std::vector<std::string>& headers, const std::string* body, std::string& response);

	// Same as request(), with the bearer token attached. Returns STM_ERR_AUTH without a token.
	STM_ERROR authedRequest(const std::string& verb, const std::string& url,
		const std::string* body, std::string& response);

	// Authenticated GET whose response is parsed as JSON. The caller must hold apiSync.
	STM_ERROR getJson(const std::string& url, rapidjson::Document& doc);
};
