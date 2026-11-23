#include "spotify.h"

#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>

#include <curl/curl.h>
#include <rapidjson/document.h>

#include "base64.h"
#include "logger.h"
#include "shared.h"

namespace {

const std::string accountsApi = "https://accounts.spotify.com/api/token";
const std::string webApi = "https://api.spotify.com/v1";

// Used when the config does not specify a refresh interval. Access tokens expire after 60 minutes.
constexpr unsigned int defaultRefreshRateMinutes = 30;

size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp)
{
	static_cast<std::string*>(userp)->append(static_cast<char*>(contents), size * nmemb);

	return size * nmemb;
}

// --- JSON helpers: tolerate missing / null fields instead of crashing ---

const rapidjson::Value* member(const rapidjson::Value& v, const char* key)
{
	if (!v.IsObject()) {
		return nullptr;
	}

	const rapidjson::Value::ConstMemberIterator it = v.FindMember(key);

	return it != v.MemberEnd() ? &it->value : nullptr;
}

std::string getString(const rapidjson::Value& v, const char* key, const std::string& def = "")
{
	const rapidjson::Value* m = member(v, key);

	return (m && m->IsString()) ? m->GetString() : def;
}

unsigned int getUint(const rapidjson::Value& v, const char* key, unsigned int def = 0)
{
	const rapidjson::Value* m = member(v, key);

	return (m && m->IsUint()) ? m->GetUint() : def;
}

bool getBool(const rapidjson::Value& v, const char* key, bool def = false)
{
	const rapidjson::Value* m = member(v, key);

	return (m && m->IsBool()) ? m->GetBool() : def;
}

// Returns the member, or logs and returns nullptr if it is missing
const rapidjson::Value* requireMember(const rapidjson::Value& v, const char* key)
{
	const rapidjson::Value* m = member(v, key);
	if (!m) {
		logger::error("Spotify response is missing field: ", key);
	}

	return m;
}

// Returns the array member, or logs and returns nullptr if it is missing or not an array
const rapidjson::Value* requireArray(const rapidjson::Value& v, const char* key)
{
	const rapidjson::Value* m = requireMember(v, key);
	if (m && !m->IsArray()) {
		logger::error("Spotify response field is not an array: ", key);

		return nullptr;
	}

	return m;
}

// Parse a response body.
// Returns STM_ERR_JSON if it is invalid JSON, STM_ERR_API if it is a Spotify error object.
STM_ERROR parseResponse(const std::string& body, rapidjson::Document& doc)
{
	doc.Parse(body.c_str());
	if (doc.HasParseError() || !doc.IsObject()) {
		logger::error("Invalid JSON response from Spotify: ", body);

		return STM_ERR_JSON;
	}

	const rapidjson::Value* err = member(doc, "error");
	if (err) {
		const std::string msg = err->IsString() ? err->GetString()
			: getString(*err, "message", "unknown error");
		logger::error("Spotify API error: ", msg);

		return STM_ERR_API;
	}

	return STM_OK;
}

spotify::PLAYLIST parsePlaylist(const rapidjson::Value& v)
{
	spotify::PLAYLIST p;
	p.playlistName = getString(v, "name");
	p.id = getString(v, "id");
	p.URI = getString(v, "href");

	const rapidjson::Value* owner = member(v, "owner");
	if (owner) {
		p.owner = getString(*owner, "display_name");
	}

	const rapidjson::Value* tracks = member(v, "tracks");
	if (tracks) {
		p.numOfTracks = getUint(*tracks, "total");
	}

	return p;
}

// Extract the leading 4-digit year from an ISO date ("2020-01-31T..."), or 0
unsigned int parseYear(const std::string& date)
{
	if (date.size() < 4) {
		return 0;
	}

	unsigned int year = 0;
	for (size_t i = 0; i < 4; i++) {
		if (!std::isdigit(static_cast<unsigned char>(date[i]))) {
			return 0;
		}

		year = year * 10 + static_cast<unsigned int>(date[i] - '0');
	}

	return year;
}

}

spotify::spotify(std::string clientId, std::string clientSecret, unsigned int accessRefreshRate) :
	spotify(std::move(clientId), std::move(clientSecret), "", accessRefreshRate)
{
}

spotify::spotify(std::string clientId, std::string clientSecret, std::string refreshToken, unsigned int accessRefreshRate) :
	clientId(std::move(clientId)),
	clientSecret(std::move(clientSecret)),
	refreshToken(std::move(refreshToken)),
	accessTokenRefreshRate(accessRefreshRate ? accessRefreshRate : defaultRefreshRateMinutes)
{
}

spotify::~spotify()
{
	{
		std::lock_guard<std::mutex> lock(stopMutex);
		stopRequested = true;
	}

	stopCv.notify_all();

	if (refreshThread.joinable()) {
		refreshThread.join();
	}
}

STM_ERROR spotify::request(const std::string& verb, const std::string& url,
	const std::vector<std::string>& headers, const std::string* body, std::string& response)
{
	response.clear();

	std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), &curl_easy_cleanup);
	if (!curl) {
		logger::error("Failed to initialize CURL");

		return STM_ERR_NETWORK;
	}

	struct curl_slist* rawHeaders = nullptr;
	for (std::vector<std::string>::const_iterator i = headers.begin(); i != headers.end(); ++i) {
		rawHeaders = curl_slist_append(rawHeaders, i->c_str());
	}

	std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headerList(rawHeaders, &curl_slist_free_all);

	curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 0L);
	curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, verb.c_str());
	curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, writeCallback);
	curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response);
	if (headerList) {
		curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headerList.get());
	}

	// Non-GET requests always carry a body (possibly empty) so that a Content-Length header is sent
	static const std::string emptyBody;
	if (body || verb != "GET") {
		const std::string& data = body ? *body : emptyBody;
		curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE, static_cast<long>(data.size()));
		curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, data.c_str());
	}

	const CURLcode rc = curl_easy_perform(curl.get());
	if (rc != CURLE_OK) {
		logger::error("CURL error: ", curl_easy_strerror(rc));

		return STM_ERR_NETWORK;
	}

	return STM_OK;
}

STM_ERROR spotify::authedRequest(const std::string& verb, const std::string& url,
	const std::string* body, std::string& response)
{
	if (accessToken.empty()) {
		logger::error("No access token; call startAccessTokenRefresh() first");

		return STM_ERR_AUTH;
	}

	return request(verb, url, { "Authorization: Bearer " + accessToken }, body, response);
}

STM_ERROR spotify::getJson(const std::string& url, rapidjson::Document& doc)
{
	std::string response;
	const STM_ERROR err = authedRequest("GET", url, nullptr, response);
	if (err != STM_OK) {
		return err;
	}

	return parseResponse(response, doc);
}

void spotify::setRefreshTokenCallback(RefreshTokenCallback callback)
{
	refreshTokenCallback = std::move(callback);
}

void spotify::updateRefreshToken(const std::string& newToken)
{
	if (newToken.empty() || newToken == refreshToken) {
		return;
	}

	refreshToken = newToken;
	if (refreshTokenCallback) {
		refreshTokenCallback(refreshToken);
	}
}

STM_ERROR spotify::startAccessTokenRefresh()
{
	const STM_ERROR err = authRefreshToken();
	if (err != STM_OK) {
		return err;
	}

	if (!refreshThread.joinable()) {
		refreshThread = std::thread(&spotify::refreshTokenLoop, this);
	}

	return STM_OK;
}

void spotify::refreshTokenLoop()
{
	const std::chrono::minutes interval(accessTokenRefreshRate);

	std::unique_lock<std::mutex> lock(stopMutex);
	while (!stopCv.wait_for(lock, interval, [this] { return stopRequested; })) {
		lock.unlock();

		const STM_ERROR err = authRefreshToken();
		if (err != STM_OK) {
			logger::error("Error in refreshing token: ", stmErrorString(err));
			std::_Exit(1);
		}

		logger::info("Access token refreshed");
		lock.lock();
	}
}

STM_ERROR spotify::authRefreshToken()
{
	std::lock_guard<std::mutex> lock(apiSync);

	if (refreshToken.empty()) {
		logger::error("refreshToken cannot be empty with authRefreshToken()");

		return STM_ERR_AUTH;
	}

	std::string postData;
	STM_ERROR err = shared::buildQuery({
		{ "grant_type", "refresh_token" },
		{ "refresh_token", refreshToken },
		{ "client_id", clientId },
		{ "client_secret", clientSecret } }, postData);
	if (err != STM_OK) {
		return err;
	}

	std::string response;
	err = request("POST", accountsApi, { "Content-Type: application/x-www-form-urlencoded" }, &postData, response);
	if (err != STM_OK) {
		return err;
	}

	rapidjson::Document doc;
	err = parseResponse(response, doc);
	if (err == STM_ERR_API && getString(doc, "error") == "invalid_grant") {
		logger::error("Spotify rejected the refresh token (revoked or expired)");

		return STM_ERR_AUTH;
	}

	if (err != STM_OK) {
		return err;
	}

	accessToken = getString(doc, "access_token");
	if (accessToken.empty()) {
		logger::error("Failed to refresh access token: response did not contain an access_token");

		return STM_ERR_AUTH;
	}

	// Spotify may return a new refresh token; the old one can stop working after that
	const std::string rotated = getString(doc, "refresh_token");
	if (!rotated.empty() && rotated != refreshToken) {
		logger::info("Spotify issued a new refresh token");
		updateRefreshToken(rotated);
	}

	return STM_OK;
}

STM_ERROR spotify::exchangeAuthorizationCode(const std::string& code, const std::string& redirectUri)
{
	if (code.empty() || redirectUri.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	const std::string raw = clientId + ":" + clientSecret;
	const std::string authHeader = "Authorization: Basic " +
		base64_encode(reinterpret_cast<const BYTE*>(raw.data()), raw.size());
	std::string postData;
	STM_ERROR err = shared::buildQuery({
		{ "grant_type", "authorization_code" },
		{ "code", code },
		{ "redirect_uri", redirectUri } }, postData);
	if (err != STM_OK) {
		return err;
	}

	std::string response;
	err = request("POST", accountsApi, { authHeader, "Content-Type: application/x-www-form-urlencoded" }, &postData, response);
	if (err != STM_OK) {
		return err;
	}

	rapidjson::Document doc;
	err = parseResponse(response, doc);
	if (err != STM_OK) {
		logger::error("Failed to exchange authorization code: ", response);

		return err == STM_ERR_API ? STM_ERR_AUTH : err;
	}

	const std::string newAccessToken = getString(doc, "access_token");
	const std::string newRefreshToken = getString(doc, "refresh_token");
	if (newAccessToken.empty() || newRefreshToken.empty()) {
		logger::error("Token response is missing access_token or refresh_token");

		return STM_ERR_AUTH;
	}

	accessToken = newAccessToken;
	updateRefreshToken(newRefreshToken);

	return STM_OK;
}

STM_ERROR spotify::obtainAccessToken()
{
	std::lock_guard<std::mutex> lock(apiSync);

	const std::string raw = clientId + ":" + clientSecret;
	const std::string authHeader = "Authorization: Basic " +
		base64_encode(reinterpret_cast<const BYTE*>(raw.data()), raw.size());
	const std::string postData = "grant_type=client_credentials";

	std::string response;
	STM_ERROR err = request("POST", accountsApi, { authHeader, "Content-Type: application/x-www-form-urlencoded" }, &postData, response);
	if (err != STM_OK) {
		return err;
	}

	rapidjson::Document doc;
	err = parseResponse(response, doc);
	if (err != STM_OK) {
		return err;
	}

	accessToken = getString(doc, "access_token");

	return accessToken.empty() ? STM_ERR_AUTH : STM_OK;
}

STM_ERROR spotify::cmdPausePlayback()
{
	if (primaryDeviceId.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	std::string response;

	return authedRequest("PUT", webApi + "/me/player/pause?device_id=" + primaryDeviceId, nullptr, response);
}

STM_ERROR spotify::cmdResumePlayback()
{
	if (primaryDeviceId.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	std::string response;

	return authedRequest("PUT", webApi + "/me/player/play?device_id=" + primaryDeviceId, nullptr, response);
}

STM_ERROR spotify::cmdResumePlaybackTrack(const std::string& trackId)
{
	if (primaryDeviceId.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	const std::string body = "{ \"uris\": [\"spotify:track:" + trackId + "\"] }";
	std::string response;
	const STM_ERROR err = authedRequest("PUT", webApi + "/me/player/play?device_id=" + primaryDeviceId, &body, response);
	if (err != STM_OK) {
		return err;
	}

	// Success is "204 No Content"; anything in the body is an error
	if (!response.empty()) {
		logger::error("Invalid response buffer for resume playback");
		logger::print(response);

		return STM_ERR_API;
	}

	return STM_OK;
}

STM_ERROR spotify::getDeviceList(std::vector<SDEVICE>& out)
{
	out.clear();
	std::lock_guard<std::mutex> lock(apiSync);

	rapidjson::Document doc;
	const STM_ERROR err = getJson(webApi + "/me/player/devices", doc);
	if (err != STM_OK) {
		return err;
	}

	const rapidjson::Value* devices = requireArray(doc, "devices");
	if (!devices) {
		return STM_ERR_JSON;
	}

	for (rapidjson::Value::ConstValueIterator i = devices->Begin(); i != devices->End(); ++i) {
		out.push_back(SDEVICE{
			getString(*i, "id"),
			getString(*i, "name"),
			getString(*i, "type"),
			getBool(*i, "is_active"),
			getBool(*i, "is_private_session"),
			getBool(*i, "is_restricted"),
			getUint(*i, "volume_percent")
		});
	}

	return STM_OK;
}

STM_ERROR spotify::returnAllPlaylists(const std::string& playlistQueryString, std::vector<PLAYLIST>& out)
{
	out.clear();
	std::lock_guard<std::mutex> lock(apiSync);

	std::string query;
	STM_ERROR err = shared::buildQuery({ { "q", playlistQueryString }, { "type", "playlist" } }, query);
	if (err != STM_OK) {
		return err;
	}

	rapidjson::Document doc;
	err = getJson(webApi + "/search?" + query, doc);
	if (err != STM_OK) {
		return err;
	}

	const rapidjson::Value* playlists = requireMember(doc, "playlists");
	if (!playlists) {
		return STM_ERR_JSON;
	}

	const rapidjson::Value* items = requireArray(*playlists, "items");
	if (!items) {
		return STM_ERR_JSON;
	}

	for (rapidjson::Value::ConstValueIterator i = items->Begin(); i != items->End(); ++i) {
		// The search endpoint can return null entries
		if (i->IsObject()) {
			out.push_back(parsePlaylist(*i));
		}
	}

	return STM_OK;
}

STM_ERROR spotify::searchPlaylist(const std::string& playlist, const std::string& owner)
{
	std::vector<PLAYLIST> results;
	const STM_ERROR err = returnAllPlaylists(playlist, results);
	if (err != STM_OK) {
		return err;
	}

	for (std::vector<PLAYLIST>::const_iterator i = results.begin(); i != results.end(); ++i) {
		if (i->playlistName == playlist && i->owner == owner) {
			targetPlaylistId = i->id;

			return STM_OK;
		}
	}

	return STM_ERR_NOT_FOUND;
}

STM_ERROR spotify::getPlaylistDetails(const std::string& playlistId, PLAYLIST& out)
{
	std::lock_guard<std::mutex> lock(apiSync);

	rapidjson::Document doc;
	const STM_ERROR err = getJson(webApi + "/playlists/" + playlistId, doc);
	if (err != STM_OK) {
		return err;
	}

	if (!requireMember(doc, "tracks")) {
		return STM_ERR_JSON;
	}

	out = parsePlaylist(doc);

	return STM_OK;
}

STM_ERROR spotify::enumTracksPlaylist(const std::string& playlistId, unsigned int numOfTracks)
{
	std::lock_guard<std::mutex> lock(apiSync);

	unsigned int offset = 0;
	while (offset < numOfTracks) {
		rapidjson::Document doc;
		const STM_ERROR err = getJson(webApi + "/playlists/" + playlistId + "/tracks?offset=" + std::to_string(offset), doc);
		if (err != STM_OK) {
			return err;
		}

		const rapidjson::Value* items = requireArray(doc, "items");
		if (!items) {
			return STM_ERR_JSON;
		}

		if (items->Empty()) {
			break;
		}

		offset += items->Size();

		for (rapidjson::Value::ConstValueIterator item = items->Begin(); item != items->End(); ++item) {
			const rapidjson::Value* track = member(*item, "track");

			// Removed/unavailable entries and local files have no track or id
			if (!track || !track->IsObject() || getString(*track, "id").empty()) {
				continue;
			}

			std::string artistName;
			const rapidjson::Value* artists = member(*track, "artists");
			if (artists && artists->IsArray() && !artists->Empty()) {
				artistName = getString((*artists)[0], "name");
			}

			std::string albumName;
			const rapidjson::Value* album = member(*track, "album");
			if (album) {
				albumName = getString(*album, "name");
			}

			trackList.push_back(TRACK{
				getString(*track, "id"),
				artistName,
				getString(*track, "name"),
				getUint(*track, "duration_ms"),
				albumName,
				parseYear(getString(*item, "added_at")),
				getUint(*track, "track_number"),
				"unknown"
			});
		}
	}

	return STM_OK;
}

STM_ERROR spotify::setPrimaryDevice(const std::string& deviceName)
{
	std::vector<SDEVICE> devices;
	const STM_ERROR err = getDeviceList(devices);
	if (err != STM_OK) {
		return err;
	}

	if (devices.empty()) {
		logger::error("Returned 0 physical devices");

		return STM_ERR_NOT_FOUND;
	}

	for (std::vector<SDEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		if (i->name == deviceName) {
			primaryDeviceId = i->id;

			return STM_OK;
		}
	}

	logger::error("Failed to find device: ", deviceName);
	logger::info("Available devices:");
	for (std::vector<SDEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		logger::print("    ", i->name, " (", i->type, ")");
	}

	return STM_ERR_NOT_FOUND;
}
