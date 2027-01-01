#ifndef CFOS_PIPE_H
#define CFOS_PIPE_H

#include <stdint.h>

/* Process-file handles below -3 encode one endpoint of a kernel pipe. */
#define PIPE_HANDLE_BASE 4
#define PIPE_LIMIT       16U
#define PIPE_BUFFER_SIZE 4096U

int pipe_is_handle(int fd);
int pipe_is_write_handle(int fd);
int pipe_ready(int fd);

/* Create both endpoints (already referenced once each). 1 success, 0 failure. */
int pipe_create_handles(int *read_fd, int *write_fd);
int channel_create(int *a, int *b, int tty);
int channel_tty(int handle);
/* Add one reference to an endpoint for fork/dup2. 1 success, 0 failure. */
int pipe_dup_handle(int fd);
/* Drop one endpoint reference. 1 success, 0 invalid handle. */
int pipe_close_handle(int fd);

/* Blocking byte-stream operations on kernel buffers. */
int64_t pipe_read_handle(int fd, void *buf, uint64_t size);
int64_t pipe_write_handle(int fd, const void *buf, uint64_t size);

#endif
