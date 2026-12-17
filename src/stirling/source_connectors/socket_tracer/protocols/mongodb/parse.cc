/*
 * Copyright 2018- The Pixie Authors.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <string>
#include <string_view>
#include <utility>

#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/decode.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/types.h"
#include "src/stirling/utils/binary_decoder.h"

namespace px {
namespace stirling {
namespace protocols {
namespace mongodb {

ParseState ParseFrame(message_type_t type, std::string_view* buf, Frame* frame, State* state) {
  if (type != message_type_t::kRequest && type != message_type_t::kResponse) {
    return ParseState::kInvalid;
  }

  if (buf->size() < mongodb::kHeaderLength) {
    return ParseState::kNeedsMoreData;
  }

  BinaryDecoder header_decoder(*buf);

  // Get the length of the packet. This length includes the 16-byte standard message header.
  // Validate bounds before casting to size_t so sub-header or negative lengths cannot underflow.
  PX_ASSIGN_OR(frame->length, header_decoder.ExtractLEInt<int32_t>(), return ParseState::kInvalid);
  if (frame->length < mongodb::kHeaderLength || frame->length > mongodb::kMaxMessageSize) {
    return ParseState::kInvalid;
  }

  const size_t frame_length = static_cast<size_t>(frame->length);
  if (buf->size() < frame_length) {
    return ParseState::kNeedsMoreData;
  }

  // Get the Request ID, Response To, and opCode.
  PX_ASSIGN_OR(frame->request_id, header_decoder.ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  PX_ASSIGN_OR(frame->response_to, header_decoder.ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  PX_ASSIGN_OR(frame->op_code, header_decoder.ExtractLEInt<int32_t>(), return ParseState::kInvalid);

  // Make sure the opCode is a valid type for MongoDB.
  Type frame_type = static_cast<Type>(frame->op_code);
  if (!(frame_type == Type::kOPMsg || frame_type == Type::kOPReply ||
        frame_type == Type::kOPUpdate || frame_type == Type::kOPInsert ||
        frame_type == Type::kReserved || frame_type == Type::kOPQuery ||
        frame_type == Type::kOPGetMore || frame_type == Type::kOPDelete ||
        frame_type == Type::kOPKillCursors || frame_type == Type::kOPCompressed)) {
    return ParseState::kInvalid;
  }

  // Slice the exact payload for this frame so payload decoding cannot read into subsequent frames
  // or leave unconsumed bytes on the TCP stream.
  std::string_view payload =
      buf->substr(mongodb::kHeaderLength, frame_length - mongodb::kHeaderLength);
  BinaryDecoder payload_decoder(payload);

  ParseState parse_state = mongodb::ProcessPayload(type, &payload_decoder, frame);
  if (parse_state == ParseState::kIgnored) {
    buf->remove_prefix(frame_length);
    return ParseState::kIgnored;
  }
  if (parse_state == ParseState::kSuccess) {
    buf->remove_prefix(frame_length);

    if (type == message_type_t::kRequest) {
      state->stream_order.push_back(std::pair(frame->request_id, false));
    }
  }

  return parse_state;
}

}  // namespace mongodb

template <>
ParseState ParseFrame(message_type_t type, std::string_view* buf, mongodb::Frame* frame,
                      mongodb::StateWrapper* state) {
  return mongodb::ParseFrame(type, buf, frame, &state->global);
}

template <>
size_t FindFrameBoundary<mongodb::Frame>(message_type_t, std::string_view, size_t,
                                         mongodb::StateWrapper*) {
  // Not implemented.
  return std::string::npos;
}

template <>
mongodb::stream_id_t GetStreamID(mongodb::Frame* frame) {
  if (frame->response_to == 0) {
    return frame->request_id;
  }

  return frame->response_to;
}

}  // namespace protocols
}  // namespace stirling
}  // namespace px
