// Print a packed game file unpacked: rrcat FILE > OUT. Test for rr_pack.inl.
#include "rr_pack.h"
#include <cstdio>
#include <vector>
int main(int, char **a)
{
    uint64_t n = 0;
    if (!rr_pack::size(a[1], n)) { std::fprintf(stderr, "plain\n"); return 1; }
    std::vector<uint8_t> b(100000);
    for (uint64_t at = 0; at < n;) { const int64_t g = rr_pack::read(a[1], at, b.data(), b.size()); if (g <= 0) return 2; std::fwrite(b.data(), 1, size_t(g), stdout); at += g; }
}
#include "rr_pack.inl"
