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

#include "src/carnot/exec/local_grpc_result_server.h"

#include <grpcpp/grpcpp.h>

#ifdef TCMALLOC
#include <gperftools/malloc_extension.h>
#endif

#include "src/common/testing/testing.h"

namespace px {
namespace carnot {
namespace exec {

namespace {

void SendSingleChunk(carnotpb::ResultSinkService::StubInterface* stub) {
  grpc::ClientContext ctx;
  carnotpb::TransferResultChunkResponse resp;
  auto writer = stub->TransferResultChunk(&ctx, &resp);
  carnotpb::TransferResultChunkRequest req;
  req.mutable_initiate_conn();
  ASSERT_TRUE(writer->Write(req));
  ASSERT_TRUE(writer->WritesDone());
  ASSERT_TRUE(writer->Finish().ok());
  EXPECT_TRUE(resp.success());
}

}  // namespace

TEST(LocalGRPCResultSinkServerTest, ReusesSingleInProcessChannelAcrossStubGenerations) {
  ASSERT_OK_AND_ASSIGN(auto sink_server, LocalGRPCResultSinkServer::Create());
  EXPECT_EQ(1U, sink_server->inproc_channels_created());

  {
    auto warmup_stub = sink_server->StubGenerator("local");
    SendSingleChunk(warmup_stub.get());
    sink_server->ResetQueryResults();
  }

#if defined(TCMALLOC) && !defined(ADDRESS_SANITIZER)
  size_t baseline_inuse = 0;
  bool has_tcmalloc = false;
  if (MallocExtension::instance() != nullptr) {
    MallocExtension::instance()->ReleaseFreeMemory();
    has_tcmalloc = MallocExtension::instance()->GetNumericProperty(
        "generic.current_allocated_bytes", &baseline_inuse);
  }
#endif

  constexpr int kNumIterations = 2000;
  for (int i = 0; i < kNumIterations; ++i) {
    auto stub = sink_server->StubGenerator("local");
    SendSingleChunk(stub.get());
    sink_server->ResetQueryResults();
  }

  EXPECT_EQ(1U, sink_server->inproc_channels_created());

#if defined(TCMALLOC) && !defined(ADDRESS_SANITIZER)
  if (has_tcmalloc) {
    MallocExtension::instance()->ReleaseFreeMemory();
    size_t after_inuse = 0;
    ASSERT_TRUE(MallocExtension::instance()->GetNumericProperty("generic.current_allocated_bytes",
                                                                &after_inuse));
    constexpr size_t kHeapToleranceBytes = 256 * 1024;
    EXPECT_LE(after_inuse, baseline_inuse + kHeapToleranceBytes)
        << "baseline_inuse=" << baseline_inuse << " after_inuse=" << after_inuse;
  }
#endif
}

}  // namespace exec
}  // namespace carnot
}  // namespace px
