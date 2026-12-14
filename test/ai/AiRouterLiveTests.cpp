/*
 * AiRouterLiveTests.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#ifdef ENABLE_LIBCURL

#include "../../lib/ai/DecisionClients.h"
#include "../../lib/ai/DirectChatClients.h"
#include "../../lib/ai/LiteLlmClient.h"
#include "../../lib/network/HttpClient.h"

/// Checks against a real AI router and providers; costs a fraction of a cent. Skipped unless VCMI_AI_LIVE_TEST=1.
/// Reads VCMI_AI_ROUTER_URL, VCMI_AI_ROUTER_KEY, VCMI_AI_TEST_CHAT_MODEL (an opponent id such as
/// litellm:<model>, or openai:<model> straight to OpenAI with OPENAI_API_KEY) and VCMI_AI_TEST_DECISION_MODELS (comma separated; litellm-decisions:<model> ids go through
/// the router's /v1/decisions, openai-decisions:<model> and openrouter-decisions:<model> ids straight to the
/// provider with OPENAI_API_KEY / OPENROUTER_API_KEY) from the environment, e.g.:
///   set -a; source ai.env; set +a; VCMI_AI_LIVE_TEST=1 ./vcmitest --gtest_filter='AiRouterLiveTest.*'
namespace
{
std::string env(const char * name)
{
	const char * value = std::getenv(name);
	return value ? value : "";
}

#define REQUIRE_LIVE_ROUTER() \
	do { \
		if(env("VCMI_AI_LIVE_TEST") != "1") GTEST_SKIP() << "set VCMI_AI_LIVE_TEST=1 to call the real router"; \
		if(env("VCMI_AI_ROUTER_URL").empty()) GTEST_SKIP() << "VCMI_AI_ROUTER_URL not set"; \
	} while(false)
}

TEST(AiRouterLiveTest, routerListsModelsWithInfo)
{
	REQUIRE_LIVE_ROUTER();
	HttpClient http;
	AiRouter::LiteLlmClient client(http, env("VCMI_AI_ROUTER_URL"), env("VCMI_AI_ROUTER_KEY"));
	std::vector<AiRouter::ModelInfo> models;
	std::string error;
	ASSERT_TRUE(client.listModelInfo(models, error)) << error;
	EXPECT_FALSE(models.empty());
	size_t withTools = 0;
	for(const auto & model : models)
		withTools += model.supportsTools ? 1 : 0;
	EXPECT_GT(withTools, 0);
}

TEST(AiRouterLiveTest, chatModelCallsATool)
{
	if(env("VCMI_AI_LIVE_TEST") != "1")
		GTEST_SKIP() << "set VCMI_AI_LIVE_TEST=1 to call the real router";
	const std::string id = env("VCMI_AI_TEST_CHAT_MODEL");
	HttpClient http;
	std::unique_ptr<AiRouter::IChatClient> client;
	if(id.rfind("litellm:", 0) == 0 && !env("VCMI_AI_ROUTER_URL").empty())
		client = std::make_unique<AiRouter::LiteLlmClient>(http, env("VCMI_AI_ROUTER_URL"), env("VCMI_AI_ROUTER_KEY"));
	else if(id.rfind("openai:", 0) == 0 && !env("OPENAI_API_KEY").empty())
		client = std::make_unique<AiRouter::OpenAiChatClient>(http, "openai", env("VCMI_AI_OPENAI_BASE_URL"), env("OPENAI_API_KEY"));
	if(!client)
		GTEST_SKIP() << "VCMI_AI_TEST_CHAT_MODEL must be a litellm:<model> id with VCMI_AI_ROUTER_URL, or openai:<model> with OPENAI_API_KEY";

	AiRouter::ChatRequest request;
	request.model = id.substr(id.find(':') + 1);
	request.timeout = std::chrono::seconds(60);
	request.maxTokens = 2000;
	request.toolChoice = "required";
	request.effort = "low"; // with tools, as ModelAI sends it
	JsonNode message;
	message["role"].String() = "user";
	message["content"].String() = "Two actions are possible: build:t1:b11 (build a town hall) and end_turn. Pick the one that grows the economy.";
	request.messages.Vector().push_back(message);
	JsonNode tool;
	tool["type"].String() = "function";
	tool["function"]["name"].String() = "choose_option";
	tool["function"]["parameters"]["type"].String() = "object";
	tool["function"]["parameters"]["properties"]["option_id"]["type"].String() = "string";
	tool["function"]["parameters"]["properties"]["option_id"]["enum"].Vector() = {JsonNode("build:t1:b11"), JsonNode("end_turn")};
	tool["function"]["parameters"]["required"].Vector().emplace_back("option_id");
	request.tools.Vector().push_back(tool);

	// Two rounds: the second carries the first reply and its tool results, as a turn plan's replans do
	for(int round = 1; round <= 2; ++round)
	{
		AiRouter::ChatResponse response = client->chat(request);
		ASSERT_TRUE(response.ok) << "round " << round << ": " << response.error;
		ASSERT_FALSE(response.toolCalls.empty()) << "round " << round;
		EXPECT_EQ(response.toolCalls[0].name, "choose_option");
		const std::string choice = response.toolCalls[0].arguments["option_id"].String();
		EXPECT_TRUE(choice == "build:t1:b11" || choice == "end_turn") << choice;
		EXPECT_GT(response.usage.inputTokens, 0);
		EXPECT_GT(response.usage.costUsd, 0);
		std::cout << "live call " << round << ": " << id << " chose " << choice << ", " << response.usage.inputTokens << " in / "
			<< response.usage.outputTokens << " out tokens, $" << response.usage.costUsd
			<< (response.usage.costReported ? " (reported by the router)" : " (estimated)") << ", " << response.latency.count() << " ms" << std::endl;

		request.messages.Vector().push_back(response.message);
		for(const auto & call : response.toolCalls)
		{
			JsonNode result;
			result["role"].String() = "tool";
			result["tool_call_id"].String() = call.id;
			result["content"].String() = call.arguments["option_id"].String() == "end_turn" ? "the turn ended" : "the town hall is built";
			request.messages.Vector().push_back(result);
		}
		JsonNode next;
		next["role"].String() = "user";
		next["content"].String() = "Day 2. The same two actions are possible again. Pick one.";
		request.messages.Vector().push_back(next);
	}
}

TEST(AiRouterLiveTest, decisionModelsPickAnOption)
{
	if(env("VCMI_AI_LIVE_TEST") != "1")
		GTEST_SKIP() << "set VCMI_AI_LIVE_TEST=1 to call the real router";
	std::vector<std::string> ids;
	boost::split(ids, env("VCMI_AI_TEST_DECISION_MODELS"), boost::is_any_of(","));
	HttpClient http;
	int tested = 0;
	for(auto id : ids)
	{
		boost::algorithm::trim(id);
		const size_t colon = id.find(':');
		if(colon == std::string::npos)
			continue;
		const std::string router = id.substr(0, colon);
		std::unique_ptr<AiRouter::IDecisionClient> client;
		if(router == "litellm-decisions" && !env("VCMI_AI_ROUTER_URL").empty())
			client = std::make_unique<AiRouter::OpenAiDecisionsClient>(http, env("VCMI_AI_ROUTER_URL"), env("VCMI_AI_ROUTER_KEY"));
		else if(router == "openai-decisions" && !env("OPENAI_API_KEY").empty())
			client = std::make_unique<AiRouter::OpenAiDecisionsClient>(http, env("VCMI_AI_OPENAI_BASE_URL"), env("OPENAI_API_KEY"));
		else if(router == "openrouter-decisions" && !env("OPENROUTER_API_KEY").empty())
			client = std::make_unique<AiRouter::OpenRouterDecisionsClient>(http, env("VCMI_AI_OPENROUTER_BASE_URL"), env("OPENROUTER_API_KEY"));
		if(!client)
		{
			std::cout << "skipped " << id << ": no router URL or provider key for it" << std::endl;
			continue;
		}

		AiRouter::DecisionRequest request;
		request.model = id.substr(colon + 1);
		request.context = "You play a strategy game. Growing the economy early wins games.";
		request.state["day"].Integer() = 1;
		request.state["gold"].Integer() = 5000;
		request.question = "Which action should the player take now?";
		request.options = {{"build:t1:b11", "Build a town hall (more gold every day)"}, {"end_turn", "End the turn without doing anything"}};
		request.timeout = std::chrono::seconds(60);

		AiRouter::DecisionResponse response = client->decide(request);
		ASSERT_TRUE(response.ok) << id << ": " << response.error;
		EXPECT_TRUE(response.choice == "build:t1:b11" || response.choice == "end_turn") << response.choice;
		EXPECT_GT(response.usage.inputTokens, 0);
		std::cout << "live decision: " << id << " chose " << response.choice << " (confidence " << response.confidence << ", "
			<< response.scores.size() << " option scores), " << response.usage.inputTokens << " in / " << response.usage.outputTokens
			<< " out tokens, $" << response.usage.costUsd << (response.usage.costReported ? " (reported)" : " (estimated)") << ", "
			<< response.latency.count() << " ms" << std::endl;
		++tested;
	}
	if(tested == 0)
		GTEST_SKIP() << "no decision model in VCMI_AI_TEST_DECISION_MODELS has a router URL or provider key";
}

#endif
