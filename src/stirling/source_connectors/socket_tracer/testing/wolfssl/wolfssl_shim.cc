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

#include "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_shim.h"

#include <openssl/bio.h>
#include <openssl/ssl.h>

#define WOLFSSL_EXPORT extern "C" __attribute__((visibility("default"), noinline))

namespace {

__attribute__((noinline)) int wolfSSL_read_internal(WOLFSSL* ssl, void* data, int sz) {
  if (ssl == nullptr || data == nullptr || sz < 0) {
    return -1;
  }
  int ret = SSL_read(reinterpret_cast<SSL*>(ssl), data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

__attribute__((noinline)) int wolfSSL_write_internal(WOLFSSL* ssl, const void* data, int sz) {
  if (ssl == nullptr || data == nullptr || sz < 0) {
    return -1;
  }
  int ret = SSL_write(reinterpret_cast<SSL*>(ssl), data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

}  // namespace

WOLFSSL_EXPORT int wolfSSL_Init(void) {
  SSL_library_init();
  return WOLFSSL_SUCCESS;
}

WOLFSSL_EXPORT int wolfSSL_Cleanup(void) { return WOLFSSL_SUCCESS; }

WOLFSSL_EXPORT WOLFSSL_METHOD* wolfTLS_server_method(void) {
  return reinterpret_cast<WOLFSSL_METHOD*>(const_cast<SSL_METHOD*>(TLS_server_method()));
}

WOLFSSL_EXPORT WOLFSSL_METHOD* wolfTLS_client_method(void) {
  return reinterpret_cast<WOLFSSL_METHOD*>(const_cast<SSL_METHOD*>(TLS_client_method()));
}

WOLFSSL_EXPORT WOLFSSL_CTX* wolfSSL_CTX_new(WOLFSSL_METHOD* method) {
  return reinterpret_cast<WOLFSSL_CTX*>(SSL_CTX_new(reinterpret_cast<const SSL_METHOD*>(method)));
}

WOLFSSL_EXPORT void wolfSSL_CTX_free(WOLFSSL_CTX* ctx) {
  if (ctx != nullptr) {
    SSL_CTX_free(reinterpret_cast<SSL_CTX*>(ctx));
  }
}

WOLFSSL_EXPORT int wolfSSL_CTX_use_certificate_file(WOLFSSL_CTX* ctx, const char* file,
                                                    int /*format*/) {
  if (SSL_CTX_use_certificate_file(reinterpret_cast<SSL_CTX*>(ctx), file, SSL_FILETYPE_PEM) == 1) {
    return WOLFSSL_SUCCESS;
  }
  return WOLFSSL_FAILURE;
}

WOLFSSL_EXPORT int wolfSSL_CTX_use_PrivateKey_file(WOLFSSL_CTX* ctx, const char* file,
                                                   int /*format*/) {
  if (SSL_CTX_use_PrivateKey_file(reinterpret_cast<SSL_CTX*>(ctx), file, SSL_FILETYPE_PEM) == 1) {
    return WOLFSSL_SUCCESS;
  }
  return WOLFSSL_FAILURE;
}

WOLFSSL_EXPORT void wolfSSL_CTX_set_verify(WOLFSSL_CTX* ctx, int mode, void* /*verify_callback*/) {
  SSL_CTX_set_verify(reinterpret_cast<SSL_CTX*>(ctx), mode, nullptr);
}

WOLFSSL_EXPORT WOLFSSL* wolfSSL_new(WOLFSSL_CTX* ctx) {
  WOLFSSL* ret = reinterpret_cast<WOLFSSL*>(SSL_new(reinterpret_cast<SSL_CTX*>(ctx)));
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT void wolfSSL_free(WOLFSSL* ssl) {
  __asm__ volatile("" : "+r"(ssl) : : "memory");
  if (ssl != nullptr) {
    SSL_free(reinterpret_cast<SSL*>(ssl));
  }
}

WOLFSSL_EXPORT int wolfSSL_set_fd(WOLFSSL* ssl, int fd) {
  __asm__ volatile("" : "+r"(ssl), "+r"(fd) : : "memory");
  if (ssl == nullptr || fd < 0) {
    return WOLFSSL_FAILURE;
  }
  int ret = SSL_set_fd(reinterpret_cast<SSL*>(ssl), fd) == 1 ? WOLFSSL_SUCCESS : WOLFSSL_FAILURE;
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_set_custom_io_fd(WOLFSSL* ssl, int fd) {
  if (ssl == nullptr || fd < 0) {
    return WOLFSSL_FAILURE;
  }
  BIO* bio = BIO_new_socket(fd, BIO_NOCLOSE);
  if (bio == nullptr) {
    return WOLFSSL_FAILURE;
  }
  SSL_set_bio(reinterpret_cast<SSL*>(ssl), bio, bio);
  return WOLFSSL_SUCCESS;
}

WOLFSSL_EXPORT int wolfSSL_accept(WOLFSSL* ssl) {
  int ret = SSL_accept(reinterpret_cast<SSL*>(ssl)) == 1 ? WOLFSSL_SUCCESS : WOLFSSL_FAILURE;
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_connect(WOLFSSL* ssl) {
  int ret = SSL_connect(reinterpret_cast<SSL*>(ssl)) == 1 ? WOLFSSL_SUCCESS : WOLFSSL_FAILURE;
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_write(WOLFSSL* ssl, const void* data, int sz) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz) : : "memory");
  int ret = wolfSSL_write_internal(ssl, data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_read(WOLFSSL* ssl, void* data, int sz) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz) : : "memory");
  int ret = wolfSSL_read_internal(ssl, data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

// Mirrors upstream WolfSSL src/ssl_api_rw.c: wolfSSL_send delegates to wolfSSL_write,
// exercising nested uprobe re-entrancy protection.
WOLFSSL_EXPORT int wolfSSL_send(WOLFSSL* ssl, const void* data, int sz, int flags) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz), "+r"(flags) : : "memory");
  int ret = wolfSSL_write(ssl, data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

// Exercises the compiler-inlined path where wolfSSL_recv calls the internal helper directly
// without invoking wolfSSL_read.
WOLFSSL_EXPORT int wolfSSL_recv(WOLFSSL* ssl, void* data, int sz, int flags) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz), "+r"(flags) : : "memory");
  int ret = wolfSSL_read_internal(ssl, data, sz);
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_write_ex(WOLFSSL* ssl, const void* data, size_t sz, size_t* wr) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz), "+r"(wr) : : "memory");
  if (wr != nullptr) {
    *wr = 0;
  }
  int n = wolfSSL_write_internal(ssl, data, static_cast<int>(sz));
  if (n <= 0) {
    return 0;
  }
  if (wr != nullptr) {
    *wr = static_cast<size_t>(n);
  }
  int ret = 1;
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_read_ex(WOLFSSL* ssl, void* data, size_t sz, size_t* rd) {
  __asm__ volatile("" : "+r"(ssl), "+r"(data), "+r"(sz), "+r"(rd) : : "memory");
  if (rd != nullptr) {
    *rd = 0;
  }
  int n = wolfSSL_read_internal(ssl, data, static_cast<int>(sz));
  if (n <= 0) {
    return 0;
  }
  if (rd != nullptr) {
    *rd = static_cast<size_t>(n);
  }
  int ret = 1;
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret;
}

WOLFSSL_EXPORT int wolfSSL_shutdown(WOLFSSL* ssl) {
  if (ssl == nullptr) {
    return WOLFSSL_FAILURE;
  }
  int ret = SSL_shutdown(reinterpret_cast<SSL*>(ssl));
  __asm__ volatile("" : "+r"(ret) : : "memory");
  return ret >= 0 ? WOLFSSL_SUCCESS : WOLFSSL_FAILURE;
}
