// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
// Frame vectors: tests/vectors.txt, one per line: <frame hex> | <expected decode_frame text, or "bad"> | <source>
#include <fstream>
#include <map>
#include <string>
#include "bust4/proto/decode.h"
#include "check.h"

using namespace bust4;

static std::string trim(const std::string &s) {
  size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t\r");
  return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

int main(int argc, char **argv) {
  CHECK(argc == 2);
  std::ifstream in(argv[1]);
  CHECK(in.good());
  std::string line;
  int n = 0, lineno = 0;
  std::map<std::string, int> by_source;
  while (std::getline(in, line)) {
    lineno++;
    if (trim(line).empty() || trim(line)[0] == '#') continue;
    size_t p1 = line.find('|'), p2 = line.rfind('|');
    CHECK(p1 != std::string::npos && p2 > p1);
    link::Bytes f;
    CHECK(link::unhex(trim(line.substr(0, p1)), f));
    const std::string want = trim(line.substr(p1 + 1, p2 - p1 - 1)), source = trim(line.substr(p2 + 1));
    CHECK(!source.empty());
    const bool bad = want == "bad";
    const std::string got = proto::decode_frame(f.data(), f.size());
    if (link::frame_ok(f.data(), f.size()) == bad || got != (bad ? "" : want)) {
      std::cerr << "vectors.txt:" << lineno << "\n  want: " << want << "\n  got:  " << got << "\n";
      CHECK(false);
    }
    n++;
    by_source[source.substr(0, source.find(' '))]++;
  }
  CHECK(n > 0);
  std::cout << "test_vectors: " << n << " vectors (";
  for (auto &[s, c] : by_source) std::cout << s << " " << c << "; ";
  std::cout << ")\n";
}
