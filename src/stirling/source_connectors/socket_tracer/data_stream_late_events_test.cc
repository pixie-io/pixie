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

// Tests of events that arrive after later ones. The perf buffers of the CPUs are read one after the
// other, so an iteration can get an event without the ones that another CPU submitted before it.

#include "src/stirling/source_connectors/socket_tracer/data_stream.h"

#include <algorithm>
#include <deque>
#include <iterator>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "src/common/testing/testing.h"
#include "src/stirling/source_connectors/socket_tracer/conn_tracker.h"
#include "src/stirling/source_connectors/socket_tracer/metrics.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/common/event_parser.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/cql/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/dns/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/http/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/kafka/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mux/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mysql/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/nats/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/pgsql/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/redis/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/stitchers.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/tls/parse.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/types.h"

namespace px {
namespace stirling {

using ::std::string_view_literals::operator""sv;
using ::testing::ElementsAre;

using Rng = std::mt19937;

constexpr size_t kSpikeSize = 50 * 1024 * 1024;
constexpr size_t kMaxGapSize = 10 * 1024 * 1024;
constexpr size_t kAllowBeforeGapSize = 1024 * 1024;
constexpr size_t kRetentionSize = 1024 * 1024;

//-----------------------------------------------------------------------------
// Protocols
//-----------------------------------------------------------------------------

std::string BigEndian(uint32_t value, int size) {
  std::string bytes;
  for (int shift = 8 * (size - 1); shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<char>(value >> shift));
  }
  return bytes;
}

std::string LittleEndian(uint32_t value) {
  std::string bytes = BigEndian(value, sizeof(value));
  std::reverse(bytes.begin(), bytes.end());
  return bytes;
}

// Each has messages with an id and a text, and says of a parsed frame which message it is.

struct HTTPRequests {
  using Key = protocols::http::stream_id_t;
  using Frame = protocols::http::Message;
  using State = protocols::http::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolHTTP;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    return absl::Substitute("GET /$0 HTTP/1.1\r\nHost: pixie\r\nX-Text: $1\r\n\r\n", id, text);
  }
  static std::string Describe(const Frame& frame) { return frame.ToString(); }
};

struct HTTPResponses {
  using Key = protocols::http::stream_id_t;
  using Frame = protocols::http::Message;
  using State = protocols::http::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolHTTP;
  static constexpr message_type_t kType = message_type_t::kResponse;

  static std::string Message(int id, std::string_view text) {
    return absl::Substitute("HTTP/1.1 200 OK\r\nX-Id: $0\r\nContent-Length: $1\r\n\r\n$2", id,
                            text.size(), text);
  }
  static std::string Describe(const Frame& frame) { return frame.ToString(); }
};

struct RedisRequests {
  using Key = protocols::redis::stream_id_t;
  using Frame = protocols::redis::Message;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolRedis;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    const std::string value = absl::StrCat(id, " ", text);
    return absl::StrCat("*2\r\n$4\r\nECHO\r\n$", value.size(), "\r\n", value, "\r\n");
  }
  static std::string Describe(const Frame& frame) { return frame.payload; }
};

struct MySQLRequests {
  using Key = protocols::mysql::connection_id_t;
  using Frame = protocols::mysql::Packet;
  using State = protocols::mysql::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolMySQL;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    const std::string packet = absl::StrCat("\x03", "SELECT ", id, " ", text);
    std::string message = {static_cast<char>(packet.size()), 0, 0, 0};
    return absl::StrCat(message, packet);
  }
  static std::string Describe(const Frame& frame) { return frame.msg; }
};

struct PGSQLRequests {
  using Key = protocols::pgsql::connection_id_t;
  using Frame = protocols::pgsql::RegularMessage;
  using State = protocols::pgsql::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolPGSQL;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    const std::string query = absl::StrCat("SELECT ", id, " ", text, "\0"sv);
    return absl::StrCat("Q", BigEndian(query.size() + 4, 4), query);
  }
  static std::string Describe(const Frame& frame) { return frame.ToString(); }
};

struct CQLRequests {
  using Key = protocols::cass::stream_id_t;
  using Frame = protocols::cass::Frame;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolCQL;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kVersionAndFlags = "\x04\x00"sv;
    constexpr std::string_view kQuery = "\x07"sv;
    return absl::StrCat(kVersionAndFlags, BigEndian(id, 2), kQuery, BigEndian(text.size(), 4),
                        text);
  }
  static std::string Describe(const Frame& frame) {
    return absl::StrCat(frame.hdr.stream, " ", frame.msg);
  }
};

struct NATSRequests {
  using Key = protocols::nats::stream_id_t;
  using Frame = protocols::nats::Message;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolNATS;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    return absl::StrCat("PUB subject", id, " ", text.size(), "\r\n", text, "\r\n");
  }
  static std::string Describe(const Frame& frame) {
    return absl::StrCat(frame.command, " ", frame.options);
  }
};

struct MuxResponses {
  using Key = protocols::mux::stream_id_t;
  using Frame = protocols::mux::Frame;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolMux;
  static constexpr message_type_t kType = message_type_t::kResponse;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kError = "\x80"sv;
    return absl::StrCat(BigEndian(text.size() + 4, 4), kError, BigEndian(id + 1, 3), text);
  }
  static std::string Describe(const Frame& frame) {
    return absl::StrCat(uint32_t(frame.tag), " ", frame.why);
  }
};

struct AMQPRequests {
  using Key = protocols::amqp::channel_id;
  using Frame = protocols::amqp::Frame;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolAMQP;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kBody = "\x03"sv;
    constexpr std::string_view kEnd = "\xce"sv;
    return absl::StrCat(kBody, BigEndian(id, 2), BigEndian(text.size(), 4), text, kEnd);
  }
  static std::string Describe(const Frame& frame) {
    return absl::StrCat(frame.channel, " ", frame.payload_size);
  }
};

struct MongoDBRequests {
  using Key = protocols::mongodb::stream_id_t;
  using Frame = protocols::mongodb::Frame;
  using State = protocols::mongodb::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolMongo;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    const std::string value = absl::StrCat(text, "\0"sv);
    const std::string element =
        absl::StrCat("\x02", "insert", "\0"sv, LittleEndian(value.size()), value, "\0"sv);
    constexpr int kMessageOpcode = 2013;
    const std::string body =
        absl::StrCat(LittleEndian(id), LittleEndian(0), LittleEndian(kMessageOpcode),
                     LittleEndian(0), "\0"sv, LittleEndian(element.size() + 4), element);
    return absl::StrCat(LittleEndian(body.size() + 4), body);
  }
  static std::string Describe(const Frame& frame) { return frame.ToString(); }
};

struct KafkaRequests {
  using Key = protocols::kafka::correlation_id_t;
  using Frame = protocols::kafka::Packet;
  using State = protocols::kafka::StateWrapper;
  static constexpr traffic_protocol_t kProtocol = kProtocolKafka;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kMetadataVersion5 = "\x00\x03\x00\x05"sv;
    const std::string packet = absl::StrCat(kMetadataVersion5, BigEndian(id, 4), "text ", text);
    return absl::StrCat(BigEndian(packet.size(), 4), packet);
  }
  static std::string Describe(const Frame& frame) {
    return absl::StrCat(frame.correlation_id, " ", frame.msg);
  }
};

struct TLSRecords {
  using Key = protocols::tls::stream_id_t;
  using Frame = protocols::tls::Frame;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolTLS;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kApplicationData = "\x17\x03\x03"sv;
    const std::string data = absl::StrCat(id, " ", text);
    return absl::StrCat(kApplicationData, BigEndian(data.size(), 2), data);
  }
  static std::string Describe(const Frame& frame) { return absl::StrCat(frame.length); }
};

// Each message is a datagram, so an event holds a whole one.
struct DNSRequests {
  using Key = protocols::dns::stream_id_t;
  using Frame = protocols::dns::Frame;
  using State = protocols::NoState;
  static constexpr traffic_protocol_t kProtocol = kProtocolDNS;
  static constexpr message_type_t kType = message_type_t::kRequest;

  static std::string Message(int id, std::string_view text) {
    constexpr std::string_view kOneQuestion = "\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00"sv;
    constexpr std::string_view kEndTypeAndClass = "\x00\x00\x01\x00\x01"sv;
    const std::string label = absl::StrCat(id, "-", text);
    return absl::StrCat(BigEndian(id, 2), kOneQuestion, BigEndian(label.size(), 1), label,
                        kEndTypeAndClass);
  }
  static std::string Describe(const Frame& frame) { return absl::StrCat(frame.header.txid); }
};

//-----------------------------------------------------------------------------
// Streams
//-----------------------------------------------------------------------------

struct Event {
  size_t pos;
  uint64_t timestamp;
  std::string data;
  traffic_direction_t direction = kEgress;
};

using Events = std::vector<Event>;

struct Stream {
  Events events;
  // The number of events up to the end of each message at which an event ends too.
  std::vector<size_t> message_ends = {0};
};

std::unique_ptr<SocketDataEvent> ToDataEvent(const Event& event, traffic_protocol_t protocol) {
  auto data_event = std::make_unique<SocketDataEvent>();
  data_event->attr.direction = event.direction;
  data_event->attr.protocol = protocol;
  data_event->attr.role = kRoleClient;
  data_event->attr.pos = event.pos;
  data_event->attr.timestamp_ns = event.timestamp;
  data_event->attr.msg_size = event.data.size();
  data_event->attr.msg_buf_size = event.data.size();
  data_event->msg = event.data;
  return data_event;
}

size_t Uniform(Rng* rng, size_t min, size_t max) {
  return std::uniform_int_distribution<size_t>(min, max)(*rng);
}

bool Chance(Rng* rng, double p) { return std::bernoulli_distribution(p)(*rng); }

template <typename TProtocol>
Stream RandomStream(Rng* rng) {
  constexpr bool kDatagrams = TProtocol::kProtocol == kProtocolDNS;
  constexpr std::string_view kChars = "abcdefghijklmnopqrstuvwxyz0123456789 $*+-:/";
  Stream stream;
  // A stream that is traced from its beginning can still start at a later position: the bytes of a
  // TLS handshake count.
  size_t pos = Chance(rng, 0.5) ? 0 : Uniform(rng, 1, 3000);

  const int num_messages = Uniform(rng, 1, 8);
  std::string data;
  auto add_event = [&](size_t size) {
    stream.events.push_back({pos, 1000 + 10 * stream.events.size(), data.substr(0, size)});
    pos += size;
    data.erase(0, size);
  };
  for (int id = 0; id < num_messages; ++id) {
    std::string text;
    for (size_t size = Uniform(rng, 0, 60); text.size() < size;) {
      text.push_back(kChars[Uniform(rng, 0, kChars.size() - 1)]);
    }
    data.append(TProtocol::Message(id, text));
    const bool ends_with_event = kDatagrams || id == num_messages - 1 || Chance(rng, 0.6);
    while (!kDatagrams && data.size() > 1 && Chance(rng, 0.6)) {
      add_event(Uniform(rng, 1, data.size() - 1));
    }
    if (ends_with_event) {
      add_event(data.size());
      stream.message_ends.push_back(stream.events.size());
    }
  }
  return stream;
}

// Assigns events to iterations. An iteration reads one perf buffer after the other, and gets what
// was submitted to each until then. The next iteration begins when all of them were read.
std::vector<Events> RandomIterations(const Events& events, bool cpus_differ, Rng* rng) {
  const size_t num_cpus = Uniform(rng, 1, 4);
  std::vector<size_t> cpus;
  size_t cpu = 0;
  for (size_t i = 0; i < events.size(); ++i) {
    cpu = Chance(rng, 0.4) ? Uniform(rng, 0, num_cpus - 1) : cpu;
    cpus.push_back(cpu);
  }

  std::vector<bool> read(events.size());
  std::vector<Events> iterations;
  for (size_t begin = 0, end = 0; begin < events.size(); begin = end) {
    iterations.emplace_back();
    begin = Uniform(rng, begin, events.size());
    end = begin;
    for (size_t c = 0; c < num_cpus; ++c) {
      const size_t until = begin + (cpus_differ ? Uniform(rng, 0, 8) : 0);
      end = std::max(end, until);
      for (size_t i = 0; i < std::min(until, events.size()); ++i) {
        if (cpus[i] == c && !read[i]) {
          read[i] = true;
          iterations.back().push_back(events[i]);
        }
      }
    }
    if (end == begin) {
      ++end;
    }
  }
  iterations.emplace_back();
  for (size_t i = 0; i < events.size(); ++i) {
    if (!read[i]) {
      iterations.back().push_back(events[i]);
    }
  }
  return iterations;
}

Events LoseSome(const Events& events, Rng* rng) {
  Events kept;
  std::copy_if(events.begin(), events.end(), std::back_inserter(kept),
               [&](const Event&) { return !Chance(rng, 0.15); });
  return kept;
}

//-----------------------------------------------------------------------------
// Runs
//-----------------------------------------------------------------------------

struct Result {
  std::vector<std::string> frames;
  // How many frames there were after each iteration.
  std::vector<size_t> num_frames;
  int valid_frames;
  int invalid_frames;
  int gaps;
  double lost_bytes;
};

template <typename TProtocol>
Result Run(const std::vector<Events>& iterations, size_t allow_before_gap_size,
           size_t retention_size = kRetentionSize) {
  using Key = typename TProtocol::Key;
  using Frame = typename TProtocol::Frame;

  auto& lost_bytes =
      SocketTracerMetrics::GetProtocolMetrics(TProtocol::kProtocol, kSSLNone).data_loss_bytes;
  const double lost_bytes_before = lost_bytes.Value();

  typename TProtocol::State state{};
  DataStream stream(kSpikeSize, kMaxGapSize, allow_before_gap_size);
  stream.set_protocol(TProtocol::kProtocol);
  Result result;
  auto iterate = [&](const Events& events) {
    for (const Event& event : events) {
      stream.AddData(ToDataEvent(event, TProtocol::kProtocol));
    }
    stream.ProcessBytesToFrames<Key, Frame>(TProtocol::kType, &state);
    stream.CleanupEvents(retention_size, std::chrono::steady_clock::time_point::min());
    size_t num_frames = 0;
    for (const auto& [key, frames] : stream.Frames<Key, Frame>()) {
      num_frames += frames.size();
    }
    result.num_frames.push_back(num_frames);
  };
  for (const Events& events : iterations) {
    iterate(events);
  }
  // What is kept for one more iteration is dropped now, and what was dropped before is counted.
  iterate({});
  iterate({});

  for (const auto& [key, frames] : stream.Frames<Key, Frame>()) {
    for (const Frame& frame : frames) {
      result.frames.push_back(
          absl::StrCat(key, " ", frame.timestamp_ns, " ", TProtocol::Describe(frame)));
    }
  }
  std::sort(result.frames.begin(), result.frames.end());
  result.valid_frames = stream.stat_valid_frames();
  result.invalid_frames = stream.stat_invalid_frames();
  result.gaps = stream.stat_raw_data_gaps();
  result.lost_bytes = lost_bytes.Value() - lost_bytes_before;
  return result;
}

// Whether the parser takes nothing of the events, which follow one another.
template <typename TProtocol>
bool TakesNothing(const Events& events) {
  std::string data;
  for (const Event& event : events) {
    data.append(event.data);
  }
  typename TProtocol::State state{};
  absl::flat_hash_map<typename TProtocol::Key, std::deque<typename TProtocol::Frame>> frames;
  return protocols::ParseFramesLoop(TProtocol::kType, data, &frames, &state).end_position == 0;
}

std::string DebugString(const std::vector<Events>& iterations) {
  std::string out;
  for (const Events& events : iterations) {
    absl::StrAppend(&out, "iteration\n");
    for (const Event& event : events) {
      absl::StrAppend(&out, event.direction == kEgress ? "  > " : "  < ", event.pos, " ",
                      event.timestamp, " ", absl::CEscape(event.data), "\n");
    }
  }
  return out;
}

//-----------------------------------------------------------------------------
// Tests
//-----------------------------------------------------------------------------

template <typename TProtocol>
class LateEventsTest : public ::testing::Test {};

// Late events are ignored for PostgreSQL, and a DNS message is parsed as soon as it arrives.
using ProtocolsWithLateEvents =
    ::testing::Types<HTTPRequests, HTTPResponses, RedisRequests, MySQLRequests, CQLRequests,
                     NATSRequests, MuxResponses, AMQPRequests, MongoDBRequests, KafkaRequests,
                     TLSRecords>;
TYPED_TEST_SUITE(LateEventsTest, ProtocolsWithLateEvents);

template <typename TProtocol>
class NoLateEventsTest : public ::testing::Test {};

using AllProtocols =
    ::testing::Types<HTTPRequests, HTTPResponses, RedisRequests, MySQLRequests, PGSQLRequests,
                     CQLRequests, NATSRequests, MuxResponses, AMQPRequests, MongoDBRequests,
                     KafkaRequests, TLSRecords, DNSRequests>;
TYPED_TEST_SUITE(NoLateEventsTest, AllProtocols);

constexpr int kNumStreams = 10000;

// If nothing behind late events was parsed yet, then the frames are the same, with the same times,
// as if the events had been in time.
TYPED_TEST(LateEventsTest, AreParsedLikeEventsInTime) {
  int num_checked = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    Rng rng(seed);
    const Stream stream = RandomStream<TypeParam>(&rng);
    const Events& events = stream.events;
    if (events.size() < 2) {
      continue;
    }

    // The first iteration gets whole messages, or nothing, and then events behind a gap.
    const size_t gap_begin = stream.message_ends[Uniform(&rng, 0, stream.message_ends.size() - 1)];
    if (gap_begin + 1 >= events.size()) {
      continue;
    }
    const size_t gap_end = Uniform(&rng, gap_begin + 1, events.size() - 1);
    const size_t end = Uniform(&rng, gap_end + 1, events.size());
    const Events early(events.begin() + gap_end, events.begin() + end);
    if (!TakesNothing<TypeParam>(early)) {
      continue;
    }

    const Events first(events.begin(), events.begin() + gap_begin);
    Events late(events.begin() + gap_begin, events.begin() + gap_end);
    Events rest(events.begin() + end, events.end());
    if (Chance(&rng, 0.3)) {
      late = LoseSome(late, &rng);
      rest = LoseSome(rest, &rng);
    }
    if (late.empty()) {
      continue;
    }

    std::vector<Events> iterations = {first, late};
    iterations[0].insert(iterations[0].end(), early.begin(), early.end());
    Events in_time = first;
    for (const Events& part : {late, early}) {
      in_time.insert(in_time.end(), part.begin(), part.end());
    }
    std::vector<Events> iterations_in_time = {in_time};
    switch (Uniform(&rng, 0, 2)) {
      case 0:
        iterations[1].insert(iterations[1].begin(), rest.begin(), rest.end());
        iterations_in_time[0].insert(iterations_in_time[0].end(), rest.begin(), rest.end());
        break;
      case 1:
        iterations[1].insert(iterations[1].end(), rest.begin(), rest.end());
        iterations_in_time[0].insert(iterations_in_time[0].end(), rest.begin(), rest.end());
        break;
      default:
        iterations.push_back(rest);
        iterations_in_time.push_back(rest);
        break;
    }

    ASSERT_EQ(Run<TypeParam>(iterations, kAllowBeforeGapSize).frames,
              Run<TypeParam>(iterations_in_time, kAllowBeforeGapSize).frames)
        << "seed " << seed << "\n"
        << DebugString(iterations);
    ++num_checked;
  }
  EXPECT_GT(num_checked, kNumStreams / 100);
}

// However the reads of the perf buffers fall together with the events: no message is missing that
// was there when late events were ignored, and there are more messages overall.
TYPED_TEST(LateEventsTest, NeverCostAMessage) {
  size_t num_frames = 0;
  size_t num_frames_if_ignored = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    Rng rng(seed);
    const Stream stream = RandomStream<TypeParam>(&rng);
    const std::vector<Events> iterations = RandomIterations(stream.events, true, &rng);

    const std::vector<std::string> sent = Run<TypeParam>({stream.events}, 0).frames;
    auto messages = [&](size_t allow_before_gap_size) {
      std::multiset<std::string> messages;
      for (const std::string& frame : Run<TypeParam>(iterations, allow_before_gap_size).frames) {
        // Bytes from the middle of a message can look like a frame.
        if (std::find(sent.begin(), sent.end(), frame) != sent.end()) {
          messages.insert(frame);
        }
      }
      return messages;
    };
    const std::multiset<std::string> found = messages(kAllowBeforeGapSize);
    const std::multiset<std::string> found_if_ignored = messages(0);
    ASSERT_TRUE(
        std::includes(found.begin(), found.end(), found_if_ignored.begin(), found_if_ignored.end()))
        << "seed " << seed << "\n"
        << DebugString(iterations);
    ASSERT_LE(found.size(), sent.size()) << "seed " << seed << "\n" << DebugString(iterations);
    num_frames += found.size();
    num_frames_if_ignored += found_if_ignored.size();
  }
  EXPECT_GT(num_frames, num_frames_if_ignored);
}

// Without late events, everything is as if they were ignored, also if events are lost.
TYPED_TEST(NoLateEventsTest, ChangesNothing) {
  size_t num_frames = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    Rng rng(seed);
    const Events events = LoseSome(RandomStream<TypeParam>(&rng).events, &rng);
    const std::vector<Events> iterations = RandomIterations(events, false, &rng);
    const size_t retention_size = Chance(&rng, 0.3) ? Uniform(&rng, 1, 100) : kRetentionSize;

    const Result result = Run<TypeParam>(iterations, kAllowBeforeGapSize, retention_size);
    const Result expected = Run<TypeParam>(iterations, 0, retention_size);
    const std::string info = absl::StrCat("seed ", seed, "\n", DebugString(iterations));
    ASSERT_EQ(result.frames, expected.frames) << info;
    ASSERT_EQ(result.num_frames, expected.num_frames) << info;
    ASSERT_EQ(result.valid_frames, expected.valid_frames) << info;
    ASSERT_EQ(result.invalid_frames, expected.invalid_frames) << info;
    ASSERT_EQ(result.gaps, expected.gaps) << info;
    ASSERT_EQ(result.lost_bytes, expected.lost_bytes) << info;
    num_frames += result.frames.size();
  }
  EXPECT_GT(num_frames, kNumStreams);
}

//-----------------------------------------------------------------------------
// Connections
//-----------------------------------------------------------------------------

// Each has requests and responses with a tag that tells which of them belong together.

struct HTTPExchange {
  using Traits = protocols::http::ProtocolTraits;
  static constexpr traffic_protocol_t kProtocol = kProtocolHTTP;

  static std::string Request(std::string_view tag, std::string_view text) {
    return absl::Substitute("GET /$0 HTTP/1.1\r\nHost: pixie\r\nX-Text: $1\r\n\r\n", tag, text);
  }
  static std::string Response(std::string_view tag, std::string_view text) {
    return absl::Substitute("HTTP/1.1 200 OK\r\nX-Tag: $0\r\nContent-Length: $1\r\n\r\n$2", tag,
                            text.size(), text);
  }
};

struct RedisExchange {
  using Traits = protocols::redis::ProtocolTraits;
  static constexpr traffic_protocol_t kProtocol = kProtocolRedis;

  static std::string Request(std::string_view tag, std::string_view text) {
    return absl::StrCat("*2\r\n$4\r\nECHO\r\n", Response(tag, text));
  }
  static std::string Response(std::string_view tag, std::string_view text) {
    return absl::StrCat("$", tag.size() + text.size(), "\r\n", tag, text, "\r\n");
  }
};

struct MySQLExchange {
  using Traits = protocols::mysql::ProtocolTraits;
  static constexpr traffic_protocol_t kProtocol = kProtocolMySQL;

  static std::string Packet(char sequence_id, std::string_view msg) {
    std::string header = {static_cast<char>(msg.size()), 0, 0, sequence_id};
    return absl::StrCat(header, msg);
  }
  static std::string Request(std::string_view tag, std::string_view text) {
    return Packet(0, absl::StrCat("\x03", "SELECT ", tag, text));
  }
  static std::string Response(std::string_view tag, std::string_view text) {
    return Packet(1, absl::StrCat("\xff\x28\x04", "#42000", tag, text));
  }
};

struct AMQPExchange {
  using Traits = protocols::amqp::ProtocolTraits;
  static constexpr traffic_protocol_t kProtocol = kProtocolAMQP;

  static std::string Method(std::string_view method, std::string_view arguments) {
    constexpr std::string_view kMethodOnChannel1 = "\x01\x00\x01"sv;
    constexpr std::string_view kEnd = "\xce"sv;
    return absl::StrCat(kMethodOnChannel1, BigEndian(method.size() + arguments.size(), 4), method,
                        arguments, kEnd);
  }
  static std::string Request(std::string_view tag, std::string_view text) {
    constexpr std::string_view kQueueDeclare = "\x00\x32\x00\x0a\x00\x00"sv;
    constexpr std::string_view kNoFlagsNoArguments = "\x00\x00\x00\x00\x00"sv;
    return Method(kQueueDeclare, absl::StrCat(BigEndian(tag.size() + text.size(), 1), tag, text,
                                              kNoFlagsNoArguments));
  }
  static std::string Response(std::string_view tag, std::string_view text) {
    constexpr std::string_view kQueueDeclareOk = "\x00\x32\x00\x0b"sv;
    constexpr std::string_view kNoMessagesNoConsumers = "\x00\x00\x00\x00\x00\x00\x00\x00"sv;
    return Method(kQueueDeclareOk, absl::StrCat(BigEndian(tag.size() + text.size(), 1), tag, text,
                                                kNoMessagesNoConsumers));
  }
};

struct PGSQLExchange {
  using Traits = protocols::pgsql::ProtocolTraits;
  static constexpr traffic_protocol_t kProtocol = kProtocolPGSQL;

  static std::string Message(std::string_view type, std::string_view payload) {
    return absl::StrCat(type, BigEndian(payload.size() + 4, 4), payload);
  }
  static std::string Request(std::string_view tag, std::string_view text) {
    return Message("Q", absl::StrCat("SELECT ", tag, text, "\0"sv));
  }
  static std::string Response(std::string_view tag, std::string_view text) {
    return absl::StrCat(Message("C", absl::StrCat("SELECT ", tag, text, "\0"sv)),
                        Message("Z", "I"));
  }
};

// A connection on which each request is sent after the response to the one before it.
template <typename TExchange>
Events RandomConnection(Rng* rng) {
  Events events;
  size_t sent = 0;
  size_t received = 0;
  auto add_events = [&](std::string data, traffic_direction_t direction, size_t* pos) {
    while (!data.empty()) {
      const size_t size =
          data.size() > 1 && Chance(rng, 0.3) ? Uniform(rng, 1, data.size() - 1) : data.size();
      events.push_back({*pos, 1000 + 10 * events.size(), data.substr(0, size), direction});
      *pos += size;
      data.erase(0, size);
    }
  };
  const int num_exchanges = Uniform(rng, 2, 12);
  for (int id = 0; id < num_exchanges; ++id) {
    const std::string tag = absl::StrCat("<", id, ">");
    const std::string text(Uniform(rng, 0, 40), 'x');
    add_events(TExchange::Request(tag, text), kEgress, &sent);
    add_events(TExchange::Response(tag, text), kIngress, &received);
  }
  return events;
}

std::string TagOf(std::string_view message) {
  const size_t begin = message.find('<');
  return begin == std::string_view::npos
             ? ""
             : std::string(message.substr(begin, message.find('>', begin) - begin + 1));
}

struct Pairs {
  std::set<std::string> right;
  size_t num_wrong = 0;
};

template <typename TExchange>
Pairs RunConnection(const std::vector<Events>& iterations, uint32_t allow_before_gap_size) {
  PX_SET_FOR_SCOPE(FLAGS_datastream_buffer_allow_before_gap_size, allow_before_gap_size);
  constexpr auto kNoExpiry = std::chrono::steady_clock::time_point::min();
  using Traits = typename TExchange::Traits;

  Pairs pairs;
  ConnTracker tracker;
  for (const Events& events : iterations) {
    for (const Event& event : events) {
      tracker.AddDataEvent(ToDataEvent(event, TExchange::kProtocol));
    }
    if (tracker.role() == kRoleUnknown) {
      // No event has arrived yet.
      continue;
    }
    for (const auto& record : tracker.ProcessToRecords<Traits>()) {
      const std::string tag = TagOf(record.req.ToString());
      if (!tag.empty() && tag == TagOf(record.resp.ToString())) {
        pairs.right.insert(tag);
      } else {
        ++pairs.num_wrong;
      }
    }
    tracker.Cleanup<Traits>(kRetentionSize, kRetentionSize, kNoExpiry, kNoExpiry);
    tracker.IterationPostTick();
  }
  return pairs;
}

// The events of a connection as they arrive, some of them late and some of them lost.
template <typename TExchange>
std::vector<Events> RandomConnectionIterations(int seed) {
  Rng rng(seed);
  Events events = RandomConnection<TExchange>(&rng);
  if (Chance(&rng, 0.2)) {
    events = LoseSome(events, &rng);
  }
  return RandomIterations(events, true, &rng);
}

template <typename TExchange>
class LateEventsOfConnectionTest : public ::testing::Test {};

using Exchanges = ::testing::Types<HTTPExchange, RedisExchange, MySQLExchange, AMQPExchange>;
TYPED_TEST_SUITE(LateEventsOfConnectionTest, Exchanges);

// More requests get their responses than when late events were ignored, and requests do not get the
// response to another one more often.
TYPED_TEST(LateEventsOfConnectionTest, DoNotMixUpResponses) {
  size_t num_right = 0;
  size_t num_right_if_ignored = 0;
  size_t num_wrong = 0;
  size_t num_wrong_if_ignored = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    const std::vector<Events> iterations = RandomConnectionIterations<TypeParam>(seed);
    const Pairs pairs = RunConnection<TypeParam>(iterations, kAllowBeforeGapSize);
    const Pairs if_ignored = RunConnection<TypeParam>(iterations, 0);
    num_right += pairs.right.size();
    num_right_if_ignored += if_ignored.right.size();
    num_wrong += pairs.num_wrong;
    num_wrong_if_ignored += if_ignored.num_wrong;
  }
  LOG(INFO) << absl::Substitute(
      "right pairs: $0, if late events are ignored: $1; wrong pairs: $2, if ignored: $3", num_right,
      num_right_if_ignored, num_wrong, num_wrong_if_ignored);
  EXPECT_GT(num_right, num_right_if_ignored);
  EXPECT_LE(num_wrong, num_wrong_if_ignored);
}

TEST(LatePGSQLEventsTest, AreIgnored) {
  size_t num_right = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    const std::vector<Events> iterations = RandomConnectionIterations<PGSQLExchange>(seed);
    const Pairs pairs = RunConnection<PGSQLExchange>(iterations, kAllowBeforeGapSize);
    const Pairs if_ignored = RunConnection<PGSQLExchange>(iterations, 0);
    ASSERT_EQ(pairs.right, if_ignored.right) << "seed " << seed << "\n" << DebugString(iterations);
    ASSERT_EQ(pairs.num_wrong, if_ignored.num_wrong) << "seed " << seed << "\n"
                                                     << DebugString(iterations);
    num_right += pairs.right.size();
  }
  EXPECT_GT(num_right, kNumStreams);
}

//-----------------------------------------------------------------------------
// Examples
//-----------------------------------------------------------------------------

std::vector<std::string> RequestPaths(const std::vector<Events>& iterations) {
  std::vector<std::string> paths;
  protocols::http::StateWrapper state{};
  DataStream stream;
  stream.set_protocol(kProtocolHTTP);
  for (const Events& events : iterations) {
    for (const Event& event : events) {
      stream.AddData(ToDataEvent(event, kProtocolHTTP));
    }
    stream.ProcessBytesToFrames<protocols::http::stream_id_t, protocols::http::Message>(
        message_type_t::kRequest, &state);
  }
  for (const auto& frame :
       stream.Frames<protocols::http::stream_id_t, protocols::http::Message>()[0]) {
    paths.push_back(frame.req_path);
  }
  return paths;
}

TEST(LateHTTPEventsTest, FillTheGapBeforeDataThatWaits) {
  const Event a1 = {0, 1, "GET /a HTTP/1.1\r\n"};
  const Event a2 = {17, 2, "Host: pixie\r\n\r\n"};
  const Event b1 = {32, 3, "GET /b HTTP/1.1\r\n"};
  const Event b2 = {49, 4, "Host: pixie\r\n\r\n"};

  // The end of a request is not valid by itself.
  EXPECT_THAT(RequestPaths({{a2}, {a1}, {b1, b2}}), ElementsAre("/a", "/b"));
  // The beginning of a request waits for the rest of it.
  EXPECT_THAT(RequestPaths({{b1}, {a1, a2}, {b2}}), ElementsAre("/a", "/b"));
  EXPECT_THAT(RequestPaths({{b1}, {}, {}, {a1, a2}, {b2}}), ElementsAre("/a", "/b"));
  EXPECT_THAT(RequestPaths({{a2, b1}, {a1, b2}}), ElementsAre("/a", "/b"));
}

TEST(LateHTTPEventsTest, AreIgnoredBehindWhatWasConsumedOrDropped) {
  const Event a1 = {0, 1, "GET /a HTTP/1.1\r\n"};
  const Event a2 = {17, 2, "Host: pixie\r\n\r\n"};
  const Event b = {32, 3, "GET /b HTTP/1.1\r\nHost: pixie\r\n\r\n"};
  const Event c1 = {64, 4, "GET /c HTTP/1.1\r\n"};
  const Event c2 = {81, 5, "Host: pixie\r\n\r\n"};

  // The later request was already parsed.
  EXPECT_THAT(RequestPaths({{b}, {a1, a2}, {c1, c2}}), ElementsAre("/b", "/c"));
  // The beginning of the request was dropped at the gap.
  EXPECT_THAT(RequestPaths({{a1, c1}, {a2, b}, {c2}}), ElementsAre("/c"));
  // Data that cannot be parsed is kept for one iteration only.
  EXPECT_THAT(RequestPaths({{a2}, {}, {a1}, {b}}), ElementsAre("/b"));
}

TEST(LateHTTPEventsTest, KeepDataThatCannotBeParsedOnlyBehindAGap) {
  for (const bool behind_gap : {false, true}) {
    protocols::http::StateWrapper state{};
    DataStream stream;
    stream.set_protocol(kProtocolHTTP);
    const size_t pos = behind_gap ? 10 : 0;
    auto process = [&] {
      stream.ProcessBytesToFrames<protocols::http::stream_id_t, protocols::http::Message>(
          message_type_t::kRequest, &state);
    };
    stream.AddData(ToDataEvent({pos, 1, "not a request\r\n\r\n"}, kProtocolHTTP));
    process();
    EXPECT_EQ(stream.data_buffer().empty(), !behind_gap);
    process();
    EXPECT_TRUE(stream.data_buffer().empty());
  }
}

}  // namespace stirling
}  // namespace px
