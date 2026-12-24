#pragma once

#include <string>
#include <string_view>

namespace nova {

// UTF-16 (Windows API) <-> UTF-8 (engine-wide string encoding).
std::string WideToUtf8(std::wstring_view wide);
std::wstring Utf8ToWide(std::string_view utf8);

} // namespace nova
