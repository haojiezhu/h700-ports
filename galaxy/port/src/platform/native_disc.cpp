#include "platform/native_disc.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace galaxy::platform {
namespace {
using assets::AssetError;
class OwnedFd {
public:
    explicit OwnedFd(int value) : value_(value) {}
    ~OwnedFd() { if (value_ >= 0) ::close(value_); }
    OwnedFd(const OwnedFd&) = delete;
    OwnedFd& operator=(const OwnedFd&) = delete;
    int get() const { return value_; }
    int release() { int result = value_; value_ = -1; return result; }
    void reset(int value) { if (value_ >= 0) ::close(value_); value_ = value; }
private:
    int value_;
};
}
DiscFile::~DiscFile() { if (fd_ >= 0) ::close(fd_); }
DiscFile::DiscFile(DiscFile&& other) noexcept : fd_(other.fd_), length_(other.length_) { other.fd_ = -1; }
DiscFile& DiscFile::operator=(DiscFile&& other) noexcept {
    if (this != &other) { if (fd_ >= 0) ::close(fd_); fd_ = other.fd_; length_ = other.length_; other.fd_ = -1; }
    return *this;
}
void DiscFile::read(void* output, std::size_t bytes, std::uint32_t offset) const {
    if (fd_ < 0 || (!output && bytes) || offset > length_ || bytes > std::uint64_t(length_)-offset+31)
        throw AssetError("disc read outside file or aligned EOF padding");
    auto* destination = static_cast<unsigned char*>(output);
    const auto real = std::min<std::size_t>(bytes, length_-offset);
    std::size_t done = 0;
    while (done < real) {
        const auto count = ::pread(fd_, destination+done, real-done, static_cast<off_t>(offset)+done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) throw AssetError("disc file read failed or became truncated");
        done += static_cast<std::size_t>(count);
    }
    if (bytes > real) std::memset(destination+real, 0, bytes-real);
}
DiscFilesystem::DiscFilesystem(const assets::Bytes& fst, const char* root) : table_(fst.data(), fst.size(), 2) {
    if (!root) throw AssetError("missing extracted disc root");
    root_fd_ = ::open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root_fd_ < 0) throw AssetError("cannot open extracted disc root");
}
DiscFilesystem::~DiscFilesystem() { if (root_fd_ >= 0) ::close(root_fd_); }
DiscFile DiscFilesystem::open(std::uint32_t index) const {
    const auto& e = table_.entry(index);
    if (e.directory) throw AssetError("cannot open a disc directory as a file");
    const auto path = table_.host_path(index);
    OwnedFd directory(::fcntl(root_fd_, F_DUPFD_CLOEXEC, 0));
    if (directory.get() < 0) throw AssetError("cannot retain disc root descriptor");
    std::size_t begin = 1;
    while (true) {
        const auto end = path.find('/', begin);
        const auto component = path.substr(begin, end == std::string::npos ? end : end-begin);
        const bool final = end == std::string::npos;
        OwnedFd next(::openat(directory.get(), component.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | (final ? O_NONBLOCK : O_DIRECTORY)));
        if (next.get() < 0) throw AssetError("disc file missing or not an original regular path");
        if (final) {
            struct stat info{};
            if (::fstat(next.get(), &info) || !S_ISREG(info.st_mode) || info.st_size < 0 || std::uint64_t(info.st_size) != e.length)
                throw AssetError("disc file type or size differs from FST");
            return DiscFile(next.release(), e.length);
        }
        directory.reset(next.release()); begin = end+1;
    }
}
} // namespace galaxy::platform
