#include <cms/generate/proof.hpp>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cms/error.hpp>

namespace cms::generate {
namespace {

constexpr std::string_view PROOF_FILE = "proof.v";
constexpr std::string_view VERDICT_FILE = "verdict.txt";

/// The proof is checked by the proof assistant, which can spend longer than a submitted program: it searches for a
/// argument a student never has to write. The wall clock is generous for that reason and is not the run half-limit.
constexpr int CHECK_WALL_SECONDS = 300;

auto write_text(const std::filesystem::path& path, std::string_view text) -> bool {
  const auto handle = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (handle < 0) {
    return false;
  }
  auto remaining = text;
  while (!remaining.empty()) {
    const auto written = write(handle, remaining.data(), remaining.size());
    if (written <= 0) {
      close(handle);
      return false;
    }
    remaining = remaining.substr(static_cast<std::size_t>(written));
  }
  close(handle);
  return true;
}

auto read_text(const std::filesystem::path& path) -> std::string {
  const auto handle = open(path.c_str(), O_RDONLY);
  if (handle < 0) {
    return {};
  }
  auto text = std::string{};
  auto chunk = std::string(4096, '\0');
  while (true) {
    const auto got = read(handle, chunk.data(), chunk.size());
    if (got <= 0) {
      break;
    }
    text.append(chunk.data(), static_cast<std::size_t>(got));
  }
  close(handle);
  return text;
}

auto first_line(std::string_view text) -> std::string {
  const auto end = text.find('\n');
  return std::string{end == std::string_view::npos ? text : text.substr(0, end)};
}

/// @return The configured command with the proof file appended, split on spaces, so a deployment names it once.
auto command_with_file(std::string_view command, std::string_view file) -> std::vector<std::string> {
  auto parts = std::vector<std::string>{};
  auto current = std::string{};
  for (const auto character : command) {
    if (character == ' ') {
      if (!current.empty()) {
        parts.push_back(current);
        current.clear();
      }
      continue;
    }
    current.push_back(character);
  }
  if (!current.empty()) {
    parts.push_back(current);
  }
  parts.push_back(std::string{file});
  return parts;
}

auto run_checking(const std::vector<std::string>& arguments, const std::filesystem::path& directory)
    -> int {
  const auto child = fork();
  if (child < 0) {
    return -1;
  }
  if (child == 0) {
    if (chdir(directory.c_str()) != 0) {
      _exit(127);
    }
    const auto verdict = open((directory / VERDICT_FILE).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (verdict < 0) {
      _exit(127);
    }
    dup2(verdict, STDOUT_FILENO);
    dup2(verdict, STDERR_FILENO);
    alarm(static_cast<unsigned int>(CHECK_WALL_SECONDS));
    auto argv = std::vector<char*>{};
    argv.reserve(arguments.size() + 1);
    for (const auto& argument : arguments) {
      argv.push_back(const_cast<char*>(argument.c_str()));
    }
    argv.push_back(nullptr);
    execvp(argv.front(), argv.data());
    _exit(127);
  }
  auto status = 0;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) {
      return -1;
    }
  }
  if (!WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

}  // namespace

/// @brief Checks a proof by running the configured proof assistant in this worker's own environment.
///
/// The worker already compiles and runs text a model wrote, and handles it as untrusted input; a proof file is the
/// same kind of material. The command is the deployment's, so the image that runs it is the deployment's too.
class ProcessProver final : public Prover {
 public:
  explicit ProcessProver(std::string command) : command_(std::move(command)) {}

  [[nodiscard]] auto check(std::string_view source) -> Result<void> override {
    const auto directory = std::filesystem::temp_directory_path() / ("cmslearn-proof-" + std::to_string(getpid()));
    auto cleanup = std::error_code{};
    std::filesystem::create_directories(directory, cleanup);
    struct Remove {
      const std::filesystem::path& path;
      ~Remove() {
        auto ignored = std::error_code{};
        std::filesystem::remove_all(path, ignored);
      }
    } remover{directory};
    if (cleanup) {
      return std::unexpected(Error::make(ErrorCode::unavailable,
                                        "no scratch directory for the proof: " + cleanup.message()));
    }
    if (!write_text(directory / PROOF_FILE, source)) {
      return std::unexpected(
          Error::make(ErrorCode::unavailable, "the proof's scratch file could not be written"));
    }
    const auto exit = run_checking(command_with_file(command_, PROOF_FILE), directory);
    const auto verdict = read_text(directory / VERDICT_FILE);
    if (exit == 0) {
      return {};
    }
    const auto said = first_line(verdict);
    return std::unexpected(Error::make(
        ErrorCode::invalid_argument,
        said.empty() ? "the prover refused the proof and wrote nothing (exit " + std::to_string(exit) + ")"
                     : "the prover refused the proof: " + said));
  }

 private:
  std::string command_;
};

auto make_process_prover(std::string command) -> std::unique_ptr<Prover> {
  return std::make_unique<ProcessProver>(std::move(command));
}

}  // namespace cms::generate
