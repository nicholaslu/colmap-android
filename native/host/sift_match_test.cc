// Compares MatchSift, with each kind of instructions this computer has, with a plain implementation.
#include "../src/sift_match.h"

#include <cmath>
#include <cstdio>
#include <random>

using Rows = std::vector<uint8_t>;
using Matches = std::vector<std::pair<uint32_t, uint32_t>>;

static Matches Plain(const Rows& a, const Rows& b, float ratio, float distance) {
  const size_t n = a.size() / 128, m = b.size() / 128;
  std::vector<int> d(n * m);
  for (size_t i = 0; i < n; ++i)
    for (size_t j = 0; j < m; ++j)
      for (int k = 0; k < 128; ++k) d[i * m + j] += (a[i * 128 + k] - b[j * 128 + k]) * (a[i * 128 + k] - b[j * 128 + k]);
  const auto best = [&](size_t count, auto at) {  // index of the nearest if it passes both tests, or -1
    int f = INT32_MAX, s = INT32_MAX, index = -1;
    for (size_t k = 0; k < count; ++k) {
      if (at(k) < f) { s = f; f = at(k); index = int(k); } else if (at(k) < s) s = at(k);
    }
    return float(f) <= 512 * 512 * distance * distance && std::sqrt(float(f)) < ratio * std::sqrt(float(s)) ? index : -1;
  };
  Matches out;
  for (size_t i = 0; i < n; ++i) {
    const int j = best(m, [&](size_t k) { return d[i * m + k]; });
    if (j >= 0 && best(n, [&](size_t k) { return d[k * m + j]; }) == int(i)) out.push_back({uint32_t(i), uint32_t(j)});
  }
  return out;
}

int main() {
  std::mt19937 random(1);
  // Like SIFT: length 512, a few large values, at most 255.
  const auto make = [&](size_t n) {
    Rows rows;
    std::gamma_distribution<float> value(0.5f);
    for (size_t i = 0; i < n; ++i) {
      float v[128], sum = 0;
      for (float& x : v) sum += x = value(random);
      for (float x : v) rows.push_back(uint8_t(std::min(255.f, 512 * std::sqrt(x / sum))));
    }
    return rows;
  };
  int failed = 0, runs = 0;
  size_t found = 0;
  const size_t sizes[] = {0, 1, 2, 7, 8, 9, 31, 255, 256, 257, 700};
  for (int level = 0; level <= int(sfm::BestSiftMatchLevel()); ++level)
    for (size_t n : sizes)
      for (size_t m : sizes) {
        Rows a = make(n), b = make(m);
        std::uniform_int_distribution<int> noise(-12, 12);  // half of b: changed copies from a, some twice
        for (size_t j = 0; n && j < m; j += 2)
          for (int k = 0; k < 128; ++k) b[j * 128 + k] = uint8_t(std::min(255, std::max(0, a[random() % 40 ? j * 7 % n * 128 + k : k] + noise(random))));
        if (n > 2 && m > 2) std::fill(a.begin(), a.begin() + 128, 255), std::fill(b.begin(), b.begin() + 128, 255);
        const sfm::SiftMatchData x(a.data(), n, sfm::SiftMatchLevel(level)), y(b.data(), m, sfm::SiftMatchLevel(level));
        for (float ratio : {0.8f, 0.95f, 1.0f}) {
          Matches got;
          sfm::MatchSift(x, y, ratio, 0.7f, &got);
          const Matches want = Plain(a, b, ratio, 0.7f);
          ++runs;
          found += want.size();
          if (got != want) { ++failed; std::printf("FAIL %s %zu x %zu ratio %.2f: %zu, not %zu\n", sfm::SiftMatchLevelName(sfm::SiftMatchLevel(level)), n, m, ratio, got.size(), want.size()); }
        }
      }
  std::printf("%d of %d cases equal, %zu matches, up to %s\n", runs - failed, runs, found, sfm::SiftMatchLevelName(sfm::BestSiftMatchLevel()));
  return failed != 0;
}
