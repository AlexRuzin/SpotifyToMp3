#include "oauthLogin.h"

#include <cctype>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <system_error>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <shellapi.h>
#include <bcrypt.h>

#include "logger.h"
#include "shared.h"

#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Bcrypt.lib")

namespace {

const std::string authorizeUrl = "https://accounts.spotify.com/authorize";

const std::string scopes =
	"user-read-playback-state "
	"user-modify-playback-state "
	"user-read-currently-playing "
	"playlist-read-private "
	"playlist-read-collaborative";

// Max bytes read from a browser request (request line + headers)
constexpr size_t maxRequestBytes = 16384;

// How long to wait for a connected browser to send its request
constexpr DWORD clientReadTimeoutMs = 5000;

// After responding, how long to wait for the browser to close its side of the connection
constexpr unsigned int closeDrainTimeoutMs = 2000;

typedef std::map<std::string, std::string> QueryMap;

class WinsockSession
{
public:
	WinsockSession() :
		started(false)
	{
	}

	~WinsockSession()
	{
		if (started) {
			WSACleanup();
		}
	}

	WinsockSession(const WinsockSession&) = delete;
	WinsockSession& operator=(const WinsockSession&) = delete;

	STM_ERROR init()
	{
		WSADATA data;
		const int rc = WSAStartup(MAKEWORD(2, 2), &data);
		if (rc != 0) {
			logger::error("WSAStartup failed: ", rc);

			return STM_ERR_NETWORK;
		}

		started = true;

		return STM_OK;
	}

private:
	bool started;
};

class SocketGuard
{
public:
	explicit SocketGuard(SOCKET s) :
		sock(s)
	{
	}

	~SocketGuard()
	{
		if (sock != INVALID_SOCKET) {
			closesocket(sock);
		}
	}

	SocketGuard(const SocketGuard&) = delete;
	SocketGuard& operator=(const SocketGuard&) = delete;

	SOCKET get() const
	{
		return sock;
	}

private:
	SOCKET sock;
};

std::string trim(const std::string& s)
{
	size_t start = 0;
	while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
		start++;
	}

	size_t end = s.size();
	while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
		end--;
	}

	return s.substr(start, end - start);
}

std::string toLower(std::string s)
{
	for (std::string::iterator i = s.begin(); i != s.end(); ++i) {
		*i = static_cast<char>(std::tolower(static_cast<unsigned char>(*i)));
	}

	return s;
}

STM_ERROR randomState(std::string& out)
{
	unsigned char bytes[16];
	const NTSTATUS status = BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
	if (!BCRYPT_SUCCESS(status)) {
		logger::error("BCryptGenRandom failed: ", status);

		return STM_ERR_GENERIC;
	}

	static const char hexDigits[] = "0123456789abcdef";
	out.clear();
	for (size_t i = 0; i < sizeof(bytes); i++) {
		out += hexDigits[bytes[i] >> 4];
		out += hexDigits[bytes[i] & 0x0F];
	}

	return STM_OK;
}

STM_ERROR parseQuery(const std::string& query, QueryMap& out)
{
	out.clear();
	size_t pos = 0;
	while (pos <= query.size()) {
		size_t amp = query.find('&', pos);
		if (amp == std::string::npos) {
			amp = query.size();
		}

		const std::string pair = query.substr(pos, amp - pos);
		if (!pair.empty()) {
			const size_t eq = pair.find('=');
			std::string key;
			STM_ERROR err = shared::urlDecode(pair.substr(0, eq), key);
			if (err != STM_OK) {
				return err;
			}

			std::string value;
			if (eq != std::string::npos) {
				err = shared::urlDecode(pair.substr(eq + 1), value);
				if (err != STM_OK) {
					return err;
				}
			}

			out[key] = value;
		}

		pos = amp + 1;
	}

	return STM_OK;
}

std::string queryValue(const QueryMap& query, const std::string& key)
{
	const QueryMap::const_iterator it = query.find(key);

	return it != query.end() ? it->second : std::string();
}

std::string readRequestHead(SOCKET client)
{
	const DWORD timeout = clientReadTimeoutMs;
	setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

	std::string data;
	char buf[1024];
	while (data.size() < maxRequestBytes) {
		const int n = recv(client, buf, sizeof(buf), 0);
		if (n <= 0) {
			break;
		}

		data.append(buf, static_cast<size_t>(n));
		if (data.find("\r\n\r\n") != std::string::npos) {
			break;
		}
	}

	const size_t eol = data.find("\r\n");

	return eol != std::string::npos ? data.substr(0, eol) : std::string();
}

void shutdownGracefully(SOCKET client)
{
	shutdown(client, SD_SEND);

	const DWORD timeout = 250;
	setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));

	const std::chrono::steady_clock::time_point deadline =
		std::chrono::steady_clock::now() + std::chrono::milliseconds(closeDrainTimeoutMs);

	char buf[1024];
	while (std::chrono::steady_clock::now() < deadline) {
		const int n = recv(client, buf, sizeof(buf), 0);
		if (n == 0) {
			return;
		}

		if (n < 0 && WSAGetLastError() != WSAETIMEDOUT) {
			return;
		}
	}
}

void sendAll(SOCKET client, const std::string& data)
{
	size_t sent = 0;
	while (sent < data.size()) {
		const int n = send(client, data.data() + sent, static_cast<int>(data.size() - sent), 0);
		if (n <= 0) {
			return;
		}

		sent += static_cast<size_t>(n);
	}
}

void sendHtml(SOCKET client, const std::string& status, const std::string& message)
{
	const std::string body = "<!doctype html><html><head><meta charset=\"utf-8\"><title>SpotifyToMp3</title></head>"
		"<body style=\"font-family:sans-serif\"><h3>" + message + "</h3></body></html>";

	std::ostringstream response;
	response << "HTTP/1.1 " << status << "\r\n"
		<< "Content-Type: text/html; charset=utf-8\r\n"
		<< "Content-Length: " << body.size() << "\r\n"
		<< "Connection: close\r\n\r\n"
		<< body;

	sendAll(client, response.str());
	shutdownGracefully(client);
}

STM_ERROR waitForCallback(SOCKET listener, unsigned int timeoutSeconds, QueryMap& outQuery)
{
	const std::chrono::steady_clock::time_point deadline =
		std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);

	for (;;) {
		const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
		if (now >= deadline) {
			return STM_ERR_TIMEOUT;
		}

		const std::chrono::milliseconds remaining =
			std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);

		fd_set readSet;
		FD_ZERO(&readSet);
		FD_SET(listener, &readSet);

		timeval tv;
		tv.tv_sec = static_cast<long>(remaining.count() / 1000);
		tv.tv_usec = static_cast<long>((remaining.count() % 1000) * 1000);

		const int ready = select(0, &readSet, nullptr, nullptr, &tv);
		if (ready == SOCKET_ERROR) {
			logger::error("select() failed: ", WSAGetLastError());

			return STM_ERR_NETWORK;
		}

		if (ready == 0) {
			return STM_ERR_TIMEOUT;
		}

		SocketGuard client(accept(listener, nullptr, nullptr));
		if (client.get() == INVALID_SOCKET) {
			continue;
		}

		// "GET /callback?code=...&state=... HTTP/1.1"
		const std::string requestLine = readRequestHead(client.get());
		const size_t firstSpace = requestLine.find(' ');
		const size_t secondSpace = firstSpace == std::string::npos
			? std::string::npos : requestLine.find(' ', firstSpace + 1);
		if (secondSpace == std::string::npos) {
			continue;
		}

		const std::string target = requestLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
		const size_t question = target.find('?');
		const std::string path = target.substr(0, question);
		if (path != "/callback") {
			sendHtml(client.get(), "404 Not Found", "Not found");
			continue;
		}

		const std::string queryString = question == std::string::npos ? std::string() : target.substr(question + 1);
		const STM_ERROR err = parseQuery(queryString, outQuery);
		if (err != STM_OK) {
			sendHtml(client.get(), "400 Bad Request", "Could not read the login response.");

			return err;
		}

		if (!queryValue(outQuery, "error").empty()) {
			sendHtml(client.get(), "200 OK", "Login was cancelled or denied. You can close this tab.");
		}
		else {
			sendHtml(client.get(), "200 OK", "Login complete. You can close this tab and return to SpotifyToMp3.");
		}

		return STM_OK;
	}
}

}

bool oauth::isValueSet(const std::string& value)
{
	const std::string v = trim(value);

	return !v.empty() && v != "unknown" && v[0] != '<';
}

std::string oauth::redirectUri(unsigned short port)
{
	return "http://127.0.0.1:" + std::to_string(port) + "/callback";
}

STM_ERROR oauth::requestAuthorizationCode(const std::string& clientId, unsigned short port,
	unsigned int timeoutSeconds, std::string& outCode)
{
	outCode.clear();
	if (!isValueSet(clientId) || port == 0) {
		return STM_ERR_INVALID_ARG;
	}

	WinsockSession winsock;
	STM_ERROR err = winsock.init();
	if (err != STM_OK) {
		return err;
	}

	SocketGuard listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
	if (listener.get() == INVALID_SOCKET) {
		logger::error("Failed to create listener socket: ", WSAGetLastError());

		return STM_ERR_NETWORK;
	}

	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(listener.get(), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
		logger::error("Failed to listen on 127.0.0.1:", port, " (is the port already in use?): ", WSAGetLastError());

		return STM_ERR_NETWORK;
	}

	if (listen(listener.get(), SOMAXCONN) == SOCKET_ERROR) {
		logger::error("listen() failed: ", WSAGetLastError());

		return STM_ERR_NETWORK;
	}

	std::string state;
	err = randomState(state);
	if (err != STM_OK) {
		return err;
	}

	const std::string uri = redirectUri(port);
	std::string authParams;
	err = shared::buildQuery({
		{ "response_type", "code" },
		{ "client_id", clientId },
		{ "scope", scopes },
		{ "redirect_uri", uri },
		{ "state", state } }, authParams);
	if (err != STM_OK) {
		return err;
	}

	const std::string url = authorizeUrl + "?" + authParams;

	logger::info("Opening your browser to log in to Spotify");
	logger::info("If it does not open, browse to:");
	logger::print(url);

	const HINSTANCE shellResult = ShellExecuteA(nullptr, "open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	if (reinterpret_cast<INT_PTR>(shellResult) <= 32) {
		logger::warn("Could not open the browser automatically; open the URL above manually");
	}

	logger::info("Waiting up to ", timeoutSeconds, " seconds for the redirect to ", uri);

	QueryMap query;
	err = waitForCallback(listener.get(), timeoutSeconds, query);
	if (err == STM_ERR_TIMEOUT) {
		logger::error("Timed out waiting for the Spotify login");

		return err;
	}

	if (err != STM_OK) {
		return err;
	}

	const std::string loginError = queryValue(query, "error");
	if (!loginError.empty()) {
		logger::error("Spotify login failed: ", loginError);

		return STM_ERR_AUTH;
	}

	if (queryValue(query, "state") != state) {
		logger::error("Login response state mismatch; ignoring it");

		return STM_ERR_AUTH;
	}

	outCode = queryValue(query, "code");
	if (outCode.empty()) {
		logger::error("Login response did not contain an authorization code");

		return STM_ERR_AUTH;
	}

	return STM_OK;
}

STM_ERROR oauth::saveRefreshToken(const std::filesystem::path& configPath, const std::string& refreshToken)
{
	std::string content;
	{
		std::ifstream in(configPath, std::ios::binary);
		if (!in.is_open()) {
			logger::error("Failed to open config for writing the refresh token: ", shared::pathToUtf8(configPath));

			return STM_ERR_IO;
		}

		content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	// Keep the file's existing line endings
	const std::string eol = content.find("\r\n") != std::string::npos ? "\r\n" : "\n";
	const bool endsWithNewline = !content.empty() && content[content.size() - 1] == '\n';

	std::vector<std::string> lines;
	size_t pos = 0;
	while (pos < content.size()) {
		size_t nl = content.find('\n', pos);
		if (nl == std::string::npos) {
			nl = content.size();
		}

		std::string line = content.substr(pos, nl - pos);
		if (!line.empty() && line[line.size() - 1] == '\r') {
			line.erase(line.size() - 1);
		}

		lines.push_back(line);
		pos = nl + 1;
	}

	const std::string newLine = "refreshToken=" + refreshToken;
	std::string section;
	bool found = false;
	size_t apiHeader = std::string::npos;
	for (size_t i = 0; i < lines.size(); i++) {
		const std::string t = trim(lines[i]);
		if (!t.empty() && t[0] == '[') {
			const size_t close = t.find(']');
			section = toLower(trim(t.substr(1, close == std::string::npos ? std::string::npos : close - 1)));
			if (section == "api" && apiHeader == std::string::npos) {
				apiHeader = i;
			}

			continue;
		}

		if (section != "api" || t.empty() || t[0] == ';' || t[0] == '#') {
			continue;
		}

		const size_t eq = t.find('=');
		if (eq != std::string::npos && toLower(trim(t.substr(0, eq))) == "refreshtoken") {
			lines[i] = newLine;
			found = true;
		}
	}

	if (!found) {
		if (apiHeader != std::string::npos) {
			lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(apiHeader + 1), newLine);
		}
		else {
			lines.push_back("[api]");
			lines.push_back(newLine);
		}
	}

	std::string output;
	for (size_t i = 0; i < lines.size(); i++) {
		output += lines[i];
		if (i + 1 < lines.size() || endsWithNewline) {
			output += eol;
		}
	}

	std::filesystem::path tmpPath = configPath;
	tmpPath += ".tmp";
	{
		std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			logger::error("Failed to create temp file: ", shared::pathToUtf8(tmpPath));

			return STM_ERR_IO;
		}

		out << output;
		out.flush();
		if (!out.good()) {
			logger::error("Failed to write temp file: ", shared::pathToUtf8(tmpPath));
			out.close();
			std::error_code removeEc;
			std::filesystem::remove(tmpPath, removeEc);

			return STM_ERR_IO;
		}
	}

	std::error_code ec;
	std::filesystem::rename(tmpPath, configPath, ec);
	if (ec) {
		logger::error("Failed to replace config file: ", ec.message());
		std::error_code removeEc;
		std::filesystem::remove(tmpPath, removeEc);

		return STM_ERR_IO;
	}

	return STM_OK;
}
