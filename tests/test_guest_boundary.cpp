// Death test: calling an unimplemented function through its guest (sysv_abi) entry point
// must log the UNIMPLEMENTED message and abort the process. It must NOT let the C++
// exception unwind into the caller. CTest matches the FATAL line (see tests/CMakeLists.txt).

#include <cstdio>

#include "ps4/libSceVideoOut.h"

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("calling guest entry sceVideoOutSubmitFlip...\n");
    const int rc = ::sceVideoOutSubmitFlip(1, 0, 1, 0);
    std::printf("NOT_ABORTED rc=%d\n", rc);  // reaching here is a failure
    return 0;
}
