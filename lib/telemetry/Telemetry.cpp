/*
 * Telemetry.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "Telemetry.h"

#include "SystemInfo.h"

#include "../CConfigHandler.h"
#include "../CThreadHelper.h"
#include "../VCMIDirs.h"
#include "../ai/AiConfig.h"
#include "../filesystem/Filesystem.h"
#include "../network/HttpClient.h"
#include "../texts/TextOperations.h"
#include "../../Version.h"

#include <zlib.h>

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid_generators.hpp>

namespace
{
namespace bfs = boost::filesystem;
using Clock = std::chrono::steady_clock;

/// Requests are about this size, unless one event alone is larger
constexpr uint64_t BATCH_BYTES = 512 * 1024;
constexpr std::chrono::milliseconds REQUEST_TIMEOUT{20000};
constexpr std::chrono::milliseconds LAST_REQUEST_TIMEOUT{1500};
constexpr std::chrono::milliseconds MAX_RETRY_DELAY{600000};
const std::string TURN_EVENT = "turn";

std::mutex instanceMutex;
std::shared_ptr<Telemetry> instance;
Clock::time_point sessionStart;

std::shared_ptr<Telemetry> current()
{
	std::lock_guard lock(instanceMutex);
	return instance;
}

std::string newId()
{
	return boost::uuids::to_string(boost::uuids::random_generator()());
}

int64_t unixMilliseconds()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

bool trackingRefused()
{
	const char * value = std::getenv("DO_NOT_TRACK");
	return value && *value && std::string(value) != "0";
}

std::string readFile(const bfs::path & path)
{
	std::ifstream in(path.c_str(), std::ios::binary);
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
}

#ifdef ENABLE_LIBCURL

namespace
{
/// Turn logs shrink to less than a tenth, which matters on slow connections
std::string gzip(std::string text)
{
	z_stream stream = {};
	constexpr int gzipFormat = 15 + 16;
	if(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, gzipFormat, 8, Z_DEFAULT_STRATEGY) != Z_OK)
		throw std::runtime_error("cannot compress events");
	std::string result(deflateBound(&stream, text.size()), '\0');
	stream.next_in = reinterpret_cast<Bytef *>(text.data());
	stream.avail_in = text.size();
	stream.next_out = reinterpret_cast<Bytef *>(result.data());
	stream.avail_out = result.size();
	const bool complete = deflate(&stream, Z_FINISH) == Z_STREAM_END;
	result.resize(stream.total_out);
	deflateEnd(&stream);
	if(!complete)
		throw std::runtime_error("cannot compress events");
	return result;
}
}

struct Telemetry::Impl
{
	struct Event
	{
		std::string line;
		bool turnLog;
	};

	Options options;
	bfs::path queue;
	std::string install;
	std::string session = newId();
	bool firstRun = false;

	std::mutex mx;
	std::condition_variable wake;
	std::condition_variable done;
	std::vector<Event> pending;
	int64_t sequence = 0;
	bool stopping = false;
	bool finished = false;

	// only used by the thread
	int64_t filesWritten = 0;
	bool online = false;

	std::shared_ptr<HttpCancellation> cancellation = std::make_shared<HttpCancellation>();
	std::thread thread;

	explicit Impl(const Options & options)
		: options(options)
		, queue(options.folder / "queue")
	{
		bfs::create_directories(queue);
		const auto idFile = options.folder / "installation-id";
		install = boost::algorithm::trim_copy(readFile(idFile));
		if(install.size() != 36)
		{
			firstRun = true;
			install = newId();
			std::ofstream(idFile.c_str()) << install << '\n';
		}
		thread = std::thread([this]()
		{
			setThreadName("telemetry");
			run();
		});
	}

	~Impl()
	{
		{
			std::unique_lock lock(mx);
			stopping = true;
			wake.notify_all();
			done.wait_for(lock, 2 * LAST_REQUEST_TIMEOUT, [this](){ return finished; });
		}
		cancellation->cancel();
		thread.join();
	}

	void record(const std::string & type, const JsonNode & data)
	{
		JsonNode event;
		event["id"].String() = newId();
		event["type"].String() = type;
		event["time"].Integer() = unixMilliseconds();
		event["install"].String() = install;
		event["session"].String() = session;
		event["app"].String() = options.app;
		event["version"].String() = GameConstants::VCMI_VERSION;
		event["data"] = data;

		std::lock_guard lock(mx);
		event["seq"].Integer() = sequence++;
		std::string line = event.toCompactString();
		// one event per line; line breaks inside strings are escaped
		vstd::erase_if(line, [](char c){ return c == '\n' || c == '\r'; });
		pending.push_back({std::move(line), type == TURN_EVENT});
		wake.notify_all();
	}

	void run()
	{
		auto nextRequest = Clock::now();
		auto retryDelay = options.retryDelay;
		bool queued = true; // there may be events of earlier sessions
		while(true)
		{
			std::vector<Event> events;
			bool last = false;
			{
				std::unique_lock lock(mx);
				const auto ready = [this](){ return stopping || !pending.empty(); };
				if(queued)
					wake.wait_until(lock, nextRequest, ready);
				else
					wake.wait(lock, ready);
				events.swap(pending);
				last = stopping;
			}
			try
			{
				if(!events.empty())
				{
					write(events);
					queued = true;
				}
				queued = queued && !files().empty();
				if(queued && (last ? online : Clock::now() >= nextRequest))
				{
					queued = sendBatch(last ? LAST_REQUEST_TIMEOUT : REQUEST_TIMEOUT);
					retryDelay = online ? options.retryDelay : std::min(retryDelay * 2, MAX_RETRY_DELAY);
					nextRequest = Clock::now() + (online ? options.sendInterval : retryDelay);
				}
			}
			catch(const std::exception & e)
			{
				// telemetry must never stop the game: a full or read-only disk only loses events
				logGlobal->warn("Telemetry: %s", e.what());
				nextRequest = Clock::now() + MAX_RETRY_DELAY;
			}
			if(last)
				break;
		}
		std::lock_guard lock(mx);
		finished = true;
		done.notify_all();
	}

	/// Each call writes whole new files and renames them, so a crash or another process never leaves a part of an event
	void write(const std::vector<Event> & events)
	{
		for(const bool turnLogs : {false, true})
		{
			std::string text;
			for(const auto & event : events)
				if(event.turnLog == turnLogs)
					text += event.line + '\n';
			if(text.empty())
				continue;
			const std::string name = boost::str(boost::format("%013d-%s-%06d%s.jsonl") % unixMilliseconds() % session.substr(0, 8) % filesWritten++ % (turnLogs ? "-turn" : ""));
			const auto temporary = queue / (name + ".tmp");
			{
				std::ofstream out(temporary.c_str(), std::ios::binary);
				out << text;
				out.close();
				if(!out)
					throw std::runtime_error("cannot write to " + TextOperations::filesystemPathToUtf8(queue));
			}
			bfs::rename(temporary, queue / name);
		}
		limitQueue();
	}

	/// Oldest first
	std::vector<bfs::path> files() const
	{
		std::vector<bfs::path> result;
		for(const auto & entry : bfs::directory_iterator(queue))
			if(entry.path().extension() == ".jsonl")
				result.push_back(entry.path());
		std::sort(result.begin(), result.end());
		return result;
	}

	/// Another process may send and delete the same files at any time, so a missing file is not an error
	static uint64_t sizeOf(const bfs::path & file)
	{
		boost::system::error_code error;
		const auto size = bfs::file_size(file, error);
		return error ? 0 : size;
	}

	static void remove(const bfs::path & file)
	{
		boost::system::error_code error;
		bfs::remove(file, error);
	}

	void limitQueue() const
	{
		const auto all = files();
		uint64_t total = 0;
		for(const auto & file : all)
			total += sizeOf(file);
		for(const bool turnLogs : {true, false})
		{
			for(const auto & file : all)
			{
				if(total <= options.maxQueueBytes)
					return;
				if(boost::algorithm::ends_with(file.stem().string(), "-turn") != turnLogs)
					continue;
				total -= sizeOf(file);
				remove(file);
			}
		}
	}

	/// Posts the oldest events. Returns whether there are more to send
	bool sendBatch(std::chrono::milliseconds timeout)
	{
		const auto all = files();
		std::vector<bfs::path> batch;
		std::string body;
		for(const auto & file : all)
		{
			if(!batch.empty() && body.size() + sizeOf(file) > BATCH_BYTES)
				break;
			body += readFile(file);
			batch.push_back(file);
		}
		if(body.empty())
			return false;

		auto request = HttpClientRequest::postJson(options.url, gzip(std::move(body)));
		request.headers = {{"Content-Type", "application/x-ndjson"}, {"Content-Encoding", "gzip"}};
		request.timeout = timeout;
		request.cancellation = cancellation;
		const auto response = HttpClient().perform(request);
		online = response.ok();
		// the server will never accept these events, and they would block the later ones
		const bool refused = response.status == 400 || response.status == 413;
		if(refused)
			logGlobal->warn("Telemetry: events refused, %s", response.describeError());
		else if(!online)
			logGlobal->debug("Telemetry: events kept for later, %s", response.describeError());

		if(!online && !refused)
			return true;
		for(const auto & file : batch)
			remove(file);
		return batch.size() < all.size();
	}
};

#else

struct Telemetry::Impl
{
	bool firstRun = false;
	explicit Impl(const Options &) {}
	void record(const std::string &, const JsonNode &) {}
};

#endif

Telemetry::Telemetry(const Options & options)
	: impl(std::make_unique<Impl>(options))
{
}

Telemetry::~Telemetry() = default;

void Telemetry::record(const std::string & type, const JsonNode & data)
{
	impl->record(type, data);
}

bool Telemetry::isFirstRun() const
{
	return impl->firstRun;
}

void Telemetry::start(const std::string & app, JsonNode openData)
{
	const auto folder = VCMIDirs::get().userDataPath() / "telemetry";
	const auto config = AiRouter::AiConfig::load();
	try
	{
		if(config.get("VCMI_AI_TELEMETRY") == "off" || trackingRefused())
		{
			logGlobal->info("Telemetry is off");
			bfs::remove_all(folder); // events recorded before it was turned off
			return;
		}

		Options options;
		options.folder = folder;
		options.url = config.get("VCMI_AI_TELEMETRY_URL");
		options.app = app;
		auto telemetry = std::make_shared<Telemetry>(options);
		logGlobal->info("Anonymous usage data is sent to %s. Turn it off with VCMI_AI_TELEMETRY=off. Details: docs/ai/TELEMETRY.md", AiRouter::redactUrl(options.url));

		openData["first_run"].Bool() = telemetry->isFirstRun();
		openData["commit"].String() = GameConstants::GIT_SHA1;
		openData["os"].String() = SystemInfo::osName();
		openData["os_version"].String() = SystemInfo::osVersion();
		openData["arch"].String() = SystemInfo::architecture();
		openData["cpu_threads"].Integer() = std::thread::hardware_concurrency();
		openData["language"].String() = settings["general"]["language"].String();
		openData["heroes3"].String() = heroesData();
		openData["classic_vcmi"].Bool() = SystemInfo::hasOtherVcmi();
		for(const auto & [name, key] : std::map<std::string, std::string>{{"anthropic", "ANTHROPIC_API_KEY"}, {"openai", "OPENAI_API_KEY"}, {"openrouter", "OPENROUTER_API_KEY"}, {"router", "VCMI_AI_ROUTER_URL"}})
			openData["ai_access"][name].Bool() = config.isSet(key);
		telemetry->record("open", openData);
		setCurrent(std::move(telemetry));
	}
	catch(const std::exception & e)
	{
		logGlobal->warn("Telemetry: %s", e.what());
	}
}

void Telemetry::setCurrent(std::shared_ptr<Telemetry> telemetry)
{
	std::lock_guard lock(instanceMutex);
	instance = std::move(telemetry);
	sessionStart = Clock::now();
}

void Telemetry::stop()
{
	std::shared_ptr<Telemetry> telemetry;
	JsonNode data;
	{
		std::lock_guard lock(instanceMutex);
		telemetry.swap(instance);
		data["duration_s"].Integer() = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - sessionStart).count();
	}
	if(telemetry)
		telemetry->record("close", data);
}

void Telemetry::send(const std::string & type, const JsonNode & data)
{
	if(auto telemetry = current())
		telemetry->record(type, data);
}

bool Telemetry::isRunning()
{
	return current() != nullptr;
}

std::string Telemetry::heroesData()
{
	const auto exists = [](const std::string & name){ return CResourceHandler::get()->existsResource(ResourcePath(name)); };
	if(!exists("DATA/GENRLTXT.TXT"))
		return "none";
	if(exists("MAPS/H3DEMO.H3M"))
		return "demo";
	return exists("DATA/TENTCOLR.TXT") ? "complete" : "roe";
}
