// https://github.com/prakhar1989/progress-cpp
#pragma once

#include <chrono>
#include <string>

#include "logger.h"

class ProgressBar {
private:
	unsigned int ticks = 0;

	const unsigned int total_ticks;
	const unsigned int bar_width;
	const char complete_char = '=';
	const char incomplete_char = ' ';
	const std::chrono::steady_clock::time_point start_time = std::chrono::steady_clock::now();

public:
	ProgressBar(unsigned int total, unsigned int width, char complete, char incomplete) :
		total_ticks{ total }, bar_width{ width }, complete_char{ complete }, incomplete_char{ incomplete } {}

	ProgressBar(unsigned int total, unsigned int width) : total_ticks{ total }, bar_width{ width } {}

	unsigned int operator++()
	{
		return ++ticks;
	}

	void display() const
	{
		const float progress = total_ticks ? static_cast<float>(ticks) / total_ticks : 1.0f;
		const unsigned int pos = static_cast<unsigned int>(bar_width * progress);

		const std::chrono::milliseconds::rep elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::steady_clock::now() - start_time).count();

		std::string bar;
		bar.reserve(bar_width);
		for (unsigned int i = 0; i < bar_width; ++i) {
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
