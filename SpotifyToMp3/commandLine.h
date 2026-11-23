#pragma once

#include <string>

#include "errors.h"

class commandLine
{
public:
	// What the program should do this run
	enum class Command {
		Record,			// no option: record a playlist as configured in config.ini
		ListDevices,	// --list-devices
		Help			// --help, -h, /?
	};

	commandLine();
	STM_ERROR parse(int argc, const char* const* argv);

	Command getCommand() const;

	// Print the usage text built from the option table
	static void printUsage();

private:
	Command command;
};
