#include <catch2/catch_test_macros.hpp>

#include "controllers/latex_controller.hpp"

TEST_CASE("LatexController initializes empty workspace snapshot", "[latex][controller]") {
    cowriter::LatexController controller;
    const auto view_snapshot = controller.snapshot();
    REQUIRE(view_snapshot.tex_files.empty());
    REQUIRE(view_snapshot.sections.empty());
}
