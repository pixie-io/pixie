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

#include <google/protobuf/text_format.h>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "src/common/event/event.h"
#include "src/common/testing/event/simulated_time_system.h"
#include "src/common/testing/testing.h"
#include "src/shared/k8s/metadatapb/metadata.pb.h"
#include "src/shared/metadata/cgroup_metadata_reader_mock.h"
#include "src/shared/metadata/metadata_state.h"
#include "src/shared/metadata/state_manager.h"
#include "src/shared/metadata/test_utils.h"

DECLARE_string(proc_path);

namespace px {
namespace md {

using ResourceUpdate = px::shared::k8s::metadatapb::ResourceUpdate;

using ::testing::_;
using ::testing::ElementsAre;
using ::testing::Pair;
using ::testing::Return;
using ::testing::ReturnArg;
using ::testing::ReturnRef;
using ::testing::UnorderedElementsAre;

constexpr char kUpdate0_0Pbtxt[] = R"(
  namespace_update {
    name: "pl"
    uid: "namespace_1"
    start_timestamp_ns: 999
  }
)";

constexpr char kUpdate1_0Pbtxt[] = R"(
  container_update {
    name: "container_name1"
    cid: "container_id1"
    start_timestamp_ns: 1001
    container_state: CONTAINER_STATE_RUNNING
    message: "running message"
    reason: "running reason"
    container_type: CONTAINER_TYPE_DOCKER
  }
)";

constexpr char kUpdate1_1Pbtxt[] = R"(
  pod_update {
    name: "pod1"
    namespace: "pl"
    uid: "pod_id1"
    start_timestamp_ns: 1000
    container_ids: "container_id1"
    qos_class: QOS_CLASS_BURSTABLE
    phase: RUNNING
    message: "running message"
    reason: "running reason"
    owner_references: {
      kind: "ReplicaSet"
      name: "rs0"
      uid: "rs0_uid"
    }
  }
)";

// TODO(philkuz) how do we associate pods or upids with each service.
constexpr char kUpdate1_2Pbtxt[] = R"(
  service_update {
    name: "service1"
    namespace: "pl"
    uid: "service_id1"
    start_timestamp_ns: 1000
  }
)";

constexpr char kUpdate2_0Pbtxt[] = R"(
  container_update {
    name: "container_name2"
    cid: "container_id2"
    start_timestamp_ns: 1201
    container_state: CONTAINER_STATE_WAITING
    message: "waiting message"
    reason: "waiting reason"
    container_type: CONTAINER_TYPE_DOCKER
  }
)";

constexpr char kUpdate2_1Pbtxt[] = R"(
  pod_update {
    name: "pod2"
    namespace: "pl"
    uid: "pod_id2"
    start_timestamp_ns: 1200
    container_ids: "container_id2"
    qos_class: QOS_CLASS_BURSTABLE
    pod_ip: "1.1.1.1"
    phase: RUNNING
    message: "running message 2"
    reason: "running reason 2"
  }
)";

constexpr char kUpdate2_2Pbtxt[] = R"(
  pod_update {
    name: "pod3"
    namespace: "pl"
    uid: "pod_id3"
    start_timestamp_ns: 1200
    qos_class: QOS_CLASS_UNKNOWN
    phase: FAILED
    message: "failed message"
    reason: "failed reason"
  }
)";

constexpr char kUpdate3_0Pbtxt[] = R"(
  replica_set_update {
    uid: "rs0_uid"
    name: "rs0"
    start_timestamp_ns: 101
    stop_timestamp_ns: 0
    namespace: "ns0"
    replicas: 5
    fully_labeled_replicas: 5
    ready_replicas: 3
    available_replicas: 3
    observed_generation: 5
  requested_replicas: 5
    conditions: {
      type: "ready"
      status: CONDITION_STATUS_TRUE
    }
    owner_references: {
      kind: "Deployment"
      name: "deployment1"
      uid: "deployment_uid"
    }
  }
)";

constexpr char kUpdate3_1Pbtxt[] = R"(
  deployment_update {
    uid: "deployment_uid"
    name: "deployment1"
    start_timestamp_ns: 101
    stop_timestamp_ns: 0
    namespace: "ns0"
    replicas: 5
    updated_replicas: 5
    ready_replicas: 3
    available_replicas: 3
    unavailable_replicas: 2
    observed_generation: 5
    requested_replicas: 5
    conditions: {
      type: 1
      status: CONDITION_STATUS_TRUE
    }
    conditions: {
      type: 2
      status: CONDITION_STATUS_TRUE
    }
  }
)";

class FakePIDData : public MockCGroupMetadataReader {
 public:
  Status ReadPIDs(PodQOSClass qos, std::string_view pod_id, std::string_view container_id,
                  ContainerType type, absl::flat_hash_set<uint32_t>* pid_set) const override {
    if (qos == PodQOSClass::kBurstable && pod_id == "pod_id1" && container_id == "container_id1" &&
        type == ContainerType::kDocker) {
      *pid_set = {100, 200};
      return Status::OK();
    }

    return error::NotFound("no found");
  }
};

// Generates some test updates for entry into the AgentMetadataState.
// This set include a pod, its container and a corresponding service.
void GenerateTestUpdateEvents(
    moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>>* updates) {
  auto update0_0 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate0_0Pbtxt, update0_0.get()));
  updates->enqueue(std::move(update0_0));

  auto update1_0 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate1_0Pbtxt, update1_0.get()));
  updates->enqueue(std::move(update1_0));

  auto update1_1 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate1_1Pbtxt, update1_1.get()));
  updates->enqueue(std::move(update1_1));

  auto update1_2 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate1_2Pbtxt, update1_2.get()));
  updates->enqueue(std::move(update1_2));

  auto update3_0 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate3_0Pbtxt, update3_0.get()));
  updates->enqueue(std::move(update3_0));

  auto update3_1 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate3_1Pbtxt, update3_1.get()));
  updates->enqueue(std::move(update3_1));
}

// Generates some test updates for entry into the AgentMetadataState.
// This set include a pod and a container which don't belong to the node in question.
void GenerateTestUpdateEventsForNonExistentPod(
    moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>>* updates) {
  auto update2_0 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate2_0Pbtxt, update2_0.get()));
  updates->enqueue(std::move(update2_0));

  auto update2_1 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate2_1Pbtxt, update2_1.get()));
  updates->enqueue(std::move(update2_1));

  auto update2_2 = std::make_unique<ResourceUpdate>();
  CHECK(google::protobuf::TextFormat::MergeFromString(kUpdate2_2Pbtxt, update2_2.get()));
  updates->enqueue(std::move(update2_2));
}

class AgentMetadataStateTest : public ::testing::Test {
 protected:
  static constexpr int kASID = 123;
  static constexpr int kPID = 654;
  static constexpr char kHostname[] = "myhost";
  static constexpr char kPodName[] = "mypod";
  static constexpr char kVizierName[] = "myvizier";
  static constexpr char kVizierNamespace[] = "myviziernamespace";

  AgentMetadataStateTest()
      : agent_id_(sole::uuid4()),
        vizier_id_(sole::uuid4()),
        start_monotonic_time_(std::chrono::steady_clock::now()),
        start_system_time_(std::chrono::system_clock::now()),
        time_system_(std::make_unique<event::SimulatedTimeSystem>(start_monotonic_time_,
                                                                  start_system_time_)),
        metadata_state_(kHostname, kASID, kPID, agent_id_, kPodName, vizier_id_, kVizierName,
                        kVizierNamespace, time_system_.get()) {}

  sole::uuid agent_id_;
  sole::uuid vizier_id_;
  event::MonotonicTimePoint start_monotonic_time_;
  event::SystemTimePoint start_system_time_;
  std::unique_ptr<event::SimulatedTimeSystem> time_system_;
  AgentMetadataState metadata_state_;
  TestAgentMetadataFilter md_filter_;
};

TEST_F(AgentMetadataStateTest, initialize_md_state) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);

  EXPECT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));
  EXPECT_EQ(0, updates.size_approx());

  EXPECT_EQ("myhost", metadata_state_.hostname());
  EXPECT_EQ("mypod", metadata_state_.pod_name());
  EXPECT_EQ(123, metadata_state_.asid());
  EXPECT_EQ(654, metadata_state_.pid());
  EXPECT_EQ(agent_id_.str(), metadata_state_.agent_id().str());
  EXPECT_EQ(vizier_id_.str(), metadata_state_.vizier_id().str());
  EXPECT_EQ("myvizier", metadata_state_.vizier_name());
  EXPECT_EQ("myviziernamespace", metadata_state_.vizier_namespace());

  K8sMetadataState* state = metadata_state_.k8s_metadata_state();
  EXPECT_THAT(state->pods_by_name(), UnorderedElementsAre(Pair(Pair("pl", "pod1"), "pod_id1")));
  EXPECT_EQ("pod_id1", state->PodIDByName({"pl", "pod1"}));

  auto* pod_info = state->PodInfoByID("pod_id1");
  ASSERT_NE(nullptr, pod_info);
  EXPECT_EQ(1000, pod_info->start_time_ns());
  EXPECT_EQ("pod_id1", pod_info->uid());
  EXPECT_EQ("pod1", pod_info->name());
  EXPECT_EQ("pl", pod_info->ns());
  EXPECT_EQ(PodQOSClass::kBurstable, pod_info->qos_class());
  EXPECT_THAT(pod_info->containers(), UnorderedElementsAre("container_id1"));
  EXPECT_EQ(PodPhase::kRunning, pod_info->phase());
  EXPECT_EQ("running message", pod_info->phase_message());
  EXPECT_EQ("running reason", pod_info->phase_reason());
  EXPECT_THAT(pod_info->owner_references(),
              UnorderedElementsAre(OwnerReference{"rs0_uid", "rs0", "ReplicaSet"}));
  // test that we can access replica set which is the owner of this pod
  EXPECT_NE(nullptr, state->ReplicaSetInfoByID(pod_info->owner_references().begin()->uid));

  auto* container_info = state->ContainerInfoByID("container_id1");
  ASSERT_NE(nullptr, container_info);
  EXPECT_EQ("container_id1", container_info->cid());
  EXPECT_EQ("pod_id1", container_info->pod_id());
  EXPECT_EQ(ContainerState::kRunning, container_info->state());
  EXPECT_EQ("running message", container_info->state_message());
  EXPECT_EQ("running reason", container_info->state_reason());

  auto* service_info = state->ServiceInfoByID("service_id1");
  ASSERT_NE(nullptr, service_info);
  EXPECT_EQ(1000, service_info->start_time_ns());
  EXPECT_EQ("service_id1", service_info->uid());
  EXPECT_EQ("service1", service_info->name());
  EXPECT_EQ("pl", service_info->ns());

  auto* ns_info = state->NamespaceInfoByID("namespace_1");
  ASSERT_NE(nullptr, ns_info);
  EXPECT_EQ(999, ns_info->start_time_ns());
  EXPECT_EQ("namespace_1", ns_info->uid());
  EXPECT_EQ("pl", ns_info->name());
  EXPECT_EQ("pl", ns_info->ns());

  auto* rs_info = state->ReplicaSetInfoByID("rs0_uid");
  ASSERT_NE(nullptr, rs_info);
  EXPECT_EQ(101, rs_info->start_time_ns());
  EXPECT_EQ(0, rs_info->stop_time_ns());
  EXPECT_EQ("rs0_uid", rs_info->uid());
  EXPECT_EQ("rs0", rs_info->name());
  EXPECT_EQ("ns0", rs_info->ns());
  EXPECT_EQ(5, rs_info->replicas());
  EXPECT_EQ(5, rs_info->fully_labeled_replicas());
  EXPECT_EQ(3, rs_info->ready_replicas());
  EXPECT_EQ(3, rs_info->available_replicas());
  EXPECT_EQ(5, rs_info->observed_generation());
  EXPECT_EQ(5, rs_info->requested_replicas());

  EXPECT_THAT(rs_info->owner_references(),
              UnorderedElementsAre(OwnerReference{"deployment_uid", "deployment1", "Deployment"}));

  auto* dep_info = state->DeploymentInfoByID("deployment_uid");
  ASSERT_NE(nullptr, dep_info);
  EXPECT_EQ("deployment_uid", dep_info->uid());
  EXPECT_EQ("deployment1", dep_info->name());
  EXPECT_EQ("ns0", dep_info->ns());
  EXPECT_EQ(5, dep_info->replicas());
  EXPECT_EQ(5, dep_info->updated_replicas());
  EXPECT_EQ(3, dep_info->ready_replicas());
  EXPECT_EQ(3, dep_info->available_replicas());
  EXPECT_EQ(2, dep_info->unavailable_replicas());
  EXPECT_EQ(5, dep_info->observed_generation());
  EXPECT_EQ(5, dep_info->requested_replicas());
  EXPECT_EQ(101, dep_info->start_time_ns());
  EXPECT_EQ(0, dep_info->stop_time_ns());
  EXPECT_EQ(2, dep_info->conditions().size());
  EXPECT_EQ(ConditionStatus::kTrue, dep_info->conditions()[DeploymentConditionType::kAvailable]);
  EXPECT_EQ(ConditionStatus::kTrue, dep_info->conditions()[DeploymentConditionType::kProgressing]);
}

TEST_F(AgentMetadataStateTest, pid_created) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);

  EXPECT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  moodycamel::BlockingConcurrentQueue<std::unique_ptr<PIDStatusEvent>> events;
  FakePIDData md_reader;
  LOG(INFO) << metadata_state_.DebugString();

  const auto proc_path = testing::BazelRunfilePath("src/shared/metadata/testdata/proc");
  PX_SET_FOR_SCOPE(FLAGS_proc_path, proc_path.string());
  system::ProcParser proc_parser;
  EXPECT_OK(ProcessPIDUpdates(1000, proc_parser, &metadata_state_, &md_reader, &events));

  std::unique_ptr<PIDStatusEvent> event;
  std::vector<PIDStartedEvent> pids_started;

  while (events.try_dequeue(event)) {
    if (event->type == PIDStatusEventType::kStarted) {
      pids_started.emplace_back(*static_cast<PIDStartedEvent*>(event.get()));
    } else {
      FAIL() << "Only expected started events";
    }
  }

  PIDInfo pid1(UPID(kASID, 100 /*pid*/, 1000 /*ts*/), "", "cmdline100", "container_id1");
  PIDInfo pid2(UPID(kASID /*asid*/, 200 /*pid*/, 2000 /*ts*/), "", "cmdline200", "container_id1");

  EXPECT_EQ(2, pids_started.size());
  EXPECT_THAT(pids_started, UnorderedElementsAre(PIDStartedEvent{pid1}, PIDStartedEvent{pid2}));
}

TEST_F(AgentMetadataStateTest, insert_into_filter) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);

  EXPECT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));
  EXPECT_EQ(0, updates.size_approx());

  EXPECT_THAT(md_filter_.metadata_types(),
              UnorderedElementsAre(MetadataType::SERVICE_ID, MetadataType::SERVICE_NAME,
                                   MetadataType::POD_ID, MetadataType::POD_NAME,
                                   MetadataType::CONTAINER_ID));
  EXPECT_THAT(md_filter_.inserted_entities(),
              ElementsAre("CONTAINER_ID=container_id1", "POD_ID=pod_id1", "POD_NAME=pod1",
                          "POD_NAME=pl/pod1", "SERVICE_ID=service_id1", "SERVICE_NAME=service1",
                          "SERVICE_NAME=pl/service1"));
}

TEST_F(AgentMetadataStateTest, cidr_test) {
  AgentMetadataStateManagerImpl mgr(
      "test_host", /*asid*/ 0, /*pid*/ 987, "test_pod",
      /*id*/ sole::uuid4(),
      /*collects_data*/ true, px::system::Config::GetInstance(), &md_filter_,
      /*vizier_id*/ sole::uuid4(), "test_vizier", "test_vizier_namespace", time_system_.get());

  EXPECT_OK(mgr.PerformMetadataStateUpdate());
  // Should not be updated yet.
  EXPECT_EQ(0, mgr.CurrentAgentMetadataState()->k8s_metadata_state().pod_cidrs().size());
  EXPECT_FALSE(mgr.CurrentAgentMetadataState()->k8s_metadata_state().service_cidr().has_value());

  CIDRBlock pod_cidr0;
  CIDRBlock pod_cidr1;
  CIDRBlock svc_cidr;

  ASSERT_OK(ParseCIDRBlock("1.2.3.4/10", &pod_cidr0));
  ASSERT_OK(ParseCIDRBlock("16.17.18.19/10", &pod_cidr1));
  ASSERT_OK(ParseCIDRBlock("1.2.3.7/10", &svc_cidr));

  mgr.SetPodCIDR(std::vector<CIDRBlock>{pod_cidr0, pod_cidr1});
  mgr.SetServiceCIDR(svc_cidr);

  // Should not be updated yet.
  EXPECT_EQ(0, mgr.CurrentAgentMetadataState()->k8s_metadata_state().pod_cidrs().size());
  EXPECT_FALSE(mgr.CurrentAgentMetadataState()->k8s_metadata_state().service_cidr().has_value());

  // Cause an update.
  EXPECT_OK(mgr.PerformMetadataStateUpdate());
  auto md_state = mgr.CurrentAgentMetadataState();
  const auto& k8s_state = md_state->k8s_metadata_state();

  auto md_pod_cidrs = k8s_state.pod_cidrs();
  EXPECT_THAT(md_pod_cidrs, ElementsAre(pod_cidr0, pod_cidr1));
  auto md_svc_cidr = k8s_state.service_cidr();
  EXPECT_TRUE(md_svc_cidr.has_value());
  EXPECT_EQ(svc_cidr, md_svc_cidr.value());
}

TEST_F(AgentMetadataStateTest, container_stopped_drains_active_upids) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);
  ASSERT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  const auto proc_path = testing::BazelRunfilePath("src/shared/metadata/testdata/proc");
  PX_SET_FOR_SCOPE(FLAGS_proc_path, proc_path.string());
  system::ProcParser proc_parser;

  moodycamel::BlockingConcurrentQueue<std::unique_ptr<PIDStatusEvent>> events;
  FakePIDData md_reader;
  ASSERT_OK(ProcessPIDUpdates(1000, proc_parser, &metadata_state_, &md_reader, &events));

  std::unique_ptr<PIDStatusEvent> event;
  while (events.try_dequeue(event)) {
  }
  ASSERT_EQ(2U, metadata_state_.upids().size());

  auto stop_update = std::make_unique<ResourceUpdate>();
  ASSERT_TRUE(google::protobuf::TextFormat::MergeFromString(R"(
    container_update {
      name: "container_name1"
      cid: "container_id1"
      start_timestamp_ns: 1001
      stop_timestamp_ns: 2500
      container_state: CONTAINER_STATE_TERMINATED
      container_type: CONTAINER_TYPE_DOCKER
    }
  )",
                                                            stop_update.get()));
  updates.enqueue(std::move(stop_update));
  ASSERT_OK(ApplyK8sUpdates(2500 /*ts*/, &metadata_state_, &md_filter_, &updates));

  ASSERT_OK(ProcessPIDUpdates(2600, proc_parser, &metadata_state_, &md_reader, &events));

  const auto* cinfo = metadata_state_.k8s_metadata_state()->ContainerInfoByID("container_id1");
  ASSERT_NE(nullptr, cinfo);
  EXPECT_TRUE(cinfo->active_upids().empty());
  EXPECT_TRUE(metadata_state_.upids().empty());
  EXPECT_EQ(2U, metadata_state_.NumStoppedPIDs());

  const UPID upid1(kASID, 100, 1000);
  const UPID upid2(kASID, 200, 2000);
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid1));
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid2));
  EXPECT_EQ(2500, metadata_state_.GetPIDByUPID(upid1)->stop_time_ns());
  EXPECT_EQ(2500, metadata_state_.GetPIDByUPID(upid2)->stop_time_ns());

  std::vector<PIDTerminatedEvent> pids_terminated;
  while (events.try_dequeue(event)) {
    ASSERT_EQ(PIDStatusEventType::kTerminated, event->type);
    pids_terminated.emplace_back(*static_cast<PIDTerminatedEvent*>(event.get()));
  }
  EXPECT_THAT(pids_terminated, UnorderedElementsAre(PIDTerminatedEvent{upid1, 2500},
                                                    PIDTerminatedEvent{upid2, 2500}));

  ASSERT_OK(DeleteMetadataForDeadObjects(&metadata_state_, /*retention_time*/ 10));
  EXPECT_TRUE(metadata_state_.pids_by_upid().empty());
}

TEST_F(AgentMetadataStateTest, pod_stopped_drains_container_active_upids) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);
  ASSERT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  const auto proc_path = testing::BazelRunfilePath("src/shared/metadata/testdata/proc");
  PX_SET_FOR_SCOPE(FLAGS_proc_path, proc_path.string());
  system::ProcParser proc_parser;

  moodycamel::BlockingConcurrentQueue<std::unique_ptr<PIDStatusEvent>> events;
  FakePIDData md_reader;
  ASSERT_OK(ProcessPIDUpdates(1000, proc_parser, &metadata_state_, &md_reader, &events));

  std::unique_ptr<PIDStatusEvent> event;
  while (events.try_dequeue(event)) {
  }
  ASSERT_EQ(2U, metadata_state_.upids().size());

  auto pod_stop_update = std::make_unique<ResourceUpdate>();
  ASSERT_TRUE(google::protobuf::TextFormat::MergeFromString(R"(
    pod_update {
      name: "pod1"
      namespace: "pl"
      uid: "pod_id1"
      start_timestamp_ns: 1000
      stop_timestamp_ns: 3000
      container_ids: "container_id1"
      qos_class: QOS_CLASS_BURSTABLE
      phase: TERMINATED
    }
  )",
                                                            pod_stop_update.get()));
  updates.enqueue(std::move(pod_stop_update));
  ASSERT_OK(ApplyK8sUpdates(3000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  ASSERT_OK(ProcessPIDUpdates(3100, proc_parser, &metadata_state_, &md_reader, &events));

  const auto* cinfo = metadata_state_.k8s_metadata_state()->ContainerInfoByID("container_id1");
  ASSERT_NE(nullptr, cinfo);
  EXPECT_EQ(3000, cinfo->stop_time_ns());
  EXPECT_TRUE(cinfo->active_upids().empty());
  EXPECT_TRUE(metadata_state_.upids().empty());

  const UPID upid1(kASID, 100, 1000);
  const UPID upid2(kASID, 200, 2000);
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid1));
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid2));
  EXPECT_EQ(3000, metadata_state_.GetPIDByUPID(upid1)->stop_time_ns());
  EXPECT_EQ(3000, metadata_state_.GetPIDByUPID(upid2)->stop_time_ns());

  std::vector<PIDTerminatedEvent> pids_terminated;
  while (events.try_dequeue(event)) {
    ASSERT_EQ(PIDStatusEventType::kTerminated, event->type);
    pids_terminated.emplace_back(*static_cast<PIDTerminatedEvent*>(event.get()));
  }
  EXPECT_THAT(pids_terminated, UnorderedElementsAre(PIDTerminatedEvent{upid1, 3000},
                                                    PIDTerminatedEvent{upid2, 3000}));
}

TEST_F(AgentMetadataStateTest, missing_pod_info_drains_container_active_upids) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);
  ASSERT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  const auto proc_path = testing::BazelRunfilePath("src/shared/metadata/testdata/proc");
  PX_SET_FOR_SCOPE(FLAGS_proc_path, proc_path.string());
  system::ProcParser proc_parser;

  moodycamel::BlockingConcurrentQueue<std::unique_ptr<PIDStatusEvent>> events;
  FakePIDData md_reader;
  ASSERT_OK(ProcessPIDUpdates(1000, proc_parser, &metadata_state_, &md_reader, &events));

  std::unique_ptr<PIDStatusEvent> event;
  while (events.try_dequeue(event)) {
  }
  ASSERT_EQ(2U, metadata_state_.upids().size());

  // Stop and expire PodInfo while ContainerInfo still has stop_time_ns == 0 and pod_id ==
  // "pod_id1".
  K8sMetadataState::PodUpdate pod_stop;
  ASSERT_TRUE(google::protobuf::TextFormat::MergeFromString(R"(
    name: "pod1"
    namespace: "pl"
    uid: "pod_id1"
    start_timestamp_ns: 1000
    stop_timestamp_ns: 2000
    container_ids: "container_id1"
    qos_class: QOS_CLASS_BURSTABLE
    phase: TERMINATED
  )",
                                                            &pod_stop));
  ASSERT_OK(metadata_state_.k8s_metadata_state()->HandlePodUpdate(pod_stop));
  ASSERT_OK(metadata_state_.k8s_metadata_state()->CleanupExpiredMetadata(/*now*/ 2100,
                                                                         /*retention_time_ns*/ 10));
  ASSERT_EQ(nullptr, metadata_state_.k8s_metadata_state()->PodInfoByID("pod_id1"));
  ASSERT_NE(nullptr, metadata_state_.k8s_metadata_state()->ContainerInfoByID("container_id1"));

  ASSERT_OK(ProcessPIDUpdates(3500, proc_parser, &metadata_state_, &md_reader, &events));

  const auto* cinfo = metadata_state_.k8s_metadata_state()->ContainerInfoByID("container_id1");
  ASSERT_NE(nullptr, cinfo);
  EXPECT_EQ(3500, cinfo->stop_time_ns());
  EXPECT_TRUE(cinfo->active_upids().empty());
  EXPECT_TRUE(metadata_state_.upids().empty());

  const UPID upid1(kASID, 100, 1000);
  const UPID upid2(kASID, 200, 2000);
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid1));
  ASSERT_NE(nullptr, metadata_state_.GetPIDByUPID(upid2));
  EXPECT_EQ(3500, metadata_state_.GetPIDByUPID(upid1)->stop_time_ns());
  EXPECT_EQ(3500, metadata_state_.GetPIDByUPID(upid2)->stop_time_ns());

  std::vector<PIDTerminatedEvent> pids_terminated;
  while (events.try_dequeue(event)) {
    ASSERT_EQ(PIDStatusEventType::kTerminated, event->type);
    pids_terminated.emplace_back(*static_cast<PIDTerminatedEvent*>(event.get()));
  }
  EXPECT_THAT(pids_terminated, UnorderedElementsAre(PIDTerminatedEvent{upid1, 3500},
                                                    PIDTerminatedEvent{upid2, 3500}));
}

TEST_F(AgentMetadataStateTest, cgroup_not_found_emits_pid_terminated_events) {
  moodycamel::BlockingConcurrentQueue<std::unique_ptr<ResourceUpdate>> updates;
  GenerateTestUpdateEvents(&updates);
  ASSERT_OK(ApplyK8sUpdates(2000 /*ts*/, &metadata_state_, &md_filter_, &updates));

  const auto proc_path = testing::BazelRunfilePath("src/shared/metadata/testdata/proc");
  PX_SET_FOR_SCOPE(FLAGS_proc_path, proc_path.string());
  system::ProcParser proc_parser;

  moodycamel::BlockingConcurrentQueue<std::unique_ptr<PIDStatusEvent>> events;
  FakePIDData initial_reader;
  ASSERT_OK(ProcessPIDUpdates(1000, proc_parser, &metadata_state_, &initial_reader, &events));

  std::unique_ptr<PIDStatusEvent> event;
  while (events.try_dequeue(event)) {
  }
  ASSERT_EQ(2U, metadata_state_.upids().size());

  MockCGroupMetadataReader missing_reader;
  EXPECT_CALL(missing_reader, ReadPIDs(_, _, _, _, _))
      .WillOnce(Return(error::NotFound("cgroup gone")));

  ASSERT_OK(ProcessPIDUpdates(4000, proc_parser, &metadata_state_, &missing_reader, &events));

  const auto* cinfo = metadata_state_.k8s_metadata_state()->ContainerInfoByID("container_id1");
  ASSERT_NE(nullptr, cinfo);
  EXPECT_EQ(4000, cinfo->stop_time_ns());
  EXPECT_TRUE(cinfo->active_upids().empty());
  EXPECT_TRUE(metadata_state_.upids().empty());

  const UPID upid1(kASID, 100, 1000);
  const UPID upid2(kASID, 200, 2000);
  std::vector<PIDTerminatedEvent> pids_terminated;
  while (events.try_dequeue(event)) {
    ASSERT_EQ(PIDStatusEventType::kTerminated, event->type);
    pids_terminated.emplace_back(*static_cast<PIDTerminatedEvent*>(event.get()));
  }
  EXPECT_THAT(pids_terminated, UnorderedElementsAre(PIDTerminatedEvent{upid1, 4000},
                                                    PIDTerminatedEvent{upid2, 4000}));
}

TEST_F(AgentMetadataStateTest, dead_pid_retention_flags_and_cap) {
  {
    PX_SET_FOR_SCOPE(FLAGS_mds_dead_pid_retention_time_s, 3600);
    EXPECT_EQ(3600LL * 1'000'000'000LL, DeadPIDRetentionTimeNS(kMinObjectRetentionAfterDeathNS));
    EXPECT_EQ(500LL, DeadPIDRetentionTimeNS(500LL));
  }
  {
    PX_SET_FOR_SCOPE(FLAGS_mds_dead_pid_retention_time_s, 0);
    EXPECT_EQ(0, DeadPIDRetentionTimeNS(kMinObjectRetentionAfterDeathNS));
  }

  PX_SET_FOR_SCOPE(FLAGS_mds_max_dead_pids, 1);
  PX_SET_FOR_SCOPE(FLAGS_mds_dead_pid_retention_time_s, 86400);

  const int64_t now = metadata_state_.current_time();
  const UPID active_upid(kASID, 10, 100);
  const UPID old_stopped_upid(kASID, 11, 200);
  const UPID new_stopped_upid(kASID, 12, 300);

  metadata_state_.AddUPID(active_upid, std::make_unique<PIDInfo>(active_upid, "/a", "a", "c0"));
  metadata_state_.AddUPID(old_stopped_upid,
                          std::make_unique<PIDInfo>(old_stopped_upid, "/b", "b", "c0"));
  metadata_state_.AddUPID(new_stopped_upid,
                          std::make_unique<PIDInfo>(new_stopped_upid, "/c", "c", "c0"));

  metadata_state_.MarkUPIDAsStopped(old_stopped_upid, now - 20);
  metadata_state_.MarkUPIDAsStopped(new_stopped_upid, now - 10);

  ASSERT_OK(DeleteMetadataForDeadObjects(&metadata_state_, kMinObjectRetentionAfterDeathNS));
  EXPECT_NE(nullptr, metadata_state_.GetPIDByUPID(active_upid));
  EXPECT_EQ(nullptr, metadata_state_.GetPIDByUPID(old_stopped_upid));
  EXPECT_NE(nullptr, metadata_state_.GetPIDByUPID(new_stopped_upid));
  EXPECT_EQ(1U, metadata_state_.NumStoppedPIDs());
}

}  // namespace md
}  // namespace px
