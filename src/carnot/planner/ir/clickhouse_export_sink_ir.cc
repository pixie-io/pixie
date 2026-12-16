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

#include "src/carnot/planner/ir/clickhouse_export_sink_ir.h"
#include <absl/strings/numbers.h>
#include <regex>
#include "src/carnot/planner/ir/ir.h"
#include "src/carnot/planpb/plan.pb.h"

namespace px {
namespace carnot {
namespace planner {

StatusOr<std::vector<absl::flat_hash_set<std::string>>>
ClickHouseExportSinkIR::RequiredInputColumns() const {
  return std::vector<absl::flat_hash_set<std::string>>{required_column_names_};
}

Status ClickHouseExportSinkIR::Init(OperatorIR* parent, const std::string& table_name,
                                    const std::string& clickhouse_dsn, bool insecure) {
  table_name_ = table_name;

  // Parse the ClickHouse DSN and initialize the config
  PX_ASSIGN_OR_RETURN(auto config, ParseClickHouseDSN(clickhouse_dsn));
  config.set_insecure(insecure);
  clickhouse_config_ = std::make_unique<planpb::ClickHouseConfig>(config);

  return AddParent(parent);
}

StatusOr<planpb::ClickHouseConfig> ClickHouseExportSinkIR::ParseClickHouseDSN(
    const std::string& dsn) {
  // Expected format: [clickhouse://]username[:password]@host:port/database
  // The clickhouse:// prefix and password (when using client-certificate mTLS) are optional.
  std::regex dsn_regex(R"((?:clickhouse://)?([^:@/]+)(?::([^@]*))?@([^:/@]+):(\d+)/(.+))");
  std::smatch matches;

  if (!std::regex_match(dsn, matches, dsn_regex)) {
    return error::InvalidArgument(
        "Invalid ClickHouse DSN format. Expected: "
        "[clickhouse://]username[:password]@host:port/database");
  }

  int port = 0;
  if (!absl::SimpleAtoi(matches[4].str(), &port) || port <= 0 || port > 65535) {
    return error::InvalidArgument("Invalid port in ClickHouse DSN: '$0'", matches[4].str());
  }

  planpb::ClickHouseConfig config;

  // Extract the components
  config.set_username(matches[1].str());
  config.set_password(matches[2].str());
  config.set_host(matches[3].str());
  config.set_port(port);
  config.set_database(matches[5].str());

  // hostname will be set by the runtime
  config.set_hostname("");

  return config;
}

Status ClickHouseExportSinkIR::ToProto(planpb::Operator* op) const {
  op->set_op_type(planpb::CLICKHOUSE_EXPORT_SINK_OPERATOR);
  auto clickhouse_op = op->mutable_clickhouse_sink_op();

  // ClickHouse config must be set before calling ToProto
  if (clickhouse_config_ == nullptr) {
    return error::InvalidArgument("ClickHouse config not set");
  }

  // Set the ClickHouse configuration
  *clickhouse_op->mutable_clickhouse_config() = *clickhouse_config_;
  clickhouse_op->set_table_name(table_name_);

  // Map all input columns to ClickHouse columns
  DCHECK(is_type_resolved());
  int64_t idx = 0;
  for (const auto& [col_name, col_type] : *resolved_table_type()) {
    DCHECK(col_type->IsValueType());
    auto value_type = std::static_pointer_cast<ValueType>(col_type);

    auto column_mapping = clickhouse_op->add_column_mappings();
    column_mapping->set_input_column_index(idx);
    column_mapping->set_clickhouse_column_name(col_name);
    column_mapping->set_column_type(value_type->data_type());
    idx++;
  }

  return Status::OK();
}

Status ClickHouseExportSinkIR::CopyFromNodeImpl(const IRNode* node,
                                                absl::flat_hash_map<const IRNode*, IRNode*>*) {
  const ClickHouseExportSinkIR* source = static_cast<const ClickHouseExportSinkIR*>(node);
  table_name_ = source->table_name_;
  required_column_names_ = source->required_column_names_;
  if (source->clickhouse_config_ != nullptr) {
    clickhouse_config_ = std::make_unique<planpb::ClickHouseConfig>(*source->clickhouse_config_);
  }
  return Status::OK();
}

Status ClickHouseExportSinkIR::ResolveType(CompilerState* compiler_state) {
  DCHECK_EQ(1U, parent_types().size());

  auto parent_table_type = std::static_pointer_cast<TableType>(parent_types()[0]);

  // Store ClickHouse config from compiler state only if not already set by Init()
  if (clickhouse_config_ == nullptr && compiler_state->clickhouse_config() != nullptr) {
    clickhouse_config_ =
        std::make_unique<planpb::ClickHouseConfig>(*compiler_state->clickhouse_config());
  }

  // Populate required column names
  for (const auto& col_name : parent_table_type->ColumnNames()) {
    required_column_names_.insert(col_name);
  }

  // Export sink passes through the input schema
  return SetResolvedType(parent_table_type);
}

}  // namespace planner
}  // namespace carnot
}  // namespace px
