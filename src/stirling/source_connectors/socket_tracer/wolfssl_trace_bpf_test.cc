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

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "src/common/exec/subprocess.h"
#include "src/common/fs/fs_wrapper.h"
#include "src/common/testing/testing.h"
#include "src/shared/types/column_wrapper.h"
#include "src/stirling/bpf_tools/bcc_wrapper.h"
#include "src/stirling/source_connectors/socket_tracer/bcc_bpf_intf/socket_trace.hpp"
#include "src/stirling/source_connectors/socket_tracer/socket_trace_connector.h"
#include "src/stirling/source_connectors/socket_tracer/testing/protocol_checkers.h"
#include "src/stirling/source_connectors/socket_tracer/testing/socket_trace_bpf_test_fixture.h"
#include "src/stirling/testing/common.h"

namespace px {
namespace stirling {
namespace {

namespace http = protocols::http;

using ::px::stirling::bpf_tools::WrappedBCCMap;
using ::px::stirling::testing::EqHTTPRecord;
using ::px::stirling::testing::FindRecordIdxMatchesPID;
using ::px::stirling::testing::GetEncrypted;
using ::px::stirling::testing::SocketTraceBPFTestFixture;
using ::px::stirling::testing::ToRecordVector;
using ::testing::Each;
using ::testing::IsTrue;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

struct TraceRecords {
  std::vector<http::Record> http_records;
  std::vector<bool> encrypted;
};

Status WaitForMarker(SubProcess* proc, std::string_view marker, std::string* out) {
  for (int i = 0; i < 300; ++i) {
    PX_RETURN_IF_ERROR(proc->Stdout(out));
    if (absl::StrContains(*out, marker)) {
      return Status::OK();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return error::DeadlineExceeded("Timed out waiting for '$0', got '$1'", marker, *out);
}

int ParsePortAfterMarker(const std::string& out, std::string_view marker) {
  size_t pos = out.find(marker);
  CHECK_NE(pos, std::string::npos);
  pos += marker.size();
  size_t end = out.find('\n', pos);
  int port = 0;
  CHECK(absl::SimpleAtoi(out.substr(pos, end - pos), &port));
  CHECK_GT(port, 0);
  return port;
}

http::Record MakeExpectedRecord(std::string_view method, std::string_view path,
                                std::string_view req_body) {
  http::Record r;
  r.req.minor_version = 1;
  r.req.req_method = std::string(method);
  r.req.req_path = std::string(path);
  r.req.body = std::string(req_body);
  r.resp.resp_status = 200;
  r.resp.resp_message = "OK";
  r.resp.body = absl::StrCat("wolfssl_ok:", path, ":", req_body);
  return r;
}

class WolfSSLTraceBPFTest : public SocketTraceBPFTestFixture</* TClientSideTracing */ false> {
 protected:
  void SetUp() override {
    FLAGS_stirling_trace_static_tls_binaries = true;
    SocketTraceBPFTestFixture::SetUp();

    lib_path_ = px::testing::BazelRunfilePath(
        "src/stirling/source_connectors/socket_tracer/testing/wolfssl/libwolfssl.so");
    dyn_app_path_ = px::testing::BazelRunfilePath(
        "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_dyn_app");
    static_app_path_ = px::testing::BazelRunfilePath(
        "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_static_app");
    cert_path_ = px::testing::BazelRunfilePath(
        "src/stirling/source_connectors/socket_tracer/testing/containers/ssl/server.crt");
    key_path_ = px::testing::BazelRunfilePath(
        "src/stirling/source_connectors/socket_tracer/testing/containers/ssl/server.key");
  }

  TraceRecords GetServerRecords(int server_pid) {
    std::vector<TaggedRecordBatch> tablets = ConsumeRecords(SocketTraceConnector::kHTTPTableNum);
    if (tablets.empty()) {
      return {};
    }
    const types::ColumnWrapperRecordBatch& rb = tablets[0].records;
    std::vector<size_t> idxs = FindRecordIdxMatchesPID(rb, kHTTPUPIDIdx, server_pid);
    return {ToRecordVector<http::Record>(rb, idxs), GetEncrypted(rb, kHTTPEncryptedIdx, idxs)};
  }

  size_t CountWolfSSLFdMapEntriesForPID(uint32_t pid) {
    auto fd_map =
        WrappedBCCMap<struct wolfssl_fd_key_t, int32_t, false>::Create(&source_->BCC(),
                                                                       "wolfssl_fd_map");
    size_t count = 0;
    for (const auto& [key, _] : fd_map->GetTableOffline(/*clear_table*/ false)) {
      if (key.tgid == pid) {
        ++count;
      }
    }
    return count;
  }

  std::filesystem::path lib_path_;
  std::filesystem::path dyn_app_path_;
  std::filesystem::path static_app_path_;
  std::filesystem::path cert_path_;
  std::filesystem::path key_path_;
};

TEST_F(WolfSSLTraceBPFTest, DynamicLibBufferedPipelinedReadsAndFreeCleanup) {
  // Copy libwolfssl.so to a versioned SONAME path (libwolfssl.so.35) to verify SONAME matching.
  ::px::testing::TempDir tmp_dir;
  const std::filesystem::path versioned_lib = tmp_dir.path() / "libwolfssl.so.35";
  ASSERT_OK(fs::Copy(lib_path_, versioned_lib));

  // Server reads 2 pipelined HTTP requests (~118 bytes total) in 16-byte wolfSSL_read chunks
  // (>= 16 bytes so infer_http_message classifies the connection on chunk 0). Only the first
  // wolfSSL_read performs a socket read() syscall; all 7 subsequent chunks including the entire
  // second pipelined request are decrypted from buffered TLS record RAM without syscalls.
  SubProcess server;
  ASSERT_OK(server.Start({
      dyn_app_path_.string(),
      "--mode=server",
      absl::StrCat("--dlopen_path=", versioned_lib.string()),
      absl::StrCat("--cert=", cert_path_.string()),
      absl::StrCat("--key=", key_path_.string()),
      "--read_chunk_size=16",
      "--num_conns=1",
      "--num_requests=2",
      "--wait_for_signal",
  }));
  std::string server_out;
  ASSERT_OK(WaitForMarker(&server, "READY ", &server_out));
  int port = ParsePortAfterMarker(server_out, "READY ");

  RefreshContext(/*blocking_deploy_uprobes*/ true);

  auto source_map =
      WrappedBCCMap<uint32_t, ssl_source_t, false>::Create(&source_->BCC(), "openssl_source_map");
  ASSERT_OK_AND_ASSIGN(ssl_source_t recorded_source, source_map->GetValue(server.child_pid()));
  EXPECT_EQ(recorded_source, kLibWolfSSLSource);

  StartTransferDataThread();

  SubProcess client;
  ASSERT_OK(client.Start({
      dyn_app_path_.string(),
      "--mode=client",
      absl::StrCat("--dlopen_path=", versioned_lib.string()),
      absl::StrCat("--port=", port),
      "--num_requests=2",
      "--pipelined",
  }));
  EXPECT_EQ(0, client.Wait());

  ASSERT_OK(WaitForMarker(&server, "CONN_DONE\n", &server_out));
  StopTransferDataThread();

  // Server called wolfSSL_free(ssl) before printing CONN_DONE and is still alive waiting on signal:
  // verify probe_entry_wolfSSL_free removed the session entry from wolfssl_fd_map.
  EXPECT_EQ(0U, CountWolfSSLFdMapEntriesForPID(server.child_pid()));

  server.Signal(SIGUSR1);
  EXPECT_EQ(0, server.Wait());

  TraceRecords records = GetServerRecords(server.child_pid());
  ASSERT_THAT(records.http_records, SizeIs(2));
  EXPECT_THAT(records.http_records,
              UnorderedElementsAre(EqHTTPRecord(MakeExpectedRecord("GET", "/item0", "")),
                                   EqHTTPRecord(MakeExpectedRecord("GET", "/item1", ""))));
  EXPECT_THAT(records.encrypted, Each(IsTrue()));
}

TEST_F(WolfSSLTraceBPFTest, SendRecvReentrancyCustomIOAndExVariants) {
  // Server uses wolfSSL_send/wolfSSL_recv WITHOUT wolfSSL_set_fd (--skip_set_fd) and 16-byte
  // buffered recv chunks: verifies nested syscall fd caching into wolfssl_fd_map and ssl_call_depth
  // re-entrancy protection when wolfSSL_send calls wolfSSL_write.
  SubProcess server;
  ASSERT_OK(server.Start({
      dyn_app_path_.string(),
      "--mode=server",
      absl::StrCat("--dlopen_path=", lib_path_.string()),
      absl::StrCat("--cert=", cert_path_.string()),
      absl::StrCat("--key=", key_path_.string()),
      "--io_api=send_recv",
      "--skip_set_fd",
      "--read_chunk_size=16",
      "--num_conns=2",
      "--num_requests=2",
  }));
  std::string server_out;
  ASSERT_OK(WaitForMarker(&server, "READY ", &server_out));
  int port = ParsePortAfterMarker(server_out, "READY ");

  RefreshContext(/*blocking_deploy_uprobes*/ true);
  StartTransferDataThread();

  // Connection 1: client uses wolfSSL_send/wolfSSL_recv.
  SubProcess client1;
  ASSERT_OK(client1.Start({
      dyn_app_path_.string(),
      "--mode=client",
      absl::StrCat("--dlopen_path=", lib_path_.string()),
      absl::StrCat("--port=", port),
      "--io_api=send_recv",
      "--num_requests=2",
  }));
  EXPECT_EQ(0, client1.Wait());

  // Connection 2: client uses wolfSSL_write_ex/wolfSSL_read_ex.
  SubProcess client2;
  ASSERT_OK(client2.Start({
      dyn_app_path_.string(),
      "--mode=client",
      absl::StrCat("--dlopen_path=", lib_path_.string()),
      absl::StrCat("--port=", port),
      "--io_api=ex",
      "--num_requests=2",
  }));
  EXPECT_EQ(0, client2.Wait());

  EXPECT_EQ(0, server.Wait());
  StopTransferDataThread();

  TraceRecords records = GetServerRecords(server.child_pid());
  ASSERT_THAT(records.http_records, SizeIs(4));
  EXPECT_THAT(records.http_records,
              UnorderedElementsAre(EqHTTPRecord(MakeExpectedRecord("GET", "/req0", "")),
                                   EqHTTPRecord(MakeExpectedRecord("POST", "/req1", "payload1")),
                                   EqHTTPRecord(MakeExpectedRecord("GET", "/req0", "")),
                                   EqHTTPRecord(MakeExpectedRecord("POST", "/req1", "payload1"))));
  EXPECT_THAT(records.encrypted, Each(IsTrue()));
}

TEST_F(WolfSSLTraceBPFTest, StaticBinaryExVariantsAndNoDoubleProbing) {
  // wolfssl_static_app statically links both wolfSSL_* and BoringSSL's SSL_*.
  // Server uses wolfSSL_write_ex/wolfSSL_read_ex to verify _ex probes and confirm SSL_write/read
  // are not double-probed on the same static executable.
  SubProcess server;
  ASSERT_OK(server.Start({
      static_app_path_.string(),
      "--mode=server",
      absl::StrCat("--cert=", cert_path_.string()),
      absl::StrCat("--key=", key_path_.string()),
      "--io_api=ex",
      "--read_chunk_size=17",
      "--num_conns=1",
      "--num_requests=2",
  }));
  std::string server_out;
  ASSERT_OK(WaitForMarker(&server, "READY ", &server_out));
  int port = ParsePortAfterMarker(server_out, "READY ");

  RefreshContext(/*blocking_deploy_uprobes*/ true);
  StartTransferDataThread();

  SubProcess client;
  ASSERT_OK(client.Start({
      static_app_path_.string(),
      "--mode=client",
      absl::StrCat("--port=", port),
      "--io_api=ex",
      "--num_requests=2",
  }));
  EXPECT_EQ(0, client.Wait());
  EXPECT_EQ(0, server.Wait());

  StopTransferDataThread();

  TraceRecords records = GetServerRecords(server.child_pid());
  ASSERT_THAT(records.http_records, SizeIs(2));
  EXPECT_THAT(records.http_records,
              UnorderedElementsAre(EqHTTPRecord(MakeExpectedRecord("GET", "/req0", "")),
                                   EqHTTPRecord(MakeExpectedRecord("POST", "/req1", "payload1"))));
  EXPECT_THAT(records.encrypted, Each(IsTrue()));
}

TEST_F(WolfSSLTraceBPFTest, DlopenRescanAndProcessExitMapCleanup) {
  PX_SET_FOR_SCOPE(FLAGS_stirling_rescan_for_dlopen, true);
  PX_SET_FOR_SCOPE(FLAGS_stirling_rescan_exp_backoff_factor, 1.0);

  StartTransferDataThread();

  // Start server that delays dlopen(libwolfssl.so) until after Stirling initially scans the PID,
  // and exits via _exit(0) without calling wolfSSL_free (--skip_free).
  SubProcess server;
  ASSERT_OK(server.Start({
      dyn_app_path_.string(),
      "--mode=server",
      absl::StrCat("--dlopen_path=", lib_path_.string()),
      absl::StrCat("--cert=", cert_path_.string()),
      absl::StrCat("--key=", key_path_.string()),
      "--delay_dlopen_ms=1500",
      "--skip_free",
      "--wait_for_signal",
      "--num_conns=1",
      "--num_requests=1",
  }));
  std::string server_out;
  ASSERT_OK(WaitForMarker(&server, "PRE_DLOPEN ", &server_out));

  // Let TransferData discover the server PID before libwolfssl.so is dlopen'd.
  RefreshContext();
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  // Wait for dlopen() to complete, then trigger rescan until WolfSSL uprobes deploy.
  ASSERT_OK(WaitForMarker(&server, "READY ", &server_out));
  int port = ParsePortAfterMarker(server_out, "READY ");
  auto source_map =
      WrappedBCCMap<uint32_t, ssl_source_t, false>::Create(&source_->BCC(), "openssl_source_map");
  bool deployed = false;
  for (int i = 0; i < 80; ++i) {
    RefreshContext();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (source_map->GetValue(server.child_pid()).ok()) {
      deployed = true;
      break;
    }
  }
  ASSERT_TRUE(deployed);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  SubProcess client;
  ASSERT_OK(client.Start({
      dyn_app_path_.string(),
      "--mode=client",
      absl::StrCat("--dlopen_path=", lib_path_.string()),
      absl::StrCat("--port=", port),
      "--num_requests=1",
  }));
  EXPECT_EQ(0, client.Wait());

  ASSERT_OK(WaitForMarker(&server, "CONN_DONE\n", &server_out));
  StopTransferDataThread();

  const uint32_t server_pid = server.child_pid();
  // Because --skip_free was set, wolfssl_fd_map still holds the entry while the process is alive.
  EXPECT_EQ(1U, CountWolfSSLFdMapEntriesForPID(server_pid));

  // Let server terminate via _exit(0) without wolfSSL_free, then run RefreshContext so
  // UProbeManager::CleanupPIDMaps evicts the dead TGID's entry from wolfssl_fd_map.
  server.Signal(SIGUSR1);
  EXPECT_EQ(0, server.Wait());
  RefreshContext(/*blocking_deploy_uprobes*/ true);
  EXPECT_EQ(0U, CountWolfSSLFdMapEntriesForPID(server_pid));

  TraceRecords records = GetServerRecords(server_pid);
  ASSERT_THAT(records.http_records, SizeIs(1));
  EXPECT_THAT(records.http_records,
              UnorderedElementsAre(EqHTTPRecord(MakeExpectedRecord("GET", "/req0", ""))));
  EXPECT_THAT(records.encrypted, Each(IsTrue()));
}

}  // namespace
}  // namespace stirling
}  // namespace px
