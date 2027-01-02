/*
 * SystemInfo.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "SystemInfo.h"

#include "../VCMIDirs.h"

#if defined(VCMI_WINDOWS)
#include <windows.h>
#elif defined(VCMI_MAC) || defined(VCMI_IOS)
#include <sys/sysctl.h>
#endif

namespace SystemInfo
{
std::string osName()
{
#if defined(VCMI_WINDOWS)
	return "windows";
#elif defined(VCMI_IOS)
	return "ios";
#elif defined(VCMI_MAC)
	return "macos";
#elif defined(VCMI_ANDROID)
	return "android";
#elif defined(__linux__)
	return "linux";
#else
	return "other";
#endif
}

std::string osVersion()
{
#if defined(VCMI_WINDOWS)
	std::array<char, 64> value = {};
	DWORD size = value.size() - 1;
	HKEY key = nullptr;
	if(RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &key) == ERROR_SUCCESS)
	{
		RegQueryValueExA(key, "CurrentBuildNumber", nullptr, nullptr, reinterpret_cast<LPBYTE>(value.data()), &size);
		RegCloseKey(key);
	}
	return value.data();
#elif defined(VCMI_MAC) || defined(VCMI_IOS)
	std::array<char, 64> value = {};
	size_t size = value.size() - 1;
	if(sysctlbyname("kern.osproductversion", value.data(), &size, nullptr, 0) != 0)
		return {};
	return value.data();
#elif defined(__linux__)
	std::ifstream file("/etc/os-release");
	std::string line;
	std::string id;
	std::string version;
	while(std::getline(file, line))
	{
		boost::algorithm::erase_all(line, "\"");
		if(boost::algorithm::starts_with(line, "ID="))
			id = line.substr(3);
		if(boost::algorithm::starts_with(line, "VERSION_ID="))
			version = line.substr(11);
	}
	return boost::algorithm::trim_copy(id + " " + version);
#else
	return {};
#endif
}

std::string architecture()
{
#if defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	return "x64";
#elif defined(__i386__) || defined(_M_IX86)
	return "x86";
#else
	return "other";
#endif
}

bool hasOtherVcmi()
{
	namespace bfs = boost::filesystem;
	std::vector<bfs::path> clients;
	// phones have no folders to look in
	[[maybe_unused]] const auto add = [&clients](const char * baseVariable, const bfs::path & path)
	{
		if(const char * base = std::getenv(baseVariable))
			clients.push_back(base / path);
	};
#if defined(VCMI_WINDOWS)
	for(const char * base : {"ProgramFiles", "ProgramFiles(x86)", "CommonProgramFiles", "LOCALAPPDATA", "APPDATA"})
		add(base, "VCMI/VCMI_client.exe");
	add("LOCALAPPDATA", "Programs/VCMI/VCMI_client.exe");
#elif defined(VCMI_MAC)
	clients.emplace_back("/Applications/VCMI.app/Contents/MacOS/vcmiclient");
	add("HOME", "Applications/VCMI.app/Contents/MacOS/vcmiclient");
#elif defined(__linux__) && !defined(VCMI_ANDROID)
	clients = {"/usr/games/vcmiclient", "/usr/bin/vcmiclient", "/usr/local/bin/vcmiclient", "/var/lib/flatpak/app/eu.vcmi.VCMI"};
	add("HOME", ".local/share/flatpak/app/eu.vcmi.VCMI");
#endif

	const auto own = VCMIDirs::get().clientPath();
	return std::any_of(clients.begin(), clients.end(), [&own](const bfs::path & client)
	{
		boost::system::error_code error;
		return bfs::exists(client, error) && !bfs::equivalent(client, own, error);
	});
}
}
