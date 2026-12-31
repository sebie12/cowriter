#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/chat_controller.hpp"
#include "controllers/provider_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("ChatController and ProviderController initialize cleanly", "[chat][provider][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ChatController chat_controller(fake_api);
    cowriter::ProviderController provider_controller(fake_api);
    REQUIRE(!chat_controller.state_snapshot().streaming);
    REQUIRE(provider_controller.snapshot().connections.empty());
}
