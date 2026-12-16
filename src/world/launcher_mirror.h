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

#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include <nlohmann/json.hpp>

//
// The client file mirror: FFXI files uploaded from Crystal's Settings -> Server tab, so other
// launchers update from this server instead of PlayOnline's slow patch servers.
//
// Files are stored by the signature PlayOnline's own file list gives them (patch.cfg):
//   <FILES_ROOT>/<MIRROR_DIR>/objects/<last two hex of md5>/<length>-<byte sum>-<md5 word>
// e.g. objects/ef/1048576-0001a2b3-deadbeef. Launchers look a file up by the signature in the
// official list and check what they download against it, exactly as for a PlayOnline download,
// so a stale or damaged copy here only means that file comes from PlayOnline instead.
//
// Uploads arrive in pieces of at most kMirrorChunkBytes (httplib's own body limit stays as it
// is) and are appended to "<object>.part". When the last piece arrives the file's signature is
// checked against its name before it's published; a mismatch is thrown away.
//
namespace launcher_mirror
{

constexpr std::size_t   kMirrorChunkBytes = 32 * 1024 * 1024;
constexpr std::uint64_t kMaxObjectBytes   = 1024ull * 1024 * 1024;

// launcher.MIRROR_ENABLED and a FILES_ROOT to keep the files in
auto enabled() -> bool;

// Public URL of the objects folder, with a trailing slash ("" when the mirror is off)
auto objectsUrl() -> std::string;

// {"missing": [names]} for the names in `names` not stored yet, or {"error": "..."}
auto missing(const nlohmann::json& names) -> nlohmann::ordered_json;

struct ChunkResult
{
    std::string   error;    // "" on success
    int           status;   // HTTP status for an error
    std::uint64_t received; // bytes of the object stored so far
    bool          complete; // the object is published
};

// Appends one piece at `offset` (which must be what's stored so far; 0 starts over)
auto storeChunk(const std::string& name, std::uint64_t offset, const std::string& body) -> ChunkResult;

// {"enabled", "objects", "bytes"} for the admin screen
auto status() -> nlohmann::ordered_json;

} // namespace launcher_mirror
