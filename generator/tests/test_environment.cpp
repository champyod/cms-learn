#include <cstdlib>

namespace {

struct SandboxTestOptOut {
  SandboxTestOptOut() {
    ::setenv("CMSLEARN_SANDBOX_ALLOW_BASELINE_WITHOUT_NSJAIL", "1", 1);
  }
};

const SandboxTestOptOut sandbox_test_opt_out;

}  // namespace
