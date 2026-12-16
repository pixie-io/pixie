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

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "src/stirling/source_connectors/socket_tracer/testing/wolfssl/wolfssl_shim.h"

namespace {

struct WolfSSLDispatch {
  decltype(&wolfSSL_Init) init = nullptr;
  decltype(&wolfSSL_Cleanup) cleanup = nullptr;
  decltype(&wolfTLS_server_method) server_method = nullptr;
  decltype(&wolfTLS_client_method) client_method = nullptr;
  decltype(&wolfSSL_CTX_new) ctx_new = nullptr;
  decltype(&wolfSSL_CTX_free) ctx_free = nullptr;
  decltype(&wolfSSL_CTX_use_certificate_file) ctx_use_cert = nullptr;
  decltype(&wolfSSL_CTX_use_PrivateKey_file) ctx_use_key = nullptr;
  decltype(&wolfSSL_CTX_set_verify) ctx_set_verify = nullptr;
  decltype(&wolfSSL_new) ssl_new = nullptr;
  decltype(&wolfSSL_free) ssl_free = nullptr;
  decltype(&wolfSSL_set_fd) set_fd = nullptr;
  decltype(&wolfSSL_set_custom_io_fd) set_custom_io_fd = nullptr;
  decltype(&wolfSSL_accept) accept = nullptr;
  decltype(&wolfSSL_connect) connect = nullptr;
  decltype(&wolfSSL_write) write = nullptr;
  decltype(&wolfSSL_read) read = nullptr;
  decltype(&wolfSSL_send) send = nullptr;
  decltype(&wolfSSL_recv) recv = nullptr;
  decltype(&wolfSSL_write_ex) write_ex = nullptr;
  decltype(&wolfSSL_read_ex) read_ex = nullptr;
  decltype(&wolfSSL_shutdown) shutdown = nullptr;
};

#ifdef WOLFSSL_STATIC_LINK
bool LoadWolfSSL(const std::string& /*dlopen_path*/, WolfSSLDispatch* fn) {
  fn->init = &wolfSSL_Init;
  fn->cleanup = &wolfSSL_Cleanup;
  fn->server_method = &wolfTLS_server_method;
  fn->client_method = &wolfTLS_client_method;
  fn->ctx_new = &wolfSSL_CTX_new;
  fn->ctx_free = &wolfSSL_CTX_free;
  fn->ctx_use_cert = &wolfSSL_CTX_use_certificate_file;
  fn->ctx_use_key = &wolfSSL_CTX_use_PrivateKey_file;
  fn->ctx_set_verify = &wolfSSL_CTX_set_verify;
  fn->ssl_new = &wolfSSL_new;
  fn->ssl_free = &wolfSSL_free;
  fn->set_fd = &wolfSSL_set_fd;
  fn->set_custom_io_fd = &wolfSSL_set_custom_io_fd;
  fn->accept = &wolfSSL_accept;
  fn->connect = &wolfSSL_connect;
  fn->write = &wolfSSL_write;
  fn->read = &wolfSSL_read;
  fn->send = &wolfSSL_send;
  fn->recv = &wolfSSL_recv;
  fn->write_ex = &wolfSSL_write_ex;
  fn->read_ex = &wolfSSL_read_ex;
  fn->shutdown = &wolfSSL_shutdown;
  return true;
}
#else
template <typename T>
bool LoadSym(void* handle, const char* name, T* out) {
  *out = reinterpret_cast<T>(dlsym(handle, name));
  if (*out == nullptr) {
    fprintf(stderr, "dlsym(%s) failed: %s\n", name, dlerror());
    return false;
  }
  return true;
}

bool LoadWolfSSL(const std::string& dlopen_path, WolfSSLDispatch* fn) {
  void* handle = dlopen(dlopen_path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    fprintf(stderr, "dlopen(%s) failed: %s\n", dlopen_path.c_str(), dlerror());
    return false;
  }
  return LoadSym(handle, "wolfSSL_Init", &fn->init) &&
         LoadSym(handle, "wolfSSL_Cleanup", &fn->cleanup) &&
         LoadSym(handle, "wolfTLS_server_method", &fn->server_method) &&
         LoadSym(handle, "wolfTLS_client_method", &fn->client_method) &&
         LoadSym(handle, "wolfSSL_CTX_new", &fn->ctx_new) &&
         LoadSym(handle, "wolfSSL_CTX_free", &fn->ctx_free) &&
         LoadSym(handle, "wolfSSL_CTX_use_certificate_file", &fn->ctx_use_cert) &&
         LoadSym(handle, "wolfSSL_CTX_use_PrivateKey_file", &fn->ctx_use_key) &&
         LoadSym(handle, "wolfSSL_CTX_set_verify", &fn->ctx_set_verify) &&
         LoadSym(handle, "wolfSSL_new", &fn->ssl_new) &&
         LoadSym(handle, "wolfSSL_free", &fn->ssl_free) &&
         LoadSym(handle, "wolfSSL_set_fd", &fn->set_fd) &&
         LoadSym(handle, "wolfSSL_set_custom_io_fd", &fn->set_custom_io_fd) &&
         LoadSym(handle, "wolfSSL_accept", &fn->accept) &&
         LoadSym(handle, "wolfSSL_connect", &fn->connect) &&
         LoadSym(handle, "wolfSSL_write", &fn->write) &&
         LoadSym(handle, "wolfSSL_read", &fn->read) &&
         LoadSym(handle, "wolfSSL_send", &fn->send) &&
         LoadSym(handle, "wolfSSL_recv", &fn->recv) &&
         LoadSym(handle, "wolfSSL_write_ex", &fn->write_ex) &&
         LoadSym(handle, "wolfSSL_read_ex", &fn->read_ex) &&
         LoadSym(handle, "wolfSSL_shutdown", &fn->shutdown);
}
#endif

enum class IOApi { kReadWrite, kSendRecv, kEx };

int DoSSLRead(const WolfSSLDispatch& fn, IOApi api, WOLFSSL* ssl, char* buf, int sz) {
  switch (api) {
    case IOApi::kReadWrite:
      return fn.read(ssl, buf, sz);
    case IOApi::kSendRecv:
      return fn.recv(ssl, buf, sz, 0);
    case IOApi::kEx: {
      size_t rd = 0;
      if (fn.read_ex(ssl, buf, static_cast<size_t>(sz), &rd) == 1) {
        return static_cast<int>(rd);
      }
      return -1;
    }
  }
  return -1;
}

int DoSSLWriteAll(const WolfSSLDispatch& fn, IOApi api, WOLFSSL* ssl, const std::string& data) {
  size_t offset = 0;
  while (offset < data.size()) {
    int n = 0;
    size_t rem = data.size() - offset;
    switch (api) {
      case IOApi::kReadWrite:
        n = fn.write(ssl, data.data() + offset, static_cast<int>(rem));
        break;
      case IOApi::kSendRecv:
        n = fn.send(ssl, data.data() + offset, static_cast<int>(rem), 0);
        break;
      case IOApi::kEx: {
        size_t wr = 0;
        if (fn.write_ex(ssl, data.data() + offset, rem, &wr) == 1) {
          n = static_cast<int>(wr);
        } else {
          n = -1;
        }
        break;
      }
    }
    if (n <= 0) {
      return -1;
    }
    offset += static_cast<size_t>(n);
  }
  return static_cast<int>(offset);
}

// Extracts one complete HTTP/1.1 message (headers + Content-Length body) from `*accum`.
bool TryPopHTTPMessage(std::string* accum, std::string* first_line, std::string* body) {
  size_t hdr_end = accum->find("\r\n\r\n");
  if (hdr_end == std::string::npos) {
    return false;
  }
  size_t content_len = 0;
  std::string headers = accum->substr(0, hdr_end);
  size_t cl_pos = headers.find("Content-Length:");
  if (cl_pos != std::string::npos) {
    content_len = static_cast<size_t>(atoi(headers.c_str() + cl_pos + strlen("Content-Length:")));
  }
  size_t total_len = hdr_end + 4 + content_len;
  if (accum->size() < total_len) {
    return false;
  }
  size_t line_end = headers.find("\r\n");
  *first_line = headers.substr(0, line_end);
  *body = accum->substr(hdr_end + 4, content_len);
  accum->erase(0, total_len);
  return true;
}

volatile sig_atomic_t g_stop_requested = 0;
void HandleStopSignal(int /*sig*/) { g_stop_requested = 1; }

struct Options {
  std::string mode = "server";
  std::string dlopen_path;
  std::string cert_path;
  std::string key_path;
  IOApi io_api = IOApi::kReadWrite;
  int port = 0;
  int read_chunk_size = 64;
  int num_conns = 1;
  int num_requests = 1;
  int delay_dlopen_ms = 0;
  bool skip_set_fd = false;
  bool skip_free = false;
  bool wait_for_signal = false;
  bool pipelined = false;
};

Options ParseArgs(int argc, char** argv) {
  Options opts;
  for (int i = 1; i < argc; ++i) {
    std::string arg(argv[i]);
    auto val = [&](const char* prefix) -> const char* {
      size_t len = strlen(prefix);
      return arg.rfind(prefix, 0) == 0 ? arg.c_str() + len : nullptr;
    };
    if (const char* v = val("--mode=")) {
      opts.mode = v;
    } else if (const char* v = val("--dlopen_path=")) {
      opts.dlopen_path = v;
    } else if (const char* v = val("--cert=")) {
      opts.cert_path = v;
    } else if (const char* v = val("--key=")) {
      opts.key_path = v;
    } else if (const char* v = val("--io_api=")) {
      if (strcmp(v, "send_recv") == 0) {
        opts.io_api = IOApi::kSendRecv;
      } else if (strcmp(v, "ex") == 0) {
        opts.io_api = IOApi::kEx;
      } else {
        opts.io_api = IOApi::kReadWrite;
      }
    } else if (const char* v = val("--port=")) {
      opts.port = atoi(v);
    } else if (const char* v = val("--read_chunk_size=")) {
      opts.read_chunk_size = std::max(1, atoi(v));
    } else if (const char* v = val("--num_conns=")) {
      opts.num_conns = atoi(v);
    } else if (const char* v = val("--num_requests=")) {
      opts.num_requests = atoi(v);
    } else if (const char* v = val("--delay_dlopen_ms=")) {
      opts.delay_dlopen_ms = atoi(v);
    } else if (arg == "--skip_set_fd") {
      opts.skip_set_fd = true;
    } else if (arg == "--skip_free") {
      opts.skip_free = true;
    } else if (arg == "--wait_for_signal") {
      opts.wait_for_signal = true;
    } else if (arg == "--pipelined") {
      opts.pipelined = true;
    }
  }
  return opts;
}

int RunServer(const Options& opts) {
  signal(SIGUSR1, HandleStopSignal);
  signal(SIGTERM, HandleStopSignal);

  int listen_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    perror("socket");
    return 1;
  }
  int reuse = 1;
  setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(opts.port));
  if (bind(listen_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
    perror("bind");
    return 1;
  }
  if (listen(listen_fd, 16) < 0) {
    perror("listen");
    return 1;
  }
  socklen_t addr_len = sizeof(addr);
  if (getsockname(listen_fd, reinterpret_cast<struct sockaddr*>(&addr), &addr_len) < 0) {
    perror("getsockname");
    return 1;
  }
  int bound_port = ntohs(addr.sin_port);

  if (opts.delay_dlopen_ms > 0) {
    printf("PRE_DLOPEN %d\n", bound_port);
    fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(opts.delay_dlopen_ms));
  }

  WolfSSLDispatch fn;
  if (!LoadWolfSSL(opts.dlopen_path, &fn)) {
    return 1;
  }
  fn.init();
  WOLFSSL_CTX* ctx = fn.ctx_new(fn.server_method());
  if (ctx == nullptr ||
      (!opts.cert_path.empty() &&
       (fn.ctx_use_cert(ctx, opts.cert_path.c_str(), WOLFSSL_FILETYPE_PEM) != 1 ||
        fn.ctx_use_key(ctx, opts.key_path.c_str(), WOLFSSL_FILETYPE_PEM) != 1))) {
    fprintf(stderr, "Failed to initialize server WOLFSSL_CTX\n");
    return 1;
  }

  printf("READY %d\n", bound_port);
  fflush(stdout);

  for (int c = 0; c < opts.num_conns; ++c) {
    struct sockaddr_in peer = {};
    socklen_t peer_len = sizeof(peer);
    int conn_fd = accept(listen_fd, reinterpret_cast<struct sockaddr*>(&peer), &peer_len);
    if (conn_fd < 0) {
      perror("accept");
      return 1;
    }

    WOLFSSL* ssl = fn.ssl_new(ctx);
    if (opts.skip_set_fd) {
      fn.set_custom_io_fd(ssl, conn_fd);
    } else {
      fn.set_fd(ssl, conn_fd);
    }
    if (fn.accept(ssl) != WOLFSSL_SUCCESS) {
      fprintf(stderr, "wolfSSL_accept failed\n");
      return 1;
    }

    std::string accum;
    std::vector<char> chunk(static_cast<size_t>(opts.read_chunk_size));
    int handled = 0;
    while (handled < opts.num_requests) {
      std::string req_line;
      std::string req_body;
      if (!TryPopHTTPMessage(&accum, &req_line, &req_body)) {
        int n = DoSSLRead(fn, opts.io_api, ssl, chunk.data(), opts.read_chunk_size);
        if (n <= 0) {
          fprintf(stderr, "DoSSLRead failed: %d\n", n);
          return 1;
        }
        accum.append(chunk.data(), static_cast<size_t>(n));
        continue;
      }

      // Extract path from "METHOD /path HTTP/1.1".
      std::string path = "/";
      size_t sp1 = req_line.find(' ');
      if (sp1 != std::string::npos) {
        size_t sp2 = req_line.find(' ', sp1 + 1);
        if (sp2 != std::string::npos) {
          path = req_line.substr(sp1 + 1, sp2 - sp1 - 1);
        }
      }
      std::string resp_body = "wolfssl_ok:" + path + ":" + req_body;
      std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: " +
                         std::to_string(resp_body.size()) + "\r\n\r\n" + resp_body;
      if (DoSSLWriteAll(fn, opts.io_api, ssl, resp) < 0) {
        fprintf(stderr, "DoSSLWriteAll failed\n");
        return 1;
      }
      ++handled;
    }

    fn.shutdown(ssl);
    if (!opts.skip_free) {
      fn.ssl_free(ssl);
    }
    close(conn_fd);
  }

  close(listen_fd);
  printf("CONN_DONE\n");
  fflush(stdout);

  if (opts.wait_for_signal) {
    while (!g_stop_requested) {
      usleep(20000);
    }
  }
  if (opts.skip_free) {
    _exit(0);
  }
  fn.ctx_free(ctx);
  fn.cleanup();
  return 0;
}

int RunClient(const Options& opts) {
  WolfSSLDispatch fn;
  if (!LoadWolfSSL(opts.dlopen_path, &fn)) {
    return 1;
  }
  fn.init();
  WOLFSSL_CTX* ctx = fn.ctx_new(fn.client_method());
  if (ctx == nullptr) {
    return 1;
  }
  fn.ctx_set_verify(ctx, WOLFSSL_VERIFY_NONE, nullptr);

  int sock_fd = socket(AF_INET, SOCK_STREAM, 0);
  if (sock_fd < 0) {
    perror("socket");
    return 1;
  }
  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(static_cast<uint16_t>(opts.port));
  if (connect(sock_fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
    perror("connect");
    return 1;
  }

  WOLFSSL* ssl = fn.ssl_new(ctx);
  if (opts.skip_set_fd) {
    fn.set_custom_io_fd(ssl, sock_fd);
  } else {
    fn.set_fd(ssl, sock_fd);
  }
  if (fn.connect(ssl) != WOLFSSL_SUCCESS) {
    fprintf(stderr, "wolfSSL_connect failed\n");
    return 1;
  }

  if (opts.pipelined && opts.num_requests >= 2) {
    std::string combined;
    for (int i = 0; i < opts.num_requests; ++i) {
      combined += "GET /item" + std::to_string(i) +
                  " HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n";
    }
    if (DoSSLWriteAll(fn, opts.io_api, ssl, combined) < 0) {
      return 1;
    }
    std::string accum;
    std::vector<char> chunk(static_cast<size_t>(opts.read_chunk_size));
    int received = 0;
    while (received < opts.num_requests) {
      std::string status_line;
      std::string resp_body;
      if (!TryPopHTTPMessage(&accum, &status_line, &resp_body)) {
        int n = DoSSLRead(fn, opts.io_api, ssl, chunk.data(), opts.read_chunk_size);
        if (n <= 0) {
          return 1;
        }
        accum.append(chunk.data(), static_cast<size_t>(n));
        continue;
      }
      ++received;
    }
  } else {
    std::string accum;
    std::vector<char> chunk(static_cast<size_t>(opts.read_chunk_size));
    for (int i = 0; i < opts.num_requests; ++i) {
      std::string body = (i % 2 == 1) ? ("payload" + std::to_string(i)) : "";
      std::string method = body.empty() ? "GET" : "POST";
      std::string req = method + " /req" + std::to_string(i) +
                        " HTTP/1.1\r\nHost: localhost\r\nContent-Length: " +
                        std::to_string(body.size()) + "\r\n\r\n" + body;
      if (DoSSLWriteAll(fn, opts.io_api, ssl, req) < 0) {
        return 1;
      }
      std::string status_line;
      std::string resp_body;
      while (!TryPopHTTPMessage(&accum, &status_line, &resp_body)) {
        int n = DoSSLRead(fn, opts.io_api, ssl, chunk.data(), opts.read_chunk_size);
        if (n <= 0) {
          return 1;
        }
        accum.append(chunk.data(), static_cast<size_t>(n));
      }
    }
  }

  fn.shutdown(ssl);
  fn.ssl_free(ssl);
  close(sock_fd);
  fn.ctx_free(ctx);
  fn.cleanup();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  Options opts = ParseArgs(argc, argv);
  if (opts.mode == "server") {
    return RunServer(opts);
  }
  return RunClient(opts);
}
