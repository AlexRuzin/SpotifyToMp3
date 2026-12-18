// https://gist.github.com/eruffaldi/86755065f4c777f01f972abf51890a6e

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdint.h>
#include <string>
#include <thread>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <INIReader.h>

#include "commandLine.h"
#include "console.h"
#include "errors.h"
#include "interrupt.h"
#include "logger.h"
#include "oauthLogin.h"
#include "shared.h"
#include "audioRecorder.h"
#include "streamReader.h"
#include "spotify.h"
#include "tokenStore.h"
#include "progressBar.h"

namespace {

const std::string configFilename = "config.ini";

// Default for outputDirectory=, relative to config.ini's folder
const char* const defaultOutputDirectory = "./playlists";

enum class Mode {
	// Use ini to configure a static playlist
	Static,

	// Interactively select a playlist
	Search,

	// Specify a playlist ID
	IdOnly
};

// Where the refresh token is kept between runs
enum class TokenStorage {
	// Windows Credential Manager (default)
	CredentialManager,

	// Never written anywhere; log in through the browser on every run
	Memory,

	// Plain text in config.ini
	ConfigFile
};

struct Config {
	Mode mode = Mode::Search;

	std::string clientId;
	std::string refreshToken;
	std::string defaultSpotifyDevice;

	std::string playlist;
	std::string author;
	uint32_t playlistOffset = 0;

	std::string defaultAudioDevice;

	uint32_t accessTokenRefresh = 0; // minutes

	// Loopback port for the browser login redirect (http://127.0.0.1:<port>/callback)
	uint16_t redirectPort = oauth::defaultRedirectPort;

	TokenStorage tokenStorage = TokenStorage::CredentialManager;

	// Seconds to wait for the browser login
	uint32_t loginTimeoutSeconds = oauth::defaultLoginTimeoutSeconds;

	// Recording format; see audioEncoder.h
	OutputFormat outputFormat = OutputFormat::Mp3;
	EncoderSettings encoderSettings;

	// Where playlist folders are created. A relative path is relative to the folder holding config.ini
	std::filesystem::path outputDirectory;

	// Continue an interrupted playlist after its last finished track, instead of starting over
	bool resume = true;

	// Delete the playlist folder before recording from the first track
	bool cleanPlaylistFolder = true;

	// Pause before each track, so the audio device and Spotify client can settle
	uint32_t trackDelayMs = 3000;

	// After recording, keep checking the playlist for added tracks every this many minutes (0 = off)
	uint32_t watchIntervalMinutes = 0;

	logger::Level logLevel = logger::Level::Info;
	bool logTimestamps = false;
};

void sleepMs(uint32_t ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Locate the config file by checking the executable's directory, then each parent directory.
// Returns STM_ERR_NOT_FOUND if it is not found anywhere up to the drive root.
STM_ERROR findConfigFile(std::filesystem::path& out)
{
	wchar_t exePath[MAX_PATH];
	const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
	if (len == 0 || len >= MAX_PATH) {
		logger::error("Failed to get executable path");

		return STM_ERR_IO;
	}

	std::filesystem::path dir = std::filesystem::path(exePath).parent_path();
	for (;;) {
		const std::filesystem::path candidate = dir / configFilename;
		std::error_code ec;
		if (std::filesystem::is_regular_file(candidate, ec)) {
			out = candidate;

			return STM_OK;
		}

		const std::filesystem::path parent = dir.parent_path();
		if (parent == dir) {
			break;
		}

		dir = parent;
	}

	logger::error("Could not find ", configFilename, " in the executable's directory or any parent directory");

	return STM_ERR_NOT_FOUND;
}

// Read a whole-number setting. A missing key gives `def`; anything that is not a number,
// or is outside [minValue, maxValue], is a config error (INIReader::GetInteger would silently use the default).
STM_ERROR readInt(const INIReader& reader, const std::string& sec, const char* key,
	long def, long minValue, long maxValue, long& out)
{
	const std::string text = reader.GetString(sec, key, "");
	if (text.empty()) {
		out = def;

		return STM_OK;
	}

	char* end = nullptr;
	errno = 0;
	const long value = std::strtol(text.c_str(), &end, 10);
	if (errno != 0 || end == text.c_str() || *end != '\0') {
		logger::error(key, " must be a whole number, got \"", text, "\"");

		return STM_ERR_CONFIG;
	}

	if (value < minValue || value > maxValue) {
		logger::error(key, " must be between ", minValue, " and ", maxValue, ", got ", value);

		return STM_ERR_CONFIG;
	}

	out = value;

	return STM_OK;
}

STM_ERROR readBool(const INIReader& reader, const std::string& sec, const char* key, bool def, bool& out)
{
	std::string text = reader.GetString(sec, key, "");
	for (std::string::iterator i = text.begin(); i != text.end(); ++i) {
		*i = static_cast<char>(std::tolower(static_cast<uint8_t>(*i)));
	}

	if (text.empty()) {
		out = def;

		return STM_OK;
	}

	if (text == "true" || text == "yes" || text == "on" || text == "1") {
		out = true;

		return STM_OK;
	}

	if (text == "false" || text == "no" || text == "off" || text == "0") {
		out = false;

		return STM_OK;
	}

	logger::error(key, " must be true or false, got \"", text, "\"");

	return STM_ERR_CONFIG;
}

bool isValidMp3Bitrate(long kbps)
{
	static const long valid[] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
	for (size_t i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
		if (valid[i] == kbps) {
			return true;
		}
	}

	return false;
}

STM_ERROR parseLogLevel(const std::string& name, logger::Level& out)
{
	if (name == "debug") {
		out = logger::Level::Debug;
	}
	else if (name == "info") {
		out = logger::Level::Info;
	}
	else if (name == "warn") {
		out = logger::Level::Warn;
	}
	else if (name == "error") {
		out = logger::Level::Error;
	}
	else {
		logger::error("Unknown logLevel: ", name, " (use debug, info, warn or error)");

		return STM_ERR_CONFIG;
	}

	return STM_OK;
}

STM_ERROR processIni(const std::filesystem::path& filename, Config& cfg)
{
	std::string content;
	{
		std::ifstream in(filename, std::ios::binary);
		if (!in.is_open()) {
			logger::error("Failed to open ini: ", shared::pathToUtf8(filename));

			return STM_ERR_CONFIG;
		}

		content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	INIReader reader(content.data(), content.size());
	if (reader.ParseError() < 0) {
		logger::error("Failed to load ini");

		return STM_ERR_CONFIG;
	}

	const std::string sec = "api";

	const std::string m = reader.GetString(sec, "mode", "search");
	if (m == "search") {
		cfg.mode = Mode::Search;
	}
	else if (m == "static") {
		cfg.mode = Mode::Static;
	}
	else if (m == "id") {
		cfg.mode = Mode::IdOnly;
	}
	else {
		logger::error("Unknown mode: ", m);

		return STM_ERR_CONFIG;
	}

	cfg.clientId = reader.Get(sec, "clientId", "unknown");

	// Login uses PKCE now, so the client secret is never read or sent
	if (oauth::isValueSet(reader.Get(sec, "clientSecret", ""))) {
		logger::warn("clientSecret in config.ini is no longer used (login now uses PKCE). "
			"Delete that line so the secret is not kept on disk");
	}

	cfg.refreshToken = reader.Get(sec, "refreshToken", "unknown");
	cfg.defaultSpotifyDevice = reader.Get(sec, "defaultSpotifyDevice", "unknown");
	cfg.playlist = reader.Get(sec, "playlistSearch", "unknown");
	cfg.author = reader.Get(sec, "playlistAuthor", "unknown");
	cfg.defaultAudioDevice = reader.Get(sec, "defaultAudioDevice", "unknown");

	long value = 0;
	STM_ERROR err = readInt(reader, sec, "playlistTrackOffset", 0, 0, 1000000, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.playlistOffset = static_cast<uint32_t>(value);

	// Access tokens expire after 60 minutes, so refresh before that; 0 uses the built-in default
	err = readInt(reader, sec, "accessTokenRefresh", 0, 0, 59, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.accessTokenRefresh = static_cast<uint32_t>(value);

	err = readInt(reader, sec, "redirectPort", oauth::defaultRedirectPort, 1, 65535, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.redirectPort = static_cast<uint16_t>(value);

	err = readInt(reader, sec, "loginTimeout", oauth::defaultLoginTimeoutSeconds, 30, 3600, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.loginTimeoutSeconds = static_cast<uint32_t>(value);

	const std::string storage = reader.GetString(sec, "tokenStorage", "credman");
	if (storage == "credman") {
		cfg.tokenStorage = TokenStorage::CredentialManager;
	}
	else if (storage == "memory") {
		cfg.tokenStorage = TokenStorage::Memory;
	}
	else if (storage == "config") {
		cfg.tokenStorage = TokenStorage::ConfigFile;
	}
	else {
		logger::error("Unknown tokenStorage: ", storage, " (use credman, memory or config)");

		return STM_ERR_CONFIG;
	}

	err = parseOutputFormat(reader.GetString(sec, "outputFormat", "mp3"), cfg.outputFormat);
	if (err != STM_OK) {
		return err;
	}

	err = readInt(reader, sec, "mp3Bitrate", cfg.encoderSettings.mp3BitrateKbps, 32, 320, value);
	if (err != STM_OK) {
		return err;
	}

	if (!isValidMp3Bitrate(value)) {
		logger::error("mp3Bitrate must be one of 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320; got ", value);

		return STM_ERR_CONFIG;
	}

	cfg.encoderSettings.mp3BitrateKbps = static_cast<int>(value);

	err = readInt(reader, sec, "flacCompression", cfg.encoderSettings.flacCompressionLevel, 0, 8, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.encoderSettings.flacCompressionLevel = static_cast<uint32_t>(value);

	err = readInt(reader, sec, "flacBitDepth", cfg.encoderSettings.flacBitsPerSample, 16, 24, value);
	if (err != STM_OK) {
		return err;
	}

	if (value != 16 && value != 24) {
		logger::error("flacBitDepth must be 16 or 24, got ", value);

		return STM_ERR_CONFIG;
	}

	cfg.encoderSettings.flacBitsPerSample = static_cast<uint32_t>(value);

	// UTF-8 in the ini, so folder names in any language work. Relative paths are resolved against
	// config.ini's folder rather than the working directory, which changes with how the app is started
	std::string outputDir = reader.GetString(sec, "outputDirectory", defaultOutputDirectory);
	if (outputDir.empty()) {
		outputDir = defaultOutputDirectory;
	}

	cfg.outputDirectory = shared::utf8ToPath(outputDir);
	if (cfg.outputDirectory.is_relative()) {
		cfg.outputDirectory = filename.parent_path() / cfg.outputDirectory;
	}

	cfg.outputDirectory = cfg.outputDirectory.lexically_normal();

	err = readBool(reader, sec, "resume", true, cfg.resume);
	if (err != STM_OK) {
		return err;
	}

	err = readBool(reader, sec, "cleanPlaylistFolder", true, cfg.cleanPlaylistFolder);
	if (err != STM_OK) {
		return err;
	}

	err = readInt(reader, sec, "trackDelayMs", 3000, 0, 60000, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.trackDelayMs = static_cast<uint32_t>(value);

	err = readInt(reader, sec, "watchIntervalMinutes", 0, 0, 1440, value);
	if (err != STM_OK) {
		return err;
	}

	cfg.watchIntervalMinutes = static_cast<uint32_t>(value);

	err = parseLogLevel(reader.GetString(sec, "logLevel", "info"), cfg.logLevel);
	if (err != STM_OK) {
		return err;
	}

	err = readBool(reader, sec, "logTimestamps", false, cfg.logTimestamps);
	if (err != STM_OK) {
		return err;
	}

	return STM_OK;
}

// Find the saved refresh token; `out` is left empty if there is none.
// A token in config.ini always wins, so a token pasted in by hand is picked up.
// With Credential Manager storage, that token is moved into Credential Manager and cleared from the file.
STM_ERROR loadRefreshToken(const Config& cfg, const std::filesystem::path& configPath, std::string& out)
{
	out.clear();
	const bool inConfigFile = oauth::isValueSet(cfg.refreshToken);
	if (cfg.tokenStorage != TokenStorage::CredentialManager) {
		if (inConfigFile) {
			out = cfg.refreshToken;
		}

		return STM_OK;
	}

	if (inConfigFile) {
		STM_ERROR err = tokenStore::writeRefreshToken(cfg.clientId, cfg.refreshToken);
		if (err != STM_OK) {
			logger::error("Failed to move the refresh token from config.ini into Windows Credential Manager");

			return err;
		}

		err = oauth::saveRefreshToken(configPath, "");
		if (err != STM_OK) {
			logger::warn("Refresh token copied into Windows Credential Manager, but it could not be cleared from ",
				shared::pathToUtf8(configPath), "; remove it by hand");
		}
		else {
			logger::info("Moved the refresh token from config.ini into Windows Credential Manager");
		}

		out = cfg.refreshToken;

		return STM_OK;
	}

	const STM_ERROR err = tokenStore::readRefreshToken(cfg.clientId, out);
	if (err == STM_ERR_NOT_FOUND) {
		return STM_OK;
	}

	if (err != STM_OK) {
		logger::error("Could not read the refresh token from Windows Credential Manager. "
			"Set tokenStorage=config to keep it in config.ini instead");

		return err;
	}

	logger::info("Loaded refresh token from Windows Credential Manager (", tokenStore::credentialName(cfg.clientId), ")");

	return STM_OK;
}

void setTokenSaver(spotify& spot, const Config& cfg, const std::filesystem::path& configPath)
{
	if (cfg.tokenStorage == TokenStorage::CredentialManager) {
		const std::string clientId = cfg.clientId;
		spot.setRefreshTokenCallback([clientId](const std::string& token) {
			if (tokenStore::writeRefreshToken(clientId, token) == STM_OK) {
				logger::info("Saved refresh token to Windows Credential Manager");
			}
		});
	}
	else if (cfg.tokenStorage == TokenStorage::ConfigFile) {
		spot.setRefreshTokenCallback([configPath](const std::string& token) {
			if (oauth::saveRefreshToken(configPath, token) == STM_OK) {
				logger::info("Saved refresh token to ", shared::pathToUtf8(configPath));
			}
		});
	}
	else {
		logger::info("tokenStorage=memory: the refresh token is kept in memory only and not saved");
	}
}

STM_ERROR browserLogin(spotify& spot, const Config& cfg)
{
	std::string code;
	std::string codeVerifier;
	STM_ERROR err = oauth::requestAuthorizationCode(cfg.clientId, cfg.redirectPort,
		cfg.loginTimeoutSeconds, code, codeVerifier);
	if (err != STM_OK) {
		logger::error("Spotify login failed. Check that the app's Redirect URI is exactly ",
			oauth::redirectUri(cfg.redirectPort));

		return err;
	}

	err = spot.exchangeAuthorizationCode(code, oauth::redirectUri(cfg.redirectPort), codeVerifier);
	if (err != STM_OK) {
		logger::error("Failed to exchange the authorization code for tokens");

		return err;
	}

	logger::info("Spotify login succeeded");

	return STM_OK;
}

std::string pad2(long long v)
{
	return (v < 10 ? "0" : "") + std::to_string(v);
}

// "m:ss"
std::string formatTrackLength(uint32_t durationMs)
{
	const long long totalSeconds = durationMs / 1000;

	return std::to_string(totalSeconds / 60) + ":" + pad2(totalSeconds % 60);
}

// "Hh Mm Ss"
std::string formatTotalTime(const std::vector<spotify::TRACK>& trackList)
{
	uint64_t totalMs = 0;
	for (std::vector<spotify::TRACK>::const_iterator i = trackList.begin(); i != trackList.end(); ++i) {
		totalMs += i->duration;
	}

	const uint64_t totalSeconds = totalMs / 1000;

	return std::to_string(totalSeconds / 3600) + "h " +
		std::to_string((totalSeconds / 60) % 60) + "m " +
		std::to_string(totalSeconds % 60) + "s";
}

STM_ERROR searchConsole(spotify& s, spotify::PLAYLIST& out)
{
	for (;;) {
		logger::prompt("Enter playlist search term: ");
		std::string term;
		STM_ERROR err = console::readLine(term);
		if (err != STM_OK) {
			return err;
		}

		std::vector<spotify::PLAYLIST> playlists;
		if (s.returnAllPlaylists(term, playlists) != STM_OK) {
			logger::error("Search failed");
			continue;
		}

		if (playlists.empty()) {
			logger::error("No results");
			continue;
		}

		logger::info("Results: ");
		for (size_t i = 0; i < playlists.size(); i++) {
			logger::print("[", i + 1, "] ", playlists[i].playlistName, " by ", playlists[i].owner);
		}

		logger::prompt("Select playlist number (\"Q\" to search again): ");
		err = console::readLine(term);
		if (err != STM_OK) {
			return err;
		}

		if (term == "Q" || term == "q") {
			continue;
		}

		const uint64_t userIndex = std::strtoull(term.c_str(), nullptr, 10);
		if (userIndex < 1 || userIndex > playlists.size()) {
			logger::error("Invalid value");
			continue;
		}

		out = playlists[userIndex - 1];

		return STM_OK;
	}
}

// Ask for a playlist until a valid ID, spotify:playlist: URI or open.spotify.com link is entered
STM_ERROR promptPlaylistId(std::string& out)
{
	out.clear();
	for (;;) {
		logger::prompt("Enter playlist ID or link: ");
		std::string input;
		const STM_ERROR err = console::readLine(input);
		if (err != STM_OK) {
			return err;
		}

		if (spotify::parsePlaylistId(input, out) == STM_OK) {
			return STM_OK;
		}

		logger::error("Not a playlist ID or link. Paste an ID like 37i9dQZF1DXcBWIGoYBM5M, or a link like "
			"https://open.spotify.com/playlist/37i9dQZF1DXcBWIGoYBM5M");
	}
}

bool sleepUnlessInterrupted(uint32_t ms)
{
	const uint32_t slice = 100;
	uint32_t slept = 0;
	while (slept < ms) {
		if (interrupt::requested()) {
			return false;
		}

		const uint32_t step = std::min(slice, ms - slept);
		sleepMs(step);
		slept += step;
	}

	return !interrupt::requested();
}

bool displayTrackProgress(uint32_t durationMs, spotify& s)
{
	const std::unique_lock<std::mutex> apiLock = s.holdApi();

	const uint32_t seconds = durationMs / 1000;
	ProgressBar pb(seconds, 40);
	for (uint32_t i = 0; i < seconds; i++) {
		++pb;
		pb.display();
		if (!sleepUnlessInterrupted(1000)) {
			logger::raw("\n");

			return false;
		}
	}

	if (!sleepUnlessInterrupted(durationMs % 1000)) {
		logger::raw("\n");

		return false;
	}

	pb.done();

	return true;
}

const char* const partialSuffix = ".part";

// The finished file for a track: "<artist> - <title>.<ext>" in the playlist folder
std::filesystem::path trackFilePath(const std::filesystem::path& playlistDir, const spotify::TRACK& track, OutputFormat format)
{
	return playlistDir /
		shared::utf8ToPath(shared::sanitizeFilename(track.artistName + " - " + track.trackName) + outputFormatExtension(format));
}

std::filesystem::path partialPath(const std::filesystem::path& file)
{
	std::filesystem::path part = file;
	part += partialSuffix;

	return part;
}

void deletePartialFile(const std::filesystem::path& part)
{
	std::error_code ec;
	if (std::filesystem::remove(part, ec)) {
		logger::info("Deleted partial recording: ", shared::pathToUtf8(part));
	}
	else if (ec) {
		logger::warn("Could not delete partial recording ", shared::pathToUtf8(part), ": ", ec.message());
	}
}

void removeLeftoverPartials(const std::filesystem::path& dir)
{
	std::vector<std::filesystem::path> leftovers;
	std::error_code ec;
	std::filesystem::directory_iterator it(dir, ec);
	const std::filesystem::directory_iterator end;
	while (!ec && it != end) {
		if (it->path().extension() == partialSuffix) {
			leftovers.push_back(it->path());
		}

		it.increment(ec);
	}

	for (std::vector<std::filesystem::path>::const_iterator i = leftovers.begin(); i != leftovers.end(); ++i) {
		deletePartialFile(*i);
	}
}

// True if the track has a finished file in any supported format, so switching outputFormat
// between runs keeps building on the tracks already recorded
bool isTrackRecorded(const std::filesystem::path& dir, const spotify::TRACK& track)
{
	for (size_t f = 0; f < allOutputFormatCount; f++) {
		std::error_code ec;
		if (std::filesystem::is_regular_file(trackFilePath(dir, track, allOutputFormats[f]), ec)) {
			return true;
		}
	}

	return false;
}

// Fills `recorded` with one flag per track: true if that track already has a finished file in `dir`
void findRecordedTracks(const std::filesystem::path& dir, const std::vector<spotify::TRACK>& tracks,
	std::vector<bool>& recorded)
{
	recorded.assign(tracks.size(), false);
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec)) {
		return;
	}

	for (size_t i = 0; i < tracks.size(); i++) {
		recorded[i] = isTrackRecorded(dir, tracks[i]);
	}
}

STM_ERROR recordTrack(spotify& spot, const spotify::TRACK& track, const std::filesystem::path& playlistDir,
	PaDeviceIndex audioDevice, const Config& cfg)
{
	const std::filesystem::path file = trackFilePath(playlistDir, track, cfg.outputFormat);
	const std::filesystem::path part = partialPath(file);
	const interrupt::deferGuard defer;

	audioRecorder recorder(part, audioDevice, TrackTags{ track.artistName, track.trackName, track.album, track.year },
		cfg.outputFormat, cfg.encoderSettings);
	STM_ERROR err = recorder.start();
	if (err != STM_OK) {
		logger::error("Failed to start recording: ", shared::pathToUtf8(file));
		deletePartialFile(part);

		return err;
	}

	err = spot.cmdResumePlaybackTrack(track.id);
	if (err != STM_OK) {
		logger::error("Failed to resume playback");
		recorder.close();
		deletePartialFile(part);

		return err;
	}

	const bool completed = displayTrackProgress(track.duration, spot);

	// Close the file before pausing: the pause request can take a while when it has to be retried,
	// and nothing played after the track ends should land in the recording
	logger::info(completed ? "Gracefully closing current stream" : "Stopping the recording");
	err = recorder.close();

	const STM_ERROR pauseErr = spot.cmdPausePlayback();
	if (pauseErr != STM_OK) {
		logger::error("Failed to pause playback");
	}

	if (!completed) {
		deletePartialFile(part);

		return STM_ERR_INTERRUPTED;
	}

	if (err != STM_OK) {
		logger::error("Failed to finalize: ", shared::pathToUtf8(file));
		deletePartialFile(part);

		return err;
	}

	std::error_code ec;
	std::filesystem::rename(part, file, ec);
	if (ec) {
		logger::error("Failed to rename ", shared::pathToUtf8(part), " to ", shared::pathToUtf8(file), ": ", ec.message());

		return STM_ERR_IO;
	}

	return pauseErr;
}

// Tracks at or after `offset` that still need recording: all of them, or with skipRecorded only those
// without a finished file. `recorded` gets one flag per track in `trackList`.
void collectPendingTracks(const std::filesystem::path& dir, const std::vector<spotify::TRACK>& trackList,
	size_t offset, bool skipRecorded, std::vector<bool>& recorded, std::vector<spotify::TRACK>& pending)
{
	recorded.assign(trackList.size(), false);
	if (skipRecorded) {
		findRecordedTracks(dir, trackList, recorded);
	}

	pending.clear();
	for (size_t i = offset; i < trackList.size(); i++) {
		if (!recorded[i]) {
			pending.push_back(trackList[i]);
		}
	}
}

// Record each track in order. With skipRecorded, a track whose file appeared since the list was made
// (the same artist/title listed twice) is skipped.
STM_ERROR recordTrackList(spotify& spot, const std::vector<spotify::TRACK>& tracks, bool skipRecorded,
	const std::filesystem::path& playlistDir, PaDeviceIndex audioDevice, const Config& cfg)
{
	for (size_t i = 0; i < tracks.size(); i++) {
		const spotify::TRACK& track = tracks[i];
		if (skipRecorded && isTrackRecorded(playlistDir, track)) {
			logger::info("Skipping duplicate: ", track.artistName, " - ", track.trackName);
			continue;
		}

		logger::info("Track ", i + 1, "/", tracks.size(), " Title: ", track.trackName,
			" Artist: ", track.artistName, " (", track.album, ")");
		logger::info("Track Length: ", formatTrackLength(track.duration));

		// Give the audio device / Spotify client time to settle between tracks
		sleepMs(cfg.trackDelayMs);

		const STM_ERROR err = recordTrack(spot, track, playlistDir, audioDevice, cfg);
		if (err != STM_OK) {
			return err;
		}
	}

	return STM_OK;
}

// Check whether the playlist changed since `snapshotId` and record any tracks added to it, repeating
// until a check finds nothing new (tracks can be added while the new ones are recording).
// `snapshotId` is updated to the version that was last listed.
STM_ERROR recordAddedTracks(spotify& spot, const std::string& playlistId, std::string& snapshotId,
	const std::filesystem::path& playlistDir, PaDeviceIndex audioDevice, const Config& cfg)
{
	for (;;) {
		spotify::PLAYLIST detail;
		STM_ERROR err = spot.getPlaylistDetails(playlistId, detail);
		if (err != STM_OK) {
			logger::error("Failed to check the playlist for added tracks");

			return err;
		}

		if (!detail.snapshotId.empty() && detail.snapshotId == snapshotId) {
			logger::debug("Playlist unchanged (snapshot ", snapshotId, ")");

			return STM_OK;
		}

		logger::info("Playlist was changed; listing its tracks again");
		err = spot.enumTracksPlaylist(playlistId, detail.numOfTracks);
		if (err != STM_OK) {
			logger::error("Failed to enum playlist");

			return err;
		}

		snapshotId = detail.snapshotId;

		std::vector<bool> recorded;
		std::vector<spotify::TRACK> added;
		collectPendingTracks(playlistDir, spot.getTrackList(), cfg.playlistOffset, true, recorded, added);
		if (added.empty()) {
			logger::info("No new tracks to record (", spot.getTrackList().size(), " tracks, all recorded)");

			return STM_OK;
		}

		logger::info(added.size(), " new track", added.size() == 1 ? " was" : "s were", " added to the playlist:");
		for (std::vector<spotify::TRACK>::const_iterator i = added.begin(); i != added.end(); ++i) {
			logger::print("[new]   ", i->artistName, " - ", i->trackName, " (", i->album, ") ");
		}

		logger::info("Play time to record: ", formatTotalTime(added));

		// The Spotify Connect device can get a new ID if Spotify was restarted in the meantime
		err = spot.setPrimaryDevice(cfg.defaultSpotifyDevice);
		if (err != STM_OK) {
			return err;
		}

		err = recordTrackList(spot, added, true, playlistDir, audioDevice, cfg);
		if (err != STM_OK) {
			return err;
		}
	}
}

// Check the playlist every watchIntervalMinutes and record what was added, until Ctrl+C.
// A failed check (network down, Spotify not running) is logged and tried again at the next interval.
STM_ERROR watchPlaylist(spotify& spot, const std::string& playlistId, std::string& snapshotId,
	const std::filesystem::path& playlistDir, PaDeviceIndex audioDevice, const Config& cfg)
{
	const uint32_t intervalMs = cfg.watchIntervalMinutes * 60 * 1000;
	for (;;) {
		logger::info("Watching the playlist for new tracks; checking again in ", cfg.watchIntervalMinutes,
			cfg.watchIntervalMinutes == 1 ? " minute" : " minutes", " (Ctrl+C to stop)");
		if (!sleepUnlessInterrupted(intervalMs)) {
			return STM_ERR_INTERRUPTED;
		}

		const STM_ERROR err = recordAddedTracks(spot, playlistId, snapshotId, playlistDir, audioDevice, cfg);
		if (err == STM_ERR_INTERRUPTED) {
			return err;
		}

		if (err != STM_OK) {
			logger::warn("Check for new tracks failed (", stmErrorString(err), "); trying again at the next interval");
		}
	}
}

STM_ERROR loadConfig(std::filesystem::path& configPath, Config& cfg)
{
	STM_ERROR err = findConfigFile(configPath);
	if (err != STM_OK) {
		return err;
	}

	logger::info("Parsing config: ", shared::pathToUtf8(configPath));
	err = processIni(configPath, cfg);
	if (err != STM_OK) {
		logger::error("Failed to parse config: ", shared::pathToUtf8(configPath));

		return err;
	}

	logger::setLevel(cfg.logLevel);
	logger::setTimestamps(cfg.logTimestamps);

	return STM_OK;
}

STM_ERROR prepareSpotifyLogin(const Config& cfg, const std::filesystem::path& configPath, std::string& savedRefreshToken)
{
	if (!oauth::isValueSet(cfg.clientId)) {
		logger::error("Set clientId in ", shared::pathToUtf8(configPath));

		return STM_ERR_CONFIG;
	}

	return loadRefreshToken(cfg, configPath, savedRefreshToken);
}

STM_ERROR authenticate(spotify& spot, const Config& cfg, const std::filesystem::path& configPath, bool haveRefreshToken)
{
	setTokenSaver(spot, cfg, configPath);

	STM_ERROR err = STM_OK;
	if (!haveRefreshToken) {
		logger::info("No saved refresh token; starting Spotify login");
		err = browserLogin(spot, cfg);
		if (err != STM_OK) {
			return err;
		}
	}

	logger::info("Attempting authentication using refresh token");
	err = spot.startAccessTokenRefresh();
	if (err == STM_ERR_AUTH && haveRefreshToken) {
		logger::warn("Saved refresh token no longer works; starting Spotify login");
		err = browserLogin(spot, cfg);
		if (err != STM_OK) {
			return err;
		}

		err = spot.startAccessTokenRefresh();
	}

	if (err != STM_OK) {
		logger::error("Failed to obtain access token from refresh token");

		return err;
	}

	return STM_OK;
}

STM_ERROR printAudioDevices(const Config& cfg)
{
	streamReader portAudio;
	STM_ERROR err = portAudio.init();
	if (err != STM_OK) {
		return err;
	}

	std::vector<streamReader::INPUT_DEVICE> devices;
	err = portAudio.listInputDevices(devices);
	if (err != STM_OK) {
		return err;
	}

	logger::print("");
	logger::print("Audio input devices (use part of a name for defaultAudioDevice):");
	if (devices.empty()) {
		logger::print("    none found");
	}

	// The first match is the one recording would use, same as streamReader::findDevice()
	bool matched = false;
	for (std::vector<streamReader::INPUT_DEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		const bool selected = !matched && streamReader::nameMatches(i->name, cfg.defaultAudioDevice);
		matched = matched || selected;
		logger::print("  [", i->index, "] ", i->name, "  (", i->hostApi, ", ", i->maxInputChannels, " ch, ",
			static_cast<long>(i->defaultSampleRate), " Hz)", selected ? "   <- selected by defaultAudioDevice" : "");
	}

	if (!matched) {
		logger::print("  defaultAudioDevice=", cfg.defaultAudioDevice, " matches none of these");
	}

	return STM_OK;
}

// test
STM_ERROR printSpotifyDevices(const Config& cfg, const std::filesystem::path& configPath)
{
	std::string savedRefreshToken;
	STM_ERROR err = prepareSpotifyLogin(cfg, configPath, savedRefreshToken);
	if (err != STM_OK) {
		return err;
	}

	spotify spot{ cfg.clientId, savedRefreshToken, cfg.accessTokenRefresh };
	err = authenticate(spot, cfg, configPath, !savedRefreshToken.empty());
	if (err != STM_OK) {
		return err;
	}

	std::vector<spotify::SDEVICE> devices;
	err = spot.getDeviceList(devices);
	if (err != STM_OK) {
		logger::error("Failed to get the Spotify device list");

		return err;
	}

	logger::print("");
	logger::print("Spotify Connect devices (use the exact name for defaultSpotifyDevice):");
	if (devices.empty()) {
		logger::print("    none online. Open Spotify on the PC that should play, then run this again");
	}

	bool matched = false;
	for (std::vector<spotify::SDEVICE>::const_iterator i = devices.begin(); i != devices.end(); ++i) {
		const bool selected = i->name == cfg.defaultSpotifyDevice;
		matched = matched || selected;
		logger::print("    ", i->name, "  (", i->type, i->isActive ? ", playing now" : "", ")",
			selected ? "   <- selected by defaultSpotifyDevice" : "");
	}

	if (!matched && !devices.empty()) {
		logger::print("  defaultSpotifyDevice=", cfg.defaultSpotifyDevice, " matches none of these (names are case-sensitive)");
	}

	return STM_OK;
}

STM_ERROR listDevices()
{
	std::filesystem::path configPath;
	Config cfg;
	STM_ERROR err = loadConfig(configPath, cfg);
	if (err != STM_OK) {
		return err;
	}

	err = printAudioDevices(cfg);
	if (err != STM_OK) {
		return err;
	}

	return printSpotifyDevices(cfg, configPath);
}

STM_ERROR run()
{
	std::filesystem::path configPath;
	Config cfg;
	STM_ERROR err = loadConfig(configPath, cfg);
	if (err != STM_OK) {
		return err;
	}

	std::string savedRefreshToken;
	err = prepareSpotifyLogin(cfg, configPath, savedRefreshToken);
	if (err != STM_OK) {
		return err;
	}

	spotify spot{ cfg.clientId, savedRefreshToken, cfg.accessTokenRefresh };
	err = authenticate(spot, cfg, configPath, !savedRefreshToken.empty());
	if (err != STM_OK) {
		return err;
	}

	std::string playlistName, owner, playlistId;
	switch (cfg.mode) {
	case Mode::Static:
		playlistName = cfg.playlist;
		owner = cfg.author;
		break;

	case Mode::Search: {
		spotify::PLAYLIST selected;
		err = searchConsole(spot, selected);
		if (err != STM_OK) {
			return err;
		}

		playlistName = selected.playlistName;
		owner = selected.owner;
		logger::info("Selecting: ", playlistName, " by ", owner);
		break;
	}

	case Mode::IdOnly:
		err = promptPlaylistId(playlistId);
		if (err != STM_OK) {
			return err;
		}

		break;
	}

	if (cfg.mode != Mode::IdOnly) {
		err = spot.searchPlaylist(playlistName, owner);
		if (err != STM_OK) {
			logger::error("Failed to find playlist: ", playlistName);

			return err;
		}

		playlistId = spot.getTargetPlaylistId();
	}

	logger::info("Enumerating tracks for playlist: ", playlistName);
	spotify::PLAYLIST playlistDetail;
	err = spot.getPlaylistDetails(playlistId, playlistDetail);
	if (err != STM_OK) {
		logger::error("Failed to get playlist details for ID: ", playlistId);

		return err;
	}

	if (cfg.mode == Mode::IdOnly) {
		playlistName = playlistDetail.playlistName;
		owner = playlistDetail.owner;
	}

	// The version of the playlist that was listed; later checks compare against it to spot added tracks
	std::string snapshotId = playlistDetail.snapshotId;

	err = spot.enumTracksPlaylist(playlistId, playlistDetail.numOfTracks);
	if (err != STM_OK) {
		logger::error("Failed to enum playlist");

		return err;
	}

	logger::info("Getting tracks for playlist: ", playlistName, ", by author: ", owner);
	const std::vector<spotify::TRACK>& trackList = spot.getTrackList();

	logger::info("Querying default device: ", cfg.defaultSpotifyDevice);
	err = spot.setPrimaryDevice(cfg.defaultSpotifyDevice);
	if (err != STM_OK) {
		return err;
	}

	if (trackList.empty()) {
		logger::error("Playlist has no playable tracks");

		return STM_ERR_NOT_FOUND;
	}

	if (cfg.playlistOffset >= trackList.size()) {
		logger::error("Playlist offset must be less than the track count");

		return STM_ERR_CONFIG;
	}

	logger::info("We have ", trackList.size(), " tracks available");
	if (cfg.playlistOffset > 0) {
		logger::info("Playlist offset: ", cfg.playlistOffset);
	}

	logger::info("Output format: ", outputFormatName(cfg.outputFormat));
	logger::info("Initializing PA for audio device: ", cfg.defaultAudioDevice);
	streamReader portAudio;
	err = portAudio.init();
	if (err != STM_OK) {
		return err;
	}

	logger::info("PortAudio successfully initialized");

	PaDeviceIndex audioDevice = paNoDevice;
	err = portAudio.findDevice(cfg.defaultAudioDevice, audioDevice);
	if (err != STM_OK) {
		logger::error("Failed to find audio device: ", cfg.defaultAudioDevice);

		return err;
	}

	const PaDeviceInfo* audioInfo = Pa_GetDeviceInfo(audioDevice);
	logger::info("Using device: ", audioInfo->name);
	logger::info("Default device sample rate: ", audioInfo->defaultSampleRate);

	const std::filesystem::path playlistDir = cfg.outputDirectory /
		shared::utf8ToPath(shared::sanitizeFilename(playlistName + " - " + owner));

	// With resume on (and no offset), every track that already has a finished file is skipped and
	// every missing one is recorded, so tracks added to the playlist since the last run are picked up
	// wherever they were inserted
	const bool skipRecorded = cfg.playlistOffset == 0 && cfg.resume;
	std::vector<bool> recorded;
	std::vector<spotify::TRACK> toRecord;
	collectPendingTracks(playlistDir, trackList, cfg.playlistOffset, skipRecorded, recorded, toRecord);

	const size_t alreadyRecorded = trackList.size() - cfg.playlistOffset - toRecord.size();
	if (skipRecorded && alreadyRecorded > 0) {
		if (toRecord.empty()) {
			logger::info("All ", trackList.size(), " tracks are already recorded in ", shared::pathToUtf8(playlistDir));
		}
		else {
			logger::info(alreadyRecorded, " of ", trackList.size(), " tracks are already recorded; ",
				toRecord.size(), " new or missing tracks will be recorded");
		}
	}
	else if (cfg.playlistOffset == 0 && !cfg.resume && cfg.cleanPlaylistFolder) {
		// Only when resume is off: with resume on, existing recordings are never deleted
		err = shared::removeDirectoryRecursive(playlistDir);
		if (err == STM_OK) {
			logger::info("Deleted previous recordings in: ", shared::pathToUtf8(playlistDir));
		}
		else if (err != STM_ERR_NOT_FOUND) {
			logger::error("Failed to delete old playlist folder: ", shared::pathToUtf8(playlistDir));

			return err;
		}
	}

	logger::info("Creating directory: ", shared::pathToUtf8(playlistDir));
	err = shared::createDirectory(playlistDir);
	if (err != STM_OK) {
		logger::error("Failed to create directory: ", shared::pathToUtf8(playlistDir));

		return err;
	}

	removeLeftoverPartials(playlistDir);

	for (size_t i = 0; i < trackList.size(); i++) {
		const char* status = "        ";
		if (i < cfg.playlistOffset) {
			status = "[skip]  ";
		}
		else if (recorded[i]) {
			status = "[have]  ";
		}
		else if (skipRecorded && alreadyRecorded > 0) {
			status = "[new]   ";
		}

		logger::print(status, trackList[i].artistName, " - ", trackList[i].trackName, " (", trackList[i].album, ") ");
	}

	logger::info("Total playlist play time: ", formatTotalTime(trackList));
	if (toRecord.size() != trackList.size()) {
		logger::info("Play time to record: ", formatTotalTime(toRecord));
	}

	sleepMs(2000);

	err = recordTrackList(spot, toRecord, skipRecorded, playlistDir, audioDevice, cfg);
	if (err != STM_OK) {
		return err;
	}

	// Recording a playlist takes as long as playing it, so tracks may have been added in the meantime
	if (!toRecord.empty()) {
		err = recordAddedTracks(spot, playlistId, snapshotId, playlistDir, audioDevice, cfg);
		if (err != STM_OK) {
			return err;
		}
	}

	if (cfg.watchIntervalMinutes > 0) {
		return watchPlaylist(spot, playlistId, snapshotId, playlistDir, audioDevice, cfg);
	}

	logger::info("All operations done, closing PA");

	return STM_OK;
}

}

int main(int argc, char** argv)
{
	// Not fatal: without the handler, recording still works and Ctrl+C just ends the app at once
	if (interrupt::install() != STM_OK) {
		logger::info("Continuing without Ctrl+C cleanup");
	}

	console::initUtf8();

	commandLine args;
	if (args.parse(argc, argv) != STM_OK) {
		commandLine::printUsage();
		console::restore();

		return 1;
	}

	STM_ERROR err = STM_OK;
	switch (args.getCommand()) {
	case commandLine::Command::Help:
		commandLine::printUsage();
		console::restore();

		return 0;
	case commandLine::Command::ListDevices:
		err = listDevices();
		break;
	case commandLine::Command::Record:
	default:
		err = run();
		break;
	}

	console::restore();
	if (err == STM_ERR_INTERRUPTED) {
		logger::info("Stopped by Ctrl+C. Finished tracks are kept; the unfinished one was deleted");

		return 130;
	}

	if (err != STM_OK) {
		logger::error("Exiting with error: ", stmErrorString(err), " (", static_cast<int>(err), ")");

		return 1;
	}

	return 0;
}
