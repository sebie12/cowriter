#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/project_modal_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("ProjectModalController opens and closes cleanly", "[project_modal][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::ProjectModalController controller(fake_api);
    REQUIRE(!controller.is_open());
    controller.open();
    REQUIRE(controller.is_open());
    controller.close();
    REQUIRE(!controller.is_open());
}
