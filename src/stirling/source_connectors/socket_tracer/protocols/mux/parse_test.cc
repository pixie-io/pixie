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

#include "src/stirling/source_connectors/socket_tracer/protocols/mux/parse.h"

#include <deque>
#include <string>
#include <utility>

#include <absl/strings/str_cat.h>

#include "src/common/testing/testing.h"

namespace px {
namespace stirling {
namespace protocols {

constexpr std::string_view kTinitCheck = ConstStringView("tinit check");

// clang-format off

// Size: 15 Type: 127 Tag: 1 Why: tinit check NumCtx: 0 Ctx: map[]
// Dest:  Dtabs: map[] Payload length: 0
constexpr uint8_t muxTinitFrame[] = {
    // mux length (15 bytes)
    0x00, 0x00, 0x00, 0x0f,
    // type
    0x7f,
    // tag
    0x00, 0x00, 0x01,
    // why
    0x74, 0x69, 0x6e, 0x69, 0x74, 0x20, 0x63, 0x68, 0x65, 0x63, 0x6b,
};

constexpr uint8_t muxRpingFrame[] = {
    // mux length (4 bytes)
    0x00, 0x00, 0x00, 0x04,
    // type
    0xbf,
    // tag
    0x00, 0x00, 0x01
};

constexpr uint8_t muxInvalidType[] = {
    // mux length (15 bytes)
    0x00, 0x00, 0x00, 0x0f,
    // type
    0x03,
    // tag
    0x00, 0x00, 0x01,
    // why
    0x74, 0x69, 0x6e, 0x69, 0x74, 0x20, 0x63, 0x68, 0x65, 0x63, 0x6b,
};

constexpr uint8_t muxNeedMoreData[] = {
    // mux length (15 bytes)
    0x00, 0x00, 0x00, 0x0f,
    // type
    0x7f,
    // tag
    0x00, 0x00, 0x01,
};

constexpr uint8_t muxRdispatchFrame[] = {
    // mux header length
    0x00, 0x00, 0x00, 0x22,
    // type
    0xfe,
    // tag
    0x00, 0x00, 0x02,
    // reply status
    0x01,
    // # context
    0x00, 0x00,
    // Thrift data
    0x80, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x03, 0x67, 0x65, 0x74, 0x00, 0x00,
    0x00, 0x00, 0x0a, 0x00, 0x00, 0x14, 0x00, 0x35, 0xc9, 0xd0, 0x80, 0x00, 0x00, 0x00,
};

constexpr uint8_t muxTdispatchFrame[] = {
    // mux header length
    0x00, 0x00, 0x00, 0xc8,
    // type
    0x02,
    // tag
    0x40, 0x00, 0x0f,
    // # context
    0x00, 0x03,
    // Thrift data
    0x00, 0x28, 0x63, 0x6f,
    0x6d, 0x2e, 0x74, 0x77, 0x69, 0x74, 0x74, 0x65, 0x72, 0x2e, 0x66, 0x69, 0x6e, 0x61, 0x67, 0x6c,
    0x65, 0x2e, 0x74, 0x72, 0x61, 0x63, 0x69, 0x6e, 0x67, 0x2e, 0x54, 0x72, 0x61, 0x63, 0x65, 0x43,
    0x6f, 0x6e, 0x74, 0x65, 0x78, 0x74, 0x00, 0x20, 0x42, 0xea, 0x40, 0xa4, 0xcb, 0x74, 0x9e, 0xd6,
    0x42, 0xea, 0x40, 0xa4, 0xcb, 0x74, 0x9e, 0xd6, 0x42, 0xea, 0x40, 0xa4, 0xcb, 0x74, 0x9e, 0xd6,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1b, 0x63, 0x6f, 0x6d, 0x2e, 0x74, 0x77,
    0x69, 0x74, 0x74, 0x65, 0x72, 0x2e, 0x66, 0x69, 0x6e, 0x61, 0x67, 0x6c, 0x65, 0x2e, 0x52, 0x65,
    0x74, 0x72, 0x69, 0x65, 0x73, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1c, 0x63, 0x6f, 0x6d,
    0x2e, 0x74, 0x77, 0x69, 0x74, 0x74, 0x65, 0x72, 0x2e, 0x66, 0x69, 0x6e, 0x61, 0x67, 0x6c, 0x65,
    0x2e, 0x44, 0x65, 0x61, 0x64, 0x6c, 0x69, 0x6e, 0x65, 0x00, 0x10, 0x16, 0x95, 0x3b, 0x99, 0xd1,
    0x7d, 0x7e, 0xc0, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
    // These lines are repeated to avoid kNeedsMoreData
    0x7d, 0x7e, 0xc0, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
    0x7d, 0x7e, 0xc0, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
    0x7d, 0x7e, 0xc0, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
    0x7d, 0x7e, 0xc0, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00,
};

// clang-format on

class MuxParserTest : public ::testing::Test {};

TEST_F(MuxParserTest, ParseFrameWhenNeedsMoreData) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxNeedMoreData));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  ASSERT_EQ(frame.length, 15);
  ASSERT_EQ(state, ParseState::kNeedsMoreData);
}

TEST_F(MuxParserTest, ParseFrameWhenNotValidMuxType) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxInvalidType));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  ASSERT_EQ(state, ParseState::kInvalid);
}

TEST_F(MuxParserTest, ParseFrameCanITinit) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxTinitFrame));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  ASSERT_EQ(state, ParseState::kSuccess);
  ASSERT_EQ(frame.length, 15);

  ASSERT_EQ(frame.tag, 1);
  ASSERT_EQ(frame.type, static_cast<int8_t>(mux::Type::kRerrOld));

  ASSERT_EQ(frame.why, kTinitCheck);
}

TEST_F(MuxParserTest, ParseFrameRping) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxRpingFrame));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  ASSERT_EQ(state, ParseState::kSuccess);
  ASSERT_EQ(frame.length, 4);

  ASSERT_EQ(frame.tag, 1);
  ASSERT_EQ(frame.type, static_cast<int8_t>(mux::Type::kRping));
}

TEST_F(MuxParserTest, ParseFrameRdispatch) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxRdispatchFrame));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  ASSERT_EQ(frame.tag, 0x02);
  ASSERT_EQ(frame.type, static_cast<int8_t>(mux::Type::kRdispatch));
  ASSERT_EQ(frame.reply_status, 1);
  ASSERT_EQ(state, ParseState::kSuccess);
}

TEST_F(MuxParserTest, ParseFrameTdispatch) {
  using ::testing::Pair;
  using ::testing::UnorderedElementsAre;

  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(muxTdispatchFrame));

  mux::Frame frame;
  ParseState state = ParseFrame(message_type_t::kRequest, &frame_view, &frame);

  // Verify that tags 24 bit wide are properly constructed (only 23 bits are usable)
  ASSERT_EQ(frame.tag, 0x40000F);
  ASSERT_EQ(frame.type, static_cast<int8_t>(mux::Type::kTdispatch));
  ASSERT_EQ(state, ParseState::kSuccess);

  ASSERT_EQ(frame.context().size(), 3);
  absl::flat_hash_map<std::string, std::string> trace_ctx = {
      {"span id", "4821737427585769174"},
      {"parent id", "4821737427585769174"},
      {"trace id", "4821737427585769174"},
      {"flags", "0"},
  };
  absl::flat_hash_map<std::string, std::string> deadline = {
      {"timestamp", "1627272372195000"},
      {"deadline", "9223372036854775"},
  };
  absl::flat_hash_map<std::string, std::string> retries = {
      {"length", "4"},
  };

  const auto& context = frame.context();
  ASSERT_THAT(context,
              UnorderedElementsAre(Pair("com.twitter.finagle.tracing.TraceContext", trace_ctx),
                                   Pair("com.twitter.finagle.Deadline", deadline),
                                   Pair("com.twitter.finagle.Retries", retries)));
}

TEST_F(MuxParserTest, ParseFrameSubHeaderOrNegativeLengthIsInvalid) {
  for (std::string_view raw : {CreateStringView<char>("\x00\x00\x00\x00\xbf\x00\x00\x01"),
                               CreateStringView<char>("\x00\x00\x00\x03\xbf\x00\x00\x01"),
                               CreateStringView<char>("\xff\xff\xff\xff\xbf\x00\x00\x01")}) {
    std::string heap_buf(raw);
    std::string_view frame_view(heap_buf);
    mux::Frame frame;
    EXPECT_EQ(ParseFrame(message_type_t::kRequest, &frame_view, &frame), ParseState::kInvalid);
  }
}

TEST_F(MuxParserTest, ParseFrameBufferShorterThanLengthPlusHeaderNeedsMoreData) {
  // frame.length = 8 (total wire size = 12 bytes), but buffer only has 8 bytes.
  std::string heap_buf(CreateStringView<char>("\x00\x00\x00\x08\xbf\x00\x00\x01"));
  std::string_view frame_view(heap_buf);
  mux::Frame frame;
  EXPECT_EQ(ParseFrame(message_type_t::kRequest, &frame_view, &frame), ParseState::kNeedsMoreData);
  EXPECT_EQ(frame_view.size(), 8U);
}

TEST_F(MuxParserTest, ParseFrameNegativeContextCountIsInvalid) {
  std::string heap_buf(CreateStringView<char>("\x00\x00\x00\x06\x02\x00\x00\x01\xff\xff"));
  std::string_view frame_view(heap_buf);
  mux::Frame frame;
  EXPECT_EQ(ParseFrame(message_type_t::kRequest, &frame_view, &frame), ParseState::kInvalid);
}

TEST_F(MuxParserTest, ParseEmptyBodyControlFramesFollowedByDispatch) {
  // Tdrain (type=64=0x40), Rdrain (type=-64=0xc0), and Rdiscarded (type=-66=0xbe) each have a
  // 4-byte header body (type + 3-byte tag) and 0 payload bytes, followed by an Rdispatch frame.
  const std::string tdrain(CreateStringView<char>("\x00\x00\x00\x04\x40\x00\x00\x03"));
  const std::string rdrain(CreateStringView<char>("\x00\x00\x00\x04\xc0\x00\x00\x03"));
  const std::string rdiscarded(CreateStringView<char>("\x00\x00\x00\x04\xbe\x00\x00\x04"));
  const std::string rdispatch(
      CreateStringView<char>(CharArrayStringView<uint8_t>(muxRdispatchFrame)));

  std::string combined = absl::StrCat(tdrain, rdrain, rdiscarded, rdispatch);
  std::string_view view(combined);

  mux::Frame f1;
  ASSERT_EQ(ParseFrame(message_type_t::kRequest, &view, &f1), ParseState::kSuccess);
  EXPECT_EQ(f1.type, static_cast<int8_t>(mux::Type::kTdrain));
  EXPECT_EQ(f1.tag, 3U);

  mux::Frame f2;
  ASSERT_EQ(ParseFrame(message_type_t::kResponse, &view, &f2), ParseState::kSuccess);
  EXPECT_EQ(f2.type, static_cast<int8_t>(mux::Type::kRdrain));
  EXPECT_EQ(f2.tag, 3U);

  mux::Frame f3;
  ASSERT_EQ(ParseFrame(message_type_t::kResponse, &view, &f3), ParseState::kSuccess);
  EXPECT_EQ(f3.type, static_cast<int8_t>(mux::Type::kRdiscarded));
  EXPECT_EQ(f3.tag, 4U);

  mux::Frame f4;
  ASSERT_EQ(ParseFrame(message_type_t::kResponse, &view, &f4), ParseState::kSuccess);
  EXPECT_EQ(f4.type, static_cast<int8_t>(mux::Type::kRdispatch));
  EXPECT_EQ(f4.tag, 2U);
  EXPECT_TRUE(view.empty());
}

TEST_F(MuxParserTest, FindFrameBoundaryResyncsAfterCorruptFrame) {
  // Corrupt frame (negative context count) followed by valid Tdrain and Rdispatch frames.
  const std::string corrupt(CreateStringView<char>("\x00\x00\x00\x06\x02\x00\x00\x01\xff\xff"));
  const std::string tdrain(CreateStringView<char>("\x00\x00\x00\x04\x40\x00\x00\x05"));
  const std::string rdispatch(
      CreateStringView<char>(CharArrayStringView<uint8_t>(muxRdispatchFrame)));

  std::string stream = absl::StrCat(corrupt, tdrain, rdispatch);
  EXPECT_EQ(FindFrameBoundary<mux::Frame>(message_type_t::kRequest, stream, 1), corrupt.size());

  absl::flat_hash_map<mux::stream_id_t, std::deque<mux::Frame>> parsed_frames;
  ParseResult<mux::stream_id_t> res =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(stream), &parsed_frames);
  EXPECT_EQ(res.state, ParseState::kSuccess);
  ASSERT_EQ(parsed_frames[0].size(), 2U);
  EXPECT_EQ(parsed_frames[0][0].type, static_cast<int8_t>(mux::Type::kTdrain));
  EXPECT_EQ(parsed_frames[0][0].tag, 5U);
  EXPECT_EQ(parsed_frames[0][1].type, static_cast<int8_t>(mux::Type::kRdispatch));
  EXPECT_EQ(parsed_frames[0][1].tag, 2U);
}

namespace mux {}  // namespace mux
}  // namespace protocols
}  // namespace stirling
}  // namespace px
