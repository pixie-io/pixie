/*
 * This code runs using bpf in the Linux kernel.
 * Copyright 2018- The Pixie Authors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 *
 * SPDX-License-Identifier: GPL-2.0
 */

// LINT_C_FILE: Do not remove this line. It ensures cpplint treats this as a C file.

// Maps {tgid, WOLFSSL*} -> socket fd without relying on WOLFSSL struct offsets.
// Populated by wolfSSL_set_fd and nested socket syscalls; cleaned up on wolfSSL_free
// and on process exit in user space.
BPF_HASH(wolfssl_fd_map, struct wolfssl_fd_key_t, int32_t, 32768);

static __inline int32_t get_wolfssl_fd(uint32_t tgid, const void* ssl) {
  if (ssl == NULL) {
    return kInvalidFD;
  }
  struct wolfssl_fd_key_t key = {};
  key.tgid = tgid;
  key.ssl_ptr = (uint64_t)ssl;
  int32_t* fd_ptr = wolfssl_fd_map.lookup(&key);
  if (fd_ptr == NULL) {
    return kInvalidFD;
  }
  return *fd_ptr;
}

static __inline void set_wolfssl_fd(uint32_t tgid, const void* ssl, int32_t fd) {
  if (ssl == NULL || fd < 0) {
    return;
  }
  struct wolfssl_fd_key_t key = {};
  key.tgid = tgid;
  key.ssl_ptr = (uint64_t)ssl;
  wolfssl_fd_map.update(&key, &fd);
}

// Function signature being probed:
// int wolfSSL_set_fd(WOLFSSL* ssl, int fd);
int probe_entry_wolfSSL_set_fd(struct pt_regs* ctx) {
  uint64_t id = bpf_get_current_pid_tgid();
  uint32_t tgid = id >> 32;
  const void* ssl = (const void*)PT_REGS_PARM1(ctx);
  int32_t fd = (int32_t)PT_REGS_PARM2(ctx);
  set_wolfssl_fd(tgid, ssl, fd);
  return 0;
}

// Function signature being probed:
// void wolfSSL_free(WOLFSSL* ssl);
int probe_entry_wolfSSL_free(struct pt_regs* ctx) {
  uint64_t id = bpf_get_current_pid_tgid();
  uint32_t tgid = id >> 32;
  const void* ssl = (const void*)PT_REGS_PARM1(ctx);
  if (ssl == NULL) {
    return 0;
  }
  struct wolfssl_fd_key_t key = {};
  key.tgid = tgid;
  key.ssl_ptr = (uint64_t)ssl;
  wolfssl_fd_map.delete(&key);
  return 0;
}

static __inline int probe_entry_wolfSSL_write_impl(struct pt_regs* ctx, bool is_ex_call) {
  uint64_t id = bpf_get_current_pid_tgid();

  // Guard against nested wrapper calls (e.g. wolfSSL_send -> wolfSSL_write).
  struct data_args_t* existing = active_ssl_write_args_map.lookup(&id);
  if (existing != NULL) {
    existing->ssl_call_depth += 1;
    return 0;
  }

  uint32_t tgid = id >> 32;
  const void* ssl = (const void*)PT_REGS_PARM1(ctx);
  int32_t cached_fd = get_wolfssl_fd(tgid, ssl);
  if (cached_fd != kInvalidFD) {
    set_conn_as_ssl(tgid, cached_fd, get_ssl_source(tgid));
  }

  struct nested_syscall_fd_t nested_syscall_fd = {
      .fd = kInvalidFD,
  };
  ssl_user_space_call_map.update(&id, &nested_syscall_fd);

  struct data_args_t write_args = {};
  write_args.source_fn = kSSLWrite;
  write_args.fd = cached_fd;
  write_args.buf = (const char*)PT_REGS_PARM2(ctx);
  write_args.ssl_ptr = ssl;
  write_args.ssl_call_depth = 1;
  if (is_ex_call) {
    write_args.ssl_ex_len = (size_t*)PT_REGS_PARM4(ctx);
  }

  active_ssl_write_args_map.update(&id, &write_args);
  return 0;
}

static __inline int probe_ret_wolfSSL_write_impl(struct pt_regs* ctx, bool is_ex_call) {
  uint64_t id = bpf_get_current_pid_tgid();

  struct data_args_t* write_args = active_ssl_write_args_map.lookup(&id);
  if (write_args == NULL) {
    ssl_user_space_call_map.delete(&id);
    return 0;
  }
  if (write_args->ssl_call_depth > 1) {
    write_args->ssl_call_depth -= 1;
    return 0;
  }

  uint32_t tgid = id >> 32;
  int32_t fd = get_fd_and_eval_nested_syscall_detection(id);
  if (fd != kInvalidFD) {
    set_wolfssl_fd(tgid, write_args->ssl_ptr, fd);
  } else {
    fd = write_args->fd;
  }

  if (fd != kInvalidFD) {
    set_conn_as_ssl(tgid, fd, get_ssl_source(tgid));
    write_args->fd = fd;
    process_openssl_data(ctx, id, kEgress, write_args, is_ex_call);
  }

  active_ssl_write_args_map.delete(&id);
  return 0;
}

// Function signatures being probed:
// int wolfSSL_write(WOLFSSL* ssl, const void* data, int sz);
// int wolfSSL_send(WOLFSSL* ssl, const void* data, int sz, int flags);
int probe_entry_wolfSSL_write(struct pt_regs* ctx) {
  return probe_entry_wolfSSL_write_impl(ctx, false);
}

int probe_ret_wolfSSL_write(struct pt_regs* ctx) {
  return probe_ret_wolfSSL_write_impl(ctx, false);
}

// Function signature being probed:
// int wolfSSL_write_ex(WOLFSSL* ssl, const void* data, size_t sz, size_t* wr);
int probe_entry_wolfSSL_write_ex(struct pt_regs* ctx) {
  return probe_entry_wolfSSL_write_impl(ctx, true);
}

int probe_ret_wolfSSL_write_ex(struct pt_regs* ctx) {
  return probe_ret_wolfSSL_write_impl(ctx, true);
}

static __inline int probe_entry_wolfSSL_read_impl(struct pt_regs* ctx, bool is_ex_call) {
  uint64_t id = bpf_get_current_pid_tgid();

  // Guard against nested wrapper calls (e.g. wolfSSL_recv -> wolfSSL_read).
  struct data_args_t* existing = active_ssl_read_args_map.lookup(&id);
  if (existing != NULL) {
    existing->ssl_call_depth += 1;
    return 0;
  }

  uint32_t tgid = id >> 32;
  const void* ssl = (const void*)PT_REGS_PARM1(ctx);
  int32_t cached_fd = get_wolfssl_fd(tgid, ssl);
  if (cached_fd != kInvalidFD) {
    set_conn_as_ssl(tgid, cached_fd, get_ssl_source(tgid));
  }

  struct nested_syscall_fd_t nested_syscall_fd = {
      .fd = kInvalidFD,
  };
  ssl_user_space_call_map.update(&id, &nested_syscall_fd);

  struct data_args_t read_args = {};
  read_args.source_fn = kSSLRead;
  read_args.fd = cached_fd;
  read_args.buf = (const char*)PT_REGS_PARM2(ctx);
  read_args.ssl_ptr = ssl;
  read_args.ssl_call_depth = 1;
  if (is_ex_call) {
    read_args.ssl_ex_len = (size_t*)PT_REGS_PARM4(ctx);
  }

  active_ssl_read_args_map.update(&id, &read_args);
  return 0;
}

static __inline int probe_ret_wolfSSL_read_impl(struct pt_regs* ctx, bool is_ex_call) {
  uint64_t id = bpf_get_current_pid_tgid();

  struct data_args_t* read_args = active_ssl_read_args_map.lookup(&id);
  if (read_args == NULL) {
    ssl_user_space_call_map.delete(&id);
    return 0;
  }
  if (read_args->ssl_call_depth > 1) {
    read_args->ssl_call_depth -= 1;
    return 0;
  }

  uint32_t tgid = id >> 32;
  int32_t fd = get_fd_and_eval_nested_syscall_detection(id);
  if (fd != kInvalidFD) {
    set_wolfssl_fd(tgid, read_args->ssl_ptr, fd);
  } else {
    fd = read_args->fd;
  }

  if (fd != kInvalidFD) {
    set_conn_as_ssl(tgid, fd, get_ssl_source(tgid));
    read_args->fd = fd;
    process_openssl_data(ctx, id, kIngress, read_args, is_ex_call);
  }

  active_ssl_read_args_map.delete(&id);
  return 0;
}

// Function signatures being probed:
// int wolfSSL_read(WOLFSSL* ssl, void* data, int sz);
// int wolfSSL_recv(WOLFSSL* ssl, void* data, int sz, int flags);
int probe_entry_wolfSSL_read(struct pt_regs* ctx) {
  return probe_entry_wolfSSL_read_impl(ctx, false);
}

int probe_ret_wolfSSL_read(struct pt_regs* ctx) {
  return probe_ret_wolfSSL_read_impl(ctx, false);
}

// Function signature being probed:
// int wolfSSL_read_ex(WOLFSSL* ssl, void* data, size_t sz, size_t* rd);
int probe_entry_wolfSSL_read_ex(struct pt_regs* ctx) {
  return probe_entry_wolfSSL_read_impl(ctx, true);
}

int probe_ret_wolfSSL_read_ex(struct pt_regs* ctx) {
  return probe_ret_wolfSSL_read_impl(ctx, true);
}
