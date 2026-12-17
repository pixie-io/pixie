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

#pragma once

#include "src/stirling/source_connectors/socket_tracer/bcc_bpf_intf/common.h"
#include "src/stirling/source_connectors/socket_tracer/protocols/mongodb/types.h"
#include "src/stirling/utils/binary_decoder.h"

namespace px {
namespace stirling {
namespace protocols {
namespace mongodb {

ParseState ProcessOpMsg(message_type_t type, BinaryDecoder* decoder, Frame* frame);
ParseState ProcessOpQuery(message_type_t type, BinaryDecoder* decoder, Frame* frame);
ParseState ProcessOpReply(BinaryDecoder* decoder, Frame* frame);
ParseState ProcessOpCompressed(message_type_t type, BinaryDecoder* decoder, Frame* frame);
ParseState ProcessPayload(message_type_t type, BinaryDecoder* decoder, Frame* frame);

}  // namespace mongodb
}  // namespace protocols
}  // namespace stirling
}  // namespace px
