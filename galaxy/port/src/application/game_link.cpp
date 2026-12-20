// This non-running integration target deliberately retains unresolved services.
// The application owner and graphics/audio backends must be installed before boot.
void petari_main();
int main() { petari_main(); }
