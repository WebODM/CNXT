#pragma once
#include "nxt_format.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace cnxt {

struct NxtOutput {
    nxt::Header header;                 // signature, sphere, nvert, nface filled by the caller
    std::string metadata;               // JSON text (may be empty)
    std::vector<nxt::Node> nodes;       // final order, INCLUDING the trailing sink (offset/first_patch are set here)
    std::vector<nxt::Patch> patches;    // node = final child id (sink = nodes.size()-1), texture = texture index or 0xffffffff
    std::vector<nxt::NodeBox> boxes;    // v2: one per node including the sink
    uint32_t n_textures = 0;            // number of real textures (a sentinel is appended when > 0)
};

// Writes an NXT file whose node data arrives in final order but possibly from several threads:
// place() assigns node i's offsets (call it for i = 0, 1, ... in order), write() stores bytes at an
// offset from any thread, finish() writes the index once every node is placed.
class NxtWriter {
public:
    ~NxtWriter();
    bool open(const std::string& path, NxtOutput& out, std::string& err);
    // Offsets of node i's payload and texture (texAt = 0 without texture).
    bool place(uint32_t i, size_t payloadSize, size_t texSize, uint64_t& payloadAt, uint64_t& texAt, std::string& err);
    bool write(const uint8_t* data, size_t size, uint64_t at);
    bool finish(std::string& err);
    void abandon();

private:
    std::string path_;
    NxtOutput* out_ = nullptr;
    std::vector<nxt::Texture> textures_;
    uint64_t indexSize_ = 0, dataStart_ = 0, pos_ = 0;
    uint32_t next_ = 0, texIndex_ = 0;
#ifdef _WIN32
    FILE* f_ = nullptr;
    std::mutex m_;
#else
    int fd_ = -1;
#endif
};

} // namespace cnxt
