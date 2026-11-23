#pragma once

#include <string>

#include "errors.h"

// Startup parameters. Every option is listed in one table in commandLine.cpp, which drives both
// parsing and the --help text; to add an option, add a Command value and a row to that table.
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

	// Parse the program arguments (argv[0] is the program itself and is skipped).
	// --help wins over any other option. Returns STM_ERR_INVALID_ARG for an unknown option or
	// for two different commands, after logging which argument was wrong.
	STM_ERROR parse(int argc, const char* const* argv);

	Command getCommand() const;

	// Print the usage text built from the option table
	static void printUsage();

private:
	Command command;
};
