#include <cms/ctl/cli.hpp>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

namespace cms::ctl {
namespace {

constexpr std::string_view USAGE =
    "Usage: cmsctl [global flags] <command>\n"
    "\n"
    "Global flags:\n"
    "  --endpoint <host:port> Admin mTLS endpoint (default: 127.0.0.1:8444)\n"
    "  --cert <path>         Operator client certificate (overrides CMSCTL_MTLS_CERT_FILE)\n"
    "  --key <path>          Operator client key (overrides CMSCTL_MTLS_KEY_FILE)\n"
    "  --ca <path>           step-ca bundle (overrides CMSCTL_MTLS_CA_FILE)\n"
    "  --server-san <san>    Expected control server SAN (default: cms-control)\n"
    "  --socket <path>       Legacy admin Unix socket (default: /run/cmslearn/admin.sock)\n"
    "  --json                Emit raw JSON response\n"
    "  --request-id <id>     Propagate correlation request ID\n"
    "  --traceparent <tp>    Propagate W3C traceparent header\n"
    "  --help                Show help\n"
    "  --version             Show version\n"
    "\n"
    "Commands:\n"
    "  whoami\n"
    "  settings plan (--desired-json <json> | --file <path>) [--summary <text>] [--idempotency-key <key>]\n"
    "  settings diff --from <version> --to <version>\n"
    "  settings apply --plan-id <id> [--expected-digest <sha256>] [--idempotency-key <key>]\n"
    "  settings rollback --to-version <version> --reason <text> [--idempotency-key <key>]\n"
    "  secrets rotate [--new-master-key-id <id>] [--reason <text>] [--idempotency-key <key>]\n"
    "  audit verify [--from-seq <n>] [--to-seq <n>]\n"
    "  audit checkpoint [--up-to-seq <n>] [--idempotency-key <key>]\n"
    "  health\n";

[[nodiscard]] auto next_value(std::span<const std::string_view> args, std::size_t& idx,
                              std::string_view flag) -> Result<std::string_view> {
  if (idx + 1 >= args.size()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "missing value for flag: " + std::string{flag}));
  }
  ++idx;
  return args[idx];
}

[[nodiscard]] auto parse_int64(std::string_view text, std::string_view flag)
    -> Result<std::int64_t> {
  std::int64_t val = 0;
  const auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), val);
  if (ec != std::errc{} || ptr != text.data() + text.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "invalid integer for " + std::string{flag} + ": " +
                                           std::string{text}));
  }
  return val;
}

[[nodiscard]] auto read_file_text(std::string_view path) -> Result<std::string> {
  const std::filesystem::path file_path{path};
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file_path, ec) || ec) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "file must be a readable regular file: " +
                                                     std::string{path}));
  }
  const auto file_size = std::filesystem::file_size(file_path, ec);
  if (ec) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cannot stat file: " + std::string{path}));
  }
  if (file_size > MAX_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "file exceeds 1 MiB limit: " + std::string{path}));
  }
  std::ifstream input{file_path, std::ios::binary};
  if (!input.is_open()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "cannot open file: " + std::string{path}));
  }
  std::string out(MAX_FRAME_BYTES + 1, '\0');
  input.read(out.data(), static_cast<std::streamsize>(out.size()));
  if (input.bad()) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "failed reading file: " + std::string{path}));
  }
  const auto read_count = static_cast<std::size_t>(input.gcount());
  if (read_count > MAX_FRAME_BYTES) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "file exceeds 1 MiB limit: " + std::string{path}));
  }
  out.resize(read_count);
  return out;
}

void append_kv(std::string& obj, bool& first, std::string_view key, std::string_view raw_value) {
  if (!first) {
    obj.push_back(',');
  }
  first = false;
  obj.append(json_quote(key));
  obj.push_back(':');
  obj.append(raw_value);
}

}  // namespace

auto usage_text() -> std::string_view { return USAGE; }

auto parse_cli_args(std::span<const std::string_view> args) -> Result<ParsedCommand> {
  ParsedCommand cmd;
  std::size_t i = 1;
  while (i < args.size()) {
    const std::string_view tok = args[i];
    if (tok == "--help" || tok == "-h") {
      cmd.show_help = true;
      return cmd;
    }
    if (tok == "--version" || tok == "-V") {
      cmd.show_version = true;
      return cmd;
    }
    if (tok == "--json") {
      cmd.json_output = true;
      ++i;
      continue;
    }
    if (tok == "--socket") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.socket_path = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--endpoint") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.admin_endpoint = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--cert") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.cert_file = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--key") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.key_file = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--ca") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.ca_file = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--server-san") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.server_san = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--request-id") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.request_id = std::string{*val};
      ++i;
      continue;
    }
    if (tok == "--traceparent") {
      auto val = next_value(args, i, tok);
      if (!val.has_value()) {
        return std::unexpected(val.error());
      }
      cmd.traceparent = std::string{*val};
      ++i;
      continue;
    }
    break;
  }

  if (i >= args.size()) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "missing command"));
  }
  const std::string_view group = args[i++];
  if (group == "whoami") {
    cmd.method = "WhoAmI";
    cmd.params_json = "{}";
    return cmd;
  }
  if (group == "health") {
    cmd.method = "GetServiceHealth";
    cmd.params_json = "{}";
    return cmd;
  }

  if (group == "settings") {
    if (i >= args.size()) {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "missing settings subcommand"));
    }
    const std::string_view sub = args[i++];
    if (sub == "plan") {
      std::string desired_json;
      std::string summary = "cmsctl settings plan";
      std::string idem_key;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--desired-json") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          desired_json = std::string{*val};
        } else if (flag == "--file") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto content = read_file_text(*val);
          if (!content.has_value()) {
            return std::unexpected(content.error());
          }
          desired_json = std::move(*content);
        } else if (flag == "--summary") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          summary = std::string{*val};
        } else if (flag == "--idempotency-key") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          idem_key = std::string{*val};
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for settings plan: " + std::string{flag}));
        }
      }
      if (desired_json.empty()) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "settings plan requires --desired-json or --file"));
      }
      std::string obj = "{";
      bool first = true;
      append_kv(obj, first, "desired_config_json", json_quote(desired_json));
      append_kv(obj, first, "idempotency_key", json_quote(idem_key));
      append_kv(obj, first, "summary", json_quote(summary));
      obj.push_back('}');
      cmd.method = "PlanConfig";
      cmd.params_json = std::move(obj);
      return cmd;
    }
    if (sub == "diff") {
      std::int64_t from_ver = 0;
      std::int64_t to_ver = 0;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--from") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          from_ver = *parsed;
        } else if (flag == "--to") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          to_ver = *parsed;
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for settings diff: " + std::string{flag}));
        }
      }
      if (from_ver <= 0 || to_ver <= 0) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "settings diff requires positive --from and --to"));
      }
      cmd.method = "DiffConfig";
      cmd.params_json =
          "{\"from_version\":" + std::to_string(from_ver) + ",\"to_version\":" +
          std::to_string(to_ver) + "}";
      return cmd;
    }
    if (sub == "apply") {
      std::string plan_id;
      std::string expected_digest;
      std::string idem_key;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--plan-id") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          plan_id = std::string{*val};
        } else if (flag == "--expected-digest") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          expected_digest = std::string{*val};
        } else if (flag == "--idempotency-key") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          idem_key = std::string{*val};
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for settings apply: " + std::string{flag}));
        }
      }
      if (plan_id.empty()) {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument, "settings apply requires --plan-id"));
      }
      std::string obj = "{";
      bool first = true;
      append_kv(obj, first, "expected_plan_digest_sha256", json_quote(expected_digest));
      append_kv(obj, first, "idempotency_key", json_quote(idem_key));
      append_kv(obj, first, "plan_id", json_quote(plan_id));
      obj.push_back('}');
      cmd.method = "ApplyConfig";
      cmd.params_json = std::move(obj);
      return cmd;
    }
    if (sub == "rollback") {
      std::int64_t target_version = 0;
      std::string reason;
      std::string idem_key;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--to-version") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          target_version = *parsed;
        } else if (flag == "--reason") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          reason = std::string{*val};
        } else if (flag == "--idempotency-key") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          idem_key = std::string{*val};
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for settings rollback: " + std::string{flag}));
        }
      }
      if (target_version <= 0 || reason.empty()) {
        return std::unexpected(Error::make(
            ErrorCode::invalid_argument,
            "settings rollback requires positive --to-version and non-empty --reason"));
      }
      std::string obj = "{";
      bool first = true;
      append_kv(obj, first, "idempotency_key", json_quote(idem_key));
      append_kv(obj, first, "reason", json_quote(reason));
      append_kv(obj, first, "target_version", std::to_string(target_version));
      obj.push_back('}');
      cmd.method = "RollbackConfig";
      cmd.params_json = std::move(obj);
      return cmd;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "unknown settings subcommand: " + std::string{sub}));
  }

  if (group == "secrets") {
    if (i >= args.size() || args[i++] != "rotate") {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "secrets supports only 'rotate'"));
    }
    std::string new_key_id;
    std::string reason = "cmsctl seal key rotation";
    std::string idem_key;
    for (; i < args.size(); ++i) {
      const std::string_view flag = args[i];
      if (flag == "--new-master-key-id") {
        auto val = next_value(args, i, flag);
        if (!val.has_value()) {
          return std::unexpected(val.error());
        }
        new_key_id = std::string{*val};
      } else if (flag == "--reason") {
        auto val = next_value(args, i, flag);
        if (!val.has_value()) {
          return std::unexpected(val.error());
        }
        reason = std::string{*val};
      } else if (flag == "--idempotency-key") {
        auto val = next_value(args, i, flag);
        if (!val.has_value()) {
          return std::unexpected(val.error());
        }
        idem_key = std::string{*val};
      } else if (flag == "--json") {
        cmd.json_output = true;
      } else {
        return std::unexpected(
            Error::make(ErrorCode::invalid_argument,
                        "unknown flag for secrets rotate: " + std::string{flag}));
      }
    }
    std::string obj = "{";
    bool first = true;
    append_kv(obj, first, "idempotency_key", json_quote(idem_key));
    append_kv(obj, first, "new_master_key_id", json_quote(new_key_id));
    append_kv(obj, first, "reason", json_quote(reason));
    obj.push_back('}');
    cmd.method = "RotateSealKey";
    cmd.params_json = std::move(obj);
    return cmd;
  }

  if (group == "audit") {
    if (i >= args.size()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "missing audit subcommand"));
    }
    const std::string_view sub = args[i++];
    if (sub == "verify") {
      std::int64_t from_seq = 0;
      std::int64_t to_seq = 0;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--from-seq") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          from_seq = *parsed;
        } else if (flag == "--to-seq") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          to_seq = *parsed;
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for audit verify: " + std::string{flag}));
        }
      }
      cmd.method = "VerifyAuditChain";
      cmd.params_json =
          "{\"from_seq\":" + std::to_string(from_seq) + ",\"to_seq\":" + std::to_string(to_seq) +
          "}";
      return cmd;
    }
    if (sub == "checkpoint") {
      std::int64_t up_to_seq = 0;
      std::string idem_key;
      for (; i < args.size(); ++i) {
        const std::string_view flag = args[i];
        if (flag == "--up-to-seq") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          auto parsed = parse_int64(*val, flag);
          if (!parsed.has_value()) {
            return std::unexpected(parsed.error());
          }
          up_to_seq = *parsed;
        } else if (flag == "--idempotency-key") {
          auto val = next_value(args, i, flag);
          if (!val.has_value()) {
            return std::unexpected(val.error());
          }
          idem_key = std::string{*val};
        } else if (flag == "--json") {
          cmd.json_output = true;
        } else {
          return std::unexpected(
              Error::make(ErrorCode::invalid_argument,
                          "unknown flag for audit checkpoint: " + std::string{flag}));
        }
      }
      std::string obj = "{";
      bool first = true;
      append_kv(obj, first, "idempotency_key", json_quote(idem_key));
      append_kv(obj, first, "up_to_seq", std::to_string(up_to_seq));
      obj.push_back('}');
      cmd.method = "CreateAuditCheckpoint";
      cmd.params_json = std::move(obj);
      return cmd;
    }
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument,
                    "unknown audit subcommand: " + std::string{sub}));
  }

  return std::unexpected(
      Error::make(ErrorCode::invalid_argument, "unknown command: " + std::string{group}));
}

}  // namespace cms::ctl
