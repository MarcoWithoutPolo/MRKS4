#pragma once
// libSceMsgDialog — clean-room native replacement for the system message dialog (a message,
// a yes/no question or a progress bar shown over the title).

#include <cstdint>

#include "ps4/common.hpp"

// ---- Native C++ API (host ABI). Unimplemented functions throw UNIMPLEMENTED. ----
namespace ps4::libSceMsgDialog {}  // namespace ps4::libSceMsgDialog

PS4_DECLARE_NID_TABLE(libSceMsgDialog);
