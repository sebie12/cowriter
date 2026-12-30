#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/instructions_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("InstructionsController initializes snapshot from project", "[instructions][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::InstructionsController controller(fake_api);
    cowriter::Project project;
    project.id = "project-1";
    const auto view_snapshot = controller.snapshot(project);
    REQUIRE(view_snapshot.project_id == "project-1");
    REQUIRE(!controller.has_loaded_memories("project-1"));
}
