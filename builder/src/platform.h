// Cross-platform helpers: file mapping, temp dirs, paths, timing.
#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace cnxt {

// Read-only memory mapping of a whole file. Never throws; check open() result.
class MappedFile {
public:
    MappedFile() = default;
    ~MappedFile() { close(); }
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
    MappedFile(MappedFile&& o) noexcept { *this = std::move(o); }
    MappedFile& operator=(MappedFile&& o) noexcept;

    bool open(const std::string& path, std::string* err = nullptr);
    void close();
    const uint8_t* data() const { return data_; }
    uint64_t size() const { return size_; }

private:
    const uint8_t* data_ = nullptr;
    uint64_t size_ = 0;
#ifdef _WIN32
    void* file_ = nullptr;
    void* mapping_ = nullptr;
#else
    int fd_ = -1;
#endif
};

std::string joinPath(const std::string& a, const std::string& b);
std::string dirName(const std::string& path);
std::string baseName(const std::string& path);
std::string fileExtensionLower(const std::string& path);
bool isAbsolutePath(const std::string& path);
bool fileExists(const std::string& path);
bool isDirectory(const std::string& path);
int64_t fileSize(const std::string& path);   // -1 if missing
bool removeFile(const std::string& path);
bool makeDirectory(const std::string& path);   // ok if exists

FILE* openFile(const std::string& path, const char* mode);
bool seek64(FILE* f, int64_t off);
bool readWholeFile(const std::string& path, std::vector<uint8_t>& out, std::string* err = nullptr);
bool writeWholeFile(const std::string& path, const void* data, size_t size, std::string* err = nullptr);

unsigned hardwareThreads();
double nowSeconds();
uint64_t processPeakRSS(); // bytes, 0 if unknown
std::string formatBytes(uint64_t bytes);
std::string formatSeconds(double s);

} // namespace cnxt
