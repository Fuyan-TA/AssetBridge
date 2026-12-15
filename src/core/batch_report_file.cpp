#include "batch_report_file.hpp"

#include <atomic>
#include <chrono>
#include <fstream>
#include <system_error>

namespace assetbridge::detail {
namespace {

class ReportStagingArea {
public:
    ReportStagingArea() = default;
    ReportStagingArea(const ReportStagingArea&) = delete;
    ReportStagingArea& operator=(const ReportStagingArea&) = delete;

    ~ReportStagingArea() {
        if (!owns_directory_) return;
        std::error_code ignored;
        std::filesystem::remove(file_, ignored);
        std::filesystem::remove(directory_, ignored);
    }

    bool create(const std::filesystem::path& root, std::error_code& error) {
        static std::atomic<unsigned long long> sequence {0};
        const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int attempt = 0; attempt < 128; ++attempt) {
            const auto id = sequence.fetch_add(1, std::memory_order_relaxed);
            directory_ = root / (".assetbridge-tmp-report-" + std::to_string(ticks)
                                  + "-" + std::to_string(id));
            file_ = directory_ / "report.tmp";
            if (std::filesystem::create_directory(directory_, error)) {
                owns_directory_ = true;
                return true;
            }
            if (error && error != std::errc::file_exists) return false;
        }
        error = std::make_error_code(std::errc::file_exists);
        return false;
    }

    [[nodiscard]] const std::filesystem::path& file() const noexcept { return file_; }

private:
    std::filesystem::path directory_;
    std::filesystem::path file_;
    bool owns_directory_ = false;
};

} // namespace

bool write_batch_report_file(
    const std::filesystem::path& output_root,
    std::string_view report_json,
    std::string& error_message) {
    error_message.clear();
    if (output_root.empty()) {
        error_message = "The batch output root is empty.";
        return false;
    }

    std::error_code error;
    std::filesystem::create_directories(output_root, error);
    if (error || !std::filesystem::is_directory(output_root, error)) {
        error_message = "Could not create the batch output root";
        if (error) error_message += ": " + error.message();
        error_message += '.';
        return false;
    }

    const auto final_path = output_root / "batch-report.json";
    ReportStagingArea staging;
    if (!staging.create(output_root, error)) {
        error_message = "Could not create a temporary batch report directory: " + error.message();
        return false;
    }
    {
        std::ofstream output(staging.file(), std::ios::binary | std::ios::trunc);
        if (!output) {
            error_message = "Could not open the temporary batch report.";
            return false;
        }
        output << report_json << '\n';
        output.close();
        if (!output) {
            error_message = "Could not finish writing the temporary batch report.";
            return false;
        }
    }

    // A same-volume rename replaces an existing report without deleting it first.
    std::filesystem::rename(staging.file(), final_path, error);
    if (error) {
        error_message = "Could not commit the batch report: " + error.message();
        return false;
    }
    return true;
}

} // namespace assetbridge::detail
