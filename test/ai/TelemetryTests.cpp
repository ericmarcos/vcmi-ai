/*
 * TelemetryTests.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#ifdef ENABLE_LIBCURL

#include "GameRecord.h"

#include "mock/TinyMapGameTest.h"

#include "../../lib/ai/AiConfig.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/network/NetworkInterface.h"
#include "../../lib/networkPacks/PacksForServer.h"
#include "../../lib/telemetry/Telemetry.h"

#include <boost/asio.hpp>

namespace
{
struct TelemetryFolder
{
	boost::filesystem::path path = boost::filesystem::current_path() / boost::filesystem::unique_path("vcmi-telemetry-%%%%-%%%%-%%%%");

	~TelemetryFolder()
	{
		boost::filesystem::remove_all(path);
	}

	/// Nothing listens at this address, as on a computer without a connection
	Telemetry::Options offline() const
	{
		Telemetry::Options options;
		options.folder = path;
		options.url = "http://127.0.0.1:1/v1/events";
		options.app = "client";
		return options;
	}

	std::string queued() const
	{
		std::vector<boost::filesystem::path> files(boost::filesystem::directory_iterator(path / "queue"), {});
		std::sort(files.begin(), files.end());
		std::stringstream text;
		for(const auto & file : files)
			text << std::ifstream(file.c_str()).rdbuf();
		return text.str();
	}

	std::vector<JsonNode> events() const
	{
		std::vector<JsonNode> result;
		std::istringstream lines(queued());
		for(std::string line; std::getline(lines, line);)
			result.emplace_back(line.data(), line.size(), "telemetry");
		return result;
	}
};

/// Accepts every event, as the real server does
class TelemetryServer : public IHttpRequestListener
{
	std::unique_ptr<INetworkHandler> network = INetworkHandler::createHandler();
	std::unique_ptr<IHttpServer> server = network->createServerHTTP(*this);
	std::thread thread;
	std::atomic<int> requests = 0;

public:
	uint16_t port;

	TelemetryServer()
	{
		boost::asio::io_context context;
		port = boost::asio::ip::tcp::acceptor(context, {boost::asio::ip::address_v4::loopback(), 0}).local_endpoint().port();
		server->start(port, true);
		thread = std::thread([this](){ network->run(); });
	}

	~TelemetryServer()
	{
		network->stop();
		thread.join();
	}

	HttpResponse onHttpRequest(const HttpRequest & request) override
	{
		EXPECT_EQ(request.method, "POST");
		++requests;
		return {};
	}

	bool waitForRequests(int count) const
	{
		for(int i = 0; i < 500 && requests < count; ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		return requests == count;
	}
};

JsonNode number(int value)
{
	JsonNode data;
	data["number"].Integer() = value;
	return data;
}
}

TEST(TelemetryTest, eventsWithoutAConnectionWaitForTheNextSession)
{
	TelemetryFolder folder;
	const auto start = std::chrono::steady_clock::now();
	{
		Telemetry first(folder.offline());
		EXPECT_TRUE(first.isFirstRun());
		first.record("open", number(1));
		first.record("game_start", number(2));
	}
	std::this_thread::sleep_for(std::chrono::milliseconds(5)); // files are ordered by the millisecond
	{
		Telemetry second(folder.offline());
		EXPECT_FALSE(second.isFirstRun());
		second.record("open", number(3));
	}
	EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(3)) << "closing the game waited for the network";

	const auto events = folder.events();
	ASSERT_EQ(events.size(), 3);
	for(int i = 0; i < 3; ++i)
	{
		EXPECT_EQ(events[i]["data"]["number"].Integer(), i + 1);
		EXPECT_EQ(events[i]["install"].String(), events[0]["install"].String());
		EXPECT_GT(events[i]["time"].Integer(), 1700000000000);
	}
	EXPECT_EQ(events[0]["session"].String(), events[1]["session"].String());
	EXPECT_NE(events[0]["session"].String(), events[2]["session"].String());
}

TEST(TelemetryTest, eventsAreSentWhileTheGameRunsAndWhenItCloses)
{
	TelemetryFolder folder;
	{
		Telemetry earlier(folder.offline());
		earlier.record("startup_error", number(1));
	}

	TelemetryServer server;
	auto options = folder.offline();
	options.url = "http://127.0.0.1:" + std::to_string(server.port) + "/v1/events";
	{
		Telemetry telemetry(options);
		EXPECT_TRUE(server.waitForRequests(1)) << "events of an earlier session";
	}
	{
		Telemetry telemetry(options);
		std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the thread finds an empty queue first
		telemetry.record("open", number(2));
		EXPECT_TRUE(server.waitForRequests(2)) << "the first event waits for no interval";
		telemetry.record("close", number(3));
	}
	EXPECT_TRUE(server.waitForRequests(3));
	EXPECT_TRUE(folder.events().empty());
}

TEST(TelemetryTest, fullQueueKeepsMainEventsBeforeTurnLogs)
{
	TelemetryFolder folder;
	auto options = folder.offline();
	options.maxQueueBytes = 5000;
	JsonNode turn;
	turn["log"].Vector().emplace_back(std::string(2000, 'x'));
	for(int i = 0; i < 6; ++i)
	{
		Telemetry telemetry(options);
		telemetry.record("open", number(i));
		telemetry.record("turn", turn);
	}
	const auto events = folder.events();
	EXPECT_EQ(std::count_if(events.begin(), events.end(), [](const JsonNode & e){ return e["type"].String() == "open"; }), 6);
	EXPECT_LE(folder.queued().size(), options.maxQueueBytes);
}

TEST(TelemetryTest, onlyAClearYesKeepsItOn)
{
	const auto value = [](const std::string & text)
	{
		const auto env = [&text](const std::string & name) -> std::optional<std::string>
		{
			return name == "VCMI_AI_TELEMETRY" ? std::make_optional(text) : std::nullopt;
		};
		return AiRouter::AiConfig::resolve({}, env, JsonNode(), {}).get("VCMI_AI_TELEMETRY");
	};
	EXPECT_EQ(value(""), "on"); // not set
	EXPECT_EQ(value("on"), "on");
	for(const std::string off : {"off", "OFF", "0", "false", "no", "of"})
		EXPECT_EQ(value(off), "off") << off;
}

class GameTelemetryTest : public TinyMapGameTest
{
protected:
	TelemetryFolder folder;
	TelemetryFolder records;

	void SetUp() override
	{
		TinyMapGameTest::SetUp();
		boost::filesystem::create_directory(records.path);
		AiRouter::AiConfig::setLogFolder(records.path);
		TinyH3M::TinyH3MBuilder builder(EMapFormat::SOD);
		builder.size(36, false).playerActive(PlayerColor(0));
		startWithMap(std::move(builder));
		Telemetry::setCurrent(std::make_shared<Telemetry>(folder.offline()));
	}

	void TearDown() override
	{
		Telemetry::stop();
		AiRouter::AiConfig::setLogFolder({});
		TinyMapGameTest::TearDown();
	}

	void request(GameRecord & record, CPackForServer & pack)
	{
		pack.player = PlayerColor(0);
		record.recordRequest(pack, *gameState(), true);
	}
};

TEST_F(GameTelemetryTest, turnLogHasTheMovesAndNoTextOfThePlayer)
{
	{
		GameRecord record;
		record.open(*gameState(), false, 1234);
		PlayerMessage chat("my name is Secret", ObjectInstanceID());
		request(record, chat);
		SetTownName town(ObjectInstanceID(5), "Secret town");
		request(record, town);
		record.recordSave("Saves/Secret save", *gameState());
		BuildStructure build(ObjectInstanceID(5), BuildingID::TAVERN);
		request(record, build);
	}
	Telemetry::stop();

	EXPECT_EQ(folder.queued().find("Secret"), std::string::npos);
	const auto events = folder.events();
	const auto turn = std::find_if(events.begin(), events.end(), [](const JsonNode & e){ return e["type"].String() == "turn"; });
	ASSERT_NE(turn, events.end());
	const auto & log = (*turn)["data"]["log"].Vector();
	ASSERT_EQ(log.size(), 5);
	EXPECT_EQ(log[0]["seed"].Integer(), 1234);
	EXPECT_TRUE(log[1]["pack"].isNull()) << "the serialized request holds the chat text too";
	EXPECT_TRUE(log[2]["pack"].isNull());
	EXPECT_FALSE(log[4]["pack"].String().empty());
}

TEST_F(GameTelemetryTest, gamesWithPeopleOnOtherComputersAreNotSent)
{
	{
		GameRecord record;
		record.open(*gameState(), false);
		record.disableTelemetry();
		BuildStructure build(ObjectInstanceID(5), BuildingID::TAVERN);
		request(record, build);
	}
	Telemetry::stop();
	EXPECT_EQ(folder.queued().find("BuildStructure"), std::string::npos);
}

#endif
