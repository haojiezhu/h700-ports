#include "nerve_fixture.hpp"
const Nerve* other_shared_nerve() { return &SharedNerves::Wait::sInstance; }
const Nerve* other_shared_end_nerve() { return &SharedNerves::WaitWithEnd::sInstance; }
const Nerve* other_local_nerve() { return &LocalWait::sInstance; }
