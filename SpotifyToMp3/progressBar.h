// https://github.com/prakhar1989/progress-cpp
#pragma once

#include <chrono>
#include <stdint.h>
#include <string>

#include "logger.h"

class ProgressBar {
private:
	uint32_t ticks = 0;

	const uint32_t total_ticks;
	const uint32_t bar_width;
	const char complete_char = '=';
	const char incomplete_char = ' ';
	const std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();

public:
	ProgressBar(uint32_t total, uint32_t width, char complete, char incomplete) :
		total_ticks{ total }, bar_width{ width }, complete_char{ complete }, incomplete_char{ incomplete } {}

	ProgressBar(uint32_t total, uint32_t width) : total_ticks{ total }, bar_width{ width } {}

	uint32_t operator++()
	{
		return ++ticks;
	}

	void display() const
	{
		const float progress = total_ticks ? static_cast<float>(ticks) / total_ticks : 1.0f;
		const uint32_t pos = static_cast<uint32_t>(bar_width * progress);

		const std::chrono::milliseconds::rep elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start_time).count();

		std::string bar;
		bar.reserve(bar_width);
		for (uint32_t i = 0; i < bar_width; ++i) {
			if (i < pos) {
				bar += complete_char;
			}
			else if (i == pos) {
				bar += '>';
			}
			else {
				bar += incomplete_char;
			}
		}

		logger::raw("[", bar, "] ", static_cast<int>(progress * 100.0f), "% ", elapsedMs / 1000.0, "s\r");
	}

	void done() const
	{
		display();
		logger::raw("\n");
	}
};
