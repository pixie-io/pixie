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

#include <unistd.h>
#include <cstring>
#include <regex>
#include <string>

#include <gmock/gmock.h>

#include "src/common/testing/testing.h"
#include "src/stirling/source_connectors/dynamic_tracer/dynamic_trace_connector.h"

namespace px {
namespace stirling {

TEST(DynamicTraceConnectorTest, ConvertFields) {
  constexpr std::string_view kOutputStruct = R"(
      name: "out_table_value_t"
      fields {
        name: "tgid_"
        type: INT32
      }
      fields {
        name: "tgid_start_time_"
        type: UINT64
      }
      fields {
        name: "goid_"
        type: INT64
      }
      fields {
        name: "time_"
        type: UINT64
      }
      fields {
        name: "arg0"
        type: INT
      }
      fields {
        name: "arg1"
        type: BOOL
      }
      fields {
        name: "arg2"
        type: BOOL
      }
  )";

  ::px::stirling::dynamic_tracing::ir::physical::Struct output_struct;
  ASSERT_TRUE(
      google::protobuf::TextFormat::ParseFromString(std::string(kOutputStruct), &output_struct));

  BackedDataElements elements = ConvertFields(output_struct.fields());

  ASSERT_EQ(elements.elements().size(), 6);
  // Check that tgid_ and tgid_start_time_ -> upid.
  EXPECT_EQ(elements.elements()[0].name(), "upid");
  EXPECT_EQ(elements.elements()[1].name(), "goid_");
  EXPECT_EQ(elements.elements()[2].name(), "time_");
  EXPECT_EQ(elements.elements()[3].name(), "arg0");
  EXPECT_EQ(elements.elements()[4].name(), "arg1");
  EXPECT_EQ(elements.elements()[5].name(), "arg2");

  // There's a hack to convert any column with name "time_" to TIME64NS. Check that.
  EXPECT_EQ(elements.elements()[2].type(), types::TIME64NS);
}

TEST(DynamicTraceConnectorTest, StructDecoderExtractStringBoundsAndClamp) {
  {
    std::string truncated_buf(12, '\0');
    StructDecoder decoder(truncated_buf);
    EXPECT_NOT_OK(decoder.ExtractString());
  }
  {
    constexpr size_t kMaxStrLen = dynamic_tracing::kStructStringSize - sizeof(size_t) - 1;
    std::string buf(dynamic_tracing::kStructStringSize + 16, 'Z');
    size_t oversized_len = 500;
    std::memcpy(buf.data(), &oversized_len, sizeof(oversized_len));
    std::memset(buf.data() + sizeof(size_t), 'a', kMaxStrLen);
    buf[dynamic_tracing::kStructStringSize - 1] = 0;

    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string s, decoder.ExtractString());
    EXPECT_EQ(s, std::string(kMaxStrLen, 'a'));
  }
}

TEST(DynamicTraceConnectorTest, StructDecoderExtractByteArrayBoundsAndClamp) {
  {
    std::string truncated_buf(20, '\0');
    StructDecoder decoder(truncated_buf);
    EXPECT_NOT_OK(decoder.ExtractByteArrayAsHex());
  }
  {
    constexpr size_t kMaxByteArrayLen = dynamic_tracing::kStructByteArraySize - sizeof(size_t) - 1;
    std::string buf(dynamic_tracing::kStructByteArraySize + 16, '\xff');
    size_t oversized_len = 500;
    std::memcpy(buf.data(), &oversized_len, sizeof(oversized_len));
    std::memset(buf.data() + sizeof(size_t), 0xab, kMaxByteArrayLen);
    buf[dynamic_tracing::kStructByteArraySize - 1] = 0;

    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string hex, decoder.ExtractByteArrayAsHex());
    EXPECT_EQ(hex.size(), 2 * kMaxByteArrayLen);
  }
}

TEST(DynamicTraceConnectorTest, StructDecoderExtractStructBlobBoundsAndIndexValidation) {
  google::protobuf::RepeatedPtrField<dynamic_tracing::ir::physical::StructSpec> specs;
  auto* spec = specs.Add();
  auto* entry = spec->add_entries();
  entry->set_offset(0);
  entry->set_size(4);
  entry->set_type(dynamic_tracing::ir::shared::ScalarType::INT32);
  entry->set_path("/x");

  {
    std::string truncated_buf(16, '\0');
    StructDecoder decoder(truncated_buf);
    EXPECT_NOT_OK(decoder.ExtractStructBlobAsJSON(specs));
  }
  {
    std::string buf(dynamic_tracing::kStructBlobSize, '\0');
    size_t len = 4;
    int8_t neg_idx = -1;
    uint32_t raw_payload = 0x04030201;
    std::memcpy(buf.data(), &len, sizeof(len));
    std::memcpy(buf.data() + sizeof(len), &neg_idx, sizeof(neg_idx));
    std::memcpy(buf.data() + sizeof(len) + sizeof(neg_idx), &raw_payload, sizeof(raw_payload));
    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string json, decoder.ExtractStructBlobAsJSON(specs));
    EXPECT_EQ(json, R"({"bytes": "\x01\x02\x03\x04"})");
  }
  {
    // Verify int8_t wraparound for decoder_idx in 128..255 (e.g., Go interface with >127 impls).
    std::string buf(dynamic_tracing::kStructBlobSize, '\0');
    size_t len = 2;
    int8_t wrapped_idx = static_cast<int8_t>(128);
    buf[sizeof(len) + sizeof(wrapped_idx)] = static_cast<char>(0xab);
    buf[sizeof(len) + sizeof(wrapped_idx) + 1] = static_cast<char>(0xcd);
    std::memcpy(buf.data(), &len, sizeof(len));
    std::memcpy(buf.data() + sizeof(len), &wrapped_idx, sizeof(wrapped_idx));
    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string json, decoder.ExtractStructBlobAsJSON(specs));
    EXPECT_EQ(json, R"({"bytes": "\xAB\xCD"})");
  }
  {
    std::string buf(dynamic_tracing::kStructBlobSize, '\0');
    size_t len = 2;
    int8_t oob_idx = 1;
    buf[sizeof(len) + sizeof(oob_idx)] = static_cast<char>(0x12);
    buf[sizeof(len) + sizeof(oob_idx) + 1] = static_cast<char>(0x34);
    std::memcpy(buf.data(), &len, sizeof(len));
    std::memcpy(buf.data() + sizeof(len), &oob_idx, sizeof(oob_idx));
    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string json, decoder.ExtractStructBlobAsJSON(specs));
    EXPECT_EQ(json, R"({"bytes": "\x12\x34"})");
  }
  {
    std::string buf(dynamic_tracing::kStructBlobSize + 16, '\0');
    size_t oversized_len = 1024;
    int8_t valid_idx = 0;
    int32_t field_val = 42;
    std::memcpy(buf.data(), &oversized_len, sizeof(oversized_len));
    std::memcpy(buf.data() + sizeof(oversized_len), &valid_idx, sizeof(valid_idx));
    std::memcpy(buf.data() + sizeof(oversized_len) + sizeof(valid_idx), &field_val,
                sizeof(field_val));
    StructDecoder decoder(buf);
    ASSERT_OK_AND_ASSIGN(std::string json, decoder.ExtractStructBlobAsJSON(specs));
    EXPECT_EQ(json, R"({"x":42})");
  }
}

TEST(DynamicTraceConnectorTest, ParseStructBlobToJSONBoundsCheck) {
  {
    // Entries extending past the 55-byte BPF struct blob cap are skipped while in-bounds leading
    // entries are preserved.
    dynamic_tracing::ir::physical::StructSpec spec;
    auto* lead = spec.add_entries();
    lead->set_offset(0);
    lead->set_size(4);
    lead->set_type(dynamic_tracing::ir::shared::ScalarType::INT32);
    lead->set_path("/lead");

    auto* straddle = spec.add_entries();
    straddle->set_offset(4);
    straddle->set_size(8);
    straddle->set_type(dynamic_tracing::ir::shared::ScalarType::INT64);
    straddle->set_path("/straddle");

    auto* past_end = spec.add_entries();
    past_end->set_offset(64);
    past_end->set_size(8);
    past_end->set_type(dynamic_tracing::ir::shared::ScalarType::INT64);
    past_end->set_path("/past_end");

    std::string short_bytes(8, '\0');
    int32_t lead_val = 77;
    std::memcpy(short_bytes.data(), &lead_val, sizeof(lead_val));
    ASSERT_OK_AND_ASSIGN(std::string json, ParseStructBlobToJSON(spec, short_bytes));
    EXPECT_EQ(json, R"({"lead":77})");
  }
  {
    dynamic_tracing::ir::physical::StructSpec spec;
    auto* entry = spec.add_entries();
    entry->set_offset(-4);
    entry->set_size(4);
    entry->set_type(dynamic_tracing::ir::shared::ScalarType::INT32);
    entry->set_path("/val");

    std::string bytes(8, '\0');
    EXPECT_NOT_OK(ParseStructBlobToJSON(spec, bytes));
  }
}

namespace {

class TestDynamicTraceConnector : public DynamicTraceConnector {
 public:
  TestDynamicTraceConnector(std::unique_ptr<DynamicDataTableSchema> schema,
                            dynamic_tracing::BCCProgram program)
      : DynamicTraceConnector("test_dt", std::move(schema), std::move(program)) {}

  using DynamicTraceConnector::AppendRecord;
};

}  // namespace

TEST(DynamicTraceConnectorTest, AppendRecordEmitsPartialOversizedStructBlobAndWrappedIfaceRow) {
  constexpr std::string_view kOutputStruct = R"(
      name: "out_table_value_t"
      fields {
        name: "tgid_"
        type: UINT32
      }
      fields {
        name: "tgid_start_time_"
        type: UINT64
      }
      fields {
        name: "big_struct"
        type: STRUCT_BLOB
        blob_decoders {
          entries {
            offset: 0
            size: 8
            type: INT64
            path: "/a"
          }
          entries {
            offset: 48
            size: 4
            type: INT32
            path: "/b"
          }
          entries {
            offset: 52
            size: 8
            type: INT64
            path: "/c_straddles_55b_cap"
          }
          entries {
            offset: 64
            size: 8
            type: INT64
            path: "/d_past_55b_cap"
          }
        }
      }
      fields {
        name: "wrapped_iface"
        type: STRUCT_BLOB
        blob_decoders {
          entries {
            offset: 0
            size: 8
            type: INT64
            path: "/tab"
          }
        }
      }
      fields {
        name: "trailing_val"
        type: INT64
      }
  )";

  dynamic_tracing::ir::physical::Struct output_struct;
  ASSERT_TRUE(
      google::protobuf::TextFormat::ParseFromString(std::string(kOutputStruct), &output_struct));

  auto table_schema = DynamicDataTableSchema::Create("dt_out", "test dynamic table",
                                                     ConvertFields(output_struct.fields()));
  DataTable data_table(/*id*/ 0, table_schema->Get());
  TestDynamicTraceConnector connector(std::move(table_schema), dynamic_tracing::BCCProgram{});

  constexpr size_t kBlobPayloadCap =
      dynamic_tracing::kStructBlobSize - sizeof(size_t) - sizeof(int8_t);
  const size_t total_size =
      sizeof(uint32_t) + sizeof(uint64_t) + 2 * dynamic_tracing::kStructBlobSize + sizeof(int64_t);
  std::string raw_event(total_size, '\0');
  size_t pos = 0;

  const uint32_t tgid = 1234;
  std::memcpy(raw_event.data() + pos, &tgid, sizeof(tgid));
  pos += sizeof(tgid);

  const uint64_t tgid_start = 5678;
  std::memcpy(raw_event.data() + pos, &tgid_start, sizeof(tgid_start));
  pos += sizeof(tgid_start);

  // First STRUCT_BLOB: 72-byte struct truncated to 55 bytes by BPF.
  const size_t blob1_len = kBlobPayloadCap;
  const int8_t blob1_idx = 0;
  const int64_t field_a = 1001;
  const int32_t field_b = 2002;
  std::memcpy(raw_event.data() + pos, &blob1_len, sizeof(blob1_len));
  std::memcpy(raw_event.data() + pos + sizeof(size_t), &blob1_idx, sizeof(blob1_idx));
  std::memcpy(raw_event.data() + pos + sizeof(size_t) + sizeof(int8_t) + 0, &field_a,
              sizeof(field_a));
  std::memcpy(raw_event.data() + pos + sizeof(size_t) + sizeof(int8_t) + 48, &field_b,
              sizeof(field_b));
  pos += dynamic_tracing::kStructBlobSize;

  // Second STRUCT_BLOB: Go interface with decoder_idx = 130 wrapped to negative int8_t.
  const size_t blob2_len = 2;
  const int8_t blob2_idx = static_cast<int8_t>(130);
  std::memcpy(raw_event.data() + pos, &blob2_len, sizeof(blob2_len));
  std::memcpy(raw_event.data() + pos + sizeof(size_t), &blob2_idx, sizeof(blob2_idx));
  raw_event[pos + sizeof(size_t) + sizeof(int8_t)] = static_cast<char>(0xde);
  raw_event[pos + sizeof(size_t) + sizeof(int8_t) + 1] = static_cast<char>(0xad);
  pos += dynamic_tracing::kStructBlobSize;

  const int64_t trailing = 987654321LL;
  std::memcpy(raw_event.data() + pos, &trailing, sizeof(trailing));

  ASSERT_OK(connector.AppendRecord(output_struct, /*asid*/ 7, raw_event, &data_table));

  auto tablets = data_table.ConsumeRecords();
  ASSERT_EQ(tablets.size(), 1U);
  const auto& records = tablets[0].records;
  ASSERT_EQ(records.size(), 4U);
  ASSERT_EQ(records[0]->Size(), 1U);
  EXPECT_EQ(records[1]->Get<types::StringValue>(0), R"({"a":1001,"b":2002})");
  EXPECT_EQ(records[2]->Get<types::StringValue>(0), R"({"bytes": "\xDE\xAD"})");
  EXPECT_EQ(records[3]->Get<types::Int64Value>(0).val, trailing);
}

}  // namespace stirling
}  // namespace px
