// Eternal Palace Sakura's shaders out of the game's Unity RomFS (romfs/Data), on the phone or PC:
//   <out>/sakura/manifest.tsv, code_<sha1>.bin, ctrl_<sha1>.bin
// Scans .assets files and UnityFS .bundle archives (LZ4-decompressing both UnityFS blocks and Unity Shader
// subprogram blobs) for Maxwell NVN shaders (0x98761234 control + 0x12345678/0x12345679 code).
#pragma once

#include <functional>
#include <string>

namespace sakura {

// Distinct code blocks written, or -1 with `error` set. progress(done, total) counts scanned files.
long extract_shaders(const std::string& romfs_data_dir, const std::string& out_dir,
                     const std::function<void(int, int)>& progress, std::string& error);

}  // namespace sakura
