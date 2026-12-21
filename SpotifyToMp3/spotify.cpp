#include "spotify.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <stdint.h>
#include <thread>

#include <curl/curl.h>
#include <rapidjson/document.h>

#include "interrupt.h"
#include "logger.h"
#include "shared.h"

namespace {

const std::string accountsApi = "https://accounts.spotify.com/api/token";
const std::string webApi = "https://api.spotify.com/v1";

// Used when the config does not specify a refresh interval. Access tokens expire after 60 minutes.
constexpr uint32_t defaultRefreshRateMinutes = 30;

size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp)
{
	static_cast<std::string*>(userp)->append(static_cast<char*>(contents), size * nmemb);

	return size * nmemb;
}

// Delay before each retry of a failed request, in seconds. A request is tried once plus once per entry,
// so a network outage of about a minute and a half (DNS hiccup, Wi-Fi reconnect) is ridden out.
const uint32_t retryDelaysSeconds[] = { 2, 4, 8, 16, 30, 30 };
const size_t retryCount = sizeof(retryDelaysSeconds) / sizeof(retryDelaysSeconds[0]);

// Longest Retry-After (HTTP 429) that is honored, in seconds
constexpr uint32_t maxRetryAfterSeconds = 60;

constexpr long connectTimeoutSeconds = 15;
constexpr long requestTimeoutSeconds = 30;

constexpr size_t maxLoggedBodyLength = 500;

bool isTransientCurlError(CURLcode rc)
{
	switch (rc) {
	case CURLE_COULDNT_RESOLVE_PROXY:
	case CURLE_COULDNT_RESOLVE_HOST:
	case CURLE_COULDNT_CONNECT:
	case CURLE_OPERATION_TIMEDOUT:
	case CURLE_SSL_CONNECT_ERROR:
	case CURLE_GOT_NOTHING:
	case CURLE_SEND_ERROR:
	case CURLE_RECV_ERROR:
	case CURLE_PARTIAL_FILE:
	case CURLE_HTTP2:
	case CURLE_HTTP2_STREAM:
		return true;
	default:
		return false;
	}
}

bool isTransientHttpStatus(uint32_t status)
{
	return status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
}

std::string truncateForLog(const std::string& text)
{
	if (text.size() <= maxLoggedBodyLength) {
		return text;
	}

	return text.substr(0, maxLoggedBodyLength) + "... (" + std::to_string(text.size()) + " bytes)";
}

bool sleepUnlessInterrupted(uint32_t seconds)
{
	const uint32_t sliceMs = 100;
	for (uint32_t slept = 0; slept < seconds * 1000; slept += sliceMs) {
		if (interrupt::requested()) {
			return false;
		}

		std::this_thread::sleep_for(std::chrono::milliseconds(sliceMs));
	}

	return !interrupt::requested();
}

struct HTTP_ATTEMPT {
	CURLcode curlCode = CURLE_OK;
	std::string curlDetail;		// curl's detailed message, e.g. "Could not resolve host: api.spotify.com"
	long httpStatus = 0;
	uint32_t retryAfterSeconds = 0;
};

// Send one HTTP request. `attempt` describes the outcome; the return value is STM_ERR_NETWORK
// only when the request could not be set up or sent at all.
STM_ERROR performOnce(const std::string& verb, const std::string& url, const std::vector<std::string>& headers,
	const std::string* body, std::string& response, HTTP_ATTEMPT& attempt)
{
	response.clear();
	attempt = HTTP_ATTEMPT();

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

	char errorBuffer[CURL_ERROR_SIZE] = { 0 };
	curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, errorBuffer);
	curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, connectTimeoutSeconds);
	curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, requestTimeoutSeconds);
	// Always verify the server certificate and host name. Tokens travel over these connections, so
	// never turn this off; Schannel (vcpkg's default on Windows) checks against the Windows certificate store
	curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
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

	attempt.curlCode = curl_easy_perform(curl.get());
	if (attempt.curlCode != CURLE_OK) {
		attempt.curlDetail = errorBuffer[0] != '\0' ? std::string(errorBuffer) : std::string(curl_easy_strerror(attempt.curlCode));

		return STM_OK;
	}

	curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &attempt.httpStatus);

	curl_off_t retryAfter = 0;
	if (curl_easy_getinfo(curl.get(), CURLINFO_RETRY_AFTER, &retryAfter) == CURLE_OK && retryAfter > 0) {
		attempt.retryAfterSeconds = static_cast<uint32_t>(std::min<curl_off_t>(retryAfter, maxRetryAfterSeconds));
	}

	return STM_OK;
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

uint32_t getUint(const rapidjson::Value& v, const char* key, uint32_t def = 0)
{
	const rapidjson::Value* m = member(v, key);

	return (m && m->IsUint()) ? m->GetUint() : def;
}

bool getBool(const rapidjson::Value& v, const char* key, bool def = false)
{
	const rapidjson::Value* m = member(v, key);

	return (m && m->IsBool()) ? m->GetBool() : def;
}

const rapidjson::Value* requireMember(const rapidjson::Value& v, const char* key)
{
	const rapidjson::Value* m = member(v, key);
	if (!m) {
		logger::error("Spotify response is missing field: ", key);
	}

	return m;
}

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
	p.snapshotId = getString(v, "snapshot_id");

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
uint32_t parseYear(const std::string& date)
{
	if (date.size() < 4) {
		return 0;
	}

	uint32_t year = 0;
	for (size_t i = 0; i < 4; i++) {
		if (!std::isdigit(static_cast<uint8_t>(date[i]))) {
			return 0;
		}

		year = year * 10 + static_cast<uint32_t>(date[i] - '0');
	}

	return year;
}

// Token endpoint "error" codes that mean the refresh token cannot be used, so a new login is needed.
// A token issued before the switch to PKCE needs the old client secret and is refused with one of these.
bool isRejectedTokenError(const std::string& error)
{
	return error == "invalid_grant" || error == "invalid_client" ||
		error == "invalid_request" || error == "unauthorized_client";
}

bool isBase62(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

}

bool spotify::isValidId(const std::string& id)
{
	if (id.size() != 22) {
		return false;
	}

	for (size_t i = 0; i < id.size(); i++) {
		if (!isBase62(id[i])) {
			return false;
		}
	}

	return true;
}

STM_ERROR spotify::parsePlaylistId(const std::string& input, std::string& outId)
{
	outId.clear();

	size_t start = 0;
	size_t end = input.size();
	while (start < end && std::isspace(static_cast<uint8_t>(input[start]))) {
		start++;
	}

	while (end > start && std::isspace(static_cast<uint8_t>(input[end - 1]))) {
		end--;
	}

	const std::string text = input.substr(start, end - start);
	if (isValidId(text)) {
		outId = text;

		return STM_OK;
	}

	// "spotify:playlist:<id>" or ".../playlist/<id>?si=..."
	const char* const markers[] = { "playlist:", "playlist/" };
	for (size_t m = 0; m < sizeof(markers) / sizeof(markers[0]); m++) {
		const size_t pos = text.find(markers[m]);
		if (pos == std::string::npos) {
			continue;
		}

		const size_t idStart = pos + std::char_traits<char>::length(markers[m]);
		size_t idEnd = idStart;
		while (idEnd < text.size() && isBase62(text[idEnd])) {
			idEnd++;
		}

		const std::string candidate = text.substr(idStart, idEnd - idStart);
		const bool endsCleanly = idEnd == text.size() || text[idEnd] == '?' || text[idEnd] == '/' ||
			text[idEnd] == '#' || text[idEnd] == '&';
		if (endsCleanly && isValidId(candidate)) {
			outId = candidate;

			return STM_OK;
		}
	}

	return STM_ERR_INVALID_ARG;
}

spotify::spotify(std::string clientId, uint32_t accessRefreshRate) :
	spotify(std::move(clientId), "", accessRefreshRate)
{
}

spotify::spotify(std::string clientId, std::string refreshToken, uint32_t accessRefreshRate) :
	clientId(std::move(clientId)),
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
	uint32_t httpStatus = 0;
	const STM_ERROR err = requestWithStatus(verb, url, headers, body, response, httpStatus);
	if (err != STM_OK) {
		return err;
	}

	// Retried statuses were already logged when the retries ran out
	if (httpStatus >= 400 && !isTransientHttpStatus(httpStatus)) {
		logger::warn("HTTP ", httpStatus, " from ", verb, " ", url, ": ", truncateForLog(response));
	}

	return STM_OK;
}

STM_ERROR spotify::requestWithStatus(const std::string& verb, const std::string& url,
	const std::vector<std::string>& headers, const std::string* body, std::string& response, uint32_t& httpStatus)
{
	httpStatus = 0;
	for (size_t retry = 0; ; retry++) {
		HTTP_ATTEMPT attempt;
		const STM_ERROR err = performOnce(verb, url, headers, body, response, attempt);
		if (err != STM_OK) {
			return err;
		}

		const bool transportFailed = attempt.curlCode != CURLE_OK;
		const bool transient = transportFailed ? isTransientCurlError(attempt.curlCode)
			: isTransientHttpStatus(static_cast<uint32_t>(attempt.httpStatus));
		const bool httpFailed = !transportFailed && attempt.httpStatus >= 400;

		if (!transportFailed) {
			httpStatus = static_cast<uint32_t>(attempt.httpStatus);
		}

		if (!transportFailed && !transient) {
			// Not retried: the caller gets the status and body and decides how to report it
			if (retry > 0) {
				logger::info("Request succeeded after ", retry, retry == 1 ? " retry: " : " retries: ", verb, " ", url);
			}

			return STM_OK;
		}

		const std::string problem = transportFailed
			? "CURL error " + std::to_string(static_cast<uint32_t>(attempt.curlCode)) + " (" + attempt.curlDetail + ")"
			: "HTTP " + std::to_string(attempt.httpStatus);

		if (!transient || retry >= retryCount) {
			logger::error(problem, " from ", verb, " ", url, transient ? "; giving up after " + std::to_string(retry) + " retries" : "");
			if (httpFailed) {
				logger::error("Response: ", truncateForLog(response));

				// Spotify's error body is still returned to the caller
				return STM_OK;
			}

			return STM_ERR_NETWORK;
		}

		uint32_t delay = retryDelaysSeconds[retry];
		if (attempt.retryAfterSeconds > delay) {
			delay = attempt.retryAfterSeconds;
		}

		logger::warn(problem, " from ", verb, " ", url, "; retry ", retry + 1, "/", retryCount, " in ", delay, "s");
		if (!sleepUnlessInterrupted(delay)) {
			logger::error("Stopped retrying ", verb, " ", url, " (Ctrl+C)");

			return STM_ERR_NETWORK;
		}
	}
}

STM_ERROR spotify::authedRequestWithStatus(const std::string& verb, const std::string& url,
	const std::string* body, std::string& response, uint32_t& httpStatus)
{
	httpStatus = 0;
	if (accessToken.empty()) {
		logger::error("No access token; call startAccessTokenRefresh() first");

		return STM_ERR_AUTH;
	}

	STM_ERROR err = requestWithStatus(verb, url, { "Authorization: Bearer " + accessToken }, body, response, httpStatus);
	if (err != STM_OK || httpStatus != 401) {
		return err;
	}

	// The access token expired before the background refresh replaced it: refresh now and try once more
	logger::info("Access token expired; refreshing it and retrying ", verb, " ", url);
	err = authRefreshTokenLocked();
	if (err != STM_OK) {
		logger::error("Could not refresh the expired access token");

		return err;
	}

	return requestWithStatus(verb, url, { "Authorization: Bearer " + accessToken }, body, response, httpStatus);
}

STM_ERROR spotify::authedRequest(const std::string& verb, const std::string& url,
	const std::string* body, std::string& response)
{
	uint32_t httpStatus = 0;
	const STM_ERROR err = authedRequestWithStatus(verb, url, body, response, httpStatus);
	if (err != STM_OK) {
		return err;
	}

	// Retried statuses were already logged when the retries ran out
	if (httpStatus >= 400 && !isTransientHttpStatus(httpStatus)) {
		logger::warn("HTTP ", httpStatus, " from ", verb, " ", url, ": ", truncateForLog(response));
	}

	return STM_OK;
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

STM_ERROR spotify::deviceQuery(std::string& out) const
{
	out.clear();
	if (primaryDeviceId.empty()) {
		logger::error("No Spotify device selected; call setPrimaryDevice() first");

		return STM_ERR_INVALID_ARG;
	}

	std::string query;
	const STM_ERROR err = shared::buildQuery({ { "device_id", primaryDeviceId } }, query);
	if (err != STM_OK) {
		return err;
	}

	out = "?" + query;

	return STM_OK;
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

	// Access tokens last 60 minutes. After a network failure, keep trying every minute while the
	// current token is still usable, with a few minutes to spare
	const std::chrono::minutes retryInterval(1);
	const std::chrono::minutes giveUpAfter(55);

	// startAccessTokenRefresh() obtained a token just before starting this thread
	std::chrono::steady_clock::time_point lastRefresh = std::chrono::steady_clock::now();
	std::chrono::minutes wait = interval;

	std::unique_lock<std::mutex> lock(stopMutex);
	while (!stopCv.wait_for(lock, wait, [this] { return stopRequested; })) {
		lock.unlock();

		const STM_ERROR err = authRefreshToken();
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		if (err == STM_OK) {
			lastRefresh = now;
			wait = interval;

			// Debug level: this runs while a track's progress bar is on screen
			logger::debug("Access token refreshed");
		}
		else {
			const std::chrono::minutes sinceRefresh = std::chrono::duration_cast<std::chrono::minutes>(now - lastRefresh);
			if (err != STM_ERR_NETWORK || sinceRefresh >= giveUpAfter) {
				// Stop the way Ctrl+C does, so the current track is cleaned up, Spotify is paused and
				// main() reports this error
				logger::raw("\n");
				logger::error("Error in refreshing token: ", stmErrorString(err), "; stopping");
				interrupt::requestStop(err);

				return;
			}

			logger::warn("Error in refreshing token: ", stmErrorString(err), "; trying again in 1 minute (last refresh ",
				sinceRefresh.count(), " minutes ago)");
			wait = retryInterval;
		}

		lock.lock();
	}
}

STM_ERROR spotify::authRefreshToken()
{
	std::lock_guard<std::mutex> lock(apiSync);

	return authRefreshTokenLocked();
}

STM_ERROR spotify::authRefreshTokenLocked()
{
	if (refreshToken.empty()) {
		logger::error("refreshToken cannot be empty with authRefreshToken()");

		return STM_ERR_AUTH;
	}

	// PKCE clients identify themselves with client_id alone; no client secret is sent
	std::string postData;
	STM_ERROR err = shared::buildQuery({
		{ "grant_type", "refresh_token" },
		{ "refresh_token", refreshToken },
		{ "client_id", clientId } }, postData);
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
	if (err == STM_ERR_API && isRejectedTokenError(getString(doc, "error"))) {
		logger::error("Spotify rejected the refresh token (revoked, expired, or issued before the switch to PKCE login)");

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

STM_ERROR spotify::exchangeAuthorizationCode(const std::string& code, const std::string& redirectUri,
	const std::string& codeVerifier)
{
	if (code.empty() || redirectUri.empty() || codeVerifier.empty()) {
		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	std::string postData;
	STM_ERROR err = shared::buildQuery({
		{ "grant_type", "authorization_code" },
		{ "code", code },
		{ "redirect_uri", redirectUri },
		{ "client_id", clientId },
		{ "code_verifier", codeVerifier } }, postData);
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

STM_ERROR spotify::cmdPausePlayback()
{
	std::lock_guard<std::mutex> lock(apiSync);

	std::string device;
	STM_ERROR err = deviceQuery(device);
	if (err != STM_OK) {
		return err;
	}

	const std::string url = webApi + "/me/player/pause" + device;
	std::string response;
	uint32_t httpStatus = 0;
	err = authedRequestWithStatus("PUT", url, nullptr, response, httpStatus);
	if (err != STM_OK) {
		return err;
	}

	// Spotify answers 403 "Restriction violated" when there is nothing to pause, which is the normal
	// case at the end of a track: a single track started with cmdResumePlaybackTrack() stops by itself
	if (httpStatus == 403 && response.find("Restriction violated") != std::string::npos) {
		logger::debug("Playback had already stopped; nothing to pause");

		return STM_OK;
	}

	if (httpStatus >= 400) {
		logger::warn("HTTP ", httpStatus, " from PUT ", url, ": ", truncateForLog(response));

		return STM_ERR_API;
	}

	return STM_OK;
}

STM_ERROR spotify::cmdResumePlayback()
{
	std::lock_guard<std::mutex> lock(apiSync);

	std::string device;
	const STM_ERROR err = deviceQuery(device);
	if (err != STM_OK) {
		return err;
	}

	std::string response;

	return authedRequest("PUT", webApi + "/me/player/play" + device, nullptr, response);
}

STM_ERROR spotify::cmdResumePlaybackTrack(const std::string& trackId)
{
	// The ID goes into a JSON body, so only accept a real Spotify ID
	if (!isValidId(trackId)) {
		logger::error("Invalid Spotify track ID: \"", trackId, "\"");

		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	std::string device;
	STM_ERROR err = deviceQuery(device);
	if (err != STM_OK) {
		return err;
	}

	const std::string body = "{ \"uris\": [\"spotify:track:" + trackId + "\"] }";
	std::string response;
	err = authedRequest("PUT", webApi + "/me/player/play" + device, &body, response);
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
	// The ID goes into the URL path, so anything but a real Spotify ID could reach another endpoint
	if (!isValidId(playlistId)) {
		logger::error("Invalid Spotify playlist ID: \"", playlistId, "\"");

		return STM_ERR_INVALID_ARG;
	}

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

STM_ERROR spotify::enumTracksPlaylist(const std::string& playlistId, uint32_t numOfTracks)
{
	if (!isValidId(playlistId)) {
		logger::error("Invalid Spotify playlist ID: \"", playlistId, "\"");

		return STM_ERR_INVALID_ARG;
	}

	std::lock_guard<std::mutex> lock(apiSync);

	// Replaces any earlier listing, so the playlist can be enumerated again to see what changed
	trackList.clear();

	uint32_t offset = 0;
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

			// The release year comes from the album's release_date ("2020", "2020-01" or "2020-01-31").
			std::string albumName;
			uint32_t releaseYear = 0;
			const rapidjson::Value* album = member(*track, "album");
			if (album) {
				albumName = getString(*album, "name");
				releaseYear = parseYear(getString(*album, "release_date"));
			}

			trackList.push_back(TRACK{
				getString(*track, "id"),
				artistName,
				getString(*track, "name"),
				getUint(*track, "duration_ms"),
				albumName,
				releaseYear,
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
