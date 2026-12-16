/*
===========================================================================

  Copyright (c) 2026 LandSandBoat Dev Teams

  This program is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  This program is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with this program.  If not, see http://www.gnu.org/licenses/

===========================================================================
*/

#include "launcher_mirror.h"

#include "common/logging.h"
#include "common/settings.h"

#include <openssl/evp.h>

#include <array>
#include <fmt/format.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <regex>
#include <vector>

namespace launcher_mirror
{

namespace
{

// "<length>-<byte sum>-<md5 word>": the length in decimal, the other two as 8 lower-case hex digits
const std::regex kObjectName(R"(^([0-9]{1,10})-([0-9a-f]{8})-([0-9a-f]{8})$)");

// One upload at a time is the normal case; this keeps two from interleaving pieces of one file.
std::mutex storeMutex;

auto objectsRoot() -> std::filesystem::path
{
    const auto filesRoot = std::filesystem::path(settings::get<std::string>("launcher.FILES_ROOT"));
    const auto dir       = std::filesystem::path(settings::get<std::string>("launcher.MIRROR_DIR")).relative_path();
    return filesRoot / dir / "objects";
}

// The object's length, or nothing when the name isn't one
auto parseName(const std::string& name) -> std::optional<std::uint64_t>
{
    std::smatch match;
    if (!std::regex_match(name, match, kObjectName))
    {
        return std::nullopt;
    }

    const auto length = std::stoull(match[1].str());
    if (length > kMaxObjectBytes)
    {
        return std::nullopt;
    }

    return length;
}

// Sharded by the md5 word's last two hex digits, so no folder holds tens of thousands of files
auto objectPath(const std::string& name) -> std::filesystem::path
{
    return objectsRoot() / name.substr(name.size() - 2) / name;
}

// PlayOnline's file signature (Crystal's FileSig): every byte added as a signed 8-bit value into a
// wrapping 32-bit sum, and the first four bytes of the MD5 read as a little-endian word.
auto signatureName(const std::filesystem::path& path) -> std::string
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return {};
    }

    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_md5(), nullptr) != 1)
    {
        return {};
    }

    std::vector<char> buffer(1024 * 1024);
    std::uint64_t     length = 0;
    std::uint32_t     sum    = 0;
    while (file)
    {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = file.gcount();
        if (count <= 0)
        {
            break;
        }

        for (std::streamsize i = 0; i < count; ++i)
        {
            sum += static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(buffer[i])));
        }
        if (EVP_DigestUpdate(ctx.get(), buffer.data(), static_cast<std::size_t>(count)) != 1)
        {
            return {};
        }
        length += static_cast<std::uint64_t>(count);
    }

    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int                               digestLength = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest.data(), &digestLength) != 1 || digestLength < 4)
    {
        return {};
    }

    const std::uint32_t word = static_cast<std::uint32_t>(digest[0]) | (static_cast<std::uint32_t>(digest[1]) << 8) |
                               (static_cast<std::uint32_t>(digest[2]) << 16) | (static_cast<std::uint32_t>(digest[3]) << 24);
    return fmt::format("{}-{:08x}-{:08x}", length, sum, word);
}

auto fileSize(const std::filesystem::path& path) -> std::optional<std::uint64_t>
{
    std::error_code ec;
    const auto      size = std::filesystem::file_size(path, ec);
    if (ec)
    {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(size);
}

auto stored(const std::string& name, std::uint64_t length) -> bool
{
    return fileSize(objectPath(name)) == length;
}

} // namespace

auto enabled() -> bool
{
    return settings::get<bool>("launcher.MIRROR_ENABLED") && !settings::get<std::string>("launcher.FILES_ROOT").empty();
}

auto objectsUrl() -> std::string
{
    if (!enabled())
    {
        return {};
    }

    auto base = settings::get<std::string>("launcher.PUBLIC_BASE_URL");
    if (base.empty())
    {
        return {};
    }
    while (!base.empty() && base.back() == '/')
    {
        base.pop_back();
    }

    auto dir = settings::get<std::string>("launcher.MIRROR_DIR");
    while (!dir.empty() && dir.front() == '/')
    {
        dir.erase(0, 1);
    }
    while (!dir.empty() && dir.back() == '/')
    {
        dir.pop_back();
    }

    return base + "/" + (dir.empty() ? std::string() : dir + "/") + "objects/";
}

auto missing(const nlohmann::json& names) -> nlohmann::ordered_json
{
    if (!enabled())
    {
        return { { "error", "the mirror is off (launcher.MIRROR_ENABLED)" } };
    }
    if (!names.is_array() || names.size() > 200000)
    {
        return { { "error", "send {\"objects\": [names]}" } };
    }

    auto out = nlohmann::ordered_json::array();
    for (const auto& entry : names)
    {
        const auto name   = entry.is_string() ? entry.get<std::string>() : std::string();
        const auto length = parseName(name);
        if (!length)
        {
            return { { "error", "not an object name: " + name } };
        }
        if (!stored(name, *length))
        {
            out.push_back(name);
        }
    }

    return { { "missing", out } };
}

auto storeChunk(const std::string& name, std::uint64_t offset, const std::string& body) -> ChunkResult
{
    if (!enabled())
    {
        return { "the mirror is off (launcher.MIRROR_ENABLED)", 409, 0, false };
    }

    const auto length = parseName(name);
    if (!length)
    {
        return { "not an object name: " + name, 400, 0, false };
    }
    if (body.size() > kMirrorChunkBytes)
    {
        return { "a piece is larger than 32 MB", 413, 0, false };
    }

    std::scoped_lock lock(storeMutex);

    const auto target = objectPath(name);
    if (stored(name, *length))
    {
        return { {}, 200, *length, true };
    }

    auto part = target;
    part += ".part";

    std::error_code ec;
    std::filesystem::create_directories(target.parent_path(), ec);
    if (ec)
    {
        return { "cannot create " + target.parent_path().generic_string(), 500, 0, false };
    }

    const auto have = offset == 0 ? std::uint64_t{ 0 } : fileSize(part).value_or(0);
    if (offset != have)
    {
        // The uploader starts the file over (or continues) from what's here
        return { fmt::format("expected offset {}", have), 409, have, false };
    }
    if (offset + body.size() > *length)
    {
        return { "the piece runs past the file's length", 400, have, false };
    }

    {
        std::ofstream file(part, std::ios::binary | (offset == 0 ? std::ios::trunc : std::ios::app));
        if (!file || !file.write(body.data(), static_cast<std::streamsize>(body.size())) || !file.flush())
        {
            return { "cannot write " + part.generic_string(), 500, have, false };
        }
    }

    const auto received = offset + body.size();
    if (received < *length)
    {
        return { {}, 200, received, false };
    }

    // Complete: only a file that is what its name says is published
    if (signatureName(part) != name)
    {
        std::filesystem::remove(part, ec);
        ShowWarningFmt("Launcher mirror: {} did not match its signature and was discarded", name);
        return { "the uploaded file doesn't match its signature; discarded", 422, 0, false };
    }

    std::filesystem::rename(part, target, ec);
    if (ec)
    {
        std::filesystem::remove(part, ec);
        return { "cannot publish " + target.generic_string(), 500, 0, false };
    }

    return { {}, 200, received, true };
}

auto status() -> nlohmann::ordered_json
{
    std::uint64_t objects = 0;
    std::uint64_t bytes   = 0;
    if (enabled())
    {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(objectsRoot(), ec);
             !ec && it != std::filesystem::recursive_directory_iterator();
             it.increment(ec))
        {
            if (it->is_regular_file(ec) && it->path().extension() != ".part")
            {
                ++objects;
                bytes += it->file_size(ec);
            }
        }
    }

    return {
        { "enabled", enabled() },
        { "url", objectsUrl() },
        { "objects", objects },
        { "bytes", bytes },
    };
}

} // namespace launcher_mirror
