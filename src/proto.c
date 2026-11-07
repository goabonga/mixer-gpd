/* SPDX-License-Identifier: MIT */
/* Copyright (c) 2026 Chris <goabonga@pm.me> */

#include "mixer_gpd/proto.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

const char *mg_proto_path(char *buffer, size_t size)
{
	const char *override = getenv("MIXER_SOCKET");
	int n;

	n = snprintf(buffer, size, "%s",
		     override && *override ? override
					   : "/run/mixer/daemon.sock");
	if (n <= 0 || (size_t)n >= size ||
	    (size_t)n >= sizeof(((struct sockaddr_un *)0)->sun_path))
		return NULL;
	return buffer;
}

static int address(const char *path, struct sockaddr_un *a)
{
	if (!path || strlen(path) >= sizeof(a->sun_path))
		return -ENAMETOOLONG;
	memset(a, 0, sizeof(*a));
	a->sun_family = AF_UNIX;
	snprintf(a->sun_path, sizeof(a->sun_path), "%s", path);
	return 0;
}

/* mkdir -p of the directory part of path, mode 0700. */
static int make_directory(const char *path)
{
	char dir[sizeof(((struct sockaddr_un *)0)->sun_path)];
	char *slash;

	snprintf(dir, sizeof(dir), "%s", path);
	slash = strrchr(dir, '/');
	if (!slash || slash == dir)
		return 0;
	*slash = '\0';
	for (char *p = dir + 1;; p++) {
		if (*p == '/' || !*p) {
			char saved = *p;

			*p = '\0';
			if (mkdir(dir, 0700) < 0 && errno != EEXIST)
				return -errno;
			*p = saved;
			if (!*p)
				break;
		}
	}
	return 0;
}

int mg_proto_listen(const char *path)
{
	struct sockaddr_un a;
	int rc = address(path, &a);
	int fd;
	mode_t old;

	if (rc < 0)
		return rc;
	rc = make_directory(path);
	if (rc < 0)
		return rc;
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	unlink(path);
	old = umask(0177);
	rc = bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 ? -errno : 0;
	umask(old);
	if (rc == 0 && listen(fd, 16) < 0)
		rc = -errno;
	if (rc < 0) {
		close(fd);
		return rc;
	}
	return fd;
}

int mg_proto_connect(const char *path)
{
	struct sockaddr_un a;
	int rc = address(path, &a);
	int fd;

	if (rc < 0)
		return rc;
	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;
	if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		rc = -errno;
		close(fd);
		return rc;
	}
	return fd;
}

union control {
	struct cmsghdr align;
	char bytes[CMSG_SPACE(sizeof(int))];
};

int mg_proto_send(int fd, const mg_msg *message, int attach)
{
	struct iovec io = {(void *)message, sizeof(*message)};
	union control control;
	struct msghdr header = {.msg_iov = &io, .msg_iovlen = 1};
	ssize_t n;

	if (attach >= 0) {
		struct cmsghdr *c;

		memset(&control, 0, sizeof(control));
		header.msg_control = control.bytes;
		header.msg_controllen = sizeof(control.bytes);
		c = CMSG_FIRSTHDR(&header);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &attach, sizeof(attach));
	}
	do
		n = sendmsg(fd, &header, MSG_NOSIGNAL | MSG_DONTWAIT);
	while (n < 0 && errno == EINTR);
	return n < 0 ? -errno : 0;
}

int mg_proto_recv(int fd, mg_msg *message, int *received)
{
	struct iovec io = {message, sizeof(*message)};
	union control control;
	struct msghdr header = {.msg_iov = &io,
				.msg_iovlen = 1,
				.msg_control = control.bytes,
				.msg_controllen = sizeof(control.bytes)};
	int attached = -1;
	int rc = 0;
	ssize_t n;

	if (received)
		*received = -1;
	do
		n = recvmsg(fd, &header, MSG_CMSG_CLOEXEC);
	while (n < 0 && errno == EINTR);
	for (struct cmsghdr *c = n >= 0 ? CMSG_FIRSTHDR(&header) : NULL; c;
	     c = CMSG_NXTHDR(&header, c)) {
		if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS)
			continue;
		if (attached >= 0)
			close(attached);
		memcpy(&attached, CMSG_DATA(c), sizeof(attached));
	}
	if (n < 0)
		rc = -errno;
	else if (n == 0)
		rc = -ECONNRESET;
	else if ((size_t)n != sizeof(*message) ||
		 (header.msg_flags & MSG_TRUNC) ||
		 message->version != MG_PROTO_VERSION)
		rc = -EPROTO;
	if (received && rc == 0)
		*received = attached;
	else if (attached >= 0)
		close(attached);
	return rc;
}

int mg_proto_peer(int fd, int *pid, unsigned int *uid)
{
	struct ucred c;
	socklen_t size = sizeof(c);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &size) < 0)
		return -errno;
	if (pid)
		*pid = c.pid;
	if (uid)
		*uid = c.uid;
	return 0;
}
