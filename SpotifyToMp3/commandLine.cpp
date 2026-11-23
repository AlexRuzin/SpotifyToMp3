#include "commandLine.h"

#include "logger.h"

namespace {

// One command-line option. `names` holds up to three spellings, unused ones are nullptr.
struct OPTION {
	const char* names[3];
	commandLine::Command command;
	const char* description;
};

const OPTION options[] = {
	{ { "--list-devices", nullptr, nullptr }, commandLine::Command::ListDevices,
		"List audio and Spotify devices for config.ini" },
	{ { "--help", "-h", "/?" }, commandLine::Command::Help,
		"Show this help" },
};

const size_t optionCount = sizeof(options) / sizeof(options[0]);
const size_t maxNames = sizeof(options[0].names) / sizeof(options[0].names[0]);

// Column where descriptions start in the usage text
const size_t descriptionColumn = 26;

// Find the option an argument names. Returns nullptr if there is none.
const OPTION* findOption(const std::string& arg)
{
	for (size_t i = 0; i < optionCount; i++) {
		for (size_t n = 0; n < maxNames; n++) {
			if (options[i].names[n] != nullptr && arg == options[i].names[n]) {
				return &options[i];
			}
		}
	}

	return nullptr;
}

}

commandLine::commandLine() :
	command(Command::Record)
{
}

STM_ERROR commandLine::parse(int argc, const char* const* argv)
{
	command = Command::Record;
	std::string chosenArg;
	for (int i = 1; i < argc; i++) {
		const std::string arg = argv[i] != nullptr ? argv[i] : "";
		const OPTION* option = findOption(arg);
		if (option == nullptr) {
			logger::error("Unknown option: ", arg);

			return STM_ERR_INVALID_ARG;
		}

		// --help always wins, so "--list-devices --help" just shows the help
		if (option->command == Command::Help || command == Command::Help) {
			command = Command::Help;
			continue;
		}

		if (command != Command::Record && command != option->command) {
			logger::error("Options ", chosenArg, " and ", arg, " cannot be used together");

			return STM_ERR_INVALID_ARG;
		}

		command = option->command;
		chosenArg = arg;
	}

	return STM_OK;
}

commandLine::Command commandLine::getCommand() const
{
	return command;
}

void commandLine::printUsage()
{
	logger::print("Usage: SpotifyToMp3.exe [option]");
	logger::print("");
	logger::print("  (no option)", std::string(descriptionColumn - 13, ' '), "Record a playlist, as configured in config.ini");
	for (size_t i = 0; i < optionCount; i++) {
		std::string names;
		for (size_t n = 0; n < maxNames; n++) {
			if (options[i].names[n] == nullptr) {
				continue;
			}

			if (!names.empty()) {
				names += ", ";
			}

			names += options[i].names[n];
		}

		const std::string label = "  " + names;
		const size_t pad = label.size() < descriptionColumn ? descriptionColumn - label.size() : 2;
		logger::print(label, std::string(pad, ' '), options[i].description);
	}
}
