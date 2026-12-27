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

#include "src/stirling/source_connectors/socket_tracer/protocols/common/data_stream_buffer.h"

#include <algorithm>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "src/common/testing/testing.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/common/always_contiguous_data_stream_buffer_impl.h"

namespace px {
namespace stirling {
namespace protocols {

class DataStreamBufferTest : public ::testing::TestWithParam<bool> {
 protected:
  void SetUp() override {
    old_flag_val_ = FLAGS_stirling_data_stream_buffer_always_contiguous_buffer;
    FLAGS_stirling_data_stream_buffer_always_contiguous_buffer = GetParam();
  }
  void TearDown() override {
    FLAGS_stirling_data_stream_buffer_always_contiguous_buffer = old_flag_val_;
  }

 private:
  bool old_flag_val_;
};

TEST_P(DataStreamBufferTest, AddAndGet) {
  DataStreamBuffer stream_buffer(15, 15, 15);

  // Initially everything should be empty.
  EXPECT_EQ(stream_buffer.Head(), "");

  // Add a basic event.
  stream_buffer.Add(0, "0123", 0);
  EXPECT_EQ(stream_buffer.Head(), "0123");

  // Add an adjacent event.
  stream_buffer.Add(4, "45", 4);
  EXPECT_EQ(stream_buffer.Head(), "012345");

  // Add an event with a gap
  stream_buffer.Add(8, "89", 8);
  EXPECT_EQ(stream_buffer.Head(), "012345");

  // Fill in the gap with an out-of-order event.
  stream_buffer.Add(6, "67", 6);
  EXPECT_EQ(stream_buffer.Head(), "0123456789");

  // Fill the buffer.
  stream_buffer.Add(10, "abcde", 10);
  EXPECT_EQ(stream_buffer.Head(), "0123456789abcde");

  // Cause the buffer to expand such that data should expire.
  stream_buffer.Add(15, "fghij", 15);
  // Jump ahead, leaving a gap.
  stream_buffer.Add(28, "st", 28);
  stream_buffer.Add(26, "qr", 26);
  EXPECT_EQ(stream_buffer.Head(), "fghij");

  // Fill in the gap.
  stream_buffer.Add(22, "mn", 22);
  stream_buffer.Add(20, "kl", 20);
  stream_buffer.Add(24, "op", 24);
  EXPECT_EQ(stream_buffer.Head(), "fghijklmnopqrst");

  // Remove some of the head.
  stream_buffer.RemovePrefix(5);
  EXPECT_EQ(stream_buffer.Head(), "klmnopqrst");

  // Jump ahead such that everything should expire.
  stream_buffer.Add(100, "0123456789", 100);
  stream_buffer.Trim();
  EXPECT_EQ(stream_buffer.Head(), "0123456789");

  // Add something larger than the capacity. Head should get truncated.
  stream_buffer.Add(120, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 120);
  EXPECT_EQ(stream_buffer.Head(), "LMNOPQRSTUVWXYZ");

  // Add something way in the past. Should be ignored.
  stream_buffer.Add(50, "oldie", 50);
  EXPECT_EQ(stream_buffer.Head(), "LMNOPQRSTUVWXYZ");
}

TEST_P(DataStreamBufferTest, RemovePrefixAndTrim) {
  DataStreamBuffer stream_buffer(15, 15, 15);

  // Add some events with a gap.
  stream_buffer.Add(0, "0123", 0);
  stream_buffer.Add(10, "abcd", 10);
  EXPECT_EQ(stream_buffer.Head(), "0123");

  // Remove part of the first event.
  stream_buffer.RemovePrefix(2);
  EXPECT_EQ(stream_buffer.Head(), "23");

  // Remove more of the first event.
  stream_buffer.RemovePrefix(1);
  EXPECT_EQ(stream_buffer.Head(), "3");

  // Remove more of the first event.
  stream_buffer.RemovePrefix(1);

  // Head should have a gap, trim it.
  stream_buffer.Trim();
  EXPECT_EQ(stream_buffer.Head(), "abcd");

  // Another trim shouldn't impact anything.
  stream_buffer.Trim();
  EXPECT_EQ(stream_buffer.Head(), "abcd");

  // Removing negative amount should do nothing in production.
  // In debug mode, it should die.
  EXPECT_DEBUG_DEATH(stream_buffer.RemovePrefix(-1), "");
  EXPECT_EQ(stream_buffer.Head(), "abcd");
}

TEST_P(DataStreamBufferTest, Timestamp) {
  DataStreamBuffer stream_buffer(15, 15, 15);

  EXPECT_NOT_OK(stream_buffer.GetTimestamp(0));
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(20));

  stream_buffer.Add(0, "0123", 0);
  stream_buffer.Add(4, "4567", 4);
  stream_buffer.RemovePrefix(1);

  EXPECT_EQ(stream_buffer.Head(), "1234567");

  EXPECT_NOT_OK(stream_buffer.GetTimestamp(0));
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(1), 0);
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(3), 0);
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(4), 4);
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(7), 4);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(8));

  // Same timestamp as previous timestamp
  stream_buffer.Add(8, "89", 4);
  EXPECT_EQ(stream_buffer.Head(), "123456789");
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(8), 4);

  // Test automatic adjustment of non-monotonic timestamp
  stream_buffer.Add(10, "ab", 3);  // timestamp is 3, which is less than previous timestamp 4
  EXPECT_EQ(stream_buffer.Head(), "123456789ab");
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(10),
                   5);  // timestamp is adjusted to previous timestamp + 1
}

TEST_P(DataStreamBufferTest, TimestampWithGap) {
  DataStreamBuffer stream_buffer(15, 15, 15);

  stream_buffer.Add(0, "0123", 0);
  stream_buffer.Add(10, "abcd", 10);
  EXPECT_EQ(stream_buffer.Head(), "0123");
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(0), 0);
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(3), 0);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(4));
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(9));

  stream_buffer.RemovePrefix(2);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(0));
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(2), 0);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(9));

  stream_buffer.RemovePrefix(2);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(0));
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(9));

  stream_buffer.Trim();
  EXPECT_EQ(stream_buffer.Head(), "abcd");
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(10), 10);
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(13), 10);

  stream_buffer.RemovePrefix(2);
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(0));
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(5));
  EXPECT_NOT_OK(stream_buffer.GetTimestamp(10));
  EXPECT_OK_AND_EQ(stream_buffer.GetTimestamp(13), 10);
}

TEST_P(DataStreamBufferTest, SizeAndGetPos) {
  DataStreamBuffer stream_buffer(15, 15, 15);

  // Start off empty.
  EXPECT_EQ(stream_buffer.position(), 0);
  EXPECT_EQ(stream_buffer.size(), 0);
  EXPECT_TRUE(stream_buffer.empty());

  // Add basic event.
  stream_buffer.Add(0, "0123", 0);
  EXPECT_EQ(stream_buffer.position(), 0);
  EXPECT_EQ(stream_buffer.size(), 4);
  EXPECT_FALSE(stream_buffer.empty());

  // Add event with a gap.
  stream_buffer.Add(8, "89", 8);
  EXPECT_EQ(stream_buffer.position(), 0);
  // size() is different between the two current implementations (the new impl does not
  // include the gap in size, the old one does).
  // TODO(james): remove one of the two checks when we settle on an implementation.
  if (FLAGS_stirling_data_stream_buffer_always_contiguous_buffer) {
    EXPECT_EQ(stream_buffer.size(), 10);
  } else {
    EXPECT_EQ(stream_buffer.size(), 6);
  }
  EXPECT_FALSE(stream_buffer.empty());

  EXPECT_EQ(stream_buffer.Head(), "0123");
  // Add event that causes events to expire.
  stream_buffer.Add(20, "abcdefghijklmno", 20);
  EXPECT_EQ(stream_buffer.Head(), "abcdefghijklmno");
  EXPECT_EQ(stream_buffer.position(), 20);
  EXPECT_EQ(stream_buffer.size(), 15);
  EXPECT_FALSE(stream_buffer.empty());

  // Remove prefix should shrink size.
  stream_buffer.RemovePrefix(1);
  EXPECT_EQ(stream_buffer.position(), 21);
  EXPECT_EQ(stream_buffer.size(), 14);
  EXPECT_FALSE(stream_buffer.empty());

  // Can even shrink to zero.
  stream_buffer.RemovePrefix(14);
  EXPECT_EQ(stream_buffer.size(), 0);
  EXPECT_TRUE(stream_buffer.empty());

  // Add something larger than the capacity.
  stream_buffer.Add(105, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 105);
  EXPECT_EQ(stream_buffer.size(), 15);
  EXPECT_FALSE(stream_buffer.empty());
}

TEST_P(DataStreamBufferTest, LargeGap) {
  const size_t kMaxGapSize = 32;
  const size_t kAllowBeforeGapSize = 8;
  DataStreamBuffer stream_buffer(128, kMaxGapSize, kAllowBeforeGapSize);

  // Add basic event.
  stream_buffer.Add(0, "0123", 0);
  EXPECT_EQ(stream_buffer.position(), 0);
  EXPECT_EQ(stream_buffer.size(), 4);
  EXPECT_FALSE(stream_buffer.empty());

  // Add event with gap less than max_gap_size.
  stream_buffer.Add(32, "4567", 10);
  EXPECT_EQ(stream_buffer.Head(), "0123");

  // Add event with gap larger than max_gap_size.
  stream_buffer.Add(100, "abcd", 20);

  // These tests only apply to the old implementation, the new implementation will keep all of this
  // data in its buffer, since it doesn't allocate gaps.
  // TODO(james): remove when we settle on an implementation.
  if (FLAGS_stirling_data_stream_buffer_always_contiguous_buffer) {
    EXPECT_EQ(stream_buffer.size(), 4 + kAllowBeforeGapSize);

    // Add event more than allow_before_gap_size before the last event. This event should not be
    // added to the buffer.
    stream_buffer.Add(100 - kMaxGapSize, "test", 18);
    EXPECT_EQ(stream_buffer.size(), 4 + kAllowBeforeGapSize);

    // Add event before the gap event but not more than allow_before_gap_size before. This event
    // should be added to the buffer.
    stream_buffer.Add(100 - kAllowBeforeGapSize, "allow", 19);
    EXPECT_EQ(stream_buffer.Head(), "allow");
  }
}

TEST(OpenGapTest, TakesLateDataUntilDataBehindItIsRemoved) {
  AlwaysContiguousDataStreamBufferImpl buffer(64, 64, 16);
  EXPECT_FALSE(buffer.HasOpenGap());

  buffer.Add(20, "klmn", 20);
  EXPECT_EQ(buffer.Head(), "");
  buffer.Trim();
  EXPECT_TRUE(buffer.HasOpenGap());
  EXPECT_EQ(buffer.Head(), "klmn");
  EXPECT_EQ(buffer.position(), 20);

  // Removing nothing does not close the gap.
  buffer.RemovePrefix(0);
  EXPECT_TRUE(buffer.HasOpenGap());

  buffer.Add(16, "gh", 16);
  EXPECT_EQ(buffer.position(), 16);
  EXPECT_EQ(buffer.size(), 8);
  EXPECT_EQ(buffer.Head(), "gh");
  buffer.Add(18, "ij", 18);
  EXPECT_EQ(buffer.Head(), "ghijklmn");
  EXPECT_OK_AND_EQ(buffer.GetTimestamp(16), 16);
  EXPECT_OK_AND_EQ(buffer.GetTimestamp(19), 18);
  EXPECT_OK_AND_EQ(buffer.GetTimestamp(20), 20);
  EXPECT_NOT_OK(buffer.GetTimestamp(15));

  buffer.RemovePrefix(1);
  EXPECT_FALSE(buffer.HasOpenGap());
  buffer.Add(14, "ef", 14);
  EXPECT_EQ(buffer.position(), 17);
  EXPECT_EQ(buffer.Head(), "hijklmn");
}

TEST(OpenGapTest, BeginsBehindWhatWasRemoved) {
  AlwaysContiguousDataStreamBufferImpl buffer(64, 64, 16);
  buffer.Add(0, "abcd", 0);
  buffer.Add(8, "ijkl", 8);
  buffer.RemovePrefix(4);
  buffer.Trim();

  // This overlaps with what was removed.
  buffer.Add(3, "de", 3);
  EXPECT_EQ(buffer.Head(), "ijkl");
  EXPECT_EQ(buffer.position(), 8);

  buffer.Add(4, "efgh", 4);
  EXPECT_EQ(buffer.Head(), "efghijkl");
}

TEST(OpenGapTest, CanBeClosed) {
  AlwaysContiguousDataStreamBufferImpl buffer(64, 64, 16);
  buffer.Add(8, "ijkl", 8);
  buffer.Trim();
  buffer.CloseGap();
  EXPECT_FALSE(buffer.HasOpenGap());
  buffer.Add(4, "efgh", 4);
  EXPECT_EQ(buffer.Head(), "ijkl");

  buffer.Reset();
  EXPECT_FALSE(buffer.HasOpenGap());
  buffer.Add(2, "cd", 2);
  buffer.Trim();
  EXPECT_TRUE(buffer.HasOpenGap());
}

TEST(OpenGapTest, IsNeverOpenIfNoLateDataIsAllowed) {
  AlwaysContiguousDataStreamBufferImpl buffer(64, 64, 0);
  buffer.Add(8, "ijkl", 8);
  buffer.Trim();
  EXPECT_FALSE(buffer.HasOpenGap());
  buffer.Add(4, "efgh", 4);
  EXPECT_EQ(buffer.Head(), "ijkl");
  EXPECT_EQ(buffer.position(), 8);
}

TEST(OpenGapTest, IsClosedByALargeGap) {
  constexpr size_t kMaxGapSize = 32;
  constexpr size_t kAllowBeforeGapSize = 16;
  AlwaysContiguousDataStreamBufferImpl buffer(256, kMaxGapSize, kAllowBeforeGapSize);
  buffer.Add(8, "ijkl", 8);
  buffer.Trim();
  EXPECT_TRUE(buffer.HasOpenGap());

  buffer.Add(100, "abcd", 100);
  EXPECT_FALSE(buffer.HasOpenGap());
  EXPECT_EQ(buffer.position(), 100 - kAllowBeforeGapSize);
  buffer.Add(80, "wxyz", 80);
  EXPECT_EQ(buffer.position(), 100 - kAllowBeforeGapSize);
  buffer.Add(96, "wxyz", 96);
  buffer.Trim();
  EXPECT_EQ(buffer.Head(), "wxyzabcd");
}

TEST(OpenGapTest, TakesNoMoreThanFits) {
  constexpr size_t kCapacity = 16;
  constexpr size_t kAllowBeforeGapSize = 8;
  for (size_t head_size = 1; head_size <= kCapacity; ++head_size) {
    for (size_t late_pos = 0; late_pos < 32; ++late_pos) {
      AlwaysContiguousDataStreamBufferImpl buffer(kCapacity, 64, kAllowBeforeGapSize);
      const std::string head(head_size, 'h');
      buffer.Add(32, "h", 32);
      buffer.Trim();
      buffer.Add(33, head.substr(1), 33);
      buffer.Add(late_pos, "l", late_pos);

      const size_t distance = 32 - late_pos;
      const bool fits = distance <= kAllowBeforeGapSize && head_size + distance <= kCapacity;
      EXPECT_EQ(buffer.position(), fits ? late_pos : 32) << head_size << " " << late_pos;
      EXPECT_EQ(buffer.size(), head_size + (fits ? distance : 0)) << head_size << " " << late_pos;
      EXPECT_EQ(buffer.Head(), !fits           ? head
                               : distance == 1 ? "l" + head
                                               : "l")
          << head_size << " " << late_pos;
    }
  }
}

// What the buffer should hold, byte by byte.
class ModelBuffer {
 public:
  explicit ModelBuffer(size_t allow_before_gap_size)
      : allow_before_gap_size_(allow_before_gap_size) {}

  void Add(size_t pos, std::string_view data, uint64_t timestamp) {
    if (pos < position_) {
      if (pos < gap_position_ || position_ - pos > allow_before_gap_size_) {
        return;
      }
      position_ = pos;
    }
    for (char c : data) {
      bytes_[pos++] = {c, timestamp};
    }
  }

  std::string Head() const {
    std::string head;
    for (auto iter = bytes_.find(position_ + head.size()); iter != bytes_.end();
         iter = bytes_.find(position_ + head.size())) {
      head.push_back(iter->second.first);
    }
    return head;
  }

  void RemovePrefix(size_t n) {
    bytes_.erase(bytes_.begin(), bytes_.lower_bound(position_ + n));
    position_ += n;
    if (n > 0) {
      gap_position_ = position_;
    }
  }

  void Trim() { position_ = bytes_.empty() ? position_ : bytes_.begin()->first; }
  void CloseGap() { gap_position_ = position_; }
  bool HasOpenGap() const { return gap_position_ < position_; }
  size_t position() const { return position_; }
  size_t size() const { return bytes_.empty() ? 0 : bytes_.rbegin()->first + 1 - position_; }
  const std::map<size_t, std::pair<char, uint64_t>>& bytes() const { return bytes_; }

 private:
  const size_t allow_before_gap_size_;
  size_t position_ = 0;
  size_t gap_position_ = 0;
  std::map<size_t, std::pair<char, uint64_t>> bytes_;
};

TEST(OpenGapTest, HoldsWhatTheModelHolds) {
  constexpr int kNumStreams = 5000;
  constexpr size_t kAllowBeforeGapSize = 20;
  constexpr uint64_t kNoTimestamp = std::numeric_limits<uint64_t>::max();
  int num_late = 0;
  for (int seed = 0; seed < kNumStreams; ++seed) {
    std::mt19937 rng(seed);
    auto uniform = [&](size_t min, size_t max) {
      return std::uniform_int_distribution<size_t>(min, max)(rng);
    };

    // The events of a stream, close to the order in which they were sent.
    std::vector<std::pair<size_t, std::string>> events;
    for (size_t pos = uniform(0, 30), i = 0; i < 30; ++i) {
      std::string data(uniform(1, 9), '\0');
      std::generate(data.begin(), data.end(), [&] { return uniform('a', 'z'); });
      events.emplace_back(pos, data);
      pos += data.size();
    }
    for (size_t i = 0; i < events.size(); ++i) {
      std::swap(events[i], events[uniform(i, std::min(i + 6, events.size() - 1))]);
    }

    AlwaysContiguousDataStreamBufferImpl buffer(4096, 4096, kAllowBeforeGapSize);
    ModelBuffer model(kAllowBeforeGapSize);
    for (const auto& [pos, data] : events) {
      if (uniform(0, 9) > 0) {
        const size_t position = model.position();
        buffer.Add(pos, data, pos);
        model.Add(pos, data, pos);
        num_late += model.position() < position;
      }
      switch (uniform(0, 7)) {
        case 0:
          buffer.Trim();
          model.Trim();
          break;
        case 1: {
          const size_t n = uniform(0, model.Head().size());
          buffer.RemovePrefix(n);
          model.RemovePrefix(n);
          break;
        }
        case 2:
          // What the parser does at a gap.
          buffer.RemovePrefix(model.Head().size());
          buffer.Trim();
          model.RemovePrefix(model.Head().size());
          model.Trim();
          break;
        case 3:
          if (uniform(0, 3) == 0) {
            buffer.CloseGap();
            model.CloseGap();
          }
          break;
        default:
          break;
      }

      ASSERT_EQ(buffer.Head(), model.Head()) << "seed " << seed << " pos " << pos;
      ASSERT_EQ(buffer.position(), model.position()) << "seed " << seed << " pos " << pos;
      ASSERT_EQ(buffer.size(), model.size()) << "seed " << seed << " pos " << pos;
      ASSERT_EQ(buffer.empty(), model.size() == 0) << "seed " << seed << " pos " << pos;
      ASSERT_EQ(buffer.HasOpenGap(), model.HasOpenGap()) << "seed " << seed << " pos " << pos;
      for (const auto& [byte_pos, byte] : model.bytes()) {
        ASSERT_EQ(buffer.GetTimestamp(byte_pos).ValueOr(kNoTimestamp), byte.second)
            << "seed " << seed << " pos " << byte_pos;
      }
    }
  }
  EXPECT_GT(num_late, kNumStreams / 10);
}

INSTANTIATE_TEST_SUITE_P(DataStreamBufferImplTest, DataStreamBufferTest,
                         ::testing::Values(true, false),
                         [](const ::testing::TestParamInfo<DataStreamBufferTest::ParamType>& info) {
                           if (info.param) {
                             return "AlwaysContiguousImpl";
                           } else {
                             return "LazyContiguousImpl";
                           }
                         });

}  // namespace protocols
}  // namespace stirling
}  // namespace px
