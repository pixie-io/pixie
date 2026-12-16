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

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct WOLFSSL_METHOD WOLFSSL_METHOD;
typedef struct WOLFSSL_CTX WOLFSSL_CTX;
typedef struct WOLFSSL WOLFSSL;

enum {
  WOLFSSL_SUCCESS = 1,
  WOLFSSL_FAILURE = 0,
  WOLFSSL_FILETYPE_PEM = 1,
  WOLFSSL_VERIFY_NONE = 0,
};

int wolfSSL_Init(void);
int wolfSSL_Cleanup(void);
WOLFSSL_METHOD* wolfTLS_server_method(void);
WOLFSSL_METHOD* wolfTLS_client_method(void);
WOLFSSL_CTX* wolfSSL_CTX_new(WOLFSSL_METHOD* method);
void wolfSSL_CTX_free(WOLFSSL_CTX* ctx);
int wolfSSL_CTX_use_certificate_file(WOLFSSL_CTX* ctx, const char* file, int format);
int wolfSSL_CTX_use_PrivateKey_file(WOLFSSL_CTX* ctx, const char* file, int format);
void wolfSSL_CTX_set_verify(WOLFSSL_CTX* ctx, int mode, void* verify_callback);

WOLFSSL* wolfSSL_new(WOLFSSL_CTX* ctx);
void wolfSSL_free(WOLFSSL* ssl);
int wolfSSL_set_fd(WOLFSSL* ssl, int fd);
int wolfSSL_set_custom_io_fd(WOLFSSL* ssl, int fd);
int wolfSSL_accept(WOLFSSL* ssl);
int wolfSSL_connect(WOLFSSL* ssl);
int wolfSSL_write(WOLFSSL* ssl, const void* data, int sz);
int wolfSSL_read(WOLFSSL* ssl, void* data, int sz);
int wolfSSL_send(WOLFSSL* ssl, const void* data, int sz, int flags);
int wolfSSL_recv(WOLFSSL* ssl, void* data, int sz, int flags);
int wolfSSL_write_ex(WOLFSSL* ssl, const void* data, size_t sz, size_t* wr);
int wolfSSL_read_ex(WOLFSSL* ssl, void* data, size_t sz, size_t* rd);
int wolfSSL_shutdown(WOLFSSL* ssl);

#ifdef __cplusplus
}
#endif
