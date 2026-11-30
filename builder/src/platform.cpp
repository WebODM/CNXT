#include "platform.h"
#include <chrono>
#include <cstring>
#include <thread>
#include <algorithm>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cnxt {

#ifdef _WIN32
static std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
static std::string fromWide(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
#endif

MappedFile& MappedFile::operator=(MappedFile&& o) noexcept {
    if (this != &o) {
        close();
        data_ = o.data_; size_ = o.size_;
#ifdef _WIN32
        file_ = o.file_; mapping_ = o.mapping_;
        o.file_ = nullptr; o.mapping_ = nullptr;
#else
        fd_ = o.fd_; o.fd_ = -1;
#endif
        o.data_ = nullptr; o.size_ = 0;
    }
    return *this;
}

bool MappedFile::open(const std::string& path, std::string* err) {
    close();
#ifdef _WIN32
    HANDLE f = CreateFileW(toWide(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { if (err) *err = "cannot open " + path; return false; }
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(f, &sz)) { CloseHandle(f); if (err) *err = "cannot stat " + path; return false; }
    size_ = (uint64_t)sz.QuadPart;
    if (size_ == 0) { file_ = f; data_ = (const uint8_t*)""; return true; }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m) { CloseHandle(f); if (err) *err = "cannot map " + path; return false; }
    void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!p) { CloseHandle(m); CloseHandle(f); if (err) *err = "cannot map view " + path; return false; }
    file_ = f; mapping_ = m; data_ = (const uint8_t*)p;
    return true;
#else
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) { if (err) *err = "cannot open " + path + ": " + strerror(errno); return false; }
    struct stat st;
    if (fstat(fd, &st) != 0) { ::close(fd); if (err) *err = "cannot stat " + path; return false; }
    size_ = (uint64_t)st.st_size;
    if (size_ == 0) { fd_ = fd; data_ = (const uint8_t*)""; return true; }
    void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) { ::close(fd); if (err) *err = "cannot mmap " + path + ": " + strerror(errno); return false; }
    fd_ = fd; data_ = (const uint8_t*)p;
    return true;
#endif
}

void MappedFile::close() {
#ifdef _WIN32
    if (data_ && size_) UnmapViewOfFile((void*)data_);
    if (mapping_) CloseHandle((HANDLE)mapping_);
    if (file_) CloseHandle((HANDLE)file_);
    mapping_ = nullptr; file_ = nullptr;
#else
    if (data_ && size_) munmap((void*)data_, size_);
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
#endif
    data_ = nullptr; size_ = 0;
}

// ---------------------------------------------------------------- positional reads

// ---------------------------------------------------------------- paths

std::string joinPath(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    if (isAbsolutePath(b)) return b;
    char last = a.back();
    if (last == '/' || last == '\\') return a + b;
    return a + "/" + b;
}

std::string dirName(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    if (p == std::string::npos) return "";
    if (p == 0) return path.substr(0, 1);
    return path.substr(0, p);
}

std::string baseName(const std::string& path) {
    size_t p = path.find_last_of("/\\");
    return p == std::string::npos ? path : path.substr(p + 1);
}

std::string fileExtensionLower(const std::string& path) {
    std::string b = baseName(path);
    size_t p = b.find_last_of('.');
    if (p == std::string::npos) return "";
    std::string e = b.substr(p + 1);
    std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return (char)tolower(c); });
    return e;
}

bool isAbsolutePath(const std::string& p) {
    if (p.empty()) return false;
    if (p[0] == '/' || p[0] == '\\') return true;
    if (p.size() >= 2 && isalpha((unsigned char)p[0]) && p[1] == ':') return true;
    return false;
}

bool fileExists(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st;
    return _wstat64(toWide(path).c_str(), &st) == 0;
#else
    struct stat st;
    return stat(path.c_str(), &st) == 0;
#endif
}

bool isDirectory(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st;
    if (_wstat64(toWide(path).c_str(), &st) != 0) return false;
    return (st.st_mode & _S_IFDIR) != 0;
#else
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    return S_ISDIR(st.st_mode);
#endif
}

int64_t fileSize(const std::string& path) {
#ifdef _WIN32
    struct _stat64 st;
    if (_wstat64(toWide(path).c_str(), &st) != 0) return -1;
    return (int64_t)st.st_size;
#else
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return -1;
    return (int64_t)st.st_size;
#endif
}

bool removeFile(const std::string& path) {
#ifdef _WIN32
    return _wremove(toWide(path).c_str()) == 0;
#else
    return ::unlink(path.c_str()) == 0;
#endif
}

bool makeDirectory(const std::string& path) {
    if (isDirectory(path)) return true;
#ifdef _WIN32
    return _wmkdir(toWide(path).c_str()) == 0;
#else
    return ::mkdir(path.c_str(), 0700) == 0;
#endif
}

// ---------------------------------------------------------------- files

FILE* openFile(const std::string& path, const char* mode) {
#ifdef _WIN32
    return _wfopen(toWide(path).c_str(), toWide(mode).c_str());
#else
    return fopen(path.c_str(), mode);
#endif
}

bool seek64(FILE* f, int64_t off) {
#ifdef _WIN32
    return _fseeki64(f, off, SEEK_SET) == 0;
#else
    return fseeko(f, (off_t)off, SEEK_SET) == 0;
#endif
}

bool readWholeFile(const std::string& path, std::vector<uint8_t>& out, std::string* err) {
    FILE* f = openFile(path, "rb");
    if (!f) { if (err) *err = "cannot open " + path; return false; }
    int64_t sz = fileSize(path);
    if (sz < 0) { fclose(f); if (err) *err = "cannot stat " + path; return false; }
    out.resize((size_t)sz);
    size_t got = sz ? fread(out.data(), 1, (size_t)sz, f) : 0;
    fclose(f);
    if (got != (size_t)sz) { if (err) *err = "short read on " + path; return false; }
    return true;
}

bool writeWholeFile(const std::string& path, const void* data, size_t size, std::string* err) {
    FILE* f = openFile(path, "wb");
    if (!f) { if (err) *err = "cannot create " + path; return false; }
    bool ok = size == 0 || fwrite(data, 1, size, f) == size;
    if (fclose(f) != 0) ok = false;
    if (!ok && err) *err = "write failed on " + path;
    return ok;
}

// ---------------------------------------------------------------- misc

unsigned hardwareThreads() {
    unsigned n = std::thread::hardware_concurrency();
    return n == 0 ? 4 : n;
}

double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

uint64_t processPeakRSS() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return (uint64_t)pmc.PeakWorkingSetSize;
    return 0;
#else
    struct rusage ru;
    if (getrusage(RUSAGE_SELF, &ru) != 0) return 0;
#ifdef __APPLE__
    return (uint64_t)ru.ru_maxrss;
#else
    return (uint64_t)ru.ru_maxrss * 1024ULL;
#endif
#endif
}

std::string formatBytes(uint64_t b) {
    char buf[64];
    if (b >= (1ULL << 30)) snprintf(buf, sizeof(buf), "%.2f GB", b / (double)(1ULL << 30));
    else if (b >= (1ULL << 20)) snprintf(buf, sizeof(buf), "%.1f MB", b / (double)(1ULL << 20));
    else if (b >= (1ULL << 10)) snprintf(buf, sizeof(buf), "%.1f KB", b / (double)(1ULL << 10));
    else snprintf(buf, sizeof(buf), "%llu B", (unsigned long long)b);
    return buf;
}

std::string formatSeconds(double s) {
    char buf[64];
    if (s >= 60.0) snprintf(buf, sizeof(buf), "%dm%04.1fs", (int)(s / 60.0), s - 60.0 * (int)(s / 60.0));
    else snprintf(buf, sizeof(buf), "%.2fs", s);
    return buf;
}

} // namespace cnxt
