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

#include "src/stirling/source_connectors/socket_tracer/protocols/http2/http2_streams_container.h"

#include <chrono>

#include "src/common/testing/testing.h"

namespace px {
namespace stirling {

TEST(HTTP2StreamsContainerTest, CleanupEvictsAllExpiredStreamsAcrossActiveBuckets) {
  HTTP2StreamsContainer container;

  for (uint32_t id = 1; id <= 64; id += 2) {
    bool is_active = (id % 6 == 1);
    uint64_t ts_ns = is_active ? 2000 : 100;
    container.HalfStreamPtr(id, /*write_event*/ true)->UpdateTimestamp(ts_ns);
    container.HalfStreamPtr(id, /*write_event*/ false)->UpdateTimestamp(ts_ns);
  }

  size_t expected_active = 0;
  for (const auto& entry : container.streams()) {
    if (entry.second.send.timestamp_ns == 2000) {
      ++expected_active;
    }
  }
  ASSERT_GT(expected_active, 0U);
  ASSERT_LT(expected_active, container.streams().size());

  auto expiry = std::chrono::time_point<std::chrono::steady_clock>(std::chrono::nanoseconds(1000));
  container.Cleanup(/*size_limit_bytes*/ 1024 * 1024, expiry);

  EXPECT_EQ(container.streams().size(), expected_active);
  for (const auto& entry : container.streams()) {
    EXPECT_EQ(entry.second.send.timestamp_ns, 2000U);
  }
}

}  // namespace stirling
}  // namespace px
