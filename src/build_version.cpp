// Build identifier for installers and the standalone loader smoke test.
extern "C" __declspec(dllexport) unsigned ReplayEditorBuildVersion() noexcept {
    return 1;
}
