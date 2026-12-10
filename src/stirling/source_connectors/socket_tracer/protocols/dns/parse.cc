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

#include "src/stirling/source_connectors/socket_tracer/protocols/dns/parse.h"

#include <arpa/inet.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/common/base/byte_utils.h"
#include "src/common/base/inet_utils.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/dns/types.h"
#include "src/stirling/utils/parse_state.h"

namespace px {
namespace stirling {
namespace protocols {
namespace dns {

namespace {

constexpr uint16_t kOpcodeMask = ((1 << kOpcodeWidth) - 1) << kOpcodePos;

// Sizes of the message parts, see RFC 1035 section 4.1.
constexpr size_t kHeaderSize = 12;
// QTYPE and QCLASS.
constexpr size_t kQuestionFixedSize = 4;
// TYPE, CLASS, TTL and RDLENGTH.
constexpr size_t kRecordFixedSize = 10;
constexpr size_t kRDLengthOffset = 8;
constexpr size_t kMaxNameSize = 255;
// A name has at most 127 labels, and every pointer but the first follows a label.
constexpr size_t kMaxNamePointers = 128;

// Limits on the records of one message. A message with more questions is rejected,
// answers past the limit are skipped. They bound what a single message can allocate.
constexpr size_t kMaxQuestions = 4;
constexpr size_t kMaxAnswers = 256;

constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeCNAME = 5;
constexpr uint16_t kTypePTR = 12;
constexpr uint16_t kTypeAAAA = 28;

uint16_t ReadU16(std::string_view buf, size_t pos) {
  return utils::BEndianBytesToInt<uint16_t>(buf.substr(pos, sizeof(uint16_t)));
}

// Reads the domain name at pos, following compression pointers (RFC 1035 section 4.1.4).
// Sets end to the position after the name, and name to the dotted name unless it is null.
bool ReadName(std::string_view buf, size_t pos, size_t* end, std::string* name) {
  // Holds the labels read so far, each followed by a dot.
  char dotted[kMaxNameSize];
  size_t num_pointers = 0;
  size_t name_size = 0;
  while (pos < buf.size()) {
    const uint8_t len = buf[pos];
    if (len == 0) {
      if (num_pointers == 0) {
        *end = pos + 1;
      }
      if (name != nullptr && name_size > 0) {
        name->assign(dotted, name_size - 1);
      }
      return true;
    }
    if ((len & 0xc0) == 0xc0) {
      if (pos + 1 >= buf.size()) {
        return false;
      }
      const size_t target = ((len & 0x3f) << 8) | static_cast<uint8_t>(buf[pos + 1]);
      // A pointer refers to a prior occurrence of a name, which rules out pointer loops.
      if (target >= pos || num_pointers == kMaxNamePointers) {
        return false;
      }
      if (num_pointers == 0) {
        *end = pos + 2;
      }
      ++num_pointers;
      pos = target;
      continue;
    }
    // The label types 0x40 and 0x80 are reserved.
    if ((len & 0xc0) != 0) {
      return false;
    }
    // The size of a name includes the root label.
    if (name_size + len + 2 > kMaxNameSize || pos + 1 + len > buf.size()) {
      return false;
    }
    memcpy(dotted + name_size, buf.data() + pos + 1, len);
    name_size += len + 1;
    dotted[name_size - 1] = '.';
    pos += 1 + len;
  }
  return false;
}

std::string TypeName(uint16_t type) {
  switch (type) {
    case 2:
      return "NS";
    case kTypeCNAME:
      return "CNAME";
    case 6:
      return "SOA";
    case kTypePTR:
      return "PTR";
    case 15:
      return "MX";
    case 16:
      return "TXT";
    case 33:
      return "SRV";
    case 35:
      return "NAPTR";
    case 64:
      return "SVCB";
    case 65:
      return "HTTPS";
    case 255:
      return "ANY";
    default:
      // The form for unknown types, see RFC 3597 section 5.
      return "TYPE" + std::to_string(type);
  }
}

// Sets the address of record from the RDATA of an A or AAAA record.
template <typename TAddr>
bool ReadAddr(std::string_view rdata, InetAddrFamily family, DNSRecord* record) {
  TAddr addr;
  if (rdata.size() != sizeof(addr)) {
    return false;
  }
  memcpy(&addr, rdata.data(), sizeof(addr));
  record->addr = InetAddr{family, addr};
  return true;
}

// Parses the message at the start of buf, which may be followed by further messages.
// A query yields a record per question and a response a record per answer of a type
// that is reported. Sets size to the size of the message.
bool ParseMessage(std::string_view buf, DNSHeader* header, std::vector<DNSRecord>* records,
                  size_t* size) {
  if (buf.size() < kHeaderSize) {
    return false;
  }
  header->txid = ReadU16(buf, kTXIDOffset);
  header->flags = ReadU16(buf, kFlagsOffset);
  header->num_queries = ReadU16(buf, kNumQueriesOffset);
  header->num_answers = ReadU16(buf, kNumAnswersOffset);
  header->num_auth = ReadU16(buf, kNumAuthOffset);
  header->num_addl = ReadU16(buf, kNumAddlOffset);
  if (header->num_queries > kMaxQuestions) {
    return false;
  }
  const bool is_response = EXTRACT_DNS_FLAG(header->flags, kQRPos, kQRWidth) == 1;

  size_t pos = kHeaderSize;
  for (size_t i = 0; i < header->num_queries; ++i) {
    DNSRecord record;
    if (!ReadName(buf, pos, &pos, is_response ? nullptr : &record.name) ||
        pos + kQuestionFixedSize > buf.size()) {
      return false;
    }
    if (!is_response) {
      const uint16_t type = ReadU16(buf, pos);
      if (type == kTypeA) {
        record.addr = InetAddr{InetAddrFamily::kIPv4, in_addr{}};
      } else if (type == kTypeAAAA) {
        record.addr = InetAddr{InetAddrFamily::kIPv6, in6_addr{}};
      } else {
        record.type = TypeName(type);
      }
      records->push_back(std::move(record));
    }
    pos += kQuestionFixedSize;
  }

  // The authority and additional records are only walked to find the end of the message.
  const size_t num_records =
      static_cast<size_t>(header->num_answers) + header->num_auth + header->num_addl;
  if (is_response) {
    // A record takes at least the root name and the fixed part.
    records->reserve(
        std::min<size_t>({header->num_answers, kMaxAnswers, buf.size() / (kRecordFixedSize + 1)}));
  }
  for (size_t i = 0; i < num_records; ++i) {
    const bool is_reported =
        is_response && i < header->num_answers && records->size() < kMaxAnswers;
    DNSRecord record;
    if (!ReadName(buf, pos, &pos, is_reported ? &record.name : nullptr) ||
        pos + kRecordFixedSize > buf.size()) {
      return false;
    }
    const uint16_t type = ReadU16(buf, pos);
    const size_t rdlength = ReadU16(buf, pos + kRDLengthOffset);
    pos += kRecordFixedSize;
    if (pos + rdlength > buf.size()) {
      return false;
    }
    const size_t rdata_end = pos + rdlength;
    if (is_reported) {
      const std::string_view rdata = buf.substr(pos, rdlength);
      size_t name_end = 0;
      switch (type) {
        case kTypeA:
          if (!ReadAddr<struct in_addr>(rdata, InetAddrFamily::kIPv4, &record)) {
            return false;
          }
          break;
        case kTypeAAAA:
          if (!ReadAddr<struct in6_addr>(rdata, InetAddrFamily::kIPv6, &record)) {
            return false;
          }
          break;
        case kTypeCNAME:
          if (!ReadName(buf, pos, &name_end, &record.cname) || name_end != rdata_end) {
            return false;
          }
          break;
        case kTypePTR:
          record.type = TypeName(type);
          if (!ReadName(buf, pos, &name_end, &record.ptr) || name_end != rdata_end) {
            return false;
          }
          break;
        default:
          // Answers of other types are not reported.
          pos = rdata_end;
          continue;
      }
      records->push_back(std::move(record));
    }
    pos = rdata_end;
  }

  *size = pos;
  return true;
}

}  // namespace

ParseState ParseFrame(message_type_t type, std::string_view* buf, Frame* result) {
  PX_UNUSED(type);

  std::vector<DNSRecord> records;
  size_t size = 0;
  if (!ParseMessage(*buf, &result->header, &records, &size)) {
    return ParseState::kInvalid;
  }
  const bool is_root = result->header.num_queries > 0 && (*buf)[kHeaderSize] == 0;
  buf->remove_prefix(size);

  // Only standard queries are traced, and none about the root name.
  if ((result->header.flags & kOpcodeMask) != 0 || is_root) {
    return ParseState::kIgnored;
  }
  result->AddRecords(std::move(records));
  return ParseState::kSuccess;
}
}  // namespace dns

template <>
ParseState ParseFrame(message_type_t type, std::string_view* buf, dns::Frame* result,
                      NoState* /*state*/) {
  return dns::ParseFrame(type, buf, result);
}

template <>
size_t FindFrameBoundary<dns::Frame>(message_type_t /*type*/, std::string_view /*buf*/,
                                     size_t /*start_pos*/, NoState* /*state*/) {
  // Not implemented.
  // Search for magic string that we should insert between UDP packets.
  return std::string::npos;
}

}  // namespace protocols
}  // namespace stirling
}  // namespace px
