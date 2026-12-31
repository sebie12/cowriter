#pragma once

#include <string>
#include <string_view>

namespace cowriter::math {

// Rewrites LaTeX/OCR delimiters (\(..\), \\(..\\), \[..\], Pandoc $..$,
// bare-TeX table cells) into $$ math while leaving fenced and inline code alone.
std::string prepare_math(std::string_view markdown_content);

}  // namespace cowriter::math
