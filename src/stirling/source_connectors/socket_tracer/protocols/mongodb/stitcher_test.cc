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

#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/stitcher.h"

#include <libbson-1.0/bson.h>
#include <zlib.h>

#include <cstring>
#include <deque>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <absl/container/flat_hash_map.h>
#include "src/common/testing/testing.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/common/event_parser.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/common/test_utils.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/parse.h"

namespace px {
namespace stirling {
namespace protocols {
namespace mongodb {

using ::testing::IsEmpty;
using ::testing::SizeIs;

class MongoDBStitchFramesTest : public ::testing::Test {};

Frame CreateMongoDBFrame(uint64_t ts_ns, int32_t request_id, int32_t response_to, bool more_to_come,
                         std::string doc = "", bool is_handshake = false) {
  mongodb::Frame frame;
  frame.timestamp_ns = ts_ns;
  frame.request_id = request_id;
  frame.response_to = response_to;
  frame.more_to_come = more_to_come;
  frame.is_handshake = is_handshake;

  mongodb::Section section;
  section.documents.push_back(doc);

  frame.sections.push_back(section);

  return frame;
}

TEST_F(MongoDBStitchFramesTest, VerifyStitchingWithReusedStreams) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[3].push_back(CreateMongoDBFrame(2, 3, 0, false));
  reqs[5].push_back(CreateMongoDBFrame(4, 5, 0, false));

  reqs[1].push_back(CreateMongoDBFrame(6, 1, 0, false));
  reqs[3].push_back(CreateMongoDBFrame(8, 3, 0, false));
  reqs[5].push_back(CreateMongoDBFrame(10, 5, 0, false));
  reqs[5].push_back(CreateMongoDBFrame(12, 5, 0, false));  // Unmatched Request

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, false));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, false));
  resps[5].push_back(CreateMongoDBFrame(5, 6, 5, false));

  resps[1].push_back(CreateMongoDBFrame(7, 8, 1, false));
  resps[3].push_back(CreateMongoDBFrame(9, 10, 3, false));
  resps[3].push_back(CreateMongoDBFrame(13, 13, 3, false));  // Response with no request
  resps[5].push_back(CreateMongoDBFrame(11, 12, 5, false));

  // Add the order in which the transactions's streamID's were found.
  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({3, false});
  state.stream_order.push_back({5, false});
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({3, false});
  state.stream_order.push_back({5, false});
  state.stream_order.push_back({5, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);
  EXPECT_EQ(result.error_count, 1);
  EXPECT_THAT(result.records, SizeIs(6));
  EXPECT_EQ(result.records[0].req.timestamp_ns, 0);
  EXPECT_EQ(result.records[0].resp.timestamp_ns, 1);
  EXPECT_EQ(result.records[5].req.timestamp_ns, 10);
  EXPECT_EQ(result.records[5].resp.timestamp_ns, 11);

  EXPECT_EQ(TotalDequeSize(reqs), 1);
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, VerifyOnetoOneStitching) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[3].push_back(CreateMongoDBFrame(2, 3, 0, false));
  reqs[5].push_back(CreateMongoDBFrame(4, 5, 0, false));
  reqs[7].push_back(CreateMongoDBFrame(6, 7, 0, false));
  reqs[9].push_back(CreateMongoDBFrame(8, 9, 0, false));
  reqs[11].push_back(CreateMongoDBFrame(10, 11, 0, false));
  reqs[13].push_back(CreateMongoDBFrame(12, 13, 0, false));
  reqs[15].push_back(CreateMongoDBFrame(14, 15, 0, false));

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, false));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, false));
  resps[5].push_back(CreateMongoDBFrame(5, 6, 5, false));
  resps[7].push_back(CreateMongoDBFrame(7, 8, 7, false));
  resps[9].push_back(CreateMongoDBFrame(9, 10, 9, false));
  resps[11].push_back(CreateMongoDBFrame(11, 12, 11, false));
  resps[13].push_back(CreateMongoDBFrame(13, 14, 13, false));
  resps[15].push_back(CreateMongoDBFrame(15, 16, 15, false));

  // Add the order in which the transactions's streamID's were found.
  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({3, false});
  state.stream_order.push_back({5, false});
  state.stream_order.push_back({7, false});
  state.stream_order.push_back({9, false});
  state.stream_order.push_back({11, false});
  state.stream_order.push_back({13, false});
  state.stream_order.push_back({15, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);
  EXPECT_EQ(result.error_count, 0);
  EXPECT_THAT(result.records, SizeIs(8));
  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, VerifyOnetoNStitching) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[3].push_back(CreateMongoDBFrame(2, 3, 0, false));

  // Request frame corresponding to multi frame response message.
  reqs[5].push_back(CreateMongoDBFrame(4, 5, 0, false, "request frame body"));

  reqs[9].push_back(CreateMongoDBFrame(8, 9, 0, false));
  reqs[11].push_back(CreateMongoDBFrame(10, 11, 0, false));
  reqs[13].push_back(CreateMongoDBFrame(12, 13, 0, false));
  reqs[15].push_back(CreateMongoDBFrame(14, 15, 0, false));
  reqs[17].push_back(CreateMongoDBFrame(16, 17, 0, false));

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, false));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, false));

  // Multi frame response message.
  resps[5].push_back(CreateMongoDBFrame(5, 6, 5, true, "response"));
  resps[6].push_back(CreateMongoDBFrame(6, 7, 6, true, "frame"));
  resps[7].push_back(CreateMongoDBFrame(7, 8, 7, false, "body"));

  resps[9].push_back(CreateMongoDBFrame(9, 10, 9, false));
  resps[11].push_back(CreateMongoDBFrame(11, 12, 11, false));
  resps[13].push_back(CreateMongoDBFrame(13, 14, 13, false));
  resps[15].push_back(CreateMongoDBFrame(15, 16, 15, false));
  resps[17].push_back(CreateMongoDBFrame(17, 18, 17, false));

  // Add the order in which the transactions's streamID's were found.
  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({3, false});
  state.stream_order.push_back({5, false});
  state.stream_order.push_back({9, false});
  state.stream_order.push_back({11, false});
  state.stream_order.push_back({13, false});
  state.stream_order.push_back({15, false});
  state.stream_order.push_back({17, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 0);
  EXPECT_EQ(result.records[2].req.frame_body, "request frame body ");
  EXPECT_EQ(result.records[2].resp.frame_body, "response frame body ");
  EXPECT_THAT(result.records, SizeIs(8));

  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, UnmatchedResponsesAreHandled) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  // Missing request frame
  reqs[2].push_back(CreateMongoDBFrame(1, 2, 0, false));

  // Add responses to map;
  resps[10].push_back(CreateMongoDBFrame(0, 1, 10, false));
  resps[2].push_back(CreateMongoDBFrame(2, 3, 2, false));

  // Add the order in which the streamID's were found.
  State state = {};
  state.stream_order.push_back({2, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 1);
  EXPECT_EQ(result.records.size(), 1);
  EXPECT_EQ(result.records[0].req.request_id, 2);
  EXPECT_EQ(result.records[0].resp.response_to, 2);

  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, UnmatchedRequestsAreNotCleanedUp) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[2].push_back(CreateMongoDBFrame(1, 2, 0, false));
  reqs[4].push_back(CreateMongoDBFrame(3, 4, 0, false));

  // Add responses to map.
  resps[2].push_back(CreateMongoDBFrame(2, 3, 2, false));
  resps[4].push_back(CreateMongoDBFrame(4, 5, 4, false));

  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({2, false});
  state.stream_order.push_back({4, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 0);
  EXPECT_THAT(result.records, SizeIs(2));
  EXPECT_EQ(result.records[0].req.request_id, 2);
  EXPECT_EQ(result.records[1].req.request_id, 4);

  EXPECT_EQ(TotalDequeSize(reqs), 1);
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(1));
}

TEST_F(MongoDBStitchFramesTest, MissingHeadFrameInNResponses) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[6].push_back(CreateMongoDBFrame(5, 6, 0, false));

  // Add responses to map.
  // Missing head frame in the N responses
  resps[2].push_back(CreateMongoDBFrame(2, 3, 2, true));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, false));
  resps[6].push_back(CreateMongoDBFrame(6, 7, 6, false));

  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({6, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 2);
  EXPECT_EQ(result.records.size(), 1);

  EXPECT_EQ(TotalDequeSize(reqs), 1);
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(1));
}

TEST_F(MongoDBStitchFramesTest, MissingFrameInNResponses) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[6].push_back(CreateMongoDBFrame(5, 6, 0, false));

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, true, "frame 1"));
  resps[2].push_back(CreateMongoDBFrame(2, 3, 2, true, "frame 2"));
  // Missing middle frame in the N responses.
  resps[4].push_back(CreateMongoDBFrame(4, 5, 4, false, "frame 4"));
  resps[6].push_back(CreateMongoDBFrame(6, 7, 6, false));

  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({6, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 2);
  EXPECT_EQ(result.records.size(), 2);
  EXPECT_EQ(result.records[0].resp.frame_body, "frame 1 frame 2 ");

  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, MissingTailFrameInNResponses) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[6].push_back(CreateMongoDBFrame(5, 6, 0, false));

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, true, "frame 1"));
  resps[2].push_back(CreateMongoDBFrame(2, 3, 2, true, "frame 2"));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, true, "frame 3"));
  // Missing tail frame in the N responses
  resps[6].push_back(CreateMongoDBFrame(6, 7, 6, false));

  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({6, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);

  EXPECT_EQ(result.error_count, 1);
  EXPECT_EQ(result.records.size(), 2);
  EXPECT_EQ(result.records[0].resp.frame_body, "frame 1 frame 2 frame 3 ");

  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

TEST_F(MongoDBStitchFramesTest, VerifyHandshakingMessages) {
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> reqs;
  absl::flat_hash_map<mongodb::stream_id_t, std::deque<mongodb::Frame>> resps;

  // Add requests to map.
  reqs[1].push_back(CreateMongoDBFrame(0, 1, 0, false));
  reqs[3].push_back(CreateMongoDBFrame(2, 3, 0, false));
  reqs[5].push_back(CreateMongoDBFrame(4, 5, 0, false, "", true));  // Request handshake frame.
  reqs[7].push_back(CreateMongoDBFrame(6, 7, 0, false));

  // Add responses to map.
  resps[1].push_back(CreateMongoDBFrame(1, 2, 1, false));
  resps[3].push_back(CreateMongoDBFrame(3, 4, 3, false));
  resps[5].push_back(CreateMongoDBFrame(5, 6, 5, false, "", true));  // Response handshake frame.
  resps[7].push_back(CreateMongoDBFrame(7, 8, 7, false));

  // Add the order in which the transactions's streamID's were found.
  State state = {};
  state.stream_order.push_back({1, false});
  state.stream_order.push_back({3, false});
  state.stream_order.push_back({5, false});
  state.stream_order.push_back({7, false});

  RecordsWithErrorCount<mongodb::Record> result = mongodb::StitchFrames(&reqs, &resps, &state);
  EXPECT_EQ(result.error_count, 0);
  // There should be 3 records in vector since the stitcher ignores handshaking frames but will
  // still consume them successfully.
  EXPECT_THAT(result.records, SizeIs(3));
  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.stream_order, SizeIs(0));
}

namespace {

using ::testing::HasSubstr;

template <typename T>
void AppendLEInt(std::string* out, T val) {
  using U = std::make_unsigned_t<T>;
  const uint64_t uval = static_cast<uint64_t>(static_cast<U>(val));
  for (size_t i = 0; i < sizeof(T); ++i) {
    out->push_back(static_cast<char>((uval >> (8 * i)) & 0xff));
  }
}

std::string MakeBsonCmd(const char* cmd, int32_t val) {
  bson_t doc;
  bson_init(&doc);
  BSON_APPEND_INT32(&doc, cmd, val);
  BSON_APPEND_UTF8(&doc, "$db", "admin");
  std::string out(reinterpret_cast<const char*>(bson_get_data(&doc)), doc.len);
  bson_destroy(&doc);
  return out;
}

std::string MakeBsonStatusResp(double ok_val, const char* errmsg) {
  bson_t doc;
  bson_init(&doc);
  BSON_APPEND_DOUBLE(&doc, "ok", ok_val);
  if (errmsg != nullptr) {
    BSON_APPEND_UTF8(&doc, "errmsg", errmsg);
  }
  std::string out(reinterpret_cast<const char*>(bson_get_data(&doc)), doc.len);
  bson_destroy(&doc);
  return out;
}

std::string BuildOpMsgBody(std::string_view bson_doc) {
  std::string body;
  AppendLEInt<uint32_t>(&body, 0);
  body.push_back(0x00);
  body.append(bson_doc);
  return body;
}

std::string CompressZlib(std::string_view raw) {
  uLongf bound = compressBound(raw.size());
  std::string out(bound, '\0');
  int rc = compress2(reinterpret_cast<Bytef*>(out.data()), &bound,
                     reinterpret_cast<const Bytef*>(raw.data()), raw.size(), Z_DEFAULT_COMPRESSION);
  EXPECT_EQ(rc, Z_OK);
  out.resize(bound);
  return out;
}

std::string BuildWireOpCompressed(int32_t req_id, int32_t resp_to, Type inner_opcode,
                                  int32_t declared_uncompressed_size, CompressorId comp,
                                  std::string_view comp_payload) {
  std::string payload;
  AppendLEInt<int32_t>(&payload, static_cast<int32_t>(inner_opcode));
  AppendLEInt<int32_t>(&payload, declared_uncompressed_size);
  payload.push_back(static_cast<char>(comp));
  payload.append(comp_payload);

  std::string frame;
  AppendLEInt<int32_t>(&frame, static_cast<int32_t>(kHeaderLength + payload.size()));
  AppendLEInt<int32_t>(&frame, req_id);
  AppendLEInt<int32_t>(&frame, resp_to);
  AppendLEInt<int32_t>(&frame, static_cast<int32_t>(Type::kOPCompressed));
  frame.append(payload);
  return frame;
}

}  // namespace

TEST_F(MongoDBStitchFramesTest, MalformedOpCompressedPairedWithServerErrorResponse) {
  std::string hello_body = BuildOpMsgBody(MakeBsonCmd("hello", 1));
  // Inflate inner BSON document length so inner BSON is truncated relative to declared length.
  int32_t truncated_bson_len = 2048;
  std::memcpy(hello_body.data() + 5, &truncated_bson_len, sizeof(truncated_bson_len));
  std::string z_req = CompressZlib(hello_body);
  std::string raw_req =
      BuildWireOpCompressed(77, 0, Type::kOPMsg, 8192, CompressorId::kZlib, z_req);

  std::string err_body = BuildOpMsgBody(MakeBsonStatusResp(0.0, "BSONElement: bad type"));
  std::string z_resp = CompressZlib(err_body);
  std::string raw_resp = BuildWireOpCompressed(
      88, 77, Type::kOPMsg, static_cast<int32_t>(err_body.size()), CompressorId::kZlib, z_resp);

  StateWrapper state{};
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> reqs;
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> resps;

  auto req_res = ParseFramesLoop(message_type_t::kRequest, raw_req, &reqs, &state);
  ASSERT_EQ(req_res.state, ParseState::kSuccess);
  reqs[77].front().timestamp_ns = 100;

  auto resp_res = ParseFramesLoop(message_type_t::kResponse, raw_resp, &resps, &state);
  ASSERT_EQ(resp_res.state, ParseState::kSuccess);
  resps[77].front().timestamp_ns = 110;

  RecordsWithErrorCount<Record> stitched = mongodb::StitchFrames(&reqs, &resps, &state.global);
  EXPECT_EQ(stitched.error_count, 0);
  ASSERT_THAT(stitched.records, SizeIs(1));
  EXPECT_EQ(stitched.records[0].req.op_msg_type, "OP_COMPRESSED");
  EXPECT_THAT(stitched.records[0].req.frame_body, HasSubstr("$op_compressed"));
  EXPECT_THAT(stitched.records[0].req.frame_body, HasSubstr("\"status\":\"malformed_payload\""));
  EXPECT_EQ(stitched.records[0].resp.op_msg_type, "ok: {$numberDouble: 0.0}");
  EXPECT_THAT(stitched.records[0].resp.frame_body, HasSubstr("BSONElement: bad type"));
  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
}

TEST_F(MongoDBStitchFramesTest, MalformedOpCompressedWithNoServerResponseEmitsRecord) {
  // 1. Truncated inner BSON where server closes socket without sending a reply.
  std::string bad_inner = BuildOpMsgBody(MakeBsonCmd("hello", 1));
  int32_t bad_bson_len = 4096;
  std::memcpy(bad_inner.data() + 5, &bad_bson_len, sizeof(bad_bson_len));
  std::string req1 = BuildWireOpCompressed(91, 0, Type::kOPMsg, 8192, CompressorId::kZlib,
                                           CompressZlib(bad_inner));

  // 2. Declared uncompressedSize mismatch on isMaster where server closes socket immediately.
  std::string ismaster_inner = BuildOpMsgBody(MakeBsonCmd("isMaster", 1));
  std::string req2 = BuildWireOpCompressed(92, 0, Type::kOPMsg, 8192, CompressorId::kZlib,
                                           CompressZlib(ismaster_inner));

  std::string combined_reqs = req1 + req2;
  StateWrapper state{};
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> reqs;
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> resps;

  auto req_res = ParseFramesLoop(message_type_t::kRequest, combined_reqs, &reqs, &state);
  ASSERT_EQ(req_res.state, ParseState::kSuccess);
  reqs[91].front().timestamp_ns = 200;
  reqs[92].front().timestamp_ns = 210;

  RecordsWithErrorCount<Record> stitched = mongodb::StitchFrames(&reqs, &resps, &state.global);
  EXPECT_EQ(stitched.error_count, 0);
  ASSERT_THAT(stitched.records, SizeIs(2));
  EXPECT_EQ(stitched.records[0].req.op_msg_type, "OP_COMPRESSED");
  EXPECT_EQ(stitched.records[0].resp.timestamp_ns, 200U);
  EXPECT_EQ(stitched.records[0].resp.response_to, 91);
  EXPECT_EQ(stitched.records[1].req.op_msg_type, "isMaster");
  EXPECT_THAT(stitched.records[1].req.frame_body, HasSubstr("\"status\":\"malformed_payload\""));
  EXPECT_EQ(stitched.records[1].resp.timestamp_ns, 210U);
  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_THAT(state.global.stream_order, IsEmpty());
}

TEST_F(MongoDBStitchFramesTest, PipelinedMixedOpCompressedStressTest) {
  constexpr int kNumPairs = 100;
  std::string req_stream;
  std::string resp_stream;

  for (int i = 0; i < kNumPairs; ++i) {
    const int32_t req_id = 1000 + i;
    const int32_t resp_id = 5000 + i;
    if (i == 0) {
      // Clean handshake on pair 0 (should be consumed and suppressed from output records).
      std::string hs_req = BuildOpMsgBody(MakeBsonCmd("hello", 1));
      std::string hs_resp = BuildOpMsgBody(MakeBsonStatusResp(1.0, nullptr));
      req_stream.append(BuildWireOpCompressed(req_id, 0, Type::kOPMsg,
                                              static_cast<int32_t>(hs_req.size()),
                                              CompressorId::kZlib, CompressZlib(hs_req)));
      resp_stream.append(BuildWireOpCompressed(resp_id, req_id, Type::kOPMsg,
                                               static_cast<int32_t>(hs_resp.size()),
                                               CompressorId::kZlib, CompressZlib(hs_resp)));
    } else if (i % 5 == 0) {
      // Malformed OP_COMPRESSED request (declared size mismatch + truncated inner BSON) + error
      // reply.
      std::string mal_req = BuildOpMsgBody(MakeBsonCmd("hello", 1));
      int32_t over_len = 1024;
      std::memcpy(mal_req.data() + 5, &over_len, sizeof(over_len));
      std::string err_resp = BuildOpMsgBody(MakeBsonStatusResp(0.0, "invalid bson"));
      req_stream.append(BuildWireOpCompressed(req_id, 0, Type::kOPMsg, 4096, CompressorId::kZlib,
                                              CompressZlib(mal_req)));
      resp_stream.append(BuildWireOpCompressed(resp_id, req_id, Type::kOPMsg,
                                               static_cast<int32_t>(err_resp.size()),
                                               CompressorId::kZlib, CompressZlib(err_resp)));
    } else if (i % 7 == 0) {
      // Noop-compressed aggregate request + ok response.
      std::string agg_req = BuildOpMsgBody(MakeBsonCmd("aggregate", 1));
      std::string ok_resp = BuildOpMsgBody(MakeBsonStatusResp(1.0, nullptr));
      req_stream.append(BuildWireOpCompressed(req_id, 0, Type::kOPMsg,
                                              static_cast<int32_t>(agg_req.size()),
                                              CompressorId::kNoop, agg_req));
      resp_stream.append(BuildWireOpCompressed(resp_id, req_id, Type::kOPMsg,
                                               static_cast<int32_t>(ok_resp.size()),
                                               CompressorId::kNoop, ok_resp));
    } else {
      // Zlib-compressed ping/listDatabases request + ok response.
      const char* cmd = (i % 2 == 0) ? "ping" : "listDatabases";
      std::string cmd_req = BuildOpMsgBody(MakeBsonCmd(cmd, 1));
      std::string ok_resp = BuildOpMsgBody(MakeBsonStatusResp(1.0, nullptr));
      req_stream.append(BuildWireOpCompressed(req_id, 0, Type::kOPMsg,
                                              static_cast<int32_t>(cmd_req.size()),
                                              CompressorId::kZlib, CompressZlib(cmd_req)));
      resp_stream.append(BuildWireOpCompressed(resp_id, req_id, Type::kOPMsg,
                                               static_cast<int32_t>(ok_resp.size()),
                                               CompressorId::kZlib, CompressZlib(ok_resp)));
    }
  }

  StateWrapper state{};
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> reqs;
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> resps;

  auto req_res = ParseFramesLoop(message_type_t::kRequest, req_stream, &reqs, &state);
  ASSERT_EQ(req_res.state, ParseState::kSuccess);
  EXPECT_EQ(req_res.end_position, req_stream.size());
  EXPECT_EQ(req_res.invalid_frames, 0);

  auto resp_res = ParseFramesLoop(message_type_t::kResponse, resp_stream, &resps, &state);
  ASSERT_EQ(resp_res.state, ParseState::kSuccess);
  EXPECT_EQ(resp_res.end_position, resp_stream.size());
  EXPECT_EQ(resp_res.invalid_frames, 0);

  for (int i = 0; i < kNumPairs; ++i) {
    const int32_t req_id = 1000 + i;
    reqs[req_id].front().timestamp_ns = static_cast<uint64_t>(i * 10 + 1);
    resps[req_id].front().timestamp_ns = static_cast<uint64_t>(i * 10 + 2);
  }

  RecordsWithErrorCount<Record> stitched = mongodb::StitchFrames(&reqs, &resps, &state.global);
  EXPECT_EQ(stitched.error_count, 0);
  // Pair 0 was a clean handshake; all other 99 pairs (including malformed probes) are emitted.
  EXPECT_THAT(stitched.records, SizeIs(kNumPairs - 1));
  EXPECT_TRUE(AreAllDequesEmpty(reqs));
  EXPECT_TRUE(AreAllDequesEmpty(resps));
  EXPECT_THAT(state.global.stream_order, IsEmpty());
}

}  // namespace mongodb
}  // namespace protocols
}  // namespace stirling
}  // namespace px
