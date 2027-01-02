/*
 * Telemetry.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../json/JsonNode.h"

/// Anonymous usage events of VCMI AI, see docs/ai/TELEMETRY.md for every field that is sent.
/// Off with VCMI_AI_TELEMETRY=off or DO_NOT_TRACK=1. Events go to a queue on disk, and a thread posts
/// them in order and deletes them once the server has accepted them, now or in a later session.
/// Nothing here waits for the disk or the network, except stop(), for at most a few seconds while online.
class DLL_LINKAGE Telemetry : boost::noncopyable
{
public:
	struct Options
	{
		boost::filesystem::path folder; ///< holds the installation id and the queue
		std::string url;
		std::string app; ///< "client" or "launcher"
		uint64_t maxQueueBytes = 64 * 1024 * 1024; ///< over this, the oldest turn logs are deleted first, then the oldest events
		std::chrono::milliseconds sendInterval{10000}; ///< shortest time between two requests
		std::chrono::milliseconds retryDelay{30000}; ///< after a failed request; doubles up to 10 minutes
	};

	explicit Telemetry(const Options & options);
	~Telemetry();

	/// Thread safe. `data` must not contain names, paths, or text written by a player
	void record(const std::string & type, const JsonNode & data);
	bool isFirstRun() const;

	/// Starts the telemetry of this process with an "open" event, unless it is turned off. Needs settings and the filesystem
	static void start(const std::string & app, JsonNode openData);
	/// Makes send() use this object until stop()
	static void setCurrent(std::shared_ptr<Telemetry> telemetry);
	/// Writes a "close" event with the duration of the session and ends the thread
	static void stop();
	/// Records an event if start() was called. A dedicated server never calls it, so it sends nothing
	static void send(const std::string & type, const JsonNode & data);
	static bool isRunning();

	/// Heroes III files that this installation can use: "complete", "roe", "demo" or "none"
	static std::string heroesData();

private:
	struct Impl;
	std::unique_ptr<Impl> impl;
};
