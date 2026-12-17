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

#include <libbson-1.0/bson.h>
#include <rapidjson/document.h>
#include <zlib.h>

#include <limits>
#include <string>
#include <string_view>
#include <utility>

#include <absl/strings/match.h>
#include <absl/strings/substitute.h>
#include "src/common/base/base.h"
#include "src/common/base/utils.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/decode.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/types.h"
#include "src/stirling/utils/binary_decoder.h"

namespace px {
namespace stirling {
namespace protocols {
namespace mongodb {

namespace {

enum class DecompressStatus {
  kOk,
  kExceededMaxOutput,
  kCorruptOrTruncated,
};

// Streams RFC 1950 zlib decompression in fixed-size stack chunks, strictly capping output at
// max_output_bytes without trusting or pre-allocating the wire header's uncompressedSize.
DecompressStatus InflateZlibBounded(std::string_view compressed, size_t max_output_bytes,
                                    std::string* out) {
  out->clear();
  if (compressed.empty() || compressed.size() > std::numeric_limits<uInt>::max()) {
    return DecompressStatus::kCorruptOrTruncated;
  }

  z_stream zs = {};
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.data()));
  zs.avail_in = static_cast<uInt>(compressed.size());

  if (inflateInit(&zs) != Z_OK) {
    return DecompressStatus::kCorruptOrTruncated;
  }
  DEFER(inflateEnd(&zs));

  constexpr size_t kChunkSize = 16 * 1024;
  uint8_t chunk[kChunkSize];

  int ret = Z_OK;
  while (ret == Z_OK) {
    zs.next_out = chunk;
    zs.avail_out = sizeof(chunk);
    ret = inflate(&zs, Z_NO_FLUSH);
    const size_t produced = sizeof(chunk) - zs.avail_out;
    if (produced > 0) {
      if (out->size() + produced > max_output_bytes) {
        out->append(reinterpret_cast<const char*>(chunk), max_output_bytes - out->size());
        return DecompressStatus::kExceededMaxOutput;
      }
      out->append(reinterpret_cast<const char*>(chunk), produced);
    }
    if (ret == Z_BUF_ERROR) {
      return DecompressStatus::kCorruptOrTruncated;
    }
  }

  if (ret != Z_STREAM_END || zs.avail_in != 0) {
    return DecompressStatus::kCorruptOrTruncated;
  }
  return DecompressStatus::kOk;
}

ParseState ExtractOkStatus(const rapidjson::Document& doc, std::string* status_out) {
  auto itr = doc.FindMember("ok");
  if (itr == doc.MemberEnd()) {
    return ParseState::kInvalid;
  }

  if (itr->value.IsObject() && !itr->value.ObjectEmpty()) {
    auto member = itr->value.MemberBegin();
    if (!member->name.IsString() || !member->value.IsString()) {
      return ParseState::kInvalid;
    }
    *status_out =
        absl::Substitute("ok: {$0: $1}", member->name.GetString(), member->value.GetString());
    return ParseState::kSuccess;
  }
  if (itr->value.IsInt64()) {
    *status_out = absl::Substitute("ok: $0", itr->value.GetInt64());
    return ParseState::kSuccess;
  }
  if (itr->value.IsUint64()) {
    *status_out = absl::Substitute("ok: $0", itr->value.GetUint64());
    return ParseState::kSuccess;
  }
  if (itr->value.IsDouble()) {
    *status_out = absl::Substitute("ok: $0", itr->value.GetDouble());
    return ParseState::kSuccess;
  }
  if (itr->value.IsBool()) {
    *status_out = absl::Substitute("ok: $0", itr->value.GetBool() ? 1 : 0);
    return ParseState::kSuccess;
  }
  return ParseState::kInvalid;
}

ParseState ClassifyCommandOrResponseDoc(message_type_t type, const char* json, Frame* frame) {
  rapidjson::Document doc;
  doc.Parse(json);
  if (doc.HasParseError() || !doc.IsObject() || doc.ObjectEmpty()) {
    return ParseState::kInvalid;
  }

  auto first_member = doc.MemberBegin();
  if (!first_member->name.IsString()) {
    return ParseState::kInvalid;
  }
  std::string_view op_msg_type(first_member->name.GetString(),
                               first_member->name.GetStringLength());
  if (op_msg_type.empty()) {
    return ParseState::kInvalid;
  }

  if (type == message_type_t::kRequest && frame->response_to == 0) {
    // Legacy OP_QUERY command wrappers may nest the command inside {"$query": {...}}.
    if (op_msg_type == "$query" && first_member->value.IsObject() &&
        !first_member->value.ObjectEmpty()) {
      auto nested = first_member->value.MemberBegin();
      if (nested->name.IsString() && nested->name.GetStringLength() > 0) {
        op_msg_type = std::string_view(nested->name.GetString(), nested->name.GetStringLength());
      }
    }
    frame->op_msg_type = std::string(op_msg_type);
    if (op_msg_type == kHello || op_msg_type == kIsMaster || op_msg_type == kIsMasterAlternate) {
      frame->is_handshake = true;
    }
    return ParseState::kSuccess;
  }

  if (op_msg_type == kCursor) {
    frame->op_msg_type = std::string(op_msg_type);
    return ParseState::kSuccess;
  }
  if (op_msg_type == kHello || op_msg_type == kIsMaster || op_msg_type == kIsMasterAlternate) {
    frame->is_handshake = true;
    if (ExtractOkStatus(doc, &frame->op_msg_type) != ParseState::kSuccess) {
      frame->op_msg_type = std::string(op_msg_type);
    }
    return ParseState::kSuccess;
  }

  return ExtractOkStatus(doc, &frame->op_msg_type);
}

ParseState ExtractBSONDocumentAsJson(BinaryDecoder* decoder, std::string* json_out,
                                     bool allow_four_byte_empty) {
  if (decoder->BufSize() < kSectionLengthSize) {
    return ParseState::kInvalid;
  }

  const int32_t document_length = utils::LEndianBytesToInt<int32_t, 4>(decoder->Buf());
  if (document_length < kSectionLengthSize || document_length > kMaxBSONObjSize ||
      static_cast<size_t>(document_length) > decoder->BufSize()) {
    return ParseState::kInvalid;
  }

  PX_ASSIGN_OR(std::string_view doc_bytes, decoder->ExtractString<char>(document_length),
               return ParseState::kInvalid);

  if (doc_bytes.length() == kSectionLengthSize) {
    if (!allow_four_byte_empty) {
      return ParseState::kInvalid;
    }
    json_out->clear();
    return ParseState::kSuccess;
  }

  bson_t* bson_doc =
      bson_new_from_data(reinterpret_cast<const uint8_t*>(doc_bytes.data()), document_length);
  if (bson_doc == nullptr) {
    return ParseState::kInvalid;
  }
  DEFER(bson_destroy(bson_doc));

  char* json = bson_as_canonical_extended_json(bson_doc, nullptr);
  if (json == nullptr) {
    return ParseState::kInvalid;
  }
  DEFER(bson_free(json));

  *json_out = json;
  return ParseState::kSuccess;
}

std::string MakeOpCompressedDiagnosticJson(int32_t original_opcode, uint8_t compressor_id,
                                           size_t compressed_size,
                                           int32_t declared_uncompressed_size,
                                           size_t actual_uncompressed_size, std::string_view status,
                                           std::string_view reason) {
  if (reason.empty()) {
    return absl::Substitute(
        R"({"$$op_compressed":{"originalOpcode":$0,"compressorId":$1,"compressedSize":$2,"declaredUncompressedSize":$3,"status":"$4"}})",
        original_opcode, static_cast<uint32_t>(compressor_id), compressed_size,
        declared_uncompressed_size, status);
  }
  return absl::Substitute(
      R"({"$$op_compressed":{"originalOpcode":$0,"compressorId":$1,"compressedSize":$2,"declaredUncompressedSize":$3,"actualUncompressedSize":$4,"status":"$5","reason":"$6"}})",
      original_opcode, static_cast<uint32_t>(compressor_id), compressed_size,
      declared_uncompressed_size, actual_uncompressed_size, status, reason);
}

}  // namespace

ParseState ProcessOpMsg(message_type_t type, BinaryDecoder* decoder, Frame* frame) {
  PX_ASSIGN_OR(uint32_t flag_bits, decoder->ExtractLEInt<uint32_t>(), return ParseState::kInvalid);

  // Find relevant flag bit information and ensure remaining required bits are not set.
  // Bits 0-15 are required and bits 16-31 are optional.
  frame->checksum_present = (flag_bits & kChecksumBitmask) == kChecksumBitmask;
  frame->more_to_come = (flag_bits & kMoreToComeBitmask) == kMoreToComeBitmask;
  frame->exhaust_allowed = (flag_bits & kExhaustAllowedBitmask) == kExhaustAllowedBitmask;
  if (flag_bits & kRequiredUnsetBitmask) {
    return ParseState::kInvalid;
  }

  const size_t checksum_bytes = frame->checksum_present ? sizeof(uint32_t) : 0;
  if (decoder->BufSize() < checksum_bytes) {
    return ParseState::kInvalid;
  }

  const size_t sections_bytes = decoder->BufSize() - checksum_bytes;
  if (sections_bytes == 0) {
    return ParseState::kInvalid;
  }
  PX_ASSIGN_OR(std::string_view sections_buf, decoder->ExtractString<char>(sections_bytes),
               return ParseState::kInvalid);
  BinaryDecoder sections_decoder(sections_buf);

  while (!sections_decoder.eof()) {
    mongodb::Section section;
    PX_ASSIGN_OR(section.kind, sections_decoder.ExtractLEInt<uint8_t>(),
                 return ParseState::kInvalid);

    std::string_view section_docs_buf;
    if (static_cast<SectionKind>(section.kind) == SectionKind::kSectionKindZero) {
      if (sections_decoder.BufSize() < kSectionLengthSize) {
        return ParseState::kInvalid;
      }
      section.length = utils::LEndianBytesToInt<int32_t, 4>(sections_decoder.Buf());
      if (section.length < kSectionLengthSize || section.length > kMaxBSONObjSize ||
          static_cast<size_t>(section.length) > sections_decoder.BufSize()) {
        return ParseState::kInvalid;
      }
      PX_ASSIGN_OR(section_docs_buf, sections_decoder.ExtractString<char>(section.length),
                   return ParseState::kInvalid);
    } else if (static_cast<SectionKind>(section.kind) == SectionKind::kSectionKindOne) {
      PX_ASSIGN_OR(section.length, sections_decoder.ExtractLEInt<int32_t>(),
                   return ParseState::kInvalid);
      if (section.length < kSectionLengthSize ||
          static_cast<size_t>(section.length - kSectionLengthSize) > sections_decoder.BufSize()) {
        return ParseState::kInvalid;
      }
      PX_ASSIGN_OR(std::string_view kind1_body,
                   sections_decoder.ExtractString<char>(section.length - kSectionLengthSize),
                   return ParseState::kInvalid);
      BinaryDecoder kind1_decoder(kind1_body);

      PX_ASSIGN_OR(std::string_view seq_identifier, kind1_decoder.ExtractStringUntil('\0'),
                   return ParseState::kInvalid);
      if (seq_identifier != "documents" && seq_identifier != "updates" &&
          seq_identifier != "deletes") {
        return ParseState::kInvalid;
      }
      section_docs_buf = kind1_decoder.Buf();
    } else {
      return ParseState::kInvalid;
    }

    BinaryDecoder docs_decoder(section_docs_buf);
    while (!docs_decoder.eof()) {
      std::string json_doc;
      ParseState doc_state =
          ExtractBSONDocumentAsJson(&docs_decoder, &json_doc, /*allow_four_byte_empty=*/true);
      if (doc_state != ParseState::kSuccess) {
        return doc_state;
      }

      if (!json_doc.empty() &&
          static_cast<SectionKind>(section.kind) == SectionKind::kSectionKindZero) {
        ParseState classify_state = ClassifyCommandOrResponseDoc(type, json_doc.c_str(), frame);
        if (classify_state != ParseState::kSuccess) {
          return classify_state;
        }
      }

      section.documents.push_back(std::move(json_doc));
    }

    frame->sections.push_back(std::move(section));
  }

  if (frame->checksum_present) {
    PX_ASSIGN_OR(frame->checksum, decoder->ExtractLEInt<uint32_t>(), return ParseState::kInvalid);
  }
  return ParseState::kSuccess;
}

ParseState ProcessOpQuery(message_type_t type, BinaryDecoder* decoder, Frame* frame) {
  if (!decoder->ExtractBufIgnore(sizeof(int32_t)).ok()) {
    return ParseState::kInvalid;
  }
  PX_ASSIGN_OR(std::string_view full_collection_name, decoder->ExtractStringUntil('\0'),
               return ParseState::kInvalid);
  if (full_collection_name.empty()) {
    return ParseState::kInvalid;
  }
  if (!decoder->ExtractBufIgnore(2 * sizeof(int32_t)).ok()) {
    return ParseState::kInvalid;
  }

  if (decoder->BufSize() < kMinBSONDocSize) {
    return ParseState::kInvalid;
  }

  Section section;
  section.kind = 0;
  section.length = static_cast<int32_t>(decoder->BufSize());

  // OP_QUERY carries 1 query BSON document and at most 1 optional returnFieldsSelector document.
  for (int doc_idx = 0; doc_idx < 2 && !decoder->eof(); ++doc_idx) {
    std::string json_doc;
    ParseState s = ExtractBSONDocumentAsJson(decoder, &json_doc, /*allow_four_byte_empty=*/false);
    if (s != ParseState::kSuccess) {
      return s;
    }
    if (doc_idx == 0) {
      if (absl::EndsWith(full_collection_name, ".$cmd") || full_collection_name == "$cmd") {
        ParseState cs = ClassifyCommandOrResponseDoc(type, json_doc.c_str(), frame);
        if (cs != ParseState::kSuccess) {
          return cs;
        }
      } else {
        frame->op_msg_type = "query";
      }
    }
    section.documents.push_back(std::move(json_doc));
  }

  if (!decoder->eof()) {
    return ParseState::kInvalid;
  }

  frame->sections.push_back(std::move(section));
  return ParseState::kSuccess;
}

ParseState ProcessOpReply(BinaryDecoder* decoder, Frame* frame) {
  PX_ASSIGN_OR(int32_t response_flags, decoder->ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  if (!decoder->ExtractBufIgnore(sizeof(int64_t) + sizeof(int32_t)).ok()) {
    return ParseState::kInvalid;
  }
  PX_ASSIGN_OR(int32_t number_returned, decoder->ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  if (number_returned < 0) {
    return ParseState::kInvalid;
  }

  Section section;
  section.kind = 0;
  section.length = static_cast<int32_t>(decoder->BufSize());

  int32_t docs_parsed = 0;
  while (!decoder->eof() && docs_parsed < number_returned) {
    std::string json_doc;
    ParseState s = ExtractBSONDocumentAsJson(decoder, &json_doc, /*allow_four_byte_empty=*/false);
    if (s != ParseState::kSuccess) {
      return s;
    }
    if (docs_parsed == 0) {
      rapidjson::Document doc;
      doc.Parse(json_doc.c_str());
      if (!doc.HasParseError() && doc.IsObject() && !doc.ObjectEmpty()) {
        auto first_key = std::string_view(doc.MemberBegin()->name.GetString(),
                                          doc.MemberBegin()->name.GetStringLength());
        if (first_key == kHello || first_key == kIsMaster || first_key == kIsMasterAlternate) {
          frame->is_handshake = true;
        }
        if (ExtractOkStatus(doc, &frame->op_msg_type) != ParseState::kSuccess) {
          frame->op_msg_type = (response_flags & 0x02) ? "query_failure" : "reply";
        }
      } else {
        frame->op_msg_type = (response_flags & 0x02) ? "query_failure" : "reply";
      }
    }
    section.documents.push_back(std::move(json_doc));
    ++docs_parsed;
  }

  if (docs_parsed != number_returned || !decoder->eof()) {
    return ParseState::kInvalid;
  }
  if (number_returned == 0) {
    frame->op_msg_type = (response_flags & 0x02) ? "query_failure" : "reply";
  }

  frame->sections.push_back(std::move(section));
  return ParseState::kSuccess;
}

ParseState ProcessOpCompressed(message_type_t type, BinaryDecoder* decoder, Frame* frame) {
  if (decoder->BufSize() < kOpCompressedHeaderSize) {
    return ParseState::kInvalid;
  }

  PX_ASSIGN_OR(int32_t original_opcode, decoder->ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  PX_ASSIGN_OR(int32_t declared_uncompressed_size, decoder->ExtractLEInt<int32_t>(),
               return ParseState::kInvalid);
  PX_ASSIGN_OR(uint8_t compressor_id, decoder->ExtractLEInt<uint8_t>(),
               return ParseState::kInvalid);

  std::string_view compressed_data = decoder->Buf();

  auto emit_forensic_frame = [&](std::string_view status, std::string_view reason,
                                 size_t actual_size, bool anomalous) {
    frame->sections.clear();
    Section section;
    section.kind = 0;
    std::string diag =
        MakeOpCompressedDiagnosticJson(original_opcode, compressor_id, compressed_data.size(),
                                       declared_uncompressed_size, actual_size, status, reason);
    section.length = static_cast<int32_t>(diag.size());
    section.documents.push_back(std::move(diag));
    frame->sections.push_back(std::move(section));
    frame->op_msg_type = std::string(kOpCompressed);
    frame->is_handshake = false;
    frame->is_anomalous = anomalous;
    return ParseState::kSuccess;
  };

  std::string decompressed_buf;
  std::string_view decompressed_view;

  switch (static_cast<CompressorId>(compressor_id)) {
    case CompressorId::kNoop:
      if (compressed_data.size() > kMaxDecompressedPayloadSize) {
        return emit_forensic_frame("malformed_payload", "decompressed_size_exceeded",
                                   compressed_data.size(), /*anomalous=*/true);
      }
      decompressed_view = compressed_data;
      break;
    case CompressorId::kZlib: {
      DecompressStatus ds =
          InflateZlibBounded(compressed_data, kMaxDecompressedPayloadSize, &decompressed_buf);
      if (ds == DecompressStatus::kExceededMaxOutput) {
        return emit_forensic_frame("malformed_payload", "decompressed_size_exceeded",
                                   decompressed_buf.size(), /*anomalous=*/true);
      }
      if (ds != DecompressStatus::kOk) {
        return emit_forensic_frame("malformed_payload", "decompression_failed",
                                   decompressed_buf.size(), /*anomalous=*/true);
      }
      decompressed_view = decompressed_buf;
      break;
    }
    case CompressorId::kSnappy:
    case CompressorId::kZstd:
      if (declared_uncompressed_size < 0 || declared_uncompressed_size > kMaxMessageSize) {
        return emit_forensic_frame("malformed_payload", "invalid_declared_size", 0,
                                   /*anomalous=*/true);
      }
      return emit_forensic_frame("unsupported_compressor", "", 0, /*anomalous=*/false);
    default:
      return emit_forensic_frame("malformed_payload", "invalid_compressor", 0, /*anomalous=*/true);
  }

  const bool length_mismatch =
      (declared_uncompressed_size < 0) ||
      (static_cast<size_t>(declared_uncompressed_size) != decompressed_view.size());

  Frame inner_frame;
  inner_frame.timestamp_ns = frame->timestamp_ns;
  inner_frame.length = frame->length;
  inner_frame.request_id = frame->request_id;
  inner_frame.response_to = frame->response_to;
  inner_frame.op_code = original_opcode;

  BinaryDecoder inner_decoder(decompressed_view);
  ParseState inner_state = ParseState::kInvalid;
  switch (static_cast<Type>(original_opcode)) {
    case Type::kOPMsg:
      inner_state = ProcessOpMsg(type, &inner_decoder, &inner_frame);
      break;
    case Type::kOPQuery:
      inner_state = ProcessOpQuery(type, &inner_decoder, &inner_frame);
      break;
    case Type::kOPReply:
      inner_state = ProcessOpReply(&inner_decoder, &inner_frame);
      break;
    case Type::kOPUpdate:
    case Type::kOPInsert:
    case Type::kReserved:
    case Type::kOPGetMore:
    case Type::kOPDelete:
    case Type::kOPKillCursors:
      if (!length_mismatch) {
        return ParseState::kIgnored;
      }
      return emit_forensic_frame("malformed_payload", "declared_size_mismatch",
                                 decompressed_view.size(), /*anomalous=*/true);
    default:
      return emit_forensic_frame("malformed_payload", "invalid_inner_opcode",
                                 decompressed_view.size(), /*anomalous=*/true);
  }

  if (inner_state != ParseState::kSuccess || !inner_decoder.eof()) {
    return emit_forensic_frame("malformed_payload", "invalid_inner_message",
                               decompressed_view.size(), /*anomalous=*/true);
  }

  frame->checksum_present = inner_frame.checksum_present;
  frame->more_to_come = inner_frame.more_to_come;
  frame->exhaust_allowed = inner_frame.exhaust_allowed;
  frame->sections = std::move(inner_frame.sections);
  frame->op_msg_type = std::move(inner_frame.op_msg_type);
  frame->checksum = inner_frame.checksum;
  frame->is_handshake = !length_mismatch && inner_frame.is_handshake;
  frame->is_anomalous = length_mismatch;

  if (length_mismatch) {
    Section diag_section;
    diag_section.kind = 0;
    std::string diag = MakeOpCompressedDiagnosticJson(
        original_opcode, compressor_id, compressed_data.size(), declared_uncompressed_size,
        decompressed_view.size(), "malformed_payload", "declared_size_mismatch");
    diag_section.length = static_cast<int32_t>(diag.size());
    diag_section.documents.push_back(std::move(diag));
    frame->sections.push_back(std::move(diag_section));
  }

  return ParseState::kSuccess;
}

ParseState ProcessPayload(message_type_t type, BinaryDecoder* decoder, Frame* frame) {
  Type frame_type = static_cast<Type>(frame->op_code);
  switch (frame_type) {
    case Type::kOPMsg:
      return ProcessOpMsg(type, decoder, frame);
    case Type::kOPQuery:
      return ProcessOpQuery(type, decoder, frame);
    case Type::kOPReply:
      return ProcessOpReply(decoder, frame);
    case Type::kOPCompressed:
      return ProcessOpCompressed(type, decoder, frame);
    case Type::kOPUpdate:
    case Type::kOPInsert:
    case Type::kReserved:
    case Type::kOPGetMore:
    case Type::kOPDelete:
    case Type::kOPKillCursors:
      return ParseState::kIgnored;
    default:
      return ParseState::kInvalid;
  }
}

}  // namespace mongodb
}  // namespace protocols
}  // namespace stirling
}  // namespace px
