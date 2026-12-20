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

#include "src/stirling/source_connectors/proc_exit/proc_exit_connector.h"

#include <cstring>
#include <memory>
#include <string>

#include "src/common/metrics/metrics.h"
#include "src/common/testing/testing.h"
#include "src/stirling/core/connector_context.h"
#include "src/stirling/core/data_tables.h"
#include "src/stirling/testing/common.h"

namespace px {
namespace stirling {
namespace proc_exit_tracer {

using ::px::stirling::testing::RecordBatchSizeIs;

TEST(ProcExitConnectorUnitTest, PerfBufferEventLossCounter) {
  TestOnlyResetMetricsRegistry();

  auto connector = ProcExitConnector::Create("test_proc_exit_loss");
  ASSERT_NE(nullptr, connector);
  auto* proc_connector = static_cast<ProcExitConnector*>(connector.get());

  EXPECT_DOUBLE_EQ(0.0, proc_connector->ProcExitEventLossCount());

  proc_connector->AcceptProcExitEventLoss(5);
  EXPECT_DOUBLE_EQ(5.0, proc_connector->ProcExitEventLossCount());

  HandleProcExitEventLoss(proc_connector, 12);
  EXPECT_DOUBLE_EQ(17.0, proc_connector->ProcExitEventLossCount());
}

TEST(ProcExitConnectorUnitTest, UnterminatedCommBufferBoundedToMaxSize) {
  TestOnlyResetMetricsRegistry();

  auto connector = ProcExitConnector::Create("test_proc_exit_comm");
  ASSERT_NE(nullptr, connector);
  auto* proc_connector = static_cast<ProcExitConnector*>(connector.get());

  StandaloneContext context({md::UPID{0, 1, 1}});
  DataTables data_tables{ProcExitConnector::kTables};
  DataTable* data_table = data_tables.tables().front();
  connector->set_data_tables(data_tables.tables());

  auto unterminated_event = std::make_unique<proc_exit_event_t>();
  std::memset(unterminated_event.get(), 0, sizeof(proc_exit_event_t));
  unterminated_event->timestamp_ns = 1000;
  unterminated_event->upid.pid = 4242;
  unterminated_event->upid.start_time_ticks = 777;
  unterminated_event->exit_code = (3U << 8) | 9U;
  std::memset(unterminated_event->comm, 'A', sizeof(unterminated_event->comm));

  proc_connector->AcceptProcExitEvent(*unterminated_event);
  connector->TransferData(&context);

  types::ColumnWrapperRecordBatch result =
      testing::ExtractRecordsMatchingPID(data_table, kProcExitEventsTable.ColIndex("upid"), 4242);
  ASSERT_THAT(result, RecordBatchSizeIs(1));
  EXPECT_EQ(3, result[kExitCodeIdx]->Get<types::Int64Value>(0).val);
  EXPECT_EQ(9, result[kSignalIdx]->Get<types::Int64Value>(0).val);
  EXPECT_EQ(std::string(sizeof(unterminated_event->comm), 'A'),
            result[kCommIdx]->Get<types::StringValue>(0));
}

}  // namespace proc_exit_tracer
}  // namespace stirling
}  // namespace px
