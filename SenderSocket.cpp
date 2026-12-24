/* Peter Vo
 * CSCE 612
 * Fall 2026
 */
#include "SenderSocket.h"

SenderSocket::SenderSocket() {
	QueryPerformanceCounter(&start_time); // start time for the timestamps
	sock = INVALID_SOCKET;
	rto = 1.0; // default RTO
	est_rtt = 0;
	dev_rtt = 0;
	connected = false;
	seq = 0;
	base = 0;
	sender_window = 0;
	effective_window = 0;
	timeouts = 0;
	fast_retx = 0;
	data_start_time = 0;
	last_ack_time = 0;
	stats_thread = NULL;
	quit_event = NULL;
	pending_pkts = NULL;
	empty = NULL;
	full = NULL;
	socket_ready = NULL;
	worker_thread = NULL;
	worker_status = STATUS_OK;
	next_to_send = 0;
	last_released = 0;
	base_retx = 0;
	dup_acks = 0;
	timer_expire = 0;
	closing = false;
	memset(&remote, 0, sizeof(remote));
}

SenderSocket::~SenderSocket() {
	// stop any running threads
	if (quit_event != NULL) {
		SetEvent(quit_event);
	}
	if (worker_thread != NULL) {
		WaitForSingleObject(worker_thread, INFINITE);
		CloseHandle(worker_thread);
	}
	if (stats_thread != NULL) {
		WaitForSingleObject(stats_thread, INFINITE);
		CloseHandle(stats_thread);
	}
	if (quit_event != NULL) {
		CloseHandle(quit_event);
	}
	if (empty != NULL) {
		CloseHandle(empty);
	}
	if (full != NULL) {
		CloseHandle(full);
	}
	if (socket_ready != NULL) {
		CloseHandle(socket_ready);
	}
	if (sock != INVALID_SOCKET) {
		closesocket(sock);
	}
	delete[] pending_pkts;
}

// calculate time passed since the new object
double SenderSocket::elapsed() {
	LARGE_INTEGER now, freq;
	QueryPerformanceCounter(&now);
	QueryPerformanceFrequency(&freq);
	return (double)(now.QuadPart - start_time.QuadPart) / freq.QuadPart;
}

int SenderSocket::Open(const char* target_host, int port, int sender_window, LinkProperties* lp) {
	if (connected) {
		return ALREADY_CONNECTED;
	}
	// resolve receiver address
	remote.sin_family = AF_INET;
	remote.sin_port = htons(port);
	DWORD ip = inet_addr(target_host);
	if (ip != INADDR_NONE) {
		remote.sin_addr.s_addr = ip;
	}
	else {
		struct hostent* host = gethostbyname(target_host);
		if (host == NULL) {
			printf("[%6.3f] --> target %s is invalid\n", elapsed(), target_host);
			return INVALID_NAME;
		}
		memcpy(&remote.sin_addr, host->h_addr, host->h_length);
	}
	// udp socket bound to port 0, os pick free port
	sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sock == INVALID_SOCKET) {
		printf("[%6.3f] --> failed socket with %d\n", elapsed(), WSAGetLastError());
		return FAILED_SEND;
	}
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_addr.s_addr = INADDR_ANY;
	local.sin_port = htons(0);
	if (bind(sock, (struct sockaddr*)&local, sizeof(local)) == SOCKET_ERROR) {
		printf("[%6.3f] --> failed bind with %d\n", elapsed(), WSAGetLastError());
		return FAILED_SEND;
	}
	int kernel_buffer = 20e6; // 20 meg
	if (setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (char*)&kernel_buffer, sizeof(int)) == SOCKET_ERROR) {
		printf("[%6.3f] --> failed setsockopt with %d\n", elapsed(), WSAGetLastError());
		return FAILED_SEND;
	}
	kernel_buffer = 20e6; // 20 meg
	if (setsockopt(sock, SOL_SOCKET, SO_SNDBUF, (char*)&kernel_buffer, sizeof(int)) == SOCKET_ERROR) {
		printf("[%6.3f] --> failed setsockopt with %d\n", elapsed(), WSAGetLastError());
		return FAILED_SEND;
	}
	this->sender_window = sender_window;
	lp->bufferSize = sender_window + MAX_ATTEMPTS;
	rto = max(1.0, 2.0 * lp->RTT); // SYN RTO is the larger of 1 sec and 2 * RTT

	// initialize SYN
	SenderSynHeader syn;
	syn.sdh.flags.SYN = 1;
	syn.sdh.seq = seq;
	syn.lp = *lp;
	// send the SYN
	for (int attempt = 1; attempt <= MAX_SYN_ATTEMPTS; attempt++) {
		double send_time = elapsed();
		if (sendto(sock, (char*)&syn, sizeof(syn), 0, (struct sockaddr*)&remote, sizeof(remote)) == SOCKET_ERROR) {
			printf("[%6.3f] --> failed sendto with %d\n", elapsed(), WSAGetLastError());
			return FAILED_SEND;
		}
		// wait max rto seconds for reply
		fd_set fd;
		FD_ZERO(&fd);
		FD_SET(sock, &fd);
		struct timeval timeout;
		timeout.tv_sec = (long)rto;
		timeout.tv_usec = (long)((rto - timeout.tv_sec) * 1e6);
		int select_ret = select(0, &fd, NULL, NULL, &timeout);
		// retransmit
		if (select_ret == 0) {
			continue;
		}
		if (select_ret == SOCKET_ERROR) {
			printf("[%6.3f] <-- failed recvfrom with %d\n", elapsed(), WSAGetLastError());
			return FAILED_RECV;
		}
		ReceiverHeader rh;
		if (recvfrom(sock, (char*)&rh, sizeof(rh), 0, NULL, NULL) == SOCKET_ERROR) {
			printf("[%6.3f] <-- failed recvfrom with %d\n", elapsed(), WSAGetLastError());
			return FAILED_RECV;
		}
		// SYN-ACK received, first sample is the estimated RTT
		if (rh.flags.SYN && rh.flags.ACK) {
			est_rtt = elapsed() - send_time;
			dev_rtt = 0;
			rto = 3 * est_rtt;
			effective_window = min(sender_window, (int)rh.recvWnd);
			connected = true;
			return STATUS_OK;
		}
	}
	return TIMEOUT;
}

int SenderSocket::Close(double* elapsed_time) {
	if (!connected) {
		return NOT_CONNECTED;
	}
	*elapsed_time = last_ack_time - data_start_time;
	// initialize FIN
	SenderDataHeader fin;
	fin.flags.FIN = 1;
	fin.seq = seq;
	// send the FIN
	for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
		if (sendto(sock, (char*)&fin, sizeof(fin), 0, (struct sockaddr*)&remote, sizeof(remote)) == SOCKET_ERROR) {
			printf("[%6.3f] --> failed sendto with %d\n", elapsed(), WSAGetLastError());
			return FAILED_SEND;
		}
		// wait max rto seconds for reply
		fd_set fd;
		FD_ZERO(&fd);
		FD_SET(sock, &fd);
		struct timeval timeout;
		timeout.tv_sec = (long)rto;
		timeout.tv_usec = (long)((rto - timeout.tv_sec) * 1e6);
		int select_ret = select(0, &fd, NULL, NULL, &timeout);
		// retransmit
		if (select_ret == 0) {
			continue;
		}
		if (select_ret == SOCKET_ERROR) {
			printf("[%6.3f] <-- failed recvfrom with %d\n", elapsed(), WSAGetLastError());
			return FAILED_RECV;
		}
		ReceiverHeader rh;
		if (recvfrom(sock, (char*)&rh, sizeof(rh), 0, NULL, NULL) == SOCKET_ERROR) {
			printf("[%6.3f] <-- failed recvfrom with %d\n", elapsed(), WSAGetLastError());
			return FAILED_RECV;
		}
		// FIN-ACK received, connection closed
		if (rh.flags.FIN && rh.flags.ACK) {
			printf("[%6.3f] <-- FIN-ACK %d window %X\n", elapsed(), rh.ackSeq, rh.recvWnd);
			connected = false;
			closesocket(sock);
			sock = INVALID_SOCKET;
			return STATUS_OK;
		}
	}
	return TIMEOUT;
}
