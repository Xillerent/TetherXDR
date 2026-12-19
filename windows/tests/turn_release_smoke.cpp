#include <juice/juice.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <thread>

using namespace std::chrono_literals;

struct Gathering {
    std::atomic<bool> done{false};
    std::atomic<bool> relay{false};
};

int main() {
    juice_server_credentials_t credentials{"local-test", "temporary-test", 1};
    juice_server_config_t config{};
    config.credentials = &credentials;
    config.credentials_count = 1;
    config.bind_address = "127.0.0.1";
    config.external_address = "127.0.0.1";
    config.max_allocations = 4;
    config.max_peers = 4;
    config.realm = "local-test";
    std::unique_ptr<juice_server_t, decltype(&juice_server_destroy)> server(
        juice_server_create(&config), juice_server_destroy);
    if (!server) {
        std::puts("TURN server creation failed");
        return 2;
    }

    juice_turn_server_t turn{};
    turn.host = "127.0.0.1";
    turn.port = juice_server_get_port(server.get());
    turn.username = credentials.username;
    turn.password = credentials.password;

    for (int iteration = 1; iteration <= 20; ++iteration) {
        Gathering observed;
        juice_config_t agentConfig{};
        agentConfig.concurrency_mode = JUICE_CONCURRENCY_MODE_POLL;
        agentConfig.turn_servers = &turn;
        agentConfig.turn_servers_count = 1;
        agentConfig.bind_address = "127.0.0.1";
        agentConfig.user_ptr = &observed;
        agentConfig.cb_candidate = [](juice_agent_t*, const char* candidate, void* data) {
            if (candidate && std::strstr(candidate, "typ relay"))
                static_cast<Gathering*>(data)->relay.store(true);
        };
        agentConfig.cb_gathering_done = [](juice_agent_t*, void* data) {
            static_cast<Gathering*>(data)->done.store(true);
        };
        std::unique_ptr<juice_agent_t, decltype(&juice_destroy)> agent(
            juice_create(&agentConfig), juice_destroy);
        if (!agent || juice_gather_candidates(agent.get()) != 0) {
            std::printf("Agent setup failed at iteration %d\n", iteration);
            return 2;
        }
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!observed.done.load() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(10ms);
        const bool done = observed.done.load();
        const bool relay = observed.relay.load();
        agent.reset();
        std::printf("iteration=%d relay=%d complete=%d\n", iteration, relay, done);
        if (!done || !relay) return 1;
        // Allow the local server to process the release before the next allocation.
        std::this_thread::sleep_for(60ms);
    }
    std::puts("20/20 TURN allocations released and reacquired");
    return 0;
}
