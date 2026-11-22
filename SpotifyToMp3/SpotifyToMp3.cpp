// https://gist.github.com/eruffaldi/86755065f4c777f01f972abf51890a6e

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <INIReader.h>

#include "errors.h"
#include "logger.h"
#include "shared.h"
#include "recordToMp3.h"
#include "streamReader.h"
#include "spotify.h"
#include "progressBar.h"

namespace {

const std::string configFilename = "..\\..\\config.ini";

enum class Mode {
	// Use ini to configure a static playlist
	Static,

	// Interactively select a playlist
	Search,

	// Specify a playlist ID
	IdOnly
};

struct Config {
	Mode mode = Mode::Search;

	std::string clientId;
	std::string clientSecret;
	std::string refreshToken;
	std::string defaultSpotifyDevice;

	std::string playlist;
	std::string author;
	unsigned int playlistOffset = 0;

	std::string defaultAudioDevice;

	unsigned int accessTokenRefresh = 0; // minutes
};

void sleepMs(unsigned int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

STM_ERROR processIni(const std::string& filename, Config& cfg)
{
	INIReader reader(filename);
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
	cfg.clientSecret = reader.Get(sec, "clientSecret", "unknown");
	cfg.refreshToken = reader.Get(sec, "refreshToken", "unknown");
	cfg.defaultSpotifyDevice = reader.Get(sec, "defaultSpotifyDevice", "unknown");
	cfg.playlist = reader.Get(sec, "playlistSearch", "unknown");
	cfg.author = reader.Get(sec, "playlistAuthor", "unknown");
	cfg.defaultAudioDevice = reader.Get(sec, "defaultAudioDevice", "unknown");
	cfg.playlistOffset = static_cast<unsigned int>(std::max(0L, reader.GetInteger(sec, "playlistTrackOffset", 0)));
	cfg.accessTokenRefresh = static_cast<unsigned int>(std::max(0L, reader.GetInteger(sec, "accessTokenRefresh", 0)));

	return STM_OK;
}

std::string pad2(long long v)
{
	return (v < 10 ? "0" : "") + std::to_string(v);
}

// "m:ss"
std::string formatTrackLength(unsigned int durationMs)
{
	const long long totalSeconds = durationMs / 1000;

	return std::to_string(totalSeconds / 60) + ":" + pad2(totalSeconds % 60);
}

// "Hh Mm Ss"
std::string formatTotalTime(const std::vector<spotify::TRACK>& trackList)
{
	unsigned long long totalMs = 0;
	for (std::vector<spotify::TRACK>::const_iterator i = trackList.begin(); i != trackList.end(); ++i) {
		totalMs += i->duration;
	}

	const unsigned long long totalSeconds = totalMs / 1000;

	return std::to_string(totalSeconds / 3600) + "h " +
		std::to_string((totalSeconds / 60) % 60) + "m " +
		std::to_string(totalSeconds % 60) + "s";
}

// Interactively search for a playlist and store the selection in `out`.
// Returns STM_ERR_INPUT if the console input is closed.
STM_ERROR searchConsole(spotify& s, spotify::PLAYLIST& out)
{
	for (;;) {
		logger::prompt("Enter playlist search term: ");
		std::string term;
		if (!std::getline(std::cin, term)) {
			return STM_ERR_INPUT;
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
		if (!std::getline(std::cin, term)) {
			return STM_ERR_INPUT;
		}

		if (term == "Q" || term == "q") {
			continue;
		}

		const unsigned long userIndex = std::strtoul(term.c_str(), nullptr, 10);
		if (userIndex < 1 || userIndex > playlists.size()) {
			logger::error("Invalid value");
			continue;
		}

		out = playlists[userIndex - 1];

		return STM_OK;
	}
}

// Block for the duration of the track while displaying progress.
// API calls (including token refresh) are held off until the track finishes.
void displayTrackProgress(unsigned int durationMs, spotify& s)
{
	const std::unique_lock<std::mutex> apiLock = s.holdApi();

	const unsigned int seconds = durationMs / 1000;
	ProgressBar pb(seconds, 40);
	for (unsigned int i = 0; i < seconds; i++) {
		++pb;
		pb.display();
		sleepMs(1000);
	}

	sleepMs(durationMs % 1000);
	pb.done();
}

STM_ERROR recordTrack(spotify& spot, const spotify::TRACK& track, const std::filesystem::path& playlistDir, PaDeviceIndex audioDevice)
{
	const std::filesystem::path file = playlistDir /
		(shared::sanitizeFilename(track.artistName + " - " + track.trackName) + ".mp3");

	recordToMp3 mp3(file.string(), audioDevice, Id3Tags{ track.artistName, track.trackName, track.album, track.year });
	STM_ERROR err = mp3.start();
	if (err != STM_OK) {
		logger::error("Failed to start recording: ", file.string());

		return err;
	}

	err = spot.cmdResumePlaybackTrack(track.id);
	if (err != STM_OK) {
		logger::error("Failed to resume playback");

		return err;
	}

	displayTrackProgress(track.duration, spot);

	err = spot.cmdPausePlayback();
	if (err != STM_OK) {
		logger::error("Failed to pause playback");

		return err;
	}

	logger::info("Gracefully closing current stream");
	mp3.close();

	return STM_OK;
}

void signalHandler(int /*signal*/)
{
	logger::info("Caught exit signal");
	std::_Exit(0);
}

STM_ERROR run()
{
	logger::info("Parsing config: ", configFilename);
	Config cfg;
	STM_ERROR err = processIni(configFilename, cfg);
	if (err != STM_OK) {
		logger::error("Failed to parse config: ", configFilename);

		return err;
	}

	logger::info("Attempting authentication using refresh token");
	spotify spot{ cfg.clientId, cfg.clientSecret, cfg.refreshToken, cfg.accessTokenRefresh };
	err = spot.startAccessTokenRefresh();
	if (err != STM_OK) {
		logger::error("Failed to obtain access token from refresh token");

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
		logger::prompt("Enter playlist ID: ");
		if (!std::getline(std::cin, playlistId)) {
			return STM_ERR_INPUT;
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

	const std::filesystem::path playlistDir = shared::sanitizeFilename(playlistName + " - " + owner);

	// Only start from scratch when not resuming from an offset
	if (cfg.playlistOffset == 0) {
		shared::removeDirectoryRecursive(playlistDir.string());
	}

	logger::info("Creating directory: ", playlistDir.string());
	err = shared::createDirectory(playlistDir.string());
	if (err != STM_OK) {
		logger::error("Failed to create directory: ", playlistDir.string());

		return err;
	}

	for (std::vector<spotify::TRACK>::const_iterator i = trackList.begin(); i != trackList.end(); ++i) {
		logger::print(i->artistName, " - ", i->trackName, " (", i->album, ") ");
	}

	logger::info("Total playlist play time: ", formatTotalTime(trackList));
	sleepMs(2000);

	for (size_t i = cfg.playlistOffset; i < trackList.size(); i++) {
		const spotify::TRACK& track = trackList[i];
		logger::info("Track ", i, "/", trackList.size(), " Title: ", track.trackName,
			" Artist: ", track.artistName, " (", track.album, ")");
		logger::info("Track Length: ", formatTrackLength(track.duration));

		// Give the audio device / Spotify client time to settle between tracks
		sleepMs(3000);

		err = recordTrack(spot, track, playlistDir, audioDevice);
		if (err != STM_OK) {
			return err;
		}
	}

	logger::info("All operations done, closing PA");

	return STM_OK;
}

}

int main()
{
	std::signal(SIGINT, signalHandler);
	std::signal(SIGABRT, signalHandler);

	const STM_ERROR err = run();
	if (err != STM_OK) {
		logger::error("Exiting with error: ", stmErrorString(err), " (", static_cast<int>(err), ")");

		return 1;
	}

	return 0;
}
