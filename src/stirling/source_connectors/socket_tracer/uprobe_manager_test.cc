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

#include "src/stirling/source_connectors/socket_tracer/uprobe_manager.h"

#include <string>
#include <vector>

#include <absl/strings/match.h>
#include <absl/strings/str_cat.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "src/common/testing/testing.h"
#include "src/stirling/bpf_tools/macros.h"

OBJ_STRVIEW(socket_trace_bcc_script, socket_trace);

namespace px {
namespace stirling {

class UProbeManagerTest : public ::testing::Test {
 protected:
  static std::vector<std::string> AllConfiguredUProbeFunctions() {
    std::vector<std::string> fns;
    for (const auto& spec : UProbeManager::kOpenSSLUProbes) {
      fns.push_back(spec.probe_fn);
      fns.push_back(absl::StrCat(spec.probe_fn, "_syscall_fd_access"));
    }
    fns.push_back(UProbeManager::kNodeOpenSSLNewUProbe.probe_fn);
    for (const auto& spec : UProbeManager::kGrpcCUProbes) {
      fns.push_back(spec.probe_fn);
    }
    for (const auto& spec : UProbeManager::kGrpcCDataParserParseUProbes) {
      fns.push_back(spec.probe_fn);
    }
    for (const auto& tmpl : UProbeManager::kHTTP2ProbeTmpls) {
      fns.emplace_back(tmpl.probe_fn);
    }
    for (const auto& tmpl : UProbeManager::kGoTLSUProbeTmpls) {
      fns.emplace_back(tmpl.probe_fn);
    }
    for (const auto& tmpl : UProbeManager::kNodeOpenSSLUProbeTmplsV12_3_1) {
      fns.emplace_back(tmpl.probe_fn);
    }
    for (const auto& tmpl : UProbeManager::kNodeOpenSSLUProbeTmplsV15_0_0) {
      fns.emplace_back(tmpl.probe_fn);
    }
    return fns;
  }
};

TEST_F(UProbeManagerTest, AllConfiguredSocketTracerUProbeFunctionsExistInBPFScript) {
  ASSERT_FALSE(socket_trace_bcc_script.empty());
  const std::vector<std::string> probe_fns = AllConfiguredUProbeFunctions();
  ASSERT_THAT(probe_fns, ::testing::Not(::testing::IsEmpty()));
  for (const std::string& fn_name : probe_fns) {
    EXPECT_TRUE(absl::StrContains(socket_trace_bcc_script, absl::StrCat("int ", fn_name, "(")))
        << "Missing BPF uprobe entry-point definition in socket_trace_bcc_script: " << fn_name;
  }
}

}  // namespace stirling
}  // namespace px
