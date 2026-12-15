#include "batch_report_file.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#include <windows.h>
#endif

#include <barrier>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>

namespace {

namespace fs = std::filesystem;
using assetbridge::detail::write_batch_report_file;

int require(bool condition, std::string_view what) {
    if (condition) return 0;
    std::cerr << "FAIL: " << what << '\n';
    return 1;
}

std::string read_contents(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

bool no_staging_area(const fs::path& root) {
    for (const auto& entry : fs::directory_iterator(root)) {
        if (entry.path().filename().native().starts_with(
                fs::path(".assetbridge-tmp-report-").native())) {
            return false;
        }
    }
    return true;
}

class TestArea {
public:
    TestArea() = default;
    TestArea(const TestArea&) = delete;
    TestArea& operator=(const TestArea&) = delete;

    ~TestArea() {
        if (!created_) return;
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }

    bool create(const fs::path& parent) {
        fs::create_directories(parent);
        const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = parent / ("run-" + std::to_string(ticks));
        created_ = fs::create_directory(path_);
        return created_;
    }

    [[nodiscard]] const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
    bool created_ = false;
};

int run(const fs::path& parent) {
    TestArea test_area;
    if (!test_area.create(parent)) return require(false, "reserve a new test output directory");
    const auto& base = test_area.path();
    const auto root = base / fs::path(u8"批量报告 output");
    const auto report = root / "batch-report.json";
    std::string error;
    int failures = 0;

    failures += require(write_batch_report_file(root, R"({"run":1})", error),
                        "create the first report under a Unicode output root");
    failures += require(read_contents(report) == "{\"run\":1}\n",
                        "first report contains exactly one complete payload");
    if (failures != 0) return failures;
    failures += require(no_staging_area(root), "no staging area after creation");

#ifdef _WIN32
    // Hold the old file open without FILE_SHARE_DELETE to make replacement fail.
    const HANDLE locked = CreateFileW(report.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    failures += require(locked != INVALID_HANDLE_VALUE, "open the Windows report lock");
    if (locked != INVALID_HANDLE_VALUE) {
        const bool replaced = write_batch_report_file(root, R"({"run":2})", error);
        CloseHandle(locked);
        failures += require(!replaced && error.starts_with("Could not commit"),
                            "a locked destination must fail at commit");
        failures += require(read_contents(report) == "{\"run\":1}\n",
                            "failed replacement preserves all old report bytes");
        failures += require(no_staging_area(root), "no staging area after a locked destination");
    }
#endif

    failures += require(write_batch_report_file(root, R"({"run":3})", error) && error.empty(),
                        "replace an existing report cleanly");
    failures += require(read_contents(report) == "{\"run\":3}\n",
                        "successful replacement installs exactly the new bytes");

    const auto directory_root = base / "directory-destination";
    const auto directory_destination = directory_root / "batch-report.json";
    fs::create_directories(directory_destination);
    failures += require(!write_batch_report_file(directory_root, R"({"run":4})", error)
                            && error.starts_with("Could not commit"),
                        "a directory at the report path must block the commit");
    failures += require(fs::is_directory(directory_destination),
                        "a failed commit may not delete an existing directory at the destination");
    failures += require(no_staging_area(directory_root), "no staging area after failed commit");

    const std::string first = "{\"run\":\"left\",\"data\":\"" + std::string(128 * 1024, 'a') + "\"}";
    const std::string second = "{\"run\":\"right\",\"data\":\"" + std::string(128 * 1024, 'b') + "\"}";
    std::barrier start(3);
    bool first_ok = false;
    bool second_ok = false;
    std::string first_error;
    std::string second_error;
    std::thread first_writer([&] {
        start.arrive_and_wait();
        first_ok = write_batch_report_file(root, first, first_error);
    });
    std::thread second_writer([&] {
        start.arrive_and_wait();
        second_ok = write_batch_report_file(root, second, second_error);
    });
    start.arrive_and_wait();
    first_writer.join();
    second_writer.join();

    const auto contents = read_contents(report);
    failures += require((first_ok && contents == first + '\n')
                            || (second_ok && contents == second + '\n'),
                        "concurrent writers publish one complete successful payload");
    failures += require((first_ok || first_error.starts_with("Could not commit"))
                            && (second_ok || second_error.starts_with("Could not commit")),
                        "independent staging must not collide; a commit may be blocked by the OS");
    failures += require(no_staging_area(root), "no staging area after concurrent writers");

    if (failures == 0) std::cout << "Batch report file tests passed.\n";
    return failures;
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2) {
        std::cerr << "Expected a disposable test output directory.\n";
        return 2;
    }
    try {
        return run(fs::path(argv[1])) == 0 ? 0 : 1;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
