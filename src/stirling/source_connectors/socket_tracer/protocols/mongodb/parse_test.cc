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

#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/parse.h"

#include <libbson-1.0/bson.h>
#include <zlib.h>

#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "src/common/testing/testing.h"

namespace px {
namespace stirling {
namespace protocols {
namespace mongodb {

// clang-format off

constexpr uint8_t mongoDBNeedMoreHeaderData[] = {
    // message length (4 bytes)
    0x00, 0x00, 0x00, 0x0c,
    // request id
    0x82, 0xb7, 0x31, 0x44,
    // response to
    0x00, 0x00, 0x00, 0x00,
    // op code (missing a byte)
    0xdd, 0x07, 0x00,
};

constexpr uint8_t mongoDBNeedMoreData[] = {
    // message length (18 bytes)
    0x12, 0x00, 0x00, 0x00,
    // request id
    0x82, 0xb7, 0x31, 0x44,
    // response to
    0x00, 0x00, 0x00, 0x00,
    // op code
    0xdd, 0x07, 0x00, 0x00,
    // flag bits (missing byte)
    0x00,
};

constexpr uint8_t mongoDBInvalidType[] = {
    // message length (18 bytes)
    0x12, 0x00, 0x00, 0x00,
    // request id
    0x82, 0xb7, 0x31, 0x44,
    // response to
    0x00, 0x00, 0x00, 0x00,
    // op code (2010, does not exist)
    0xda, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00,
};

constexpr uint8_t mongoDBUnsupportedType[] = {
    // message length (18 bytes)
    0x12, 0x00, 0x00, 0x00,
    // request id
    0x82, 0xb7, 0x31, 0x44,
    // response to
    0x00, 0x00, 0x00, 0x00,
    // op code (2003, OP_RESERVED is not supported)
    0xd3, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00,
};

constexpr uint8_t mongoDBInvalidFlagBits[] = {
    // message length (45 bytes)
    0x2d, 0x00, 0x00, 0x00,
    // request id (917)
    0x95, 0x03, 0x00, 0x00,
    // response to (444)
    0xbc, 0x01, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits (bits 2, 15 are set)
    0x04, 0x80, 0x00, 0x00,
    // section 1
    0x00, 0x18, 0x00, 0x00, 0x00, 0x10, 0x6e, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x3f, 0x00,
};

constexpr uint8_t mongoDBValidFlagBitsSet[] = {
    // message length (49 bytes)
    0x31, 0x00, 0x00, 0x00,
    // request id (917)
    0x95, 0x03, 0x00, 0x00,
    // response to (444)
    0xbc, 0x01, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits (checksum, more to come, exhaust allowed set)
    0x03, 0x00, 0x01, 0x00,
    // section 1 (1 kind byte, 24 section body bytes)
    0x00, 0x18, 0x00, 0x00, 0x00, 0x10, 0x6e, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x3f, 0x00,
    // checksum bytes
    0x00, 0x00, 0x00, 0x00,
};

constexpr uint8_t mongoDBMissingChecksum[] = {
    // message length (161 bytes)
    0x9d, 0x00, 0x00, 0x00,
    // request id (1144108930)
    0x82, 0xb7, 0x31, 0x44,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits (checksum set)
    0x01, 0x00, 0x00, 0x00,
    // section 1 (1 kind byte, 82 section body bytes)
    0x00, 0x52, 0x00, 0x00, 0x00, 0x02, 0x69, 0x6e, 0x73, 0x65, 0x72,
    0x74, 0x00, 0x04, 0x00, 0x00, 0x00, 0x63, 0x61, 0x72, 0x00, 0x08,
    0x6f, 0x72, 0x64, 0x65, 0x72, 0x65, 0x64, 0x00, 0x01, 0x03, 0x6c,
    0x73, 0x69, 0x64, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x05, 0x69, 0x64,
    0x00, 0x10, 0x00, 0x00, 0x00, 0x04, 0x0e, 0xab, 0xf5, 0xe5, 0x45,
    0xf8, 0x42, 0x5f, 0x8c, 0xb5, 0xb4, 0x0d, 0xff, 0x94, 0x8e, 0x1c,
    0x00, 0x02, 0x24, 0x64, 0x62, 0x00, 0x06, 0x00, 0x00, 0x00, 0x6d,
    0x79, 0x64, 0x62, 0x31, 0x00, 0x00,
    // section 2 (1 kind byte, 53 section body bytes)
    0x01, 0x35, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65,
    0x6e, 0x74, 0x73, 0x00, 0x27, 0x00, 0x00, 0x00, 0x07, 0x5f, 0x69,
    0x64, 0x00, 0x64, 0xdb, 0xd4, 0x67, 0x8f, 0x0e, 0x65, 0x5d, 0x43,
    0x14, 0xd6, 0x8a, 0x02, 0x6e, 0x61, 0x6d, 0x65, 0x00, 0x07, 0x00,
    0x00, 0x00, 0x74, 0x65, 0x73, 0x6c, 0x61, 0x34, 0x00, 0x00,
    // no checksum bytes
};

constexpr uint8_t mongoDBInvalidKindByte[] = {
    // message length (178 bytes)
    0xb2, 0x00, 0x00, 0x00,
    // request id (444)
    0xbc, 0x01, 0x00, 0x00,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1 (invalid kind byte)
    0x05, 0x9d, 0x00, 0x00, 0x00, 0x02, 0x69, 0x6e, 0x73, 0x65, 0x72,
    0x74, 0x00, 0x04, 0x00, 0x00, 0x00, 0x63, 0x61, 0x72, 0x00, 0x04,
    0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65, 0x6e, 0x74, 0x73, 0x00, 0x40,
    0x00, 0x00, 0x00, 0x03, 0x30, 0x00, 0x38, 0x00, 0x00, 0x00, 0x02,
    0x6e, 0x61, 0x6d, 0x65, 0x00, 0x18, 0x00, 0x00, 0x00, 0x70, 0x69,
    0x78, 0x69, 0x65, 0x2d, 0x63, 0x61, 0x72, 0x2d, 0x31, 0x30, 0x2d,
    0x76, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x37, 0x2e, 0x30, 0x00,
    0x07, 0x5f, 0x69, 0x64, 0x00, 0x64, 0xe6, 0x72, 0x9c, 0x99, 0x6d,
    0x67, 0x6b, 0xf5, 0x20, 0x9d, 0xba, 0x00, 0x00, 0x08, 0x6f, 0x72,
    0x64, 0x65, 0x72, 0x65, 0x64, 0x00, 0x01, 0x03, 0x6c, 0x73, 0x69,
    0x64, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x05, 0x69, 0x64, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x04, 0xe7, 0xd7, 0x16, 0xb3, 0x75, 0xb7, 0x4c,
    0x39, 0x8b, 0x75, 0x41, 0x97, 0xc4, 0x97, 0x06, 0xd1, 0x00, 0x02,
    0x24, 0x64, 0x62, 0x00, 0x06, 0x00, 0x00, 0x00, 0x6d, 0x79, 0x64,
    0x62, 0x31, 0x00, 0x00,
};

constexpr uint8_t mongoDBInvalidSeqIdentifier[] = {
    // message length (157 bytes)
    0x9d, 0x00, 0x00, 0x00,
    // request id (1144108930)
    0x82, 0xb7, 0x31, 0x44,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1 (1 kind byte, 82 section body bytes)
    0x00, 0x52, 0x00, 0x00, 0x00, 0x02, 0x69, 0x6e, 0x73, 0x65, 0x72,
    0x74, 0x00, 0x04, 0x00, 0x00, 0x00, 0x63, 0x61, 0x72, 0x00, 0x08,
    0x6f, 0x72, 0x64, 0x65, 0x72, 0x65, 0x64, 0x00, 0x01, 0x03, 0x6c,
    0x73, 0x69, 0x64, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x05, 0x69, 0x64,
    0x00, 0x10, 0x00, 0x00, 0x00, 0x04, 0x0e, 0xab, 0xf5, 0xe5, 0x45,
    0xf8, 0x42, 0x5f, 0x8c, 0xb5, 0xb4, 0x0d, 0xff, 0x94, 0x8e, 0x1c,
    0x00, 0x02, 0x24, 0x64, 0x62, 0x00, 0x06, 0x00, 0x00, 0x00, 0x6d,
    0x79, 0x64, 0x62, 0x31, 0x00, 0x00,
    // section 2 (invalid sequence identifier)
    0x01, 0x35, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65,
    0x6e, 0x74, 0x71, 0x00, 0x27, 0x00, 0x00, 0x00, 0x07, 0x5f, 0x69,
    0x64, 0x00, 0x64, 0xdb, 0xd4, 0x67, 0x8f, 0x0e, 0x65, 0x5d, 0x43,
    0x14, 0xd6, 0x8a, 0x02, 0x6e, 0x61, 0x6d, 0x65, 0x00, 0x07, 0x00,
    0x00, 0x00, 0x74, 0x65, 0x73, 0x6c, 0x61, 0x34, 0x00, 0x00,
};

constexpr uint8_t mongoDBEmptyDocument[] = {
    // message length (79 bytes)
    0x4f, 0x00, 0x00, 0x00,
    // request id (1144108930)
    0x82, 0xb7, 0x31, 0x44,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1 (1 kind byte, 0 section body bytes)
    0x00, 0x04, 0x00, 0x00, 0x00,
    // section 2 (1 kind byte, 53 section body bytes)
    0x01, 0x35, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65,
    0x6e, 0x74, 0x73, 0x00, 0x27, 0x00, 0x00, 0x00, 0x07, 0x5f, 0x69,
    0x64, 0x00, 0x64, 0xdb, 0xd4, 0x67, 0x8f, 0x0e, 0x65, 0x5d, 0x43,
    0x14, 0xd6, 0x8a, 0x02, 0x6e, 0x61, 0x6d, 0x65, 0x00, 0x07, 0x00,
    0x00, 0x00, 0x74, 0x65, 0x73, 0x6c, 0x61, 0x34, 0x00, 0x00,
};

constexpr uint8_t mongoDBValidRequest[] = {
    // message length (178 bytes)
    0xb2, 0x00, 0x00, 0x00,
    // request id (444)
    0xbc, 0x01, 0x00, 0x00,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1
    0x00, 0x9d, 0x00, 0x00, 0x00, 0x02, 0x69, 0x6e, 0x73, 0x65, 0x72,
    0x74, 0x00, 0x04, 0x00, 0x00, 0x00, 0x63, 0x61, 0x72, 0x00, 0x04,
    0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65, 0x6e, 0x74, 0x73, 0x00, 0x40,
    0x00, 0x00, 0x00, 0x03, 0x30, 0x00, 0x38, 0x00, 0x00, 0x00, 0x02,
    0x6e, 0x61, 0x6d, 0x65, 0x00, 0x18, 0x00, 0x00, 0x00, 0x70, 0x69,
    0x78, 0x69, 0x65, 0x2d, 0x63, 0x61, 0x72, 0x2d, 0x31, 0x30, 0x2d,
    0x76, 0x65, 0x72, 0x73, 0x69, 0x6f, 0x6e, 0x37, 0x2e, 0x30, 0x00,
    0x07, 0x5f, 0x69, 0x64, 0x00, 0x64, 0xe6, 0x72, 0x9c, 0x99, 0x6d,
    0x67, 0x6b, 0xf5, 0x20, 0x9d, 0xba, 0x00, 0x00, 0x08, 0x6f, 0x72,
    0x64, 0x65, 0x72, 0x65, 0x64, 0x00, 0x01, 0x03, 0x6c, 0x73, 0x69,
    0x64, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x05, 0x69, 0x64, 0x00, 0x10,
    0x00, 0x00, 0x00, 0x04, 0xe7, 0xd7, 0x16, 0xb3, 0x75, 0xb7, 0x4c,
    0x39, 0x8b, 0x75, 0x41, 0x97, 0xc4, 0x97, 0x06, 0xd1, 0x00, 0x02,
    0x24, 0x64, 0x62, 0x00, 0x06, 0x00, 0x00, 0x00, 0x6d, 0x79, 0x64,
    0x62, 0x31, 0x00, 0x00,
};

constexpr uint8_t mongoDBValidResponse[] = {
    // message length (45 bytes)
    0x2d, 0x00, 0x00, 0x00,
    // request id (917)
    0x95, 0x03, 0x00, 0x00,
    // response to (444)
    0xbc, 0x01, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1
    0x00, 0x18, 0x00, 0x00, 0x00, 0x10, 0x6e, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x3f, 0x00,
};

constexpr uint8_t mongoDBValidRequestTwoSections[] = {
    // message length (157 bytes)
    0x9d, 0x00, 0x00, 0x00,
    // request id (1144108930)
    0x82, 0xb7, 0x31, 0x44,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1 (1 kind byte, 82 section body bytes)
    0x00, 0x52, 0x00, 0x00, 0x00, 0x02, 0x69, 0x6e, 0x73, 0x65, 0x72,
    0x74, 0x00, 0x04, 0x00, 0x00, 0x00, 0x63, 0x61, 0x72, 0x00, 0x08,
    0x6f, 0x72, 0x64, 0x65, 0x72, 0x65, 0x64, 0x00, 0x01, 0x03, 0x6c,
    0x73, 0x69, 0x64, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x05, 0x69, 0x64,
    0x00, 0x10, 0x00, 0x00, 0x00, 0x04, 0x0e, 0xab, 0xf5, 0xe5, 0x45,
    0xf8, 0x42, 0x5f, 0x8c, 0xb5, 0xb4, 0x0d, 0xff, 0x94, 0x8e, 0x1c,
    0x00, 0x02, 0x24, 0x64, 0x62, 0x00, 0x06, 0x00, 0x00, 0x00, 0x6d,
    0x79, 0x64, 0x62, 0x31, 0x00, 0x00,
    // section 2 (1 kind byte, 53 section body bytes)
    0x01, 0x35, 0x00, 0x00, 0x00, 0x64, 0x6f, 0x63, 0x75, 0x6d, 0x65,
    0x6e, 0x74, 0x73, 0x00, 0x27, 0x00, 0x00, 0x00, 0x07, 0x5f, 0x69,
    0x64, 0x00, 0x64, 0xdb, 0xd4, 0x67, 0x8f, 0x0e, 0x65, 0x5d, 0x43,
    0x14, 0xd6, 0x8a, 0x02, 0x6e, 0x61, 0x6d, 0x65, 0x00, 0x07, 0x00,
    0x00, 0x00, 0x74, 0x65, 0x73, 0x6c, 0x61, 0x34, 0x00, 0x00,
};

constexpr uint8_t mongoDBValidResponseTwoSections[] = {
    // message length (45 bytes)
    0x2d, 0x00, 0x00, 0x00,
    // request id (444)
    0xbc, 0x01, 0x00, 0x00,
    // response to (1144108930)
    0x82, 0xb7, 0x31, 0x44,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1 (1 kind byte, 24 section body bytes)
    0x00, 0x18, 0x00, 0x00, 0x00, 0x10, 0x6e, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x3f, 0x00,
};

constexpr uint8_t mongoDBValidRequestAndInvalidRequest[] = {
    // valid frame
    // message length (45 bytes)
    0x2d, 0x00, 0x00, 0x00,
    // request id (917)
    0x95, 0x03, 0x00, 0x00,
    // response to (444)
    0xbc, 0x01, 0x00, 0x00,
    // op code (2013)
    0xdd, 0x07, 0x00, 0x00,
    // flag bits
    0x00, 0x00, 0x00, 0x00,
    // section 1
    0x00, 0x18, 0x00, 0x00, 0x00, 0x10, 0x6e, 0x00, 0x01, 0x00, 0x00,
    0x00, 0x01, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x3f, 0x00,

    // invalid frame
    // message length (18 bytes)
    0x12, 0x00, 0x00, 0x00,
    // request id (444)
    0xbc, 0x01, 0x00, 0x00,
    // response to (0)
    0x00, 0x00, 0x00, 0x00,
    // flag bits
    0xFF, 0xFF, 0xFF, 0xFF,
    // section data
    0x00, 0x00
};

// clang-format on

class MongoDBParserTest : public ::testing::Test {};

TEST_F(MongoDBParserTest, ParseFrameWhenNeedsMoreHeaderData) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBNeedMoreHeaderData));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kNeedsMoreData);
}

TEST_F(MongoDBParserTest, ParseFrameWhenNeedsMoreData) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBNeedMoreData));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kNeedsMoreData);
}

TEST_F(MongoDBParserTest, ParseFrameWhenNotValidType) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBInvalidType));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ParseFrameWhenUnsupportedType) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBUnsupportedType));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kIgnored);
  EXPECT_EQ(frame_view.length(), 0);
}

TEST_F(MongoDBParserTest, ParseFrameInvalidFlagBits) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBInvalidFlagBits));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ParseFrameValidFlagBitsSet) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidFlagBitsSet));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_TRUE(frame.checksum_present);
  EXPECT_TRUE(frame.more_to_come);
  EXPECT_TRUE(frame.exhaust_allowed);
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseFrameInvalidChecksum) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBMissingChecksum));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_TRUE(frame.checksum_present);
  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ParseFrameInvalidKindByte) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBInvalidKindByte));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ParseFrameInvalidSeqIdentifier) {
  auto frame_view =
      CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBInvalidSeqIdentifier));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ParseFrameEmptyDocument) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBEmptyDocument));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(frame.sections[0].kind, 0);
  EXPECT_EQ(frame.sections[0].length, 4);
  EXPECT_EQ(frame.sections[0].documents[0].length(), 0);
  EXPECT_EQ(frame.sections[1].kind, 1);
  EXPECT_EQ(frame.sections[1].length, 53);
  EXPECT_EQ(frame.sections[1].documents[0].length(), 70);
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseFrameValidRequest) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidRequest));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(frame.length, 178);
  EXPECT_EQ(frame.request_id, 444);
  EXPECT_EQ(frame.response_to, 0);
  EXPECT_EQ(frame.op_code, static_cast<int32_t>(mongodb::Type::kOPMsg));
  EXPECT_EQ(frame.sections[0].kind, 0);
  EXPECT_EQ(frame.sections[0].length, 157);
  EXPECT_EQ(frame.op_msg_type, "insert");
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseFrameValidResponse) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidResponse));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kResponse, &frame_view, &frame, &state_order);

  EXPECT_EQ(frame.length, 45);
  EXPECT_EQ(frame.request_id, 917);
  EXPECT_EQ(frame.response_to, 444);
  EXPECT_EQ(frame.op_code, static_cast<int32_t>(mongodb::Type::kOPMsg));
  EXPECT_EQ(frame.sections[0].kind, 0);
  EXPECT_EQ(frame.sections[0].length, 24);
  EXPECT_EQ(frame.op_msg_type, "ok: {$numberDouble: 1.0}");
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseFrameValidRequestTwoSections) {
  auto frame_view =
      CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidRequestTwoSections));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame, &state_order);

  EXPECT_EQ(frame.length, 157);
  EXPECT_EQ(frame.request_id, 1144108930);
  EXPECT_EQ(frame.response_to, 0);
  EXPECT_EQ(frame.op_code, static_cast<int32_t>(mongodb::Type::kOPMsg));
  EXPECT_EQ(frame.sections[0].kind, 0);
  EXPECT_EQ(frame.sections[0].length, 82);
  EXPECT_EQ(frame.op_msg_type, "insert");
  EXPECT_EQ(frame.sections[1].kind, 1);
  EXPECT_EQ(frame.sections[1].length, 53);
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseFrameValidResponseTwoSections) {
  auto frame_view =
      CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidResponseTwoSections));

  mongodb::Frame frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kResponse, &frame_view, &frame, &state_order);

  EXPECT_EQ(frame.length, 45);
  EXPECT_EQ(frame.request_id, 444);
  EXPECT_EQ(frame.response_to, 1144108930);
  EXPECT_EQ(frame.op_code, static_cast<int32_t>(mongodb::Type::kOPMsg));
  EXPECT_EQ(frame.sections[0].kind, 0);
  EXPECT_EQ(frame.sections[0].length, 24);
  EXPECT_EQ(frame.op_msg_type, "ok: {$numberDouble: 1.0}");
  EXPECT_EQ(state, ParseState::kSuccess);
}

TEST_F(MongoDBParserTest, ParseValidFrameAndInvalidFrame) {
  auto frame_view =
      CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidRequestAndInvalidRequest));

  mongodb::Frame valid_frame;
  StateWrapper state_order{};

  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &valid_frame, &state_order);

  EXPECT_EQ(valid_frame.length, 45);
  EXPECT_EQ(valid_frame.request_id, 917);
  EXPECT_EQ(valid_frame.response_to, 444);
  EXPECT_EQ(valid_frame.op_code, static_cast<int32_t>(mongodb::Type::kOPMsg));
  EXPECT_EQ(valid_frame.sections[0].kind, 0);
  EXPECT_EQ(valid_frame.sections[0].length, 24);
  EXPECT_EQ(valid_frame.op_msg_type, "ok: {$numberDouble: 1.0}");
  EXPECT_EQ(state, ParseState::kSuccess);

  mongodb::Frame invalid_frame;
  state = ParseFrame(message_type_t::kRequest, &frame_view, &invalid_frame, &state_order);
  EXPECT_EQ(state, ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, ValidateStateOrderFromFrames) {
  // Setup three different request frames.
  auto frame_view_1 = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidFlagBitsSet));
  auto frame_view_2 = CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidRequest));
  auto frame_view_3 =
      CreateStringView<char>(CharArrayStringView<uint8_t>(mongoDBValidRequestTwoSections));

  // Initialize what the state's stream order should look like after the first insertion.
  std::vector<std::pair<mongodb::stream_id_t, bool>> stream_order{{917, false}};

  StateWrapper state_order{};

  mongodb::Frame frame_1;
  ParseState state_1 = ParseFrame(message_type_t::kRequest, &frame_view_1, &frame_1, &state_order);
  EXPECT_EQ(frame_1.request_id, 917);
  EXPECT_EQ(state_order.global.stream_order, stream_order);
  EXPECT_EQ(state_1, ParseState::kSuccess);

  stream_order.push_back({444, false});
  mongodb::Frame frame_2;
  ParseState state_2 = ParseFrame(message_type_t::kRequest, &frame_view_2, &frame_2, &state_order);
  EXPECT_EQ(frame_2.request_id, 444);
  EXPECT_EQ(state_order.global.stream_order, stream_order);
  EXPECT_EQ(state_2, ParseState::kSuccess);

  stream_order.push_back({1144108930, false});
  mongodb::Frame frame_3;
  ParseState state_3 = ParseFrame(message_type_t::kRequest, &frame_view_3, &frame_3, &state_order);
  EXPECT_EQ(frame_3.request_id, 1144108930);
  EXPECT_EQ(state_order.global.stream_order, stream_order);
  EXPECT_EQ(state_3, ParseState::kSuccess);
}

namespace {

using ::testing::HasSubstr;

template <typename T>
void AppendLE(std::string* out, T val) {
  using U = std::make_unsigned_t<T>;
  const uint64_t uval = static_cast<uint64_t>(static_cast<U>(val));
  for (size_t i = 0; i < sizeof(T); ++i) {
    out->push_back(static_cast<char>((uval >> (8 * i)) & 0xff));
  }
}

std::string SerializeBson(bson_t* doc) {
  return std::string(reinterpret_cast<const char*>(bson_get_data(doc)), doc->len);
}

std::string MakeCmdBson(const char* cmd, int32_t val, const char* db = "admin") {
  bson_t doc;
  bson_init(&doc);
  BSON_APPEND_INT32(&doc, cmd, val);
  if (db != nullptr) {
    BSON_APPEND_UTF8(&doc, "$db", db);
  }
  std::string out = SerializeBson(&doc);
  bson_destroy(&doc);
  return out;
}

std::string MakeErrorRespBson(double ok_val, const char* errmsg, int32_t code) {
  bson_t doc;
  bson_init(&doc);
  BSON_APPEND_DOUBLE(&doc, "ok", ok_val);
  BSON_APPEND_UTF8(&doc, "errmsg", errmsg);
  BSON_APPEND_INT32(&doc, "code", code);
  std::string out = SerializeBson(&doc);
  bson_destroy(&doc);
  return out;
}

std::string WrapHeader(int32_t request_id, int32_t response_to, Type op_code,
                       std::string_view payload) {
  std::string frame;
  const int32_t total_len = static_cast<int32_t>(kHeaderLength + payload.size());
  AppendLE<int32_t>(&frame, total_len);
  AppendLE<int32_t>(&frame, request_id);
  AppendLE<int32_t>(&frame, response_to);
  AppendLE<int32_t>(&frame, static_cast<int32_t>(op_code));
  frame.append(payload);
  return frame;
}

std::string MakeOpMsgPayload(uint32_t flags, std::string_view kind0_bson) {
  std::string payload;
  AppendLE<uint32_t>(&payload, flags);
  payload.push_back(0x00);
  payload.append(kind0_bson);
  return payload;
}

std::string MakeOpQueryPayload(std::string_view ns, std::string_view query_bson) {
  std::string payload;
  AppendLE<int32_t>(&payload, 0);
  payload.append(ns);
  payload.push_back('\0');
  AppendLE<int32_t>(&payload, 0);
  AppendLE<int32_t>(&payload, -1);
  payload.append(query_bson);
  return payload;
}

std::string MakeOpReplyPayload(int32_t response_flags, const std::vector<std::string>& docs) {
  std::string payload;
  AppendLE<int32_t>(&payload, response_flags);
  AppendLE<int64_t>(&payload, 0);
  AppendLE<int32_t>(&payload, 0);
  AppendLE<int32_t>(&payload, static_cast<int32_t>(docs.size()));
  for (const auto& d : docs) {
    payload.append(d);
  }
  return payload;
}

std::string ZlibCompressBytes(std::string_view input) {
  uLongf bound = compressBound(input.size());
  std::string out(bound, '\0');
  int rc =
      compress2(reinterpret_cast<Bytef*>(out.data()), &bound,
                reinterpret_cast<const Bytef*>(input.data()), input.size(), Z_DEFAULT_COMPRESSION);
  EXPECT_EQ(rc, Z_OK);
  out.resize(bound);
  return out;
}

std::string MakeOpCompressedFrame(int32_t request_id, int32_t response_to, Type inner_opcode,
                                  int32_t declared_uncompressed_size, uint8_t compressor_id,
                                  std::string_view compressed_data) {
  std::string payload;
  AppendLE<int32_t>(&payload, static_cast<int32_t>(inner_opcode));
  AppendLE<int32_t>(&payload, declared_uncompressed_size);
  payload.push_back(static_cast<char>(compressor_id));
  payload.append(compressed_data);
  return WrapHeader(request_id, response_to, Type::kOPCompressed, payload);
}

}  // namespace

TEST_F(MongoDBParserTest, SubHeaderAndOversizedFrameLengthsAreInvalid) {
  const std::vector<int32_t> invalid_lengths = {
      0, -1, std::numeric_limits<int32_t>::min(), 3, 15, kMaxMessageSize + 1,
  };
  for (int32_t bad_len : invalid_lengths) {
    std::string raw;
    AppendLE<int32_t>(&raw, bad_len);
    AppendLE<int32_t>(&raw, 100);
    AppendLE<int32_t>(&raw, 0);
    AppendLE<int32_t>(&raw, static_cast<int32_t>(Type::kOPMsg));
    AppendLE<uint32_t>(&raw, 0);

    std::string_view view(raw);
    mongodb::Frame frame;
    StateWrapper state{};
    EXPECT_EQ(ParseFrame(message_type_t::kRequest, &view, &frame, &state), ParseState::kInvalid)
        << "bad_len=" << bad_len;
  }
}

TEST_F(MongoDBParserTest, MalformedDocumentLengthsAreInvalidWithoutLooping) {
  // Test Kind 0 section with document_length = 0, -1, 3, > kMaxBSONObjSize, and > section buffer.
  const std::vector<int32_t> bad_doc_lengths = {0, -1, 3, kMaxBSONObjSize + 1, 64};
  for (int32_t doc_len : bad_doc_lengths) {
    std::string body;
    AppendLE<uint32_t>(&body, 0);
    body.push_back(0x00);
    AppendLE<int32_t>(&body, doc_len);
    body.append(8, '\0');

    std::string raw = WrapHeader(11, 0, Type::kOPMsg, body);
    std::string_view view(raw);
    mongodb::Frame frame;
    StateWrapper state{};
    EXPECT_EQ(ParseFrame(message_type_t::kRequest, &view, &frame, &state), ParseState::kInvalid)
        << "doc_len=" << doc_len;
  }

  // Test Kind 1 section with a 0-length document inside the document sequence.
  std::string kind1_payload;
  AppendLE<uint32_t>(&kind1_payload, 0);
  kind1_payload.push_back(0x01);
  // Kind 1 section length = 4 (size) + 10 ("documents\0") + 4 (zero doc_len) = 18.
  AppendLE<int32_t>(&kind1_payload, 18);
  kind1_payload.append("documents", 10);
  AppendLE<int32_t>(&kind1_payload, 0);

  std::string raw_kind1 = WrapHeader(12, 0, Type::kOPMsg, kind1_payload);
  std::string_view kind1_view(raw_kind1);
  mongodb::Frame kind1_frame;
  StateWrapper state{};
  EXPECT_EQ(ParseFrame(message_type_t::kRequest, &kind1_view, &kind1_frame, &state),
            ParseState::kInvalid);
}

TEST_F(MongoDBParserTest, EmptyBsonDocumentDoesNotCrash) {
  // 5-byte valid empty BSON object "{}" in Kind 0 section must return kInvalid without crashing.
  const std::string empty_bson("\x05\x00\x00\x00\x00", 5);
  std::string raw_kind0 = WrapHeader(21, 0, Type::kOPMsg, MakeOpMsgPayload(0, empty_bson));
  std::string_view view0(raw_kind0);
  mongodb::Frame frame0;
  StateWrapper state{};
  EXPECT_EQ(ParseFrame(message_type_t::kRequest, &view0, &frame0, &state), ParseState::kInvalid);

  // 5-byte "{}" in a Kind 1 document sequence is valid (e.g., insert of an empty document).
  std::string payload = MakeOpMsgPayload(0, MakeCmdBson("insert", 1, "mydb"));
  payload.push_back(0x01);
  AppendLE<int32_t>(&payload, static_cast<int32_t>(4 + 10 + empty_bson.size()));
  payload.append("documents", 10);
  payload.append(empty_bson);

  std::string raw_kind1 = WrapHeader(22, 0, Type::kOPMsg, payload);
  std::string_view view1(raw_kind1);
  mongodb::Frame frame1;
  EXPECT_EQ(ParseFrame(message_type_t::kRequest, &view1, &frame1, &state), ParseState::kSuccess);
  EXPECT_EQ(frame1.op_msg_type, "insert");
}

TEST_F(MongoDBParserTest, ArbitraryCommandsAndErrorResponsesSupported) {
  const std::vector<std::string> commands = {
      "aggregate", "count",        "listDatabases", "createUser", "grantRolesToUser",
      "dropUser",  "dropDatabase", "ping",          "saslStart",  "getCmdLineOpts",
  };
  StateWrapper state{};
  int32_t req_id = 100;
  for (const auto& cmd : commands) {
    std::string raw =
        WrapHeader(req_id++, 0, Type::kOPMsg, MakeOpMsgPayload(0, MakeCmdBson(cmd.c_str(), 1)));
    std::string_view view(raw);
    mongodb::Frame frame;
    ASSERT_EQ(ParseFrame(message_type_t::kRequest, &view, &frame, &state), ParseState::kSuccess);
    EXPECT_EQ(frame.op_msg_type, cmd);
    EXPECT_FALSE(frame.is_handshake);
    EXPECT_TRUE(view.empty());
  }

  // Handshake commands set is_handshake = true on clean frames.
  for (const char* hs_cmd : {"hello", "isMaster", "ismaster"}) {
    std::string raw =
        WrapHeader(req_id++, 0, Type::kOPMsg, MakeOpMsgPayload(0, MakeCmdBson(hs_cmd, 1)));
    std::string_view view(raw);
    mongodb::Frame frame;
    ASSERT_EQ(ParseFrame(message_type_t::kRequest, &view, &frame, &state), ParseState::kSuccess);
    EXPECT_EQ(frame.op_msg_type, hs_cmd);
    EXPECT_TRUE(frame.is_handshake);
  }

  // Server error response with ok: 0.0 and errmsg.
  std::string err_raw = WrapHeader(
      500, 100, Type::kOPMsg, MakeOpMsgPayload(0, MakeErrorRespBson(0.0, "command failed", 13)));
  std::string_view err_view(err_raw);
  mongodb::Frame err_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kResponse, &err_view, &err_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(err_frame.op_msg_type, "ok: {$numberDouble: 0.0}");
  EXPECT_THAT(err_frame.sections[0].documents[0], HasSubstr("command failed"));
}

TEST_F(MongoDBParserTest, OpQueryAndOpReplyTopLevelAndCompressed) {
  StateWrapper state{};

  // Top-level OP_QUERY admin.$cmd {"listDatabases": 1}
  std::string op_query_payload =
      MakeOpQueryPayload("admin.$cmd", MakeCmdBson("listDatabases", 1, nullptr));
  std::string raw_query = WrapHeader(301, 0, Type::kOPQuery, op_query_payload);
  std::string_view query_view(raw_query);
  mongodb::Frame query_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &query_view, &query_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(query_frame.op_msg_type, "listDatabases");
  EXPECT_FALSE(query_frame.is_handshake);
  EXPECT_TRUE(query_view.empty());

  // OP_COMPRESSED (zlib) wrapping OP_QUERY admin.$cmd {"isMaster": 1}
  std::string ismaster_query =
      MakeOpQueryPayload("admin.$cmd", MakeCmdBson("isMaster", 1, nullptr));
  std::string z_ismaster = ZlibCompressBytes(ismaster_query);
  std::string comp_query =
      MakeOpCompressedFrame(302, 0, Type::kOPQuery, static_cast<int32_t>(ismaster_query.size()),
                            static_cast<uint8_t>(CompressorId::kZlib), z_ismaster);
  std::string_view comp_query_view(comp_query);
  mongodb::Frame comp_query_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &comp_query_view, &comp_query_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(comp_query_frame.op_msg_type, "isMaster");
  EXPECT_TRUE(comp_query_frame.is_handshake);
  EXPECT_FALSE(comp_query_frame.is_anomalous);

  // OP_COMPRESSED (zlib) wrapping OP_REPLY with ok: 0.0
  std::string reply_payload = MakeOpReplyPayload(0x02, {MakeErrorRespBson(0.0, "bad query", 2)});
  std::string z_reply = ZlibCompressBytes(reply_payload);
  std::string comp_reply =
      MakeOpCompressedFrame(303, 302, Type::kOPReply, static_cast<int32_t>(reply_payload.size()),
                            static_cast<uint8_t>(CompressorId::kZlib), z_reply);
  std::string_view comp_reply_view(comp_reply);
  mongodb::Frame comp_reply_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kResponse, &comp_reply_view, &comp_reply_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(comp_reply_frame.op_msg_type, "ok: {$numberDouble: 0.0}");
  EXPECT_THAT(comp_reply_frame.sections[0].documents[0], HasSubstr("bad query"));
}

TEST_F(MongoDBParserTest, OpCompressedNoopAndZlibValidOpMsg) {
  StateWrapper state{};

  for (const char* cmd : {"find", "insert", "aggregate", "listDatabases", "ping"}) {
    std::string inner = MakeOpMsgPayload(0, MakeCmdBson(cmd, 1));

    // noop (compressorId = 0)
    std::string noop_raw =
        MakeOpCompressedFrame(400, 0, Type::kOPMsg, static_cast<int32_t>(inner.size()),
                              static_cast<uint8_t>(CompressorId::kNoop), inner);
    std::string_view noop_view(noop_raw);
    mongodb::Frame noop_frame;
    ASSERT_EQ(ParseFrame(message_type_t::kRequest, &noop_view, &noop_frame, &state),
              ParseState::kSuccess);
    EXPECT_EQ(noop_frame.op_msg_type, cmd);
    EXPECT_FALSE(noop_frame.is_anomalous);
    EXPECT_TRUE(noop_view.empty());

    // zlib (compressorId = 2)
    std::string z_inner = ZlibCompressBytes(inner);
    std::string zlib_raw =
        MakeOpCompressedFrame(401, 0, Type::kOPMsg, static_cast<int32_t>(inner.size()),
                              static_cast<uint8_t>(CompressorId::kZlib), z_inner);
    std::string_view zlib_view(zlib_raw);
    mongodb::Frame zlib_frame;
    ASSERT_EQ(ParseFrame(message_type_t::kRequest, &zlib_view, &zlib_frame, &state),
              ParseState::kSuccess);
    EXPECT_EQ(zlib_frame.op_msg_type, cmd);
    EXPECT_FALSE(zlib_frame.is_anomalous);
    EXPECT_TRUE(zlib_view.empty());
  }
}

TEST_F(MongoDBParserTest, OpCompressedAnomaliesCapturedWithoutDroppingFraming) {
  StateWrapper state{};

  // 1. Declared uncompressedSize mismatch on an isMaster handshake disables is_handshake and
  // records diagnostic metadata.
  std::string ismaster_inner = MakeOpMsgPayload(0, MakeCmdBson("isMaster", 1));
  std::string z_ismaster = ZlibCompressBytes(ismaster_inner);
  std::string mismatch_raw =
      MakeOpCompressedFrame(501, 0, Type::kOPMsg, /*declared_uncompressed_size=*/8192,
                            static_cast<uint8_t>(CompressorId::kZlib), z_ismaster);
  std::string_view mismatch_view(mismatch_raw);
  mongodb::Frame mismatch_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &mismatch_view, &mismatch_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(mismatch_frame.op_msg_type, "isMaster");
  EXPECT_FALSE(mismatch_frame.is_handshake);
  EXPECT_TRUE(mismatch_frame.is_anomalous);
  ASSERT_EQ(mismatch_frame.sections.size(), 2U);
  EXPECT_THAT(mismatch_frame.sections[1].documents[0],
              HasSubstr("\"status\":\"malformed_payload\""));
  EXPECT_THAT(mismatch_frame.sections[1].documents[0],
              HasSubstr("\"declaredUncompressedSize\":8192"));
  EXPECT_TRUE(mismatch_view.empty());

  // 2. Inflated declaredUncompressedSize + truncated inner BSON document.
  std::string truncated_inner = ismaster_inner;
  // Overwrite BSON document length inside Kind 0 section (offset 5) to exceed decompressed size.
  int32_t inflated_bson_len = 4096;
  std::memcpy(truncated_inner.data() + 5, &inflated_bson_len, sizeof(inflated_bson_len));
  std::string z_truncated = ZlibCompressBytes(truncated_inner);
  std::string mal_bson_raw =
      MakeOpCompressedFrame(502, 0, Type::kOPMsg, /*declared_uncompressed_size=*/8192,
                            static_cast<uint8_t>(CompressorId::kZlib), z_truncated);
  std::string_view mal_bson_view(mal_bson_raw);
  mongodb::Frame mal_bson_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &mal_bson_view, &mal_bson_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(mal_bson_frame.op_msg_type, "OP_COMPRESSED");
  EXPECT_FALSE(mal_bson_frame.is_handshake);
  EXPECT_TRUE(mal_bson_frame.is_anomalous);
  EXPECT_THAT(mal_bson_frame.sections[0].documents[0],
              HasSubstr("\"status\":\"malformed_payload\""));
  EXPECT_TRUE(mal_bson_view.empty());

  // 3. Truncated zlib stream.
  std::string cut_zlib = z_ismaster.substr(0, z_ismaster.size() / 2);
  std::string cut_raw =
      MakeOpCompressedFrame(503, 0, Type::kOPMsg, /*declared_uncompressed_size=*/8192,
                            static_cast<uint8_t>(CompressorId::kZlib), cut_zlib);
  std::string_view cut_view(cut_raw);
  mongodb::Frame cut_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &cut_view, &cut_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(cut_frame.op_msg_type, "OP_COMPRESSED");
  EXPECT_TRUE(cut_frame.is_anomalous);
  EXPECT_THAT(cut_frame.sections[0].documents[0], HasSubstr("decompression_failed"));

  // 4. Unsupported compressorId (snappy = 1).
  std::string snappy_raw = MakeOpCompressedFrame(
      504, 0, Type::kOPMsg, 64, static_cast<uint8_t>(CompressorId::kSnappy), "snappy-bytes");
  std::string_view snappy_view(snappy_raw);
  mongodb::Frame snappy_frame;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &snappy_view, &snappy_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(snappy_frame.op_msg_type, "OP_COMPRESSED");
  EXPECT_FALSE(snappy_frame.is_anomalous);
  EXPECT_THAT(snappy_frame.sections[0].documents[0], HasSubstr("unsupported_compressor"));
}

TEST_F(MongoDBParserTest, OpCompressedZipBombBoundedWithoutOom) {
  // 6 MiB of zeroes compresses to ~6 KiB; exceeds kMaxDecompressedPayloadSize (4 MiB).
  std::string zeroes(6 * 1024 * 1024, '\0');
  std::string compressed_bomb = ZlibCompressBytes(zeroes);
  ASSERT_LT(compressed_bomb.size(), 16 * 1024U);

  std::string bomb_raw =
      MakeOpCompressedFrame(601, 0, Type::kOPMsg, /*declared_uncompressed_size=*/512 * 1024 * 1024,
                            static_cast<uint8_t>(CompressorId::kZlib), compressed_bomb);
  std::string_view bomb_view(bomb_raw);
  mongodb::Frame bomb_frame;
  StateWrapper state{};
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &bomb_view, &bomb_frame, &state),
            ParseState::kSuccess);
  EXPECT_EQ(bomb_frame.op_msg_type, "OP_COMPRESSED");
  EXPECT_TRUE(bomb_frame.is_anomalous);
  EXPECT_FALSE(bomb_frame.is_handshake);
  EXPECT_THAT(bomb_frame.sections[0].documents[0], HasSubstr("decompressed_size_exceeded"));
  EXPECT_TRUE(bomb_view.empty());
}

}  // namespace mongodb
}  // namespace protocols
}  // namespace stirling
}  // namespace px
