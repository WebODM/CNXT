Decoder-only subset of google/draco, tag 1.5.7 (https://github.com/google/draco).
Vendored for decoding KHR_draco_mesh_compression glTF primitives (triangular meshes,
edgebreaker + sequential encodings, quantized/octahedron attributes).
Pruned relative to upstream src/draco/: all encoder sources, tests, kd-tree point-cloud
compression, io/, animation/, javascript/, maya/, unity/, tools/, scene/, material/, texture/.
draco_features.h is hand-written (upstream generates it from CMake options).
Also removed: decoder sources and headers that nothing in the build references (unused bit
decoders, entropy/hash/status helpers, encoding transforms).
No other source modifications.
