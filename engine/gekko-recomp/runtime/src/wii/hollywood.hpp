// Hollywood's registers at 0xCD000000 and the IPC mailbox between Broadway and IOS.
#pragma once

#include <cstdint>

namespace gcrt::hollywood {

void init();
// Queues a finished IOS request (physical address) for the PPC; replies go out one at a time.
void reply(std::uint32_t request);

} // namespace gcrt::hollywood
