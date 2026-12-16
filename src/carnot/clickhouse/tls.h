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

#include <clickhouse/client.h>
#include <openssl/ssl.h>

#include <memory>

#include "src/common/base/base.h"

namespace px {
namespace carnot {
namespace clickhouse_tls {

struct SSLContextDeleter {
  void operator()(SSL_CTX* ctx) const { SSL_CTX_free(ctx); }
};

using SSLContext = std::unique_ptr<SSL_CTX, SSLContextDeleter>;

// Creates a TLS >= 1.2 client SSL_CTX with SSL_VERIFY_PEER, configured from
// --clickhouse_tls_ca_cert (or system default trust store) and optional mTLS
// --clickhouse_tls_cert / --clickhouse_tls_key.
StatusOr<SSLContext> NewClientContext();

// Configures options for TLS unless insecure is true. Callers storing both *ctx and a
// clickhouse::Client must destroy or reset the client before resetting *ctx.
Status Configure(bool insecure, clickhouse::ClientOptions* options, SSLContext* ctx);

}  // namespace clickhouse_tls
}  // namespace carnot
}  // namespace px
