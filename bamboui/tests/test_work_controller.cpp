#include <memory>

#include <catch2/catch_test_macros.hpp>

#include "controllers/work_controller.hpp"
#include "fake_api_client.hpp"

TEST_CASE("WorkController initializes snapshot for project", "[work][controller]") {
    auto fake_api = std::make_shared<cowriter::testing::FakeApiClient>();
    cowriter::WorkController controller(fake_api);
    cowriter::Project project;
    project.id = "project-1";
    const auto view_snapshot = controller.snapshot(project);
    REQUIRE(view_snapshot.project_id == "project-1");
    REQUIRE(!view_snapshot.dirty);
}
