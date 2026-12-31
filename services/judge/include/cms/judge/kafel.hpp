#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::judge::nsjail {

inline constexpr std::size_t MAX_KAFEL_POLICY_BYTES = 64U * 1024U;

/// @brief Parsed Kafel allowlist policy.
struct KafelPolicy {
  std::string name;
  std::string filename;
  std::vector<std::string> allowed_syscalls;
  std::string text;
};

/// @brief Validates a default-deny Kafel policy of the form `POLICY n { ERRNO(1) { ... }, ALLOW { ... } } USE n DEFAULT <deny action>`.
/// The policy may start with `#define NAME NUMBER` lines for syscalls the bundled Kafel table predates.
/// @param text Policy source.
/// @return Policy name or `invalid_argument` naming the syntax fault.
[[nodiscard]] auto validate_kafel_policy(std::string_view text) -> Result<std::string>;

/// @brief Loads and validates a Kafel policy file from the deploy directory.
/// @param directory Directory containing the policy files.
/// @param filename Policy file name (single relative token).
/// @return Parsed policy or an error.
[[nodiscard]] auto load_kafel_policy(const std::filesystem::path& directory,
                                     std::string_view filename) -> Result<KafelPolicy>;

/// @brief Reports whether the policy's allowlist includes @p syscall.
/// @param text Valid policy source.
/// @param syscall Syscall name.
/// @return True when the syscall is allowed; malformed policies yield false.
[[nodiscard]] auto kafel_permits(std::string_view text, std::string_view syscall) -> bool;

/// @brief Reports whether the policy omits every network egress syscall.
/// @param text Valid policy source.
/// @return True when the allowlist contains no socket, connect, bind, listen, accept, or send family
/// call. AF_UNIX `socketpair` and `recvfrom` are IPC primitives a runtime needs and do not count.
[[nodiscard]] auto kafel_forbids_network(std::string_view text) -> bool;

}  // namespace cms::judge::nsjail
