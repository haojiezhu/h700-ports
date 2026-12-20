#pragma once
#include <Game/LiveActor/Nerve.hpp>
struct TestActor { void exeWait() {} void endWait() {} };
namespace SharedNerves {
NEW_NERVE(Wait, TestActor, Wait)
NEW_NERVE_ONEND(WaitWithEnd, TestActor, Wait, Wait)
}
namespace {
NEW_NERVE(LocalWait, TestActor, Wait)
}
const Nerve* other_shared_nerve();
const Nerve* other_shared_end_nerve();
const Nerve* other_local_nerve();
