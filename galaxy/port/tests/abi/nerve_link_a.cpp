#include "nerve_fixture.hpp"
int main() {
    if (&SharedNerves::Wait::sInstance != other_shared_nerve()) return 1;
    if (&SharedNerves::WaitWithEnd::sInstance != other_shared_end_nerve()) return 2;
    if (&LocalWait::sInstance == other_local_nerve()) return 3;
    return 0;
}
