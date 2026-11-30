#include "nxt_writer.h"
#include "platform.h"
#include <algorithm>
#include <cstring>
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace cnxt {

NxtWriter::~NxtWriter() { abandon(); }

void NxtWriter::abandon() {
#ifdef _WIN32
    if (f_) { fclose(f_); f_ = nullptr; removeFile(path_); }
#else
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; removeFile(path_); }
#endif
}

bool NxtWriter::open(const std::string& path, NxtOutput& out, std::string& err) {
    using namespace nxt;
    if (out.nodes.empty()) { err = "no nodes to write"; return false; }
    const uint32_t nnodes = (uint32_t)out.nodes.size();       // includes sink
    const uint32_t nreal = nnodes - 1;
    if (out.boxes.size() != nnodes) { err = "node box table size mismatch"; return false; }
    textures_.assign(out.n_textures ? out.n_textures + 1 : 0, Texture());
    Header& h = out.header;
    h.magic = MAGIC_NXT;
    h.version = VERSION;
    h.n_nodes = nnodes;
    h.n_patches = (uint32_t)out.patches.size();
    h.n_textures = (uint32_t)textures_.size();
    out.nodes[nreal].first_patch = h.n_patches;
    out.nodes[nreal].nvert = out.nodes[nreal].nface = 0;
    const uint32_t metaLen = (uint32_t)out.metadata.size();
    indexSize_ = sizeof(Header) + 4 + ((metaLen + 3) & ~3u) + (uint64_t)nnodes * sizeof(Node) + (uint64_t)h.n_patches * sizeof(Patch) + (uint64_t)textures_.size() * sizeof(Texture) + (uint64_t)out.boxes.size() * sizeof(NodeBox);
    dataStart_ = pad(indexSize_);
    pos_ = dataStart_;
    next_ = 0; texIndex_ = 0;
    out_ = &out;
    path_ = path;
#ifdef _WIN32
    f_ = openFile(path, "wb");
    if (!f_) { err = "cannot create " + path; return false; }
#else
    fd_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd_ < 0) { err = "cannot create " + path; return false; }
#endif
    return true;
}

bool NxtWriter::place(uint32_t i, size_t payloadSize, size_t texSize, uint64_t& payloadAt, uint64_t& texAt, std::string& err) {
    using namespace nxt;
    NxtOutput& out = *out_;
    if (i != next_ || i + 1 >= out.nodes.size()) { err = "nodes must be placed in order"; return false; }
    Node& n = out.nodes[i];
    if (pos_ / PADDING > 0xffffffffULL) { err = "output exceeds the 1 TB addressable by 32-bit padded offsets"; return false; }
    n.offset = (uint32_t)(pos_ / PADDING);
    payloadAt = pos_;
    pos_ += pad(payloadSize);
    texAt = 0;
    uint32_t t = n.first_patch < out.patches.size() ? out.patches[n.first_patch].texture : 0xffffffffu;
    if (t != 0xffffffffu) {
        if (t != texIndex_) { err = "texture indices must follow node order (node " + std::to_string(i) + " references texture " + std::to_string(t) + ", expected " + std::to_string(texIndex_) + ")"; return false; }
        if (t >= out.n_textures) { err = "texture index out of range"; return false; }
        textures_[t].offset = (uint32_t)(pos_ / PADDING);
        texAt = pos_;
        pos_ += pad(texSize);
        texIndex_++;
    }
    next_++;
    return true;
}

bool NxtWriter::write(const uint8_t* d, size_t n, uint64_t at) {
#ifdef _WIN32
    std::lock_guard<std::mutex> lk(m_);
    return n == 0 || (seek64(f_, (int64_t)at) && fwrite(d, 1, n, f_) == n);
#else
    while (n) {
        ssize_t w = ::pwrite(fd_, d, n, (off_t)at);
        if (w <= 0) return false;
        d += w; n -= (size_t)w; at += (uint64_t)w;
    }
    return true;
#endif
}

bool NxtWriter::finish(std::string& err) {
    using namespace nxt;
    NxtOutput& out = *out_;
    const uint32_t nreal = (uint32_t)out.nodes.size() - 1;
    if (next_ != nreal) { err = "not all nodes were written"; return false; }
    if (texIndex_ != out.n_textures) { err = "not all textures were written"; return false; }
    out.nodes[nreal].offset = (uint32_t)(pos_ / PADDING);
    if (!textures_.empty()) textures_.back().offset = (uint32_t)(pos_ / PADDING);
    std::vector<uint8_t> index((size_t)dataStart_, 0);
    {
        Header& h = out.header;
        const uint32_t metaLen = (uint32_t)out.metadata.size();
        uint8_t* p = index.data();
        auto put = [&](const void* src, size_t n) { if (n) memcpy(p, src, n); p += n; };
        put(&h, sizeof(h));
        put(&metaLen, 4);
        put(out.metadata.data(), metaLen);
        p += ((metaLen + 3) & ~3u) - metaLen;
        put(out.nodes.data(), out.nodes.size() * sizeof(Node));
        put(out.patches.data(), out.patches.size() * sizeof(Patch));
        put(textures_.data(), textures_.size() * sizeof(Texture));
        put(out.boxes.data(), out.boxes.size() * sizeof(NodeBox));
    }
    bool ok = write(index.data(), index.size(), 0);
#ifdef _WIN32
    static const uint8_t z[PADDING] = {0};
    if (ok && _fseeki64(f_, 0, SEEK_END) == 0) {   // pad the file to its full size (the last blob's padding)
        int64_t sz = _ftelli64(f_);
        while (ok && (uint64_t)sz < pos_) { size_t k = (size_t)std::min<uint64_t>(PADDING, pos_ - (uint64_t)sz); ok = fwrite(z, 1, k, f_) == k; sz += (int64_t)k; }
    }
    if (fclose(f_) != 0) ok = false;
    f_ = nullptr;
#else
    if (ok && ::ftruncate(fd_, (off_t)pos_) != 0) ok = false;
    if (::close(fd_) != 0) ok = false;
    fd_ = -1;
#endif
    if (!ok) { removeFile(path_); err = "write failed on " + path_; return false; }
    return true;
}

} // namespace cnxt
