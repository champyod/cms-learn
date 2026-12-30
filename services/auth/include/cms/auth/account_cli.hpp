#pragma once

namespace cms::auth {

/// @brief Runs the create-account and list-accounts operator subcommands over local mTLS gRPC.
/// @param argc Argument count from main, including the executable name.
/// @param argv Argument vector from main.
/// @return Process exit code.
[[nodiscard]] auto run_account_cli(int argc, char** argv) -> int;

}  // namespace cms::auth
