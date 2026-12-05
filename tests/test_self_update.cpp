#include <doctest/doctest.h>

#include "self_update.hpp"
#include "util.hpp"

using namespace crow;

TEST_CASE("release_asset_name maps supported platforms and rejects others")
{
    CHECK(release_asset_name("windows") == "crow-windows-x86_64.zip");
    CHECK(release_asset_name("linux") == "crow-linux-x86_64.tar.gz");
    CHECK(release_asset_name("macos") == "crow-macos-arm64.tar.gz");
    CHECK_THROWS_AS(release_asset_name("freebsd"), Error);
}

TEST_CASE("find_checksum_for_asset parses SHA256SUMS.txt formats")
{
    std::string sums = "ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789  "
                       "crow-linux-x86_64.tar.gz\r\n"
                       "1234567890abcdef1234567890abcdef1234567890abcdef1234567890abcdef "
                       "*crow-windows-x86_64.zip\n";

    CHECK(find_checksum_for_asset(sums, "crow-linux-x86_64.tar.gz") ==
          "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789");
    CHECK(find_checksum_for_asset(sums, "crow-windows-x86_64.zip") ==
          "1234567890abcdef1234567890abcdef1234567890abcdef1234567890abcdef");
    CHECK_THROWS_AS(find_checksum_for_asset(sums, "crow-macos-arm64.tar.gz"), Error);
}
