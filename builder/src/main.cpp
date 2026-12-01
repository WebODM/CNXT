#include "builder.h"
#include "json.h"
#include "platform.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace cnxt;

static void usage() {
    fprintf(stderr,
        "cnxt - builds a multiresolution NXT model from an OBJ (+MTL) or GLB\n\n"
        "usage: cnxt input.obj|input.glb [options]\n\n"
        "  -o, --output FILE         output file (default: input name with .nxt)\n"
        "      --mtl FILE            use this MTL instead of the one referenced by the OBJ\n"
        "      --metadata JSON       JSON object stored in the header (available to the viewer before streaming)\n"
        "      --metadata-file FILE  read the metadata JSON from a file\n"
        "  -f, --faces-per-node N    max triangles per node (default 32768, max 65000)\n"
        "      --max-texels N        max source texels per node at the node's level (default 8000000)\n"
        "  -q, --jpeg-quality N      JPEG quality of the finest level; coarser levels step down\n"
        "                            by 10 per level, floored at 70 (default 90)\n"
        "      --max-atlas N         max node atlas size, multiple of 256 (default 4096)\n"
        "      --margin N            pixels of margin around packed texture regions (default 4)\n"
        "      --atlas-min-region N  smallest texture region packed into node atlases (default 32 px)\n"
        "      --atlas-max-region N  largest texture region packed into node atlases (default 1024 px)\n"
        "      --no-compress         store raw geometry instead of corto-compressed\n"
        "  -Q, --quantization F      corto position quantization as a fraction of the leaf error (default 0.1)\n"
        "  -s, --scaling F           per-level texture reduction: textures scale by sqrt(F) per level\n"
        "                            (default 0.25 = quarter the texels per level; geometry is never\n"
        "                            simplified - LOD levels differ only by texture resolution)\n"
        "      --max-levels N        safety bound on the number of levels (default 64)\n"
        "  -n, --no-normals          do not store per-vertex normals\n"
        "      --no-fill             keep pure-black texture background instead of padding it with chart colors\n"
        "  -j, --threads N           worker threads (default: all cores)\n"
        "  -m, --memory MB           memory budget for decoding non-JPEG textures (default 8000)\n"
        "      --dump-atlases DIR    debug: write every node atlas (JPEG) into DIR\n"
        "  -v, --verbose             more output\n"
        "      --progress            print only progress percentages (0%%-100%%), one per line, to stdout\n"
        "  -h, --help                this help\n");
}

static bool numArg(const char* v, double& out) {
    char* e = nullptr;
    out = strtod(v, &e);
    return e && *e == 0 && e != v;
}

int main(int argc, char** argv) {
    BuildOptions o;
    std::string metaFile;
    std::vector<std::string> positional;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto need = [&](const char* name) -> const char* {
            if (i + 1 >= argc) { fprintf(stderr, "error: %s requires a value\n", name); exit(2); }
            return argv[++i];
        };
        auto numeric = [&](const char* name) { double d; const char* v = need(name); if (!numArg(v, d)) { fprintf(stderr, "error: %s expects a number, got '%s'\n", name, v); exit(2); } return d; };
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "-o" || a == "--output") o.output = need("-o");
        else if (a == "--mtl") o.mtl = need("--mtl");
        else if (a == "--metadata") o.metadata = need("--metadata");
        else if (a == "--metadata-file") metaFile = need("--metadata-file");
        else if (a == "-f" || a == "--faces-per-node") o.faces_per_node = (uint32_t)numeric("-f");
        else if (a == "--max-texels") o.max_texels = (uint64_t)numeric("--max-texels");
        else if (a == "-q" || a == "--jpeg-quality") o.jpeg_quality = (int)numeric("-q");
        else if (a == "--max-atlas") o.max_atlas = (uint32_t)numeric("--max-atlas");
        else if (a == "--margin") o.margin = (int)numeric("--margin");
        else if (a == "--atlas-min-region") o.atlas_min_region = (uint32_t)numeric("--atlas-min-region");
        else if (a == "--atlas-max-region") o.atlas_max_region = (uint32_t)numeric("--atlas-max-region");
        else if (a == "--no-compress") o.compress = false;
        else if (a == "-Q" || a == "--quantization") o.coord_quantization = numeric("-Q");
        else if (a == "-s" || a == "--scaling") o.scaling = (float)numeric("-s");
        else if (a == "--max-levels") o.max_levels = (int)numeric("--max-levels");
        else if (a == "-n" || a == "--no-normals") o.normals = false;
        else if (a == "--no-fill") o.fill_background = false;
        else if (a == "-j" || a == "--threads") o.threads = (unsigned)numeric("-j");
        else if (a == "-m" || a == "--memory") o.memory_mb = (uint64_t)numeric("-m");
        else if (a == "--dump-atlases") o.dump_dir = need("--dump-atlases");
        else if (a == "-v" || a == "--verbose") o.verbose++;
        else if (a == "--progress") o.progress = true;
        else if (!a.empty() && a[0] == '-' && a.size() > 1) { fprintf(stderr, "error: unknown option '%s'\n", a.c_str()); usage(); return 2; }
        else positional.push_back(a);
    }
    if (positional.size() != 1) { usage(); return 2; }
    o.input = positional[0];
    if (!fileExists(o.input)) { fprintf(stderr, "error: input file not found: %s\n", o.input.c_str()); return 2; }
    if (o.output.empty()) {
        std::string b = o.input;
        size_t dot = baseName(b).find_last_of('.');
        if (dot != std::string::npos) b = b.substr(0, b.size() - (baseName(b).size() - dot));
        o.output = b + ".nxt";
    }
    if (!metaFile.empty()) {
        std::vector<uint8_t> d;
        std::string err;
        if (!readWholeFile(metaFile, d, &err)) { fprintf(stderr, "error: %s\n", err.c_str()); return 2; }
        o.metadata.assign(d.begin(), d.end());
    }
    if (!o.metadata.empty()) {
        std::string err;
        if (!validateJson(o.metadata, &err)) { fprintf(stderr, "error: --metadata is not valid JSON: %s\n", err.c_str()); return 2; }
    }
    // validation of ranges (hard format limits and sanity)
    auto bad = [](const char* m) { fprintf(stderr, "error: %s\n", m); return 2; };
    if (o.faces_per_node < 100 || o.faces_per_node > 65000) return bad("--faces-per-node must be in [100, 65000]");
    if (o.max_texels < 4096) return bad("--max-texels is too small");
    if (o.max_atlas < 256 || o.max_atlas > 16384 || (o.max_atlas % 256)) return bad("--max-atlas must be a multiple of 256 in [256, 16384]");
    if (o.margin < 0 || o.margin > 64) return bad("--margin must be in [0, 64]");
    if (o.atlas_min_region < 8 || o.atlas_min_region > 4096) return bad("--atlas-min-region must be in [8, 4096]");
    if (o.atlas_max_region < o.atlas_min_region || o.atlas_max_region > 16384) return bad("--atlas-max-region must be in [min-region, 16384]");
    if (o.jpeg_quality < 1 || o.jpeg_quality > 100) return bad("--jpeg-quality must be in [1, 100]");
    if (!(o.coord_quantization > 0 && o.coord_quantization <= 1)) return bad("--quantization must be in (0, 1]");
    if (!(o.scaling > 0.01f && o.scaling < 1.0f)) return bad("--scaling must be in (0.01, 1)");
    if (o.max_levels < 1 || o.max_levels > 1000) return bad("--max-levels must be in [1, 1000]");
    if (o.memory_mb < 256) return bad("--memory must be >= 256");
    if (!o.dump_dir.empty() && !makeDirectory(o.dump_dir)) return bad("cannot create --dump-atlases directory");
    return runBuild(o);
}
