#include <catch2/catch_test_macros.hpp>

#include "core/custom_theme.hpp"
#include "core/prepare_math.hpp"

TEST_CASE("prepare_math and custom_theme headers compile", "[theme][math]") {
    REQUIRE(cowriter::math::prepare_math("hello") == "hello");
    REQUIRE(!cowriter::custom_theme::default_themes_dir().empty());
}
