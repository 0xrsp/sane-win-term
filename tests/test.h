#pragma once
// Test harness: libzcomms' zc/test.h (self-registering TEST, CHECK / CHECKF, test_temp_path) plus the paths of our
// own exes. New test files (tests/*.cpp) need no other edit. Run: sane-term-tests [filter...] [-v] [-l] [-k]
#include "zc/test.h"

namespace sane {}
using namespace sane;

// Path of the GUI exe (for tests that start it with --pty-broker).
const wchar_t* test_gui_exe();
// sane-term-broker.exe (the elevated helper on its own, for embedding hosts).
const wchar_t* test_broker_exe();
