/*
 * SystemInfo.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

/// Facts about the computer for telemetry. None of them identifies it
namespace SystemInfo
{
/// "windows", "macos", "linux", "android", "ios" or "other"
std::string osName();
/// e.g. "26.1", "ubuntu 24.04" or a Windows build number. Empty if unknown
std::string osVersion();
/// "arm64", "x64", "x86" or "other"
std::string architecture();
/// Whether another VCMI is in one of the folders where its installers put it
bool hasOtherVcmi();
}
