// Runs a fuzz target over files instead of fuzzing it: the committed seeds as a regression test
// with any compiler, and a crash file libFuzzer left. Arguments are files or directories.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

namespace fs = std::filesystem;

static bool run(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "can't read %s\n", path.string().c_str());
    return false;
  }
  const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::printf("%s (%zu bytes)\n", path.string().c_str(), bytes.size());
  std::fflush(stdout);  // a crash leaves the file's name as the last line
  // An exact-size heap copy, so a read past the end is one AddressSanitizer sees.
  const std::vector<uint8_t> exact(bytes.begin(), bytes.end());
  LLVMFuzzerTestOneInput(exact.data(), exact.size());
  return true;
}

int main(int argc, char** argv) {
  int files = 0;
  for (int i = 1; i < argc; ++i) {
    if (fs::is_directory(argv[i])) {
      for (const auto& entry : fs::directory_iterator(argv[i])) {
        if (!entry.is_regular_file()) continue;
        if (!run(entry.path())) return 1;
        ++files;
      }
    } else {
      if (!run(argv[i])) return 1;
      ++files;
    }
  }
  std::printf("%d inputs\n", files);
  return files ? 0 : 1;  // no inputs: a wrong path, not a pass
}
