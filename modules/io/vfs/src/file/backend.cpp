/* file:// 后端：本地目录（挂载 source = 目录，读取 <目录>/<rel>）。docs/04 §4 P0。 */
#include "../vfs_internal.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace maque::vfs {

static bool path_within_root(const fs::path& root, const fs::path& target) {
    std::error_code ec1, ec2;
    const fs::path cr = fs::weakly_canonical(root, ec1);
    const fs::path ct = fs::weakly_canonical(target, ec2);
    if (ec1 || ec2) return false;
    auto ir = cr.begin(), it = ct.begin();
    for (; ir != cr.end(); ++ir, ++it) {
        if (it == ct.end() || *ir != *it) return false;
    }
    return true;
}

bool file_exists(const std::string& dir, const std::string& rel) {
    if (!dir.empty() && !rel_is_confined(rel)) return false;
    const fs::path target = dir.empty() ? fs::path(rel) : (fs::path(dir) / rel);
    if (!dir.empty() && !path_within_root(fs::path(dir), target)) return false;
    std::error_code ec;
    return fs::is_regular_file(target, ec) && !ec;
}

int file_read(const std::string& dir, const std::string& rel, void** out, size_t* out_size) {
    /* dir 为空 = 直接给完整路径（file:// 直读，不经挂载）；否则拼挂载目录 */
    if (!dir.empty() && !rel_is_confined(rel)) return MQ_VFS_ERR_ARG;
    const fs::path target = dir.empty() ? fs::path(rel) : (fs::path(dir) / rel);
    if (!dir.empty() && !path_within_root(fs::path(dir), target)) return MQ_VFS_ERR_ARG;
    std::error_code ec;
    if (!fs::is_regular_file(target, ec) || ec) return MQ_VFS_ERR_NOTFOUND;
    std::ifstream f(target, std::ios::binary);
    if (!f) return MQ_VFS_ERR_NOTFOUND;
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    f.seekg(0, std::ios::beg);
    if (n < 0) return MQ_VFS_ERR_IO;
    char* buf = (char*)std::malloc((size_t)n + 1);
    if (!buf) return MQ_VFS_ERR_NOMEM;
    if (n) {
        f.read(buf, n);
        if (f.gcount() != n) { std::free(buf); return MQ_VFS_ERR_IO; }
    }
    buf[n] = '\0';
    if (out) *out = buf; else std::free(buf);
    if (out_size) *out_size = (size_t)n;
    return MQ_VFS_OK;
}

} // namespace maque::vfs
