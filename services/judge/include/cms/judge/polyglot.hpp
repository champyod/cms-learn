#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {

inline constexpr std::size_t MAX_MANIFEST_BYTES = 256U * 1024U;
inline constexpr std::int32_t POLYGLOT_MANIFEST_SCHEMA = 1;
inline constexpr std::size_t POLYGLOT_PROFILE_COUNT = 10;

/// @brief One manifest-driven language profile.
struct PolyglotProfile {
  wire::LanguageId language{wire::LanguageId::unspecified};
  std::string id_token;
  std::string kind;
  std::string source_filename;
  std::string binary_name;
  std::vector<std::string> compile_argv;
  std::vector<std::string> run_argv;
  std::string kafel_compile;
  std::string kafel_run;
};

/// @brief Sandbox program profile for a checker or interactor.
struct SandboxProgramProfile {
  std::vector<std::string> argv;
  std::string kafel;
  bool clone_newnet{true};
  bool network_isolated{true};
};

/// @brief Global sandbox limits declared by the manifest.
struct ManifestLimits {
  std::int64_t rlimit_nproc{64};
  std::int64_t rlimit_nofile{64};
  std::string rootfs_source{"/"};
  std::string rootfs_target{"/"};
  std::string workdir{"/work"};
  bool read_only_rootfs{true};
  bool writable_workdir{true};
  bool clone_newnet{true};
};

/// @brief Parsed and validated `deploy/nsjail/languages.json`.
struct PolyglotManifest {
  std::int32_t schema_version{0};
  std::string sandbox_profile_version;
  ManifestLimits limits;
  std::vector<PolyglotProfile> languages;
  SandboxProgramProfile checker;
  SandboxProgramProfile interactor;
};

/// @brief Parses a polyglot manifest, rejecting malformed JSON and missing or duplicate profiles.
/// @param json_text Manifest contents.
/// @return Validated manifest or `invalid_argument` naming the fault.
[[nodiscard]] auto parse_polyglot_manifest(std::string_view json_text)
    -> Result<PolyglotManifest>;

/// @brief Reads and parses a polyglot manifest file.
/// @param path Manifest path.
/// @return Validated manifest or an error.
[[nodiscard]] auto load_polyglot_manifest(const std::filesystem::path& path)
    -> Result<PolyglotManifest>;

/// @brief Finds the profile for a language id.
/// @param manifest Parsed manifest.
/// @param language Language identifier.
/// @return Profile pointer or `not_found`.
[[nodiscard]] auto find_profile(const PolyglotManifest& manifest, wire::LanguageId language)
    -> Result<const PolyglotProfile*>;

/// @brief Expands `{placeholder}` tokens in an argv template.
/// @param template_argv Argv with placeholders.
/// @param substitutions Placeholder name to value map.
/// @return Expanded argv or `invalid_argument` for an unknown or unterminated placeholder.
[[nodiscard]] auto expand_argv(const std::vector<std::string>& template_argv,
                               const std::map<std::string, std::string>& substitutions)
    -> Result<std::vector<std::string>>;

}  // namespace cms::judge::nsjail
