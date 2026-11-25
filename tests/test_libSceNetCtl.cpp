// Tests for libSceNetCtl (AGENTS.md §4): native API ps4::libSceNetCtl::*.

#include <cstring>
#include <stdexcept>
#include <string>

#include "ps4/libSceNetCtl.h"
#include "test_framework.hpp"

namespace nc = ps4::libSceNetCtl;

TEST_CASE(sceNetCtlGetInfo_describes_a_disconnected_adapter) {
    nc::NetCtlInfo info;
    std::memset(&info, 0xAB, sizeof info);
    CHECK_EQ(nc::sceNetCtlGetInfo(nc::kInfoEtherAddr, &info), PS4_OK);
    CHECK_EQ(int{info.ether_addr[0]}, 0x02);  // locally administered, unicast
    CHECK_EQ(int{info.ether_addr[5]}, 0x01);
    CHECK_EQ(int{static_cast<unsigned char>(info.text[255])}, 0);  // the rest is zeroed
    CHECK_EQ(nc::sceNetCtlGetInfo(nc::kInfoMtu, &info), PS4_OK);
    CHECK_EQ(info.mtu, 1500u);
    CHECK_EQ(nc::sceNetCtlGetInfo(nc::kInfoIpAddress, &info), PS4_OK);
    CHECK_EQ(std::string(info.text), std::string("0.0.0.0"));
    CHECK_EQ(nc::sceNetCtlGetInfo(nc::kInfoDhcpHostname, &info), PS4_OK);
    CHECK_EQ(std::string(info.text), std::string());
    CHECK_THROWS_WITH(nc::sceNetCtlGetInfo(4, &info), "not modelled");  // link state: values unknown
    CHECK_THROWS_WITH(nc::sceNetCtlGetInfo(nc::kInfoMtu, nullptr), "null info");

    std::size_t count = 0;
    const ps4::NidEntry* table = ps4_libSceNetCtl_nid_table(&count);
    bool found = false;
    for (std::size_t i = 0; i < count; ++i) {
        found = found || (std::strcmp(table[i].name, "sceNetCtlGetInfo") == 0 && table[i].implemented);
    }
    CHECK(found);
}

int main() { return tf::run_all(); }
