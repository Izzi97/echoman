#define _GNU_SOURCE // for accept4 from sys/socket.h and splice from fcntl.h

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

#define INPUT_ADDR INADDR_LOOPBACK
#define PORT 3000
#define MAX_CONNECTIONS 1021 // max open fds - 3 (std{in,out,err})
#define SPLICE_SIZE 4096

static sem_t sem;

struct handler_args {
	int conn_fd;
	struct sockaddr peer_addr;
	socklen_t peer_addr_len;
};
static void * handle_connection(void *args) {
	struct handler_args *hargs = (struct handler_args*) args;
	printf("connection opened: %d\n", hargs->conn_fd);

	int pipefd[2];
	if (pipe(pipefd) < 0) goto cleanup;

	struct pollfd pfd = { .fd = hargs->conn_fd, .events = POLLIN };
	for (;;) {
		if (poll(&pfd, 1, -1) < 0) goto cleanup_pipe;
		if (pfd.revents != POLLIN) break;
		else {
			ssize_t received = splice(pfd.fd, NULL, pipefd[1], NULL, SPLICE_SIZE, 0);
			if (received < 0) goto cleanup_pipe;
			else if (received == 0 && close(pipefd[1]) < 0) goto cleanup;

			ssize_t tosend = received;
			do {
				ssize_t sent = splice(pipefd[0], NULL, pfd.fd, NULL, tosend, 0);
				if (sent < 0) goto cleanup_pipe;
				else if (sent == 0 && close(pipefd[0]) < 0) goto cleanup;
				tosend -= sent;
			} while (tosend > 0);
		}
	}

cleanup_pipe:
	close(pipefd[0]);
	close(pipefd[1]);
cleanup:
	close(pfd.fd);
	printf("connection closed: %d\n", pfd.fd);
	if (sem_post(&sem) != 0) err(EXIT_FAILURE, "sem_post");
	return NULL;
}

int main(int argc, char *argv[]) {
	(void)argc;

	if (sem_init(&sem, 0, MAX_CONNECTIONS) == -1) err(EXIT_FAILURE, "sem_init");
	
	struct pollfd server_pfd = {
		.fd      = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0),
		.events  = POLLIN,
		.revents = 0,
	};
	if (server_pfd.fd < 0) err(EXIT_FAILURE, "socket");
	const int enable = 1;
	if (setsockopt(server_pfd.fd, SOL_SOCKET, SO_REUSEPORT, &enable, sizeof(enable)) < 0)
		err(EXIT_FAILURE, "setsockopt");
	if (setsockopt(server_pfd.fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) < 0)
		err(EXIT_FAILURE, "setsockopt");

	struct sockaddr_in server_addr = {
		.sin_family = AF_INET,
		.sin_addr   = { htonl(INPUT_ADDR) },
		.sin_port   = htons(PORT),
	};
	if (bind(server_pfd.fd, (struct sockaddr*) &server_addr, sizeof(server_addr)) < 0)
		err(EXIT_FAILURE, "bind");
	if (listen(server_pfd.fd, MAX_CONNECTIONS) < 0)
		err(EXIT_FAILURE, "listen");
	printf("%s listening for connections on port %d\n", argv[0], PORT);

	for (;;) {
		if (poll(&server_pfd, 1, -1) < 0) err(EXIT_FAILURE, "poll");
		if (sem_wait(&sem) != 0) err(EXIT_FAILURE, "sem_wait");

		struct handler_args args = {0};
		if ((args.conn_fd = accept4(server_pfd.fd, &args.peer_addr, &args.peer_addr_len, SOCK_NONBLOCK)) < 0)
			err(EXIT_FAILURE, "accept4");

		pthread_t thread;
		if ((errno = pthread_create(&thread, NULL, &handle_connection, &args)) != 0)
			err(EXIT_FAILURE, "pthread_create");
	}

	return 0;
}

