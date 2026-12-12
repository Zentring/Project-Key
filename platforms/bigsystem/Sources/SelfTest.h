// `projectkey.pgm --selftest`, as the other platforms': the installed models load, and keys sent as the
// host sends them type 今天. Prints the result, with how long loading and the slowest key took, since the
// host lets a key through when its reply is late.
#pragma once

namespace ProjectKey::BigSystem {

// The exit code: 0 when it types 今天.
int SelfTest();

}  // namespace ProjectKey::BigSystem
