#include "assetbridge/core/asset_converter.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;

void expect(bool valid, const char* why) {
    if (!valid) throw std::runtime_error(why);
}

std::uint32_t word(std::span<const unsigned char> data, std::size_t p) {
    expect(p <= data.size() && data.size() - p >= 4, "truncated GLB word");
    std::uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) result |= std::uint32_t(data[p + i]) << (i * 8U);
    return result;
}

struct Glb {
    Json doc;
    std::vector<unsigned char> bin;
};

Glb load(const fs::path& path) {
    const auto size = fs::file_size(path);
    expect(size >= 28 && size <= 1024 * 1024, "unexpected fixture size");
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> bytes(static_cast<std::size_t>(size));
    expect(bool(file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size))),
        "fixture read failed");
    expect(word(bytes, 0) == 0x46546c67 && word(bytes, 4) == 2 && word(bytes, 8) == size,
        "expected GLB v2 header");
    const std::size_t json_size = word(bytes, 12);
    expect(json_size <= bytes.size() - 28 && word(bytes, 16) == 0x4e4f534a, "invalid JSON chunk");
    expect(word(bytes, 24 + json_size) == 0x004e4942
        && word(bytes, 20 + json_size) == bytes.size() - 28 - json_size, "invalid BIN chunk");
    const auto json_end = bytes.begin() + 20 + static_cast<std::ptrdiff_t>(json_size);
    return {Json::parse(bytes.begin() + 20, json_end), {json_end + 8, bytes.end()}};
}

std::size_t index(const Json& j) {
    expect(j.is_number_unsigned() && j.get<std::uint64_t>() <= 1024 * 1024, "invalid fixture index");
    return j.get<std::size_t>();
}

Json& attribute(Json& doc, const char* key) {
    const auto& attributes = doc.at("meshes").at(0).at("primitives").at(0).at("attributes");
    return doc.at("accessors").at(index(attributes.at(key)));
}

bool bounds_match(const Json& doc, const Json& acc, std::span<const unsigned char> bin,
                  unsigned dimensions, bool required) {
    expect(!acc.contains("sparse") && acc.at("componentType") == 5126
        && acc.at("type") == (dimensions == 2 ? "VEC2" : "VEC3"), "unexpected accessor layout");
    const auto& view = doc.at("bufferViews").at(index(acc.at("bufferView")));
    expect(view.at("buffer") == 0, "expected embedded fixture buffer");
    const auto base = index(view.value("byteOffset", Json(0U)));
    const auto offset = index(acc.value("byteOffset", Json(0U)));
    const auto size = index(view.at("byteLength"));
    const auto stride = index(view.value("byteStride", Json(4U * dimensions)));
    const auto count = index(acc.at("count"));
    const auto width = std::size_t(4U * dimensions);
    expect(base <= bin.size() && size <= bin.size() - base && offset <= size
        && width <= size - offset && stride >= width && count != 0
        && count - 1 <= (size - offset - width) / stride, "accessor outside fixture view");
    std::array<float, 3> lo, hi;
    lo.fill(std::numeric_limits<float>::infinity());
    hi.fill(-std::numeric_limits<float>::infinity());
    for (std::size_t v = 0; v < count; ++v) {
        for (unsigned c = 0; c < dimensions; ++c) {
            const float x = std::bit_cast<float>(word(bin, base + offset + v * stride + 4U * c));
            expect(std::isfinite(x), "nonfinite fixture component");
            lo[c] = std::min(lo[c], x);
            hi[c] = std::max(hi[c], x);
        }
    }
    const auto matches = [&](const char* key, const auto& values) {
        if (!acc.contains(key)) return !required;
        const auto& bound = acc.at(key);
        if (!bound.is_array() || bound.size() != dimensions) return false;
        for (unsigned c = 0; c < dimensions; ++c) {
            if (!bound.at(c).is_number() || bound.at(c).get<float>() != values[c]) return false;
        }
        return true;
    };
    return matches("min", lo) && matches("max", hi);
}

Glb convert(const fs::path& input, const fs::path& output) {
    fs::create_directories(output);
    const auto report = assetbridge::AssetConverter{}.convert(input, assetbridge::FormatId::glb2, output);
    if (!report) throw std::runtime_error(report.error_message);
    std::cout << "Assimp " << report.assimp_version << '\n';
    for (const auto& file : report.output_files) {
        if (file.extension() == ".glb") return load(file);
    }
    throw std::runtime_error("no GLB emitted");
}
}

int main(int argc, char** argv) {
    try {
        expect(argc == 3, "expected fixture directory and output directory");
        const fs::path assets(argv[1]), output(argv[2]);
        auto positive = convert(assets / "bounds_positive.obj", output);
        auto seam = convert(assets / "bounds_seam.obj", output);
        expect(bounds_match(positive.doc, attribute(positive.doc, "POSITION"), positive.bin, 3, true),
            "positive POSITION bounds differ from BIN");
        expect(bounds_match(seam.doc, attribute(seam.doc, "POSITION"), seam.bin, 3, true),
            "seam POSITION bounds differ from BIN");
        expect(bounds_match(seam.doc, attribute(seam.doc, "NORMAL"), seam.bin, 3, false),
            "seam NORMAL bounds differ from BIN");
        expect(bounds_match(seam.doc, attribute(seam.doc, "TEXCOORD_0"), seam.bin, 2, false),
            "seam TEXCOORD_0 bounds differ from BIN");

        auto bad_json = positive.doc;
        auto& bad_position = attribute(bad_json, "POSITION");
        bad_position["min"] = {0, 0, 0};
        expect(!bounds_match(bad_json, bad_position, positive.bin, 3, true),
            "checker missed JSON-only minimum change");
        bad_position = attribute(positive.doc, "POSITION");
        bad_position["max"] = {0, 0, 0};
        expect(!bounds_match(bad_json, bad_position, positive.bin, 3, true),
            "checker missed JSON-only maximum change");
        bad_position = attribute(positive.doc, "POSITION");
        bad_position.erase("min");
        expect(!bounds_match(bad_json, bad_position, positive.bin, 3, true),
            "checker accepted missing required POSITION minimum");
        std::cout << "Two real exports passed; all three JSON-only negative controls rejected.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
