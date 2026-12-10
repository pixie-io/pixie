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

#include <absl/container/flat_hash_map.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <deque>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "src/stirling/source_connectors/socket_tracer/protocols/dns/parse.h"

namespace px {
namespace stirling {
namespace protocols {
namespace dns {

// The test data below was captured via WireShark.
// Process involved triggering a DNS request with `dig` or `nslookup`.

// Domain Name System (query)
// Transaction ID: 0xc6fa
// Flags: 0x0100 Standard query
// Questions: 1
// Answer RRs: 0
// Authority RRs: 0
// Additional RRs: 1
// Queries
//         intellij-experiments.appspot.com: type A, class IN
// Additional records
constexpr uint8_t kQueryFrame[] = {
    0xc6, 0xfa, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x14, 0x69, 0x6e, 0x74,
    0x65, 0x6c, 0x6c, 0x69, 0x6a, 0x2d, 0x65, 0x78, 0x70, 0x65, 0x72, 0x69, 0x6d, 0x65, 0x6e, 0x74,
    0x73, 0x07, 0x61, 0x70, 0x70, 0x73, 0x70, 0x6f, 0x74, 0x03, 0x63, 0x6f, 0x6d, 0x00, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x00, 0x29, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// The corresponding response to the query above.
//   Domain Name System (response)
//   Transaction ID: 0xc6fa
//   Flags: 0x8180 Standard query response, No error
//   Questions: 1
//   Answer RRs: 1
//   Authority RRs: 0
//   Additional RRs: 1
//   Queries
//           intellij-experiments.appspot.com: type A, class IN
//   Answers
//           intellij-experiments.appspot.com: type A, class IN, addr 216.58.194.180
//   Additional records
constexpr uint8_t kRespFrame[] = {
    0xc6, 0xfa, 0x81, 0x80, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x14, 0x69, 0x6e, 0x74,
    0x65, 0x6c, 0x6c, 0x69, 0x6a, 0x2d, 0x65, 0x78, 0x70, 0x65, 0x72, 0x69, 0x6d, 0x65, 0x6e, 0x74,
    0x73, 0x07, 0x61, 0x70, 0x70, 0x73, 0x70, 0x6f, 0x74, 0x03, 0x63, 0x6f, 0x6d, 0x00, 0x00, 0x01,
    0x00, 0x01, 0xc0, 0x0c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x01, 0x24, 0x00, 0x04, 0xd8, 0x3a,
    0xc2, 0xb4, 0x00, 0x00, 0x29, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

// Domain Name System (query)
// Transaction ID: 0xfeae
// Flags: 0x0100 Standard query
// 0... .... .... .... = Response: Message is a query
// .000 0... .... .... = Opcode: Standard query (0)
// .... ..0. .... .... = Truncated: Message is not truncated
// .... ...1 .... .... = Recursion desired: Do query recursively
// .... .... .0.. .... = Z: reserved (0)
// .... .... ...0 .... = Non-authenticated data: Unacceptable
//         Questions: 1
// Answer RRs: 0
// Authority RRs: 0
// Additional RRs: 0
// Queries
//         www.yahoo.com: type A, class IN
//         Name: www.yahoo.com
// [Name Length: 13]
// [Label Count: 3]
// Type: A (Host Address) (1)
// Class: IN (0x0001)
constexpr uint8_t kReqFrame2[] = {0xfe, 0xae, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x03, 0x77, 0x77, 0x77, 0x05, 0x79, 0x61, 0x68, 0x6f, 0x6f,
                                  0x03, 0x63, 0x6f, 0x6d, 0x00, 0x00, 0x01, 0x00, 0x01};

// Domain Name System (response)
// Transaction ID: 0xfeae
// Flags: 0x8180 Standard query response, No error
// 1... .... .... .... = Response: Message is a response
// .000 0... .... .... = Opcode: Standard query (0)
// .... .0.. .... .... = Authoritative: Server is not an authority for domain
// .... ..0. .... .... = Truncated: Message is not truncated
// .... ...1 .... .... = Recursion desired: Do query recursively
// .... .... 1... .... = Recursion available: Server can do recursive queries
// .... .... .0.. .... = Z: reserved (0)
// .... .... ..0. .... = Answer authenticated: Answer/authority portion was not authenticated by the
// server
// .... .... ...0 .... = Non-authenticated data: Unacceptable
// .... .... .... 0000 = Reply code: No error (0)
// Questions: 1
// Answer RRs: 5
// Authority RRs: 0
// Additional RRs: 0
// Queries
//         www.yahoo.com: type A, class IN
//         Name: www.yahoo.com
// [Name Length: 13]
// [Label Count: 3]
// Type: A (Host Address) (1)
// Class: IN (0x0001)
// Answers
//         www.yahoo.com: type CNAME, class IN, cname new-fp-shed.wg1.b.yahoo.com
//         Name: www.yahoo.com
//         Type: CNAME (Canonical NAME for an alias) (5)
// Class: IN (0x0001)
// Time to live: 57 (57 seconds)
// Data length: 20
// CNAME: new-fp-shed.wg1.b.yahoo.com
// new-fp-shed.wg1.b.yahoo.com: type A, class IN, addr 98.137.11.164
// Name: new-fp-shed.wg1.b.yahoo.com
//         Type: A (Host Address) (1)
// Class: IN (0x0001)
// Time to live: 57 (57 seconds)
// Data length: 4
// Address: 98.137.11.164
// new-fp-shed.wg1.b.yahoo.com: type A, class IN, addr 74.6.231.20
// Name: new-fp-shed.wg1.b.yahoo.com
//         Type: A (Host Address) (1)
// Class: IN (0x0001)
// Time to live: 57 (57 seconds)
// Data length: 4
// Address: 74.6.231.20
// new-fp-shed.wg1.b.yahoo.com: type A, class IN, addr 74.6.231.21
// Name: new-fp-shed.wg1.b.yahoo.com
//         Type: A (Host Address) (1)
// Class: IN (0x0001)
// Time to live: 57 (57 seconds)
// Data length: 4
// Address: 74.6.231.21
// new-fp-shed.wg1.b.yahoo.com: type A, class IN, addr 98.137.11.163
// Name: new-fp-shed.wg1.b.yahoo.com
//         Type: A (Host Address) (1)
// Class: IN (0x0001)
// Time to live: 57 (57 seconds)
// Data length: 4
// Address: 98.137.11.163
constexpr uint8_t kRespFrame2[] = {
    0xfe, 0xae, 0x81, 0x80, 0x00, 0x01, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00, 0x03, 0x77, 0x77, 0x77,
    0x05, 0x79, 0x61, 0x68, 0x6f, 0x6f, 0x03, 0x63, 0x6f, 0x6d, 0x00, 0x00, 0x01, 0x00, 0x01, 0xc0,
    0x0c, 0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x39, 0x00, 0x14, 0x0b, 0x6e, 0x65, 0x77, 0x2d,
    0x66, 0x70, 0x2d, 0x73, 0x68, 0x65, 0x64, 0x03, 0x77, 0x67, 0x31, 0x01, 0x62, 0xc0, 0x10, 0xc0,
    0x2b, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x39, 0x00, 0x04, 0x62, 0x89, 0x0b, 0xa4, 0xc0,
    0x2b, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x39, 0x00, 0x04, 0x4a, 0x06, 0xe7, 0x14, 0xc0,
    0x2b, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x39, 0x00, 0x04, 0x4a, 0x06, 0xe7, 0x15, 0xc0,
    0x2b, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x39, 0x00, 0x04, 0x62, 0x89, 0x0b, 0xa3};

// Domain Name System (response)
//    Transaction ID: 0x938f
//    Flags: 0x8180 Standard query response, No error
//        1... .... .... .... = Response: Message is a response
//        .000 0... .... .... = Opcode: Standard query (0)
//        .... .0.. .... .... = Authoritative: Server is not an authority for domain
//        .... ..0. .... .... = Truncated: Message is not truncated
//        .... ...1 .... .... = Recursion desired: Do query recursively
//        .... .... 1... .... = Recursion available: Server can do recursive queries
//        .... .... .0.. .... = Z: reserved (0)
//        .... .... ..0. .... = Answer authenticated: Answer/authority portion was not authenticated
//        by the server
//        .... .... ...0 .... = Non-authenticated data: Unacceptable
//        .... .... .... 0000 = Reply code: No error (0)
//    Questions: 1
//    Answer RRs: 5
//    Authority RRs: 0
//    Additional RRs: 1
//    Queries
//        www.reddit.com: type A, class IN
//            Name: www.reddit.com
//            [Name Length: 14]
//            [Label Count: 3]
//            Type: A (Host Address) (1)
//            Class: IN (0x0001)
//    Answers
//        www.reddit.com: type CNAME, class IN, cname reddit.map.fastly.net
//            Name: www.reddit.com
//            Type: CNAME (Canonical NAME for an alias) (5)
//            Class: IN (0x0001)
//            Time to live: 190 (3 minutes, 10 seconds)
//            Data length: 23
//            CNAME: reddit.map.fastly.net
//        reddit.map.fastly.net: type A, class IN, addr 151.101.1.140
//            Name: reddit.map.fastly.net
//            Type: A (Host Address) (1)
//            Class: IN (0x0001)
//            Time to live: 29 (29 seconds)
//            Data length: 4
//            Address: 151.101.1.140
//        reddit.map.fastly.net: type A, class IN, addr 151.101.65.140
//            Name: reddit.map.fastly.net
//            Type: A (Host Address) (1)
//            Class: IN (0x0001)
//            Time to live: 29 (29 seconds)
//            Data length: 4
//            Address: 151.101.65.140
//        reddit.map.fastly.net: type A, class IN, addr 151.101.129.140
//            Name: reddit.map.fastly.net
//            Type: A (Host Address) (1)
//            Class: IN (0x0001)
//            Time to live: 29 (29 seconds)
//            Data length: 4
//            Address: 151.101.129.140
//        reddit.map.fastly.net: type A, class IN, addr 151.101.193.140
//            Name: reddit.map.fastly.net
//            Type: A (Host Address) (1)
//            Class: IN (0x0001)
//            Time to live: 29 (29 seconds)
//            Data length: 4
//            Address: 151.101.193.140
//    Additional records
//        <Root>: type OPT
//            Name: <Root>
//            Type: OPT (41)
//            UDP payload size: 512
//            Higher bits in extended RCODE: 0x00
//            EDNS0 version: 0
//            Z: 0x0000
//                0... .... .... .... = DO bit: Cannot handle DNSSEC security RRs
//                .000 0000 0000 0000 = Reserved: 0x0000
//            Data length: 0
//    [Request In: 131]
//    [Time: 0.027542535 seconds]
constexpr uint8_t kRespFrame3[] = {
    0x93, 0x8f, 0x81, 0x80, 0x00, 0x01, 0x00, 0x05, 0x00, 0x00, 0x00, 0x01, 0x03, 0x77, 0x77, 0x77,
    0x06, 0x72, 0x65, 0x64, 0x64, 0x69, 0x74, 0x03, 0x63, 0x6f, 0x6d, 0x00, 0x00, 0x01, 0x00, 0x01,
    0xc0, 0x0c, 0x00, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0xbe, 0x00, 0x17, 0x06, 0x72, 0x65, 0x64,
    0x64, 0x69, 0x74, 0x03, 0x6d, 0x61, 0x70, 0x06, 0x66, 0x61, 0x73, 0x74, 0x6c, 0x79, 0x03, 0x6e,
    0x65, 0x74, 0x00, 0xc0, 0x2c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1d, 0x00, 0x04, 0x97,
    0x65, 0x01, 0x8c, 0xc0, 0x2c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1d, 0x00, 0x04, 0x97,
    0x65, 0x41, 0x8c, 0xc0, 0x2c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1d, 0x00, 0x04, 0x97,
    0x65, 0x81, 0x8c, 0xc0, 0x2c, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x1d, 0x00, 0x04, 0x97,
    0x65, 0xc1, 0x8c, 0x00, 0x00, 0x29, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

constexpr std::string_view kPTRQueryHex =
    "123401000001000000000000023132013002343202313007696e2d61646472046172706100000c0001";

constexpr std::string_view kPTRRespHex =
    "123485000001000100000000023132013002343202313007696e2d61646472046172706100000c0001023132"
    "013002343202313007696e2d61646472046172706100000c00010000000500330a31302d34322d302d313208"
    "6b7562652d646e730b6b7562652d73797374656d0373766307636c7573746572056c6f63616c00";

constexpr std::string_view kAQueryHex =
    "234501000001000000000000086b7562652d646e730b6b7562652d73797374656d0373766307636c75737465"
    "72056c6f63616c0000010001";

constexpr std::string_view kARespHex =
    "234585000001000100000000086b7562652d646e730b6b7562652d73797374656d0373766307636c75737465"
    "72056c6f63616c0000010001086b7562652d646e730b6b7562652d73797374656d0373766307636c75737465"
    "72056c6f63616c00000100010000000500040a2b000a";

std::string Bytes(std::string_view hex) {
  return AsciiHexToBytes<std::string>(std::string(hex)).ConsumeValueOrDie();
}

std::string U16(uint16_t v) {
  return std::string{static_cast<char>(v >> 8), static_cast<char>(v & 0xff)};
}

std::string Name(std::string_view dotted) {
  std::string out;
  size_t start = 0;
  while (start < dotted.size()) {
    size_t dot = dotted.find('.', start);
    if (dot == std::string_view::npos) dot = dotted.size();
    out.push_back(static_cast<char>(dot - start));
    out.append(dotted.substr(start, dot - start));
    start = dot + 1;
  }
  out.push_back('\0');
  return out;
}

std::string Header(uint16_t txid, uint16_t flags, uint16_t qd, uint16_t an, uint16_t ns = 0,
                   uint16_t ar = 0) {
  return U16(txid) + U16(flags) + U16(qd) + U16(an) + U16(ns) + U16(ar);
}

std::string RR(std::string_view owner_wire, uint16_t type, std::string_view rdata) {
  return std::string(owner_wire) + U16(type) + U16(1) + U16(0) + U16(5) +
         U16(static_cast<uint16_t>(rdata.size())) + std::string(rdata);
}

class DNSParserTest : public ::testing::Test {};

TEST_F(DNSParserTest, BasicReq) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kQueryFrame));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);

  stream_id_t only_key =
      frames.begin()->first;  // Grab the first (and only) key. DNS has no notion of streams.
  ASSERT_EQ(frames[only_key].size(), 1);
  Frame& first_frame = frames[only_key][0];

  EXPECT_EQ(first_frame.header.txid, 0xc6fa);
  EXPECT_EQ(first_frame.header.flags, 0x0100);
  EXPECT_EQ(first_frame.header.num_queries, 1);
  EXPECT_EQ(first_frame.header.num_answers, 0);
  EXPECT_EQ(first_frame.header.num_auth, 0);
  EXPECT_EQ(first_frame.header.num_addl, 1);

  ASSERT_EQ(first_frame.records().size(), 1);
  EXPECT_EQ(first_frame.records()[0].name, "intellij-experiments.appspot.com");
  EXPECT_EQ(first_frame.records()[0].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[0].addr.AddrStr(), "0.0.0.0");
}

TEST_F(DNSParserTest, BasicResp) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kRespFrame));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);

  stream_id_t only_key =
      frames.begin()->first;  // Grab the first (and only) key. DNS has no notion of streams.
  ASSERT_EQ(frames[only_key].size(), 1);
  Frame& first_frame = frames[only_key][0];

  EXPECT_EQ(first_frame.header.txid, 0xc6fa);
  EXPECT_EQ(first_frame.header.flags, 0x8180);
  EXPECT_EQ(first_frame.header.num_queries, 1);
  EXPECT_EQ(first_frame.header.num_answers, 1);
  EXPECT_EQ(first_frame.header.num_auth, 0);
  EXPECT_EQ(first_frame.header.num_addl, 1);

  ASSERT_EQ(first_frame.records().size(), 1);
  EXPECT_EQ(first_frame.records()[0].name, "intellij-experiments.appspot.com");
  EXPECT_EQ(first_frame.records()[0].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[0].addr.AddrStr(), "216.58.194.180");
}

TEST_F(DNSParserTest, BasicReq2) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kReqFrame2));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);

  stream_id_t only_key =
      frames.begin()->first;  // Grab the first (and only) key. DNS has no notion of streams.
  ASSERT_EQ(frames[only_key].size(), 1);
  Frame& first_frame = frames[only_key][0];

  EXPECT_EQ(first_frame.header.txid, 0xfeae);
  EXPECT_EQ(first_frame.header.flags, 0x0100);
  EXPECT_EQ(first_frame.header.num_queries, 1);
  EXPECT_EQ(first_frame.header.num_answers, 0);
  EXPECT_EQ(first_frame.header.num_auth, 0);
  EXPECT_EQ(first_frame.header.num_addl, 0);

  ASSERT_EQ(first_frame.records().size(), 1);
  EXPECT_EQ(first_frame.records()[0].name, "www.yahoo.com");
  EXPECT_EQ(first_frame.records()[0].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[0].addr.AddrStr(), "0.0.0.0");
}

TEST_F(DNSParserTest, CNameAndMultipleResponses) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kRespFrame2));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  stream_id_t only_key =
      frames.begin()->first;  // Grab the first (and only) key. DNS has no notion of streams.
  ASSERT_EQ(frames[only_key].size(), 1);
  Frame& first_frame = frames[only_key][0];

  EXPECT_EQ(first_frame.header.txid, 0xfeae);
  EXPECT_EQ(first_frame.header.flags, 0x8180);
  EXPECT_EQ(first_frame.header.num_queries, 1);
  EXPECT_EQ(first_frame.header.num_answers, 5);
  EXPECT_EQ(first_frame.header.num_auth, 0);
  EXPECT_EQ(first_frame.header.num_addl, 0);

  ASSERT_EQ(first_frame.records().size(), 5);

  EXPECT_EQ(first_frame.records()[0].name, "www.yahoo.com");
  EXPECT_EQ(first_frame.records()[0].addr.family, InetAddrFamily::kUnspecified);
  EXPECT_EQ(first_frame.records()[0].cname, "new-fp-shed.wg1.b.yahoo.com");

  EXPECT_EQ(first_frame.records()[1].name, "new-fp-shed.wg1.b.yahoo.com");
  EXPECT_EQ(first_frame.records()[1].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[1].addr.AddrStr(), "98.137.11.164");
  EXPECT_EQ(first_frame.records()[1].cname, "");

  EXPECT_EQ(first_frame.records()[2].name, "new-fp-shed.wg1.b.yahoo.com");
  EXPECT_EQ(first_frame.records()[2].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[2].addr.AddrStr(), "74.6.231.20");
  EXPECT_EQ(first_frame.records()[2].cname, "");

  EXPECT_EQ(first_frame.records()[3].name, "new-fp-shed.wg1.b.yahoo.com");
  EXPECT_EQ(first_frame.records()[3].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[3].addr.AddrStr(), "74.6.231.21");
  EXPECT_EQ(first_frame.records()[3].cname, "");

  EXPECT_EQ(first_frame.records()[4].name, "new-fp-shed.wg1.b.yahoo.com");
  EXPECT_EQ(first_frame.records()[4].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[4].addr.AddrStr(), "98.137.11.163");
  EXPECT_EQ(first_frame.records()[4].cname, "");
}

TEST_F(DNSParserTest, CNameAndMultipleResponses2) {
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kRespFrame3));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);

  stream_id_t only_key =
      frames.begin()->first;  // Grab the first (and only) key. DNS has no notion of streams.
  ASSERT_EQ(frames[only_key].size(), 1);
  Frame& first_frame = frames[only_key][0];

  EXPECT_EQ(first_frame.header.txid, 0x938f);
  EXPECT_EQ(first_frame.header.flags, 0x8180);
  EXPECT_EQ(first_frame.header.num_queries, 1);
  EXPECT_EQ(first_frame.header.num_answers, 5);
  EXPECT_EQ(first_frame.header.num_auth, 0);
  EXPECT_EQ(first_frame.header.num_addl, 1);
  ASSERT_EQ(first_frame.records().size(), 5);

  EXPECT_EQ(first_frame.records()[0].name, "www.reddit.com");
  EXPECT_EQ(first_frame.records()[0].addr.family, InetAddrFamily::kUnspecified);
  EXPECT_EQ(first_frame.records()[0].cname, "reddit.map.fastly.net");

  EXPECT_EQ(first_frame.records()[1].name, "reddit.map.fastly.net");
  EXPECT_EQ(first_frame.records()[1].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[1].addr.AddrStr(), "151.101.1.140");
  EXPECT_EQ(first_frame.records()[1].cname, "");

  EXPECT_EQ(first_frame.records()[2].name, "reddit.map.fastly.net");
  EXPECT_EQ(first_frame.records()[2].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[2].addr.AddrStr(), "151.101.65.140");
  EXPECT_EQ(first_frame.records()[2].cname, "");

  EXPECT_EQ(first_frame.records()[3].name, "reddit.map.fastly.net");
  EXPECT_EQ(first_frame.records()[3].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[3].addr.AddrStr(), "151.101.129.140");
  EXPECT_EQ(first_frame.records()[3].cname, "");

  EXPECT_EQ(first_frame.records()[4].name, "reddit.map.fastly.net");
  EXPECT_EQ(first_frame.records()[4].addr.family, InetAddrFamily::kIPv4);
  EXPECT_EQ(first_frame.records()[4].addr.AddrStr(), "151.101.193.140");
  EXPECT_EQ(first_frame.records()[4].cname, "");
}

TEST_F(DNSParserTest, IncompleteHeader) {
  constexpr uint8_t kIncompleteHeader[] = {0xc6, 0xfa, 0x01, 0x00, 0x00, 0x01,
                                           0x00, 0x00, 0x00, 0x00, 0x00};
  auto frame_view = CreateStringView<char>(CharArrayStringView<uint8_t>(kIncompleteHeader));

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, frame_view, &frames);

  ASSERT_EQ(parse_result.state, ParseState::kInvalid);
}

TEST_F(DNSParserTest, TruncatedMessages) {
  for (const std::string& msg :
       {std::string(CreateStringView<char>(CharArrayStringView<uint8_t>(kRespFrame))),
        Bytes(kPTRRespHex)}) {
    for (size_t cut = 1; cut < msg.size(); ++cut) {
      std::string_view frame_view(msg);
      frame_view.remove_suffix(cut);

      absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
      ParseResult<stream_id_t> parse_result =
          ParseFramesLoop(message_type_t::kResponse, frame_view, &frames);

      EXPECT_EQ(parse_result.state, ParseState::kInvalid) << "cut=" << cut;
      EXPECT_TRUE(frames.empty()) << "cut=" << cut;
    }
  }
}

TEST_F(DNSParserTest, BackToBackRequests) {
  const std::string buf = Bytes(kPTRQueryHex) + Bytes(kAQueryHex) + Bytes(kPTRQueryHex);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  stream_id_t only_key = frames.begin()->first;
  ASSERT_EQ(frames[only_key].size(), 3);

  EXPECT_EQ(frames[only_key][0].header.txid, 0x1234);
  ASSERT_EQ(frames[only_key][0].records().size(), 1);
  EXPECT_EQ(frames[only_key][0].records()[0].name, "12.0.42.10.in-addr.arpa");
  EXPECT_EQ(frames[only_key][0].records()[0].type, "PTR");

  EXPECT_EQ(frames[only_key][1].header.txid, 0x2345);
  ASSERT_EQ(frames[only_key][1].records().size(), 1);
  EXPECT_EQ(frames[only_key][1].records()[0].name, "kube-dns.kube-system.svc.cluster.local");
  EXPECT_EQ(frames[only_key][1].records()[0].type, "");
  EXPECT_EQ(frames[only_key][1].records()[0].addr.family, InetAddrFamily::kIPv4);

  EXPECT_EQ(frames[only_key][2].header.txid, 0x1234);
}

TEST_F(DNSParserTest, BackToBackResponsesWithPTR) {
  const std::string buf = Bytes(kARespHex) + Bytes(kPTRRespHex);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  stream_id_t only_key = frames.begin()->first;
  ASSERT_EQ(frames[only_key].size(), 2);

  EXPECT_EQ(frames[only_key][0].header.txid, 0x2345);
  ASSERT_EQ(frames[only_key][0].records().size(), 1);
  EXPECT_EQ(frames[only_key][0].records()[0].addr.AddrStr(), "10.43.0.10");

  EXPECT_EQ(frames[only_key][1].header.txid, 0x1234);
  ASSERT_EQ(frames[only_key][1].records().size(), 1);
  EXPECT_EQ(frames[only_key][1].records()[0].name, "12.0.42.10.in-addr.arpa");
  EXPECT_EQ(frames[only_key][1].records()[0].type, "PTR");
  EXPECT_EQ(frames[only_key][1].records()[0].ptr,
            "10-42-0-12.kube-dns.kube-system.svc.cluster.local");
}

TEST_F(DNSParserTest, ManyBackToBackRequests) {
  std::string buf;
  for (int i = 0; i < 255; ++i) {
    buf += Bytes(kPTRQueryHex);
  }

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  EXPECT_EQ(frames.begin()->second.size(), 255);
}

TEST_F(DNSParserTest, ResponseWithManyAnswers) {
  std::string msg =
      Header(0x3456, 0x8180, 1, 30) + Name("web.shop.svc.cluster.local") + U16(1) + U16(1);
  for (int i = 0; i < 30; ++i) {
    const std::string ip{10, 0, 0, static_cast<char>(i + 1)};
    msg += RR(std::string("\xc0\x0c", 2), 1, ip);
  }
  const std::string buf = msg + Bytes(kARespHex);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  auto& f = frames.begin()->second;
  ASSERT_EQ(f.size(), 2);
  ASSERT_EQ(f[0].records().size(), 30);
  EXPECT_EQ(f[0].records()[0].name, "web.shop.svc.cluster.local");
  EXPECT_EQ(f[0].records()[0].addr.AddrStr(), "10.0.0.1");
  EXPECT_EQ(f[0].records()[29].addr.AddrStr(), "10.0.0.30");
  EXPECT_EQ(f[1].header.txid, 0x2345);
}

TEST_F(DNSParserTest, UncompressedCNAME) {
  const std::string msg = Header(0x4567, 0x8180, 1, 2) + Name("www.example.com") + U16(1) + U16(1) +
                          RR(Name("www.example.com"), 5, Name("web.example.net")) +
                          RR(Name("web.example.net"), 1, std::string{93, (char)184, (char)216, 34});

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, std::string_view(msg), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  auto& f = frames.begin()->second;
  ASSERT_EQ(f.size(), 1);
  ASSERT_EQ(f[0].records().size(), 2);
  EXPECT_EQ(f[0].records()[0].name, "www.example.com");
  EXPECT_EQ(f[0].records()[0].cname, "web.example.net");
  EXPECT_EQ(f[0].records()[1].name, "web.example.net");
  EXPECT_EQ(f[0].records()[1].addr.AddrStr(), "93.184.216.34");
}

TEST_F(DNSParserTest, NonQueryOpcodeSkippedAlone) {
  const std::string notify = Header(0x5678, 0x2000, 1, 0) + Name("example.com") + U16(6) + U16(1);
  const std::string buf = notify + Bytes(kAQueryHex);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  auto& f = frames.begin()->second;
  ASSERT_EQ(f.size(), 1);
  EXPECT_EQ(f[0].header.txid, 0x2345);
}

// Returns the state of parsing msg as a response, and the frames in frames.
ParseState ParseResponse(std::string_view msg, std::deque<Frame>* frames) {
  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames_map;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kResponse, msg, &frames_map);
  if (!frames_map.empty()) {
    *frames = std::move(frames_map.begin()->second);
  }
  return parse_result.state;
}

TEST_F(DNSParserTest, RootNameQuestionsAreSkippedAlone) {
  const std::string question = Name("") + U16(48) + U16(1);
  const std::string query = Header(0x5678, 0x0010, 1, 0) + question + Bytes(kAQueryHex);
  const std::string resp = Header(0x5678, 0x8410, 1, 1) + question +
                           RR(Name(""), 48, "\x01\x01\x03\x08") + Bytes(kARespHex);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(query), &frames);
  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  ASSERT_EQ(frames.begin()->second.size(), 1);
  EXPECT_EQ(frames.begin()->second[0].header.txid, 0x2345);

  std::deque<Frame> resp_frames;
  ASSERT_EQ(ParseResponse(resp, &resp_frames), ParseState::kSuccess);
  ASSERT_EQ(resp_frames.size(), 1);
  EXPECT_EQ(resp_frames[0].header.txid, 0x2345);
}

std::string Question() { return Name("a.example.com") + U16(1) + U16(1); }
// A compression pointer to the name of the question.
constexpr std::string_view kQuestionName("\xc0\x0c", 2);
constexpr std::string_view kIPv4("\x0a\x00\x00\x01", 4);

TEST_F(DNSParserTest, QueryTypes) {
  const std::string buf = Header(1, 0x0100, 1, 0) + Name("example.com") + U16(16) + U16(1) +
                          Header(2, 0x0100, 1, 0) + Name("example.com") + U16(4242) + U16(1) +
                          Header(3, 0x0100, 1, 0) + Name("example.com") + U16(28) + U16(1);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(buf), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  auto& f = frames.begin()->second;
  ASSERT_EQ(f.size(), 3);
  EXPECT_EQ(f[0].records()[0].type, "TXT");
  EXPECT_EQ(f[1].records()[0].type, "TYPE4242");
  EXPECT_EQ(f[2].records()[0].type, "");
  EXPECT_EQ(f[2].records()[0].addr.family, InetAddrFamily::kIPv6);
}

TEST_F(DNSParserTest, AnswersOfOtherTypesAreSkipped) {
  const std::string msg = Header(1, 0x8180, 1, 3) + Question() +
                          RR(kQuestionName, 16, std::string("\x02hi", 3)) +
                          RR(kQuestionName, 1, kIPv4) + RR(kQuestionName, 15, "ignored");

  std::deque<Frame> frames;
  ASSERT_EQ(ParseResponse(msg, &frames), ParseState::kSuccess);
  ASSERT_EQ(frames.size(), 1);
  ASSERT_EQ(frames[0].records().size(), 1);
  EXPECT_EQ(frames[0].records()[0].name, "a.example.com");
  EXPECT_EQ(frames[0].records()[0].addr.AddrStr(), "10.0.0.1");
}

TEST_F(DNSParserTest, AuthorityAndAdditionalRecordsAreNotReported) {
  const std::string msg = Header(1, 0x8180, 1, 1, 1, 1) + Question() + RR(kQuestionName, 1, kIPv4) +
                          RR(kQuestionName, 1, kIPv4) + RR(kQuestionName, 1, kIPv4);

  std::deque<Frame> frames;
  ASSERT_EQ(ParseResponse(msg + Bytes(kARespHex), &frames), ParseState::kSuccess);
  ASSERT_EQ(frames.size(), 2);
  EXPECT_EQ(frames[0].records().size(), 1);
}

TEST_F(DNSParserTest, AnswersPastTheLimitAreSkipped) {
  std::string msg = Header(1, 0x8180, 1, 300) + Question();
  for (int i = 0; i < 300; ++i) {
    msg += RR(kQuestionName, 1, kIPv4);
  }

  std::deque<Frame> frames;
  ASSERT_EQ(ParseResponse(msg + Bytes(kARespHex), &frames), ParseState::kSuccess);
  ASSERT_EQ(frames.size(), 2);
  EXPECT_EQ(frames[0].records().size(), 256);
  EXPECT_EQ(frames[1].header.txid, 0x2345);
}

TEST_F(DNSParserTest, LongestName) {
  const std::string label = std::string(1, 63) + std::string(63, 'a');
  // A name of 255 bytes, including the root label.
  const std::string msg = Header(1, 0x0100, 1, 0) + label + label + label + std::string(1, 61) +
                          std::string(61, 'a') + Name("") + U16(1) + U16(1);

  absl::flat_hash_map<stream_id_t, std::deque<Frame>> frames;
  ParseResult<stream_id_t> parse_result =
      ParseFramesLoop(message_type_t::kRequest, std::string_view(msg), &frames);

  ASSERT_EQ(parse_result.state, ParseState::kSuccess);
  EXPECT_EQ(frames.begin()->second[0].records()[0].name.size(), 253);
}

TEST_F(DNSParserTest, MalformedMessages) {
  const std::string long_label = std::string(1, 63) + std::string(63, 'a');
  // The RDATA of a TXT record at offset 43, each pointer refers to the one before it.
  std::string pointers = std::string(kQuestionName);
  for (int i = 0; i < 200; ++i) {
    pointers += U16(0xc000 + 43 + 2 * i);
  }
  const std::map<std::string, std::string> msgs = {
      {"more questions than the limit",
       Header(1, 0x8180, 5, 0) + Question() + Question() + Question() + Question() + Question()},
      {"record counts beyond the message",
       Header(1, 0x8180, 1, 0xffff, 0xffff, 0xffff) + Question() + RR(kQuestionName, 1, kIPv4)},
      {"answer count beyond the message",
       Header(1, 0x8180, 1, 2) + Question() + RR(kQuestionName, 1, kIPv4)},
      {"pointer to itself", Header(1, 0x8180, 1, 0) + std::string("\xc0\x0c", 2) + U16(1) + U16(1)},
      {"pointer forward",
       Header(1, 0x8180, 1, 0) + std::string("\xc0\x10", 2) + U16(1) + U16(1) + Name("a")},
      {"pointer loop through a label",
       Header(1, 0x8180, 1, 1) + Question() + RR(std::string("\x01\x61\xc0\x1f", 4), 1, kIPv4)},
      {"more pointers than a name can have", Header(1, 0x8180, 1, 2) + Question() +
                                                 RR(kQuestionName, 16, pointers) +
                                                 RR(U16(0xc000 + 43 + 2 * 200), 1, kIPv4)},
      {"pointer past the message",
       Header(1, 0x8180, 1, 1) + Question() + RR(std::string("\xff\xff", 2), 1, kIPv4)},
      {"reserved label type 0x40", Header(1, 0x8180, 1, 0) + std::string(1, 0x41) +
                                       std::string(0x41, 'a') + Name("") + U16(1) + U16(1)},
      {"reserved label type 0x80", Header(1, 0x8180, 1, 0) + std::string(1, '\x81') +
                                       std::string(0x81, 'a') + Name("") + U16(1) + U16(1)},
      {"question without type and class", Header(1, 0x8180, 1, 0) + Name("a.example.com")},
      {"RDATA past the message",
       (Header(1, 0x8180, 1, 1) + Question() + RR(kQuestionName, 16, "text"))
           .substr(0, 12 + 19 + 12 + 3)},
      {"name longer than 255 bytes", Header(1, 0x8180, 1, 0) + long_label + long_label +
                                         long_label + std::string(1, 62) + std::string(62, 'a') +
                                         Name("") + U16(1) + U16(1)},
      {"label past the message", Header(1, 0x8180, 1, 0) + std::string("\x05\x61", 2)},
      {"A record with 3 address bytes",
       Header(1, 0x8180, 1, 1) + Question() + RR(kQuestionName, 1, kIPv4.substr(0, 3))},
      {"A record with 5 address bytes",
       Header(1, 0x8180, 1, 1) + Question() + RR(kQuestionName, 1, std::string(kIPv4) + "x")},
      {"AAAA record with 4 address bytes",
       Header(1, 0x8180, 1, 1) + Question() + RR(kQuestionName, 28, kIPv4)},
      {"CNAME shorter than its RDATA",
       Header(1, 0x8180, 1, 1) + Question() + RR(kQuestionName, 5, Name("b") + "x")},
      {"PTR longer than its RDATA", Header(1, 0x8180, 1, 1) + Question() +
                                        RR(kQuestionName, 12, Name("b.example.com").substr(0, 2)) +
                                        Name("b.example.com").substr(2)},
  };

  for (const auto& [name, msg] : msgs) {
    std::deque<Frame> frames;
    EXPECT_EQ(ParseResponse(msg, &frames), ParseState::kInvalid) << name;
    EXPECT_TRUE(frames.empty()) << name;
  }
}

TEST_F(DNSParserTest, MessageFollowedByJunk) {
  const std::string buf = Bytes(kARespHex) + "junk";

  std::deque<Frame> frames;
  EXPECT_EQ(ParseResponse(buf, &frames), ParseState::kInvalid);
  ASSERT_EQ(frames.size(), 1);
  EXPECT_EQ(frames[0].header.txid, 0x2345);
}

}  // namespace dns
}  // namespace protocols
}  // namespace stirling
}  // namespace px
