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

#include <clickhouse/client.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <absl/strings/str_cat.h>
#include <absl/strings/substitute.h>
#include <gtest/gtest.h>
#include <sole.hpp>

#include "src/carnot/exec/clickhouse_export_sink_node.h"
#include "src/carnot/exec/clickhouse_source_node.h"
#include "src/carnot/exec/test_utils.h"
#include "src/carnot/plan/operators.h"
#include "src/carnot/planpb/plan.pb.h"
#include "src/carnot/udf/registry.h"
#include "src/common/ch/utils.h"
#include "src/common/testing/test_utils/container_runner.h"
#include "src/common/testing/testing.h"
#include "src/shared/types/types.h"

DECLARE_string(clickhouse_tls_ca_cert);
DECLARE_string(clickhouse_tls_cert);
DECLARE_string(clickhouse_tls_key);

namespace px {
namespace carnot {
namespace exec {

using table_store::schema::RowDescriptor;

namespace {

constexpr char kImage[] =
    "src/stirling/source_connectors/socket_tracer/testing/container_images/clickhouse.tar";
constexpr char kTLSDir[] = "src/carnot/exec/testdata/clickhouse_tls";
constexpr int kPlainPort = 9000;
constexpr int kTLSPort = 9440;

std::string TLSFile(const std::string& name) {
  return std::filesystem::canonical(px::testing::BazelRunfilePath(absl::StrCat(kTLSDir, "/", name)))
      .string();
}

std::string Mount(const std::string& name, const std::string& dest) {
  return absl::Substitute("--volume=$0:$1:ro", TLSFile(name), dest);
}

}  // namespace

class ClickHouseTLSTest : public ::testing::Test {
 protected:
  void SetUp() override {
    func_registry_ = std::make_unique<udf::Registry>("test_registry");
    exec_state_ = std::make_unique<ExecState>(
        func_registry_.get(), std::make_shared<table_store::TableStore>(),
        MockResultSinkStubGenerator, MockMetricsStubGenerator, MockTraceStubGenerator,
        MockLogStubGenerator, sole::uuid4(), nullptr);

    server_ = std::make_unique<ContainerRunner>(px::testing::BazelRunfilePath(kImage),
                                                "clickhouse_tls_test", "Ready for connections");
    std::vector<std::string> options = {
        "--env=CLICKHOUSE_PASSWORD=test_password",
        "--network=host",
        Mount("server.crt", "/etc/clickhouse-server/tls/server.crt"),
        Mount("server.key", "/etc/clickhouse-server/tls/server.key"),
        Mount("ca.crt", "/etc/clickhouse-server/tls/ca.crt"),
        Mount("tls.xml", "/etc/clickhouse-server/config.d/tls.xml"),
        Mount("pem_writer.xml", "/etc/clickhouse-server/users.d/pem_writer.xml"),
    };
    ASSERT_OK(server_->Run(std::chrono::seconds{60}, options, {}, true, std::chrono::seconds{300}));

    clickhouse::ClientOptions admin;
    admin.SetHost("localhost").SetPort(kPlainPort).SetUser("default").SetPassword("test_password");
    for (int i = 0; i < 30 && admin_ == nullptr; ++i) {
      auto client_or = ch::CreateClient(admin);
      if (client_or.ok() && ch::Execute(client_or.ValueOrDie().get(), "SELECT 1").ok()) {
        admin_ = client_or.ConsumeValueOrDie();
      } else {
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
    }
    ASSERT_NE(admin_, nullptr);
    ASSERT_OK(ch::Execute(admin_.get(), "DROP TABLE IF EXISTS tls_rows"));
    ASSERT_OK(ch::Execute(
        admin_.get(),
        "CREATE TABLE tls_rows (time_ DateTime64(9), event_time DateTime64(3), hostname String, "
        "count Int64) ENGINE = MergeTree() ORDER BY time_"));
    UseClientCertificate("client");
  }

  void TearDown() override {
    admin_.reset();
    FLAGS_clickhouse_tls_ca_cert = "";
    FLAGS_clickhouse_tls_cert = "";
    FLAGS_clickhouse_tls_key = "";
  }

  void UseClientCertificate(const std::string& name) {
    FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");
    FLAGS_clickhouse_tls_cert = name.empty() ? "" : TLSFile(name + ".crt");
    FLAGS_clickhouse_tls_key = name.empty() ? "" : TLSFile(name + ".key");
  }

  planpb::Operator SourcePlan(const std::string& user, const std::string& password, int port,
                              bool insecure) {
    planpb::Operator op;
    op.set_op_type(planpb::CLICKHOUSE_SOURCE_OPERATOR);
    auto* ch = op.mutable_clickhouse_source_op();
    ch->set_host("localhost");
    ch->set_port(port);
    ch->set_username(user);
    ch->set_password(password);
    ch->set_database("default");
    ch->set_insecure(insecure);
    ch->set_query("SELECT hostname, count FROM tls_rows ORDER BY time_");
    ch->set_batch_size(1024);
    ch->add_column_names("hostname");
    ch->add_column_names("count");
    ch->add_column_types(types::STRING);
    ch->add_column_types(types::INT64);
    return op;
  }

  Status Connect(const planpb::Operator& op) {
    auto plan_node = plan::ClickHouseSourceOperator::FromProto(op, 1);
    ClickHouseSourceNode node;
    PX_RETURN_IF_ERROR(node.Init(*plan_node, RowDescriptor({types::STRING, types::INT64}), {}));
    PX_RETURN_IF_ERROR(node.Prepare(exec_state_.get()));
    PX_RETURN_IF_ERROR(node.Open(exec_state_.get()));
    return node.Close(exec_state_.get());
  }

  int64_t CountRows() {
    int64_t n = 0;
    EXPECT_OK(ch::Select(admin_.get(), "SELECT count() FROM tls_rows",
                         [&](const clickhouse::Block& block) {
                           if (block.GetRowCount() > 0) {
                             auto col = block[0]->As<clickhouse::ColumnUInt64>();
                             n = static_cast<int64_t>((*col)[0]);
                           }
                         }));
    return n;
  }

  std::unique_ptr<ContainerRunner> server_;
  std::unique_ptr<clickhouse::Client> admin_;
  std::unique_ptr<ExecState> exec_state_;
  std::unique_ptr<udf::Registry> func_registry_;
};

TEST_F(ClickHouseTLSTest, SinkWritesWithClientCertificate) {
  planpb::Operator op;
  op.set_op_type(planpb::CLICKHOUSE_EXPORT_SINK_OPERATOR);
  auto* ch = op.mutable_clickhouse_sink_op();
  auto* config = ch->mutable_clickhouse_config();
  config->set_host("localhost");
  config->set_port(kTLSPort);
  config->set_username("pem_writer");
  config->set_database("default");
  ch->set_table_name("tls_rows");
  const std::vector<std::pair<std::string, types::DataType>> columns = {
      {"time_", types::TIME64NS}, {"hostname", types::STRING}, {"count", types::INT64}};
  for (size_t i = 0; i < columns.size(); ++i) {
    auto* mapping = ch->add_column_mappings();
    mapping->set_input_column_index(i);
    mapping->set_clickhouse_column_name(columns[i].first);
    mapping->set_column_type(columns[i].second);
  }
  auto plan_node = std::make_unique<plan::ClickHouseExportSinkOperator>(1);
  ASSERT_OK(plan_node->Init(op.clickhouse_sink_op()));

  RowDescriptor input_rd({types::TIME64NS, types::STRING, types::INT64});
  auto tester = ExecNodeTester<ClickHouseExportSinkNode, plan::ClickHouseExportSinkOperator>(
      *plan_node, RowDescriptor({}), {input_rd}, exec_state_.get());
  auto rb = RowBatchBuilder(input_rd, 2, true, true)
                .AddColumn<types::Time64NSValue>({1000000000000000000LL, 2000000000000000000LL})
                .AddColumn<types::StringValue>({"node-a", "node-b"})
                .AddColumn<types::Int64Value>({1, 2})
                .get();
  tester.ConsumeNext(rb, 0, 0);
  tester.Close();

  EXPECT_EQ(CountRows(), 2);
}

TEST_F(ClickHouseTLSTest, SourceReadsWithClientCertificate) {
  ASSERT_OK(ch::Execute(
      admin_.get(),
      "INSERT INTO tls_rows (time_, hostname, count) VALUES ('2026-01-01 00:00:00', 'node-a', 1), "
      "('2026-01-01 00:00:01', 'node-b', 2)"));
  auto plan_node =
      plan::ClickHouseSourceOperator::FromProto(SourcePlan("pem_writer", "", kTLSPort, false), 1);
  RowDescriptor output_rd({types::STRING, types::INT64});
  auto tester = ExecNodeTester<ClickHouseSourceNode, plan::ClickHouseSourceOperator>(
      *plan_node, output_rd, std::vector<RowDescriptor>({}), exec_state_.get());
  tester.GenerateNextResult().ExpectRowBatch(
      RowBatchBuilder(output_rd, 2, true, true)
          .AddColumn<types::StringValue>({"node-a", "node-b"})
          .AddColumn<types::Int64Value>({1, 2})
          .get());
  tester.Close();
}

TEST_F(ClickHouseTLSTest, SourceReopenPreservesContextLifetime) {
  auto plan_node =
      plan::ClickHouseSourceOperator::FromProto(SourcePlan("pem_writer", "", kTLSPort, false), 1);
  ClickHouseSourceNode node;
  ASSERT_OK(node.Init(*plan_node, RowDescriptor({types::STRING, types::INT64}), {}));
  ASSERT_OK(node.Prepare(exec_state_.get()));
  ASSERT_OK(node.Open(exec_state_.get()));
  ASSERT_OK(node.Close(exec_state_.get()));
  ASSERT_OK(node.Open(exec_state_.get()));
  ASSERT_OK(node.Close(exec_state_.get()));
}

TEST_F(ClickHouseTLSTest, PasswordOverTLSWithoutClientCertificate) {
  UseClientCertificate("");
  EXPECT_OK(Connect(SourcePlan("default", "test_password", kTLSPort, false)));
}

TEST_F(ClickHouseTLSTest, CertificateUserWithoutCertificateIsRejected) {
  UseClientCertificate("");
  EXPECT_NOT_OK(Connect(SourcePlan("pem_writer", "", kTLSPort, false)));
}

TEST_F(ClickHouseTLSTest, CertificateFromOtherCAIsRejected) {
  UseClientCertificate("other");
  EXPECT_NOT_OK(Connect(SourcePlan("pem_writer", "", kTLSPort, false)));
}

TEST_F(ClickHouseTLSTest, UntrustedServerIsRejected) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("other.crt");
  EXPECT_NOT_OK(Connect(SourcePlan("default", "test_password", kTLSPort, false)));
}

TEST_F(ClickHouseTLSTest, CertificateWithoutKeyIsRejected) {
  FLAGS_clickhouse_tls_key = "";
  Status s = Connect(SourcePlan("pem_writer", "", kTLSPort, false));
  ASSERT_NOT_OK(s);
  EXPECT_EQ(s.code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSTest, KeyWithoutCertificateIsRejected) {
  FLAGS_clickhouse_tls_cert = "";
  Status s = Connect(SourcePlan("pem_writer", "", kTLSPort, false));
  ASSERT_NOT_OK(s);
  EXPECT_EQ(s.code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSTest, MismatchedCertificateAndKeyIsRejected) {
  FLAGS_clickhouse_tls_cert = TLSFile("client.crt");
  FLAGS_clickhouse_tls_key = TLSFile("other.key");
  Status s = Connect(SourcePlan("pem_writer", "", kTLSPort, false));
  ASSERT_NOT_OK(s);
  EXPECT_EQ(s.code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSTest, NonExistentCAPathIsRejected) {
  FLAGS_clickhouse_tls_ca_cert = "/nonexistent/clickhouse/ca.crt";
  Status s = Connect(SourcePlan("default", "test_password", kTLSPort, false));
  ASSERT_NOT_OK(s);
  EXPECT_EQ(s.code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSTest, DefaultIsTLS) {
  EXPECT_NOT_OK(Connect(SourcePlan("default", "test_password", kPlainPort, false)));
}

TEST_F(ClickHouseTLSTest, InsecureUsesPlaintext) {
  EXPECT_OK(Connect(SourcePlan("default", "test_password", kPlainPort, true)));
}

}  // namespace exec
}  // namespace carnot
}  // namespace px
