#include "assetbridge/core/asset_converter.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::vector<unsigned char>;
using V3 = std::array<double, 3>;
using V2 = std::array<double, 2>;

void check(bool ok, std::string_view message) {
    if (!ok) throw std::runtime_error(std::string(message));
}

std::uint32_t read_le(const Bytes& bytes, std::size_t offset, std::size_t count) {
    check(count <= 4 && offset <= bytes.size() && count <= bytes.size() - offset,
          "GLB read outside file");
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < count; ++i) {
        value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8 * i);
    }
    return value;
}

void write_le(Bytes& bytes, std::size_t offset, std::size_t count, std::uint32_t value) {
    (void)read_le(bytes, offset, count);
    for (std::size_t i = 0; i < count; ++i) {
        bytes[offset + i] = static_cast<unsigned char>((value >> (8 * i)) & 0xffu);
    }
}

struct Accessor {
    std::size_t start, stride, width, count;
    std::size_t at(std::size_t index, std::size_t component = 0) const {
        check(index < count, "vertex index outside accessor");
        return start + index * stride + component * width;
    }
};
struct Layout { Accessor position, uv, normal, indices; };

// Deliberately fixture-sized: indexed triangles, one GLB buffer, float attributes.
Layout layout(const Bytes& b) {
    check(b.size() >= 28 && read_le(b, 0, 4) == 0x46546c67 &&
        read_le(b, 4, 4) == 2 && read_le(b, 8, 4) == b.size(), "bad GLB header");
    const auto json_size = static_cast<std::size_t>(read_le(b, 12, 4));
    check(json_size <= b.size() - 28 && read_le(b, 16, 4) == 0x4e4f534a, "bad JSON chunk");
    const auto json_end = 20 + json_size;
    const auto bin = json_end + 8;
    check(read_le(b, json_end, 4) == b.size()-bin &&
        read_le(b, json_end+4, 4) == 0x004e4942, "bad BIN chunk");
    const auto j = Json::parse(b.data()+20, b.data()+json_end);
    const auto& meshes = j.at("meshes");
    check(meshes.size() == 1 && meshes.at(0).at("primitives").size() == 1,
          "expected one fixture primitive");
    const auto& p = meshes.at(0).at("primitives").at(0);
    check(p.value("mode", 4) == 4, "fixture is not triangles");
    for (const auto& node : j.at("nodes")) {
        check(!node.contains("matrix") && !node.contains("translation") &&
              !node.contains("rotation") && !node.contains("scale"), "unexpected node transform");
    }
    const auto& buffers = j.at("buffers");
    check(buffers.size() == 1 && !buffers.at(0).contains("uri"), "expected embedded buffer");
    const auto bin_size = buffers.at(0).at("byteLength").get<std::size_t>();
    check(bin_size <= b.size() - bin, "declared buffer outside BIN");
    const auto make = [&](const Json& id, std::string_view type, std::size_t components,
                          bool index) -> Accessor {
        const auto& a = j.at("accessors").at(id.get<std::size_t>());
        const auto& v = j.at("bufferViews").at(a.at("bufferView").get<std::size_t>());
        const auto ct = a.at("componentType").get<unsigned>();
        check(a.at("type").get<std::string>() == type && !a.contains("sparse") &&
            !a.value("normalized", false) && v.at("buffer") == 0, "unexpected accessor");
        check(index ? (ct == 5121 || ct == 5123 || ct == 5125) : (ct == 5126),
              "unexpected component type");
        const std::size_t width = ct == 5121 ? 1 : ct == 5123 ? 2 : 4;
        const auto elem = width * components;
        const auto stride = v.value("byteStride", elem);
        const auto vo = v.value("byteOffset", std::size_t{0});
        const auto ao = a.value("byteOffset", std::size_t{0});
        const auto len = v.at("byteLength").get<std::size_t>();
        const auto count = a.at("count").get<std::size_t>();
        check(vo <= bin_size && len <= bin_size-vo && ao <= len &&
              elem <= len-ao && stride >= elem && count > 0 &&
              count-1 <= (len-ao-elem)/stride, "accessor outside view");
        return {bin+vo+ao, stride, width, count};
    };
    const auto& a = p.at("attributes");
    const Layout result{make(a.at("POSITION"), "VEC3", 3, false),
        make(a.at("TEXCOORD_0"), "VEC2", 2, false), make(a.at("NORMAL"), "VEC3", 3, false),
        make(p.at("indices"), "SCALAR", 1, true)};
    check(result.indices.count == 6 && result.position.count == result.uv.count &&
          result.position.count == result.normal.count, "wrong fixture item counts");
    return result;
}

template<std::size_t N>
std::array<double, N> floats(const Bytes& b, const Accessor& a, std::size_t index) {
    std::array<double, N> v{};
    for (std::size_t k = 0; k < N; ++k) {
        v[k] = std::bit_cast<float>(read_le(b, a.at(index, k), 4));
    }
    return v;
}
template<std::size_t N>
bool near(const std::array<double, N>& a, const std::array<double, N>& b) {
    for (std::size_t k = 0; k < N; ++k) {
        if (!std::isfinite(a[k]) || std::abs(a[k]-b[k]) > 1e-6) return false;
    }
    return true;
}
struct Corner { V3 position; V2 uv; V3 normal; };
using Tri = std::array<Corner, 3>;
constexpr V3 flat{0,0,1}, angled{0.6,0,0.8};
constexpr std::array expected{
    Tri{Corner{{0,0,0},{.10,.80},flat}, Corner{{2,0,0},{.75,.85},flat},
        Corner{{.25,1,0},{.20,.35},flat}},
    Tri{Corner{{2,0,0},{.55,.65},angled}, Corner{{2.5,1.25,0},{.90,.22},flat},
        Corner{{.25,1,0},{.40,.10},angled}},
};
enum Difference : unsigned { geometry = 1, uv = 2, normal = 4 };
unsigned compare(const Bytes& b, const Layout& l) {
    std::array<Tri, 2> actual{};
    for (std::size_t i = 0; i < 6; ++i) {
        const auto id = read_le(b, l.indices.at(i), l.indices.width);
        actual[i/3][i%3] = {floats<3>(b,l.position,id), floats<2>(b,l.uv,id),
                            floats<3>(b,l.normal,id)};
    }
    unsigned errors = 0;
    std::array<bool, 2> used{};
    for (const auto& e : expected) {
        bool found = false;
        for (std::size_t face = 0; face < actual.size() && !found; ++face) {
            if (used[face]) continue;
            for (std::size_t rotation = 0; rotation < 3; ++rotation) {
                const auto& t = actual[face];
                if (!near(t[rotation].position,e[0].position) ||
                    !near(t[(rotation+1)%3].position,e[1].position) ||
                    !near(t[(rotation+2)%3].position,e[2].position)) continue;
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto& c = t[(rotation+k)%3];
                    if (!near(c.uv,e[k].uv)) errors |= uv;
                    if (!near(c.normal,e[k].normal)) errors |= normal;
                }
                used[face] = found = true;
                break;
            }
        }
        if (!found) errors |= geometry;
    }
    return errors;
}

struct Scratch {
    fs::path path;
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(path, ignored); // Only the freshly created, private test directory.
    }
};
}

int wmain(int argc, wchar_t* argv[]) {
    try {
        check(argc == 3, "usage: test <OBJ fixture> <build directory>");
        const auto unique = L"uv-normal-" + std::to_wstring(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const auto work = fs::path(argv[2]) / unique;
        check(fs::create_directory(work), "could not create a fresh test output directory");
        const Scratch cleanup{work};
        const auto report = assetbridge::AssetConverter{}.convert(
            argv[1], assetbridge::FormatId::glb2, work);
        check(static_cast<bool>(report), report.error_message);
        const auto file = std::find_if(report.output_files.begin(), report.output_files.end(),
            [](const fs::path& p) { return p.extension() == L".glb"; });
        check(file != report.output_files.end(), "converter did not produce GLB");
        std::ifstream in(*file, std::ios::binary);
        check(static_cast<bool>(in), "could not read exported GLB");
        const Bytes original{std::istreambuf_iterator<char>(in), {}};
        const auto l = layout(original);
        check(compare(original,l) == 0, "actual export differs: inspect position, UV or normal");
        std::array<std::uint32_t,6> ids{};
        for (std::size_t i = 0; i < ids.size(); ++i) {
            ids[i] = read_le(original,l.indices.at(i),l.indices.width);
        }
        auto altered = original;
        constexpr std::array<std::size_t,6> order{3,4,5,1,2,0};
        for (std::size_t i = 0; i < order.size(); ++i) {
            write_le(altered,l.indices.at(i),l.indices.width,ids[order[i]]);
        }
        check(compare(altered,l) == 0, "harmless face/corner reorder rejected");
        altered = original;
        for (std::size_t k = 0; k < 2; ++k) {
            const auto a = l.uv.at(ids[0],k), b = l.uv.at(ids[1],k);
            write_le(altered,a,4,read_le(original,b,4));
            write_le(altered,b,4,read_le(original,a,4));
        }
        check(compare(altered,l) == uv, "UV-only change was not isolated");
        altered = original;
        constexpr std::array tilt{0.0f,0.6f,0.8f};
        for (std::size_t k = 0; k < tilt.size(); ++k) {
            write_le(altered,l.normal.at(ids[0],k),4,std::bit_cast<std::uint32_t>(tilt[k]));
        }
        check(compare(altered,l) == normal, "normal-only change was not isolated");
        altered = original;
        write_le(altered,l.indices.at(1),l.indices.width,ids[2]);
        write_le(altered,l.indices.at(2),l.indices.width,ids[1]);
        check(compare(altered,l) == geometry, "reversed winding was not detected");
        std::cout << "Two-face UV and normal fidelity, reordering and three controls passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
