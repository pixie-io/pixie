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
#include <vector>

#include "src/common/exec/subprocess.h"
#include "src/common/fs/fs_wrapper.h"
#include "src/common/system/proc_parser.h"
#include "src/common/system/proc_pid_path.h"
#include "src/common/testing/testing.h"
#include "src/stirling/source_connectors/socket_tracer/uprobe_manager.h"

namespace px {
namespace stirling {
namespace {

using ::testing::Contains;
using ::testing::IsEmpty;
using ::testing::Not;

class RecordingUProbeBCCWrapper : public bpf_tools::ReplayingBCCWrapperImpl {
 public:
  Status AttachUProbe(const bpf_tools::UProbeSpec& probe) override {
    attached_probes_.push_back(probe);
    return Status::OK();
  }

  const std::vector<bpf_tools::UProbeSpec>& attached_probes() const { return attached_probes_; }
  void ClearAttachedProbes() { attached_probes_.clear(); }

 private:
  std::vector<bpf_tools::UProbeSpec> attached_probes_;
};

Status WaitForStdoutSubstr(SubProcess* proc, std::string_view marker, std::string* accum) {
  for (int i = 0; i < 200; ++i) {
    PX_RETURN_IF_ERROR(proc->Stdout(accum));
    if (absl::StrContains(*accum, marker)) {
      return Status::OK();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return error::DeadlineExceeded("Timed out waiting for '$0', got '$1'", marker, *accum);
}

StatusOr<md::UPID> MakeUPID(pid_t pid) {
  PX_ASSIGN_OR_RETURN(int64_t start_time, system::GetPIDStartTimeTicks(system::ProcPidPath(pid)));
  return md::UPID(/* asid */ 0U, static_cast<uint32_t>(pid), start_time);
}

std::vector<std::string> AttachedSymbols(const std::vector<bpf_tools::UProbeSpec>& specs) {
  std::vector<std::string> syms;
  syms.reserve(specs.size());
  for (const auto& s : specs) {
    syms.push_back(s.symbol);
  }
  return syms;
}

class UProbeManagerWolfSSLTest : public ::testing::Test {
 protected:
  void SetUp() override {
    FLAGS_stirling_trace_static_tls_binaries = true;
    uprobe_mgr_ = std::make_unique<UProbeManager>(&bcc_);
    uprobe_mgr_->Init(/*disable_go_tls_tracing*/ true, /*enable_http2_tracing*/ false,
                      /*disable_self_tracing*/ true);
  }

  void DeployBlocking(const absl::flat_hash_set<md::UPID>& upids) {
    std::thread t = uprobe_mgr_->RunDeployUProbesThread(upids);
    if (t.joinable()) {
      t.join();
    }
  }

  RecordingUProbeBCCWrapper bcc_;
  std::unique_ptr<UProbeManager> uprobe_mgr_;
};

TEST_F(UProbeManagerWolfSSLTest, AttachesWolfSSLUProbesToVersionedDynamicLibraryOnce) {
  const std::filesystem::path lib_src = px::testing::BazelRunfilePath(
      "src/stirling/source_connectors/socket_tracer/testing/wolfssl/libwolfssl.so");
  const std::filesystem::path app_path = px::testing::BazelRunfilePath(
      "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_dyn_app");

  ::px::testing::TempDir tmp_dir;
  const std::filesystem::path versioned_so = tmp_dir.path() / "libwolfssl.so.35";
  ASSERT_OK(fs::Copy(lib_src, versioned_so));

  SubProcess proc1;
  ASSERT_OK(proc1.Start({app_path.string(), "--mode=server", "--num_conns=0", "--wait_for_signal",
                         absl::StrCat("--dlopen_path=", versioned_so.string())}));
  std::string out1;
  ASSERT_OK(WaitForStdoutSubstr(&proc1, "READY ", &out1));
  ASSERT_OK_AND_ASSIGN(md::UPID upid1, MakeUPID(proc1.child_pid()));

  DeployBlocking({upid1});

  const auto syms = AttachedSymbols(bcc_.attached_probes());
  EXPECT_THAT(syms, Contains("wolfSSL_write"));
  EXPECT_THAT(syms, Contains("wolfSSL_read"));
  EXPECT_THAT(syms, Contains("wolfSSL_send"));
  EXPECT_THAT(syms, Contains("wolfSSL_recv"));
  EXPECT_THAT(syms, Contains("wolfSSL_write_ex"));
  EXPECT_THAT(syms, Contains("wolfSSL_read_ex"));
  EXPECT_THAT(syms, Contains("wolfSSL_set_fd"));
  EXPECT_THAT(syms, Contains("wolfSSL_free"));
  EXPECT_THAT(syms, Not(Contains("SSL_write")));

  // A second process mapping the same libwolfssl.so.35 should not re-attach uprobes or fall
  // through to static binary probing.
  bcc_.ClearAttachedProbes();
  SubProcess proc2;
  ASSERT_OK(proc2.Start({app_path.string(), "--mode=server", "--num_conns=0", "--wait_for_signal",
                         absl::StrCat("--dlopen_path=", versioned_so.string())}));
  std::string out2;
  ASSERT_OK(WaitForStdoutSubstr(&proc2, "READY ", &out2));
  ASSERT_OK_AND_ASSIGN(md::UPID upid2, MakeUPID(proc2.child_pid()));

  DeployBlocking({upid1, upid2});
  EXPECT_THAT(bcc_.attached_probes(), IsEmpty());

  proc1.Signal(SIGUSR1);
  proc2.Signal(SIGUSR1);
  proc1.Wait();
  proc2.Wait();
}

TEST_F(UProbeManagerWolfSSLTest, StaticBinaryWithOpenSSLCompatProbesWolfSSLOnly) {
  // wolfssl_static_app statically links both wolfSSL_write and BoringSSL's SSL_write.
  // UProbeManager must attach only WolfSSL uprobes to prevent double-probing plaintext.
  const std::filesystem::path static_app = px::testing::BazelRunfilePath(
      "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_static_app");

  SubProcess proc1;
  ASSERT_OK(proc1.Start(
      {static_app.string(), "--mode=server", "--num_conns=0", "--wait_for_signal"}));
  std::string out1;
  ASSERT_OK(WaitForStdoutSubstr(&proc1, "READY ", &out1));
  ASSERT_OK_AND_ASSIGN(md::UPID upid1, MakeUPID(proc1.child_pid()));

  DeployBlocking({upid1});

  const auto syms = AttachedSymbols(bcc_.attached_probes());
  EXPECT_THAT(syms, Contains("wolfSSL_write"));
  EXPECT_THAT(syms, Contains("wolfSSL_read"));
  EXPECT_THAT(syms, Contains("wolfSSL_set_fd"));
  EXPECT_THAT(syms, Contains("wolfSSL_free"));
  EXPECT_THAT(syms, Not(Contains("SSL_write")));
  EXPECT_THAT(syms, Not(Contains("SSL_read")));

  // A second process running the same static binary must not re-attach uprobes.
  bcc_.ClearAttachedProbes();
  SubProcess proc2;
  ASSERT_OK(proc2.Start(
      {static_app.string(), "--mode=server", "--num_conns=0", "--wait_for_signal"}));
  std::string out2;
  ASSERT_OK(WaitForStdoutSubstr(&proc2, "READY ", &out2));
  ASSERT_OK_AND_ASSIGN(md::UPID upid2, MakeUPID(proc2.child_pid()));

  DeployBlocking({upid1, upid2});
  EXPECT_THAT(bcc_.attached_probes(), IsEmpty());

  proc1.Signal(SIGUSR1);
  proc2.Signal(SIGUSR1);
  proc1.Wait();
  proc2.Wait();
}

TEST_F(UProbeManagerWolfSSLTest, NonTLSProcessAttachesZeroUProbes) {
  const std::filesystem::path app_path = px::testing::BazelRunfilePath(
      "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_dyn_app");

  // Start wolfssl_dyn_app with a long delay before dlopen so no TLS library is mapped yet.
  SubProcess proc;
  ASSERT_OK(proc.Start({app_path.string(), "--mode=server", "--num_conns=0",
                        "--delay_dlopen_ms=60000"}));
  std::string out;
  ASSERT_OK(WaitForStdoutSubstr(&proc, "PRE_DLOPEN ", &out));
  ASSERT_OK_AND_ASSIGN(md::UPID upid, MakeUPID(proc.child_pid()));

  DeployBlocking({upid});
  EXPECT_THAT(bcc_.attached_probes(), IsEmpty());

  proc.Kill();
  proc.Wait();
}

}  // namespace
}  // namespace stirling
}  // namespace px
