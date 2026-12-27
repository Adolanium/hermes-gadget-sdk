// Linked into the libFuzzer programs on macOS only. libFuzzer's runtime there carries its own copy
// of common std::vector functions, built without AddressSanitizer, and the linker may pick those
// for the core too. The vector's bounds notes then go stale and correct code is reported as a
// container-overflow. Heap, stack and use-after-free checks stay on, and the replay programs,
// which don't link that runtime, keep every check.
extern "C" const char* __asan_default_options() { return "detect_container_overflow=0"; }
