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

#include <openssl/err.h>
#include <openssl/ssl.h>

#include <filesystem>
#include <string>

#include <absl/strings/match.h>
#include <absl/strings/str_cat.h>
#include <gtest/gtest.h>

#include "src/common/testing/testing.h"

DECLARE_string(clickhouse_tls_ca_cert);
DECLARE_string(clickhouse_tls_cert);
DECLARE_string(clickhouse_tls_key);

namespace px {
namespace carnot {
namespace clickhouse_tls {
namespace {

constexpr char kTLSDir[] = "src/carnot/exec/testdata/clickhouse_tls";

std::string TLSFile(const std::string& name) {
  return std::filesystem::canonical(px::testing::BazelRunfilePath(absl::StrCat(kTLSDir, "/", name)))
      .string();
}

class ClickHouseTLSContextTest : public ::testing::Test {
 protected:
  void SetUp() override { ResetFlags(); }
  void TearDown() override { ResetFlags(); }

  static void ResetFlags() {
    FLAGS_clickhouse_tls_ca_cert = "";
    FLAGS_clickhouse_tls_cert = "";
    FLAGS_clickhouse_tls_key = "";
  }
};

TEST_F(ClickHouseTLSContextTest, DefaultContextEnforcesTLS12AndPeerVerify) {
  ASSERT_OK_AND_ASSIGN(SSLContext ctx, NewClientContext());
  ASSERT_NE(ctx, nullptr);
  EXPECT_EQ(SSL_CTX_get_min_proto_version(ctx.get()), TLS1_2_VERSION);
  EXPECT_EQ(SSL_CTX_get_verify_mode(ctx.get()), SSL_VERIFY_PEER);
}

TEST_F(ClickHouseTLSContextTest, ClientCertificateAndKeyLoadCleanly) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");
  FLAGS_clickhouse_tls_cert = TLSFile("client.crt");
  FLAGS_clickhouse_tls_key = TLSFile("client.key");
  ASSERT_OK_AND_ASSIGN(SSLContext ctx, NewClientContext());
  ASSERT_NE(ctx, nullptr);
  EXPECT_EQ(SSL_CTX_get_verify_mode(ctx.get()), SSL_VERIFY_PEER);
}

TEST_F(ClickHouseTLSContextTest, RejectsMissingCAFileAndDrainsErrorQueue) {
  // Seed a stale error onto the thread-local BoringSSL queue to verify NewClientContext clears it.
  OPENSSL_PUT_ERROR(SSL, SSL_R_WRONG_VERSION_NUMBER);
  FLAGS_clickhouse_tls_ca_cert = "/nonexistent/clickhouse/ca.crt";
  StatusOr<SSLContext> ctx_or = NewClientContext();
  ASSERT_NOT_OK(ctx_or);
  EXPECT_EQ(ctx_or.status().code(), statuspb::INVALID_ARGUMENT);
  EXPECT_FALSE(absl::StrContains(ctx_or.status().msg(), "WRONG_VERSION_NUMBER"));
  EXPECT_EQ(ERR_get_error(), 0U);
}

TEST_F(ClickHouseTLSContextTest, RejectsCertificateWithoutKey) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");
  FLAGS_clickhouse_tls_cert = TLSFile("client.crt");
  StatusOr<SSLContext> ctx_or = NewClientContext();
  ASSERT_NOT_OK(ctx_or);
  EXPECT_EQ(ctx_or.status().code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSContextTest, RejectsKeyWithoutCertificate) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");
  FLAGS_clickhouse_tls_key = TLSFile("client.key");
  StatusOr<SSLContext> ctx_or = NewClientContext();
  ASSERT_NOT_OK(ctx_or);
  EXPECT_EQ(ctx_or.status().code(), statuspb::INVALID_ARGUMENT);
}

TEST_F(ClickHouseTLSContextTest, RejectsMismatchedCertificateAndKey) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");
  FLAGS_clickhouse_tls_cert = TLSFile("client.crt");
  FLAGS_clickhouse_tls_key = TLSFile("other.key");
  StatusOr<SSLContext> ctx_or = NewClientContext();
  ASSERT_NOT_OK(ctx_or);
  EXPECT_EQ(ctx_or.status().code(), statuspb::INVALID_ARGUMENT);
  EXPECT_EQ(ERR_get_error(), 0U);
}

TEST_F(ClickHouseTLSContextTest, ConfigureHandlesInsecureAndSNIForHostVsIPLiteral) {
  FLAGS_clickhouse_tls_ca_cert = TLSFile("ca.crt");

  clickhouse::ClientOptions dns_opts;
  dns_opts.SetHost("clickhouse.pl.svc");
  SSLContext ctx;
  ASSERT_OK(Configure(false, &dns_opts, &ctx));
  ASSERT_TRUE(dns_opts.ssl_options.has_value());
  EXPECT_EQ(dns_opts.ssl_options->ssl_context, ctx.get());
  EXPECT_TRUE(dns_opts.ssl_options->use_sni);
  EXPECT_FALSE(dns_opts.ssl_options->skip_verification);

  // Reconfiguring the same options/context as insecure clears both.
  ASSERT_OK(Configure(true, &dns_opts, &ctx));
  EXPECT_EQ(ctx, nullptr);
  EXPECT_FALSE(dns_opts.ssl_options.has_value());

  for (const auto* ip_host : {"127.0.0.1", "::1", "[::1]", "fe80::1%eth0", "[fe80::1%eth0]"}) {
    clickhouse::ClientOptions ip_opts;
    ip_opts.SetHost(ip_host);
    ASSERT_OK(Configure(false, &ip_opts, &ctx)) << ip_host;
    ASSERT_TRUE(ip_opts.ssl_options.has_value()) << ip_host;
    EXPECT_FALSE(ip_opts.ssl_options->use_sni) << ip_host;
  }
}

}  // namespace
}  // namespace clickhouse_tls
}  // namespace carnot
}  // namespace px
