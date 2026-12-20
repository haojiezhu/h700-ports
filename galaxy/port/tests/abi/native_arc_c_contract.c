#include <revolution/arc.h>
int native_arc_c_contract(void) {
    ARCHandle handle = {0};
    ARCFileInfo file = {0};
    ARCDir directory = {0};
    ARCDirEntry entry = {0};
    char path[1] = {'x'};
    return !ARCInitHandleBounded(0, 0, &handle) &&
           ARCConvertPathToEntrynum(&handle, "/") == -1 &&
           !ARCOpen(&handle, "/missing", &file) && !ARCGetStartAddrInMem(&file) &&
           !ARCGetLength(&file) && !ARCClose(&file) &&
           !ARCOpenDir(&handle, "/", &directory) && !ARCReadDir(&directory, &entry) &&
           !ARCCloseDir(&directory) && !ARCGetCurrentDir(&handle, path, 1) && path[0] == 0;
}
