#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace assetbridge::detail {

bool write_batch_report_file(
    const std::filesystem::path& output_root,
    std::string_view report_json,
    std::string& error_message);

} // namespace assetbridge::detail
