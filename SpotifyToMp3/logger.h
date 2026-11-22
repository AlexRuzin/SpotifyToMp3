#pragma once

#include <atomic>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>

namespace logger
{

enum class Level {
	Debug = 0,
	Info,
	Warn,
	Error,
	None	// disables all leveled output
};

namespace detail
{

struct State {
	std::mutex mutex;
	std::ostream* out = &std::cout;
	std::atomic<Level> level{ Level::Info };
	std::atomic<bool> timestamps{ false };
};

inline State& state()
{
	static State s;

	return s;
}

inline const char* prefix(Level level)
{
	switch (level) {
	case Level::Debug:
		return "[*] ";
	case Level::Info:
		return "[+] ";
	case Level::Warn:
		return "[-] ";
	case Level::Error:
		return "[!] ";
	default:
		return "";
	}
}

inline void appendTimestamp(std::ostringstream& ss)
{
	const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	std::tm local{};
#ifdef _WIN32
	localtime_s(&local, &now);
#else
	localtime_r(&now, &local);
#endif
	ss << std::put_time(&local, "%H:%M:%S") << ' ';
}

template <typename... Args>
std::string concat(Args&&... args)
{
	std::ostringstream ss;
	(ss << ... << std::forward<Args>(args));

	return ss.str();
}

inline void write(const std::string& text, bool newline)
{
	State& s = state();
	std::lock_guard<std::mutex> lock(s.mutex);
	*s.out << text;
	if (newline) {
		*s.out << '\n';
	}

	s.out->flush();
}

template <typename... Args>
void log(Level level, Args&&... args)
{
	State& s = state();
	if (level < s.level.load() || level == Level::None) {
		return;
	}

	std::ostringstream ss;
	if (s.timestamps.load()) {
		appendTimestamp(ss);
	}

	ss << prefix(level);
	(ss << ... << std::forward<Args>(args));
	write(ss.str(), true);
}

}

// --- Configuration ---

inline void setLevel(Level level)
{
	detail::state().level = level;
}

inline Level getLevel()
{
	return detail::state().level;
}

inline void setTimestamps(bool enabled)
{
	detail::state().timestamps = enabled;
}

// Redirect output (default std::cout). The stream must outlive all logging calls.
inline void setOutput(std::ostream& out)
{
	std::lock_guard<std::mutex> lock(detail::state().mutex);
	detail::state().out = &out;
}

// --- Leveled logging (prefixed, one line per call) ---

template <typename... Args>
void debug(Args&&... args)
{
	detail::log(Level::Debug, std::forward<Args>(args)...);
}

template <typename... Args>
void info(Args&&... args)
{
	detail::log(Level::Info, std::forward<Args>(args)...);
}

template <typename... Args>
void warn(Args&&... args)
{
	detail::log(Level::Warn, std::forward<Args>(args)...);
}

template <typename... Args>
void error(Args&&... args)
{
	detail::log(Level::Error, std::forward<Args>(args)...);
}

// --- Unleveled output (always shown) ---

// A plain line with no prefix, e.g. listings
template <typename... Args>
void print(Args&&... args)
{
	detail::write(detail::concat(std::forward<Args>(args)...), true);
}

// Text with no prefix and no trailing newline, e.g. progress bars using '\r'
template <typename... Args>
void raw(Args&&... args)
{
	detail::write(detail::concat(std::forward<Args>(args)...), false);
}

// An interactive prompt ("-> ..."), left on the same line for user input
template <typename... Args>
void prompt(Args&&... args)
{
	detail::write("-> " + detail::concat(std::forward<Args>(args)...), false);
}

}
