#include <cms/generate/wire.hpp>

#include "proto_wire.hpp"

#include <string>

namespace cms::generate {
namespace {

using wire_detail::append_string;
using wire_detail::append_timestamp;
using wire_detail::append_uint;
using wire_detail::Reader;
using wire_detail::WireType;

auto decode_task_ref(std::span<const std::uint8_t> bytes, std::string& task_id,
                     std::int32_t& task_version) -> Result<void> {
  auto reader = Reader{bytes};
  while (!reader.empty()) {
    auto field = std::uint32_t{0};
    auto type = WireType::varint;
    if (const auto key = reader.read_key(field, type); !key) {
      return key;
    }
    if (field == 1 && type == WireType::length_delimited) {
      if (const auto read = reader.read_string(task_id); !read) {
        return read;
      }
    } else if (field == 2 && type == WireType::varint) {
      auto value = std::uint64_t{0};
      if (const auto read = reader.read_varint(value); !read) {
        return read;
      }
      task_version = static_cast<std::int32_t>(value);
    } else if (const auto skipped = reader.skip(type); !skipped) {
      return skipped;
    }
  }
  return {};
}

}  // namespace

auto encode_generator_job_command(const GeneratorJobCommand& command) -> std::vector<std::uint8_t> {
  auto out = std::vector<std::uint8_t>{};
  append_string(out, 1, command.idempotency_key);
  if (command.job_id != 0) {
    append_uint(out, 2, static_cast<std::uint64_t>(command.job_id));
  }
  auto ref = std::vector<std::uint8_t>{};
  append_string(ref, 1, command.task_id);
  if (command.task_version != 0) {
    append_uint(ref, 2, static_cast<std::uint64_t>(command.task_version));
  }
  if (!ref.empty()) {
    wire_detail::append_bytes(out, 3, ref);
  }
  append_string(out, 4, command.request_id);
  append_string(out, 5, command.traceparent);
  append_timestamp(out, 6, command.deadline_unix_ms);
  append_timestamp(out, 7, command.enqueued_unix_ms);
  return out;
}

auto decode_generator_job_command(std::span<const std::uint8_t> payload)
    -> Result<GeneratorJobCommand> {
  auto command = GeneratorJobCommand{};
  auto reader = Reader{payload};
  while (!reader.empty()) {
    auto field = std::uint32_t{0};
    auto type = WireType::varint;
    if (const auto key = reader.read_key(field, type); !key) {
      return std::unexpected(key.error());
    }
    switch (field) {
      case 1:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand.idempotency_key is not a string"));
        }
        if (const auto read = reader.read_string(command.idempotency_key); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 2:
        if (type != WireType::varint) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand.job_id is not a varint"));
        }
        {
          auto value = std::uint64_t{0};
          if (const auto read = reader.read_varint(value); !read) {
            return std::unexpected(read.error());
          }
          command.job_id = static_cast<std::int64_t>(value);
        }
        break;
      case 3: {
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand.task_ref is not a message"));
        }
        auto bytes = std::span<const std::uint8_t>{};
        if (const auto read = reader.read_length_delimited(bytes); !read) {
          return std::unexpected(read.error());
        }
        if (const auto ref = decode_task_ref(bytes, command.task_id, command.task_version); !ref) {
          return std::unexpected(ref.error());
        }
        break;
      }
      case 4:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand.request_id is not a string"));
        }
        if (const auto read = reader.read_string(command.request_id); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 5:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand.traceparent is not a string"));
        }
        if (const auto read = reader.read_string(command.traceparent); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 6:
      case 7: {
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorJobCommand timestamp is not a message"));
        }
        auto bytes = std::span<const std::uint8_t>{};
        if (const auto read = reader.read_length_delimited(bytes); !read) {
          return std::unexpected(read.error());
        }
        const auto parsed = wire_detail::timestamp_to_ms(bytes);
        if (!parsed) {
          return std::unexpected(parsed.error());
        }
        if (field == 6) {
          command.deadline_unix_ms = *parsed;
        } else {
          command.enqueued_unix_ms = *parsed;
        }
        break;
      }
      default:
        if (const auto skipped = reader.skip(type); !skipped) {
          return std::unexpected(skipped.error());
        }
        break;
    }
  }
  if (command.deadline_unix_ms <= 0) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                       "GeneratorJobCommand.deadline_at is required and must be positive"));
  }
  return command;
}

auto encode_generator_cancel_command(const GeneratorCancelCommand& command)
    -> std::vector<std::uint8_t> {
  auto out = std::vector<std::uint8_t>{};
  append_string(out, 1, command.idempotency_key);
  if (command.job_id != 0) {
    append_uint(out, 2, static_cast<std::uint64_t>(command.job_id));
  }
  append_string(out, 3, command.cancel_reason);
  append_string(out, 4, command.request_id);
  append_string(out, 5, command.traceparent);
  append_timestamp(out, 6, command.requested_unix_ms);
  return out;
}

auto decode_generator_cancel_command(std::span<const std::uint8_t> payload)
    -> Result<GeneratorCancelCommand> {
  auto command = GeneratorCancelCommand{};
  auto reader = Reader{payload};
  while (!reader.empty()) {
    auto field = std::uint32_t{0};
    auto type = WireType::varint;
    if (const auto key = reader.read_key(field, type); !key) {
      return std::unexpected(key.error());
    }
    switch (field) {
      case 1:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand.idempotency_key is not a string"));
        }
        if (const auto read = reader.read_string(command.idempotency_key); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 2:
        if (type != WireType::varint) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand.job_id is not a varint"));
        }
        {
          auto value = std::uint64_t{0};
          if (const auto read = reader.read_varint(value); !read) {
            return std::unexpected(read.error());
          }
          command.job_id = static_cast<std::int64_t>(value);
        }
        break;
      case 3:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand.cancel_reason is not a string"));
        }
        if (const auto read = reader.read_string(command.cancel_reason); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 4:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand.request_id is not a string"));
        }
        if (const auto read = reader.read_string(command.request_id); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 5:
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand.traceparent is not a string"));
        }
        if (const auto read = reader.read_string(command.traceparent); !read) {
          return std::unexpected(read.error());
        }
        break;
      case 6: {
        if (type != WireType::length_delimited) {
          return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                             "GeneratorCancelCommand timestamp is not a message"));
        }
        auto bytes = std::span<const std::uint8_t>{};
        if (const auto read = reader.read_length_delimited(bytes); !read) {
          return std::unexpected(read.error());
        }
        const auto parsed = wire_detail::timestamp_to_ms(bytes);
        if (!parsed) {
          return std::unexpected(parsed.error());
        }
        command.requested_unix_ms = *parsed;
        break;
      }
      default:
        if (const auto skipped = reader.skip(type); !skipped) {
          return std::unexpected(skipped.error());
        }
        break;
    }
  }
  return command;
}

}  // namespace cms::generate
