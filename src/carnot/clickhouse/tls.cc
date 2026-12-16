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

#include "src/carnot/clickhouse/tls.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/err.h>

#include <string>
#include <string_view>
#include <utility>

DEFINE_string(clickhouse_tls_ca_cert, gflags::StringFromEnv("PL_CLICKHOUSE_TLS_CA_CERT", ""),
              "CA bundle that signs the ClickHouse server certificate");
DEFINE_string(clickhouse_tls_cert, gflags::StringFromEnv("PL_CLICKHOUSE_TLS_CERT", ""),
              "Client certificate presented to ClickHouse");
DEFINE_string(clickhouse_tls_key, gflags::StringFromEnv("PL_CLICKHOUSE_TLS_KEY", ""),
              "Private key of the ClickHouse client certificate");

namespace px {
namespace carnot {
namespace clickhouse_tls {

namespace {

std::string LastError() {
  const auto err = ERR_get_error();
  ERR_clear_error();
  if (err == 0) {
    return "unknown SSL error";
  }
  char buf[256];
  ERR_error_string_n(err, buf, sizeof(buf));
  return buf;
}

bool IsIPLiteral(const std::string& host) {
  unsigned char buf[sizeof(struct in6_addr)];
  if (inet_pton(AF_INET, host.c_str(), buf) == 1) {
    return true;
  }
  std::string_view v6(host);
  if (v6.size() >= 2 && v6.front() == '[' && v6.back() == ']') {
    v6.remove_prefix(1);
    v6.remove_suffix(1);
  }
  const size_t zone = v6.find('%');
  if (zone != std::string_view::npos) {
    if (zone + 1 == v6.size()) {
      return false;
    }
    v6 = v6.substr(0, zone);
  }
  const std::string v6_str(v6);
  return inet_pton(AF_INET6, v6_str.c_str(), buf) == 1;
}

}  // namespace

StatusOr<SSLContext> NewClientContext() {
  ERR_clear_error();
  SSLContext ctx(SSL_CTX_new(TLS_client_method()));
  if (ctx == nullptr) {
    return error::Internal("ClickHouse TLS context: $0", LastError());
  }
  if (SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION) != 1) {
    return error::Internal("ClickHouse TLS minimum version: $0", LastError());
  }
  SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_PEER, nullptr);
  const std::string& ca = FLAGS_clickhouse_tls_ca_cert;
  int loaded = ca.empty() ? SSL_CTX_set_default_verify_paths(ctx.get())
                          : SSL_CTX_load_verify_locations(ctx.get(), ca.c_str(), nullptr);
  if (loaded != 1) {
    return error::InvalidArgument("ClickHouse TLS CA '$0': $1", ca, LastError());
  }
  const std::string& cert = FLAGS_clickhouse_tls_cert;
  const std::string& key = FLAGS_clickhouse_tls_key;
  if (cert.empty() != key.empty()) {
    return error::InvalidArgument("ClickHouse TLS client certificate and key must be set together");
  }
  if (cert.empty()) {
    return ctx;
  }
  if (SSL_CTX_use_certificate_chain_file(ctx.get(), cert.c_str()) != 1) {
    return error::InvalidArgument("ClickHouse TLS client certificate '$0': $1", cert, LastError());
  }
  if (SSL_CTX_use_PrivateKey_file(ctx.get(), key.c_str(), SSL_FILETYPE_PEM) != 1) {
    return error::InvalidArgument("ClickHouse TLS client key '$0': $1", key, LastError());
  }
  if (SSL_CTX_check_private_key(ctx.get()) != 1) {
    return error::InvalidArgument("ClickHouse TLS client key does not match '$0': $1", cert,
                                  LastError());
  }
  return ctx;
}

Status Configure(bool insecure, clickhouse::ClientOptions* options, SSLContext* ctx) {
  DCHECK_NE(options, nullptr);
  DCHECK_NE(ctx, nullptr);
  if (insecure) {
    ctx->reset();
    options->ssl_options.reset();
    return Status::OK();
  }
  PX_ASSIGN_OR_RETURN(*ctx, NewClientContext());
  clickhouse::ClientOptions::SSLOptions ssl_options;
  ssl_options.SetExternalSSLContext(ctx->get());
  // RFC 6066 section 3 forbids IPv4/IPv6 literals in SNI HostName; clickhouse-cpp sends
  // options->host verbatim when use_sni is true.
  ssl_options.SetUseSNI(!IsIPLiteral(options->host));
  options->SetSSLOptions(std::move(ssl_options));
  return Status::OK();
}

}  // namespace clickhouse_tls
}  // namespace carnot
}  // namespace px
