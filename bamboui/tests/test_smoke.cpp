#include <catch2/catch_test_macros.hpp>

#include "core/api_client.hpp"
#include "core/app_state.hpp"
#include "core/theme.hpp"
#include "core/types.hpp"

TEST_CASE("resolve_api_base_url returns non-empty default", "[smoke]") {
    const auto url = cowriter::resolve_api_base_url();
    REQUIRE(!url.empty());
}

TEST_CASE("Palette dark and light modes have distinct backgrounds", "[smoke][theme]") {
    const auto dark = cowriter::Palette::dark_palette();
    const auto light = cowriter::Palette::light_palette();
    REQUIRE(dark.dark);
    REQUIRE(!light.dark);
    REQUIRE(dark.bg.rgb != light.bg.rgb);
}

TEST_CASE("ProviderModel::can_use_tools defaults true when capabilities omitted", "[smoke]") {
    cowriter::ProviderModel model;
    model.id = "gpt-4.1";
    REQUIRE(model.can_use_tools());
    model.capabilities = std::vector<std::string>{"vision"};
    REQUIRE(!model.can_use_tools());
    model.capabilities = std::vector<std::string>{"tools", "vision"};
    REQUIRE(model.can_use_tools());
}
