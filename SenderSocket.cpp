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

DWORD WINAPI SenderSocket::stats_run(LPVOID param) {
	SenderSocket* ss = (SenderSocket*)param;
	int payload = MAX_PKT_SIZE - sizeof(SenderDataHeader);
	DWORD prev_base = ss->base;
	double prev_time = ss->elapsed();
	while (WaitForSingleObject(ss->quit_event, 2000) == WAIT_TIMEOUT) {
		double now = ss->elapsed();
		DWORD base = ss->base;
		// speed since the last print
		double mbps = (double)(base - prev_base) * 8 * payload / (now - prev_time) / 1e6;
		printf("[%3d] B %6d (%5.1f MB) N %6d T %d F %d W %d S %.3f Mbps RTT %.3f\n",
			(int)now, base, (double)base * payload / 1e6, ss->seq, ss->timeouts,
			ss->fast_retx, ss->effective_window, mbps, ss->est_rtt);
		prev_base = base;
		prev_time = now;
	}
	return 0;
}

DWORD WINAPI SenderSocket::worker_run(LPVOID param) {
	SenderSocket* ss = (SenderSocket*)param;
	ss->worker();
	return 0;
}

void SenderSocket::worker() {
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	HANDLE events[] = {socket_ready, full, quit_event};
	while (true) {
		DWORD timeout = INFINITE;
		if (base < next_to_send) {
			timeout = (DWORD)max(0.0, (timer_expire - elapsed()) * 1000);
		}
		DWORD ret = WaitForMultipleObjects(3, events, FALSE, timeout);
		switch (ret) {
		case WAIT_TIMEOUT:
			//retx base
			if (base_retx == MAX_ATTEMPTS - 1) {
				worker_status = TIMEOUT;
				break;
			}
			worker_status = send_pkt(base);
			base_retx++;
			timeouts++;
			timer_expire = elapsed() + rto;
			break;
		case WAIT_OBJECT_0:
			worker_status = receive_ack();
			break;
		case WAIT_OBJECT_0 + 1:
			if (next_to_send == 0) {
				data_start_time = elapsed();
			}
			if (base == next_to_send) {
				timer_expire = elapsed() + rto;
			}
			worker_status = send_pkt(next_to_send);
			next_to_send++;
			break;
		case WAIT_OBJECT_0 + 2:
			break;
		default:
			printf("[%6.3f] --> failed wait with %d\n", elapsed(), GetLastError());
			worker_status = FAILED_RECV;
		}
		if (ret == WAIT_OBJECT_0 + 2 || worker_status != STATUS_OK || (closing && base == seq)) {
			break;
		}
	}
	SetEvent(quit_event); //signal quit
}

int SenderSocket::send_pkt(DWORD n) {
	Packet* p = pending_pkts + n % sender_window;
	p->tx_time = elapsed();
	if (sendto(sock, p->pkt, p->size, 0, (struct sockaddr*)&remote, sizeof(remote)) == SOCKET_ERROR) {
		printf("[%6.3f] --> failed sendto with %d\n", elapsed(), WSAGetLastError());
		return FAILED_SEND;
	}
	return STATUS_OK;
}

int SenderSocket::receive_ack() {
	ReceiverHeader rh;
	if (recvfrom(sock, (char*)&rh, sizeof(rh), 0, NULL, NULL) == SOCKET_ERROR) {
		int err = WSAGetLastError();
		if (err == WSAEWOULDBLOCK) {
			return STATUS_OK;
		}
		printf("[%6.3f] <-- failed recvfrom with %d\n", elapsed(), err);
		return FAILED_RECV;
	}
	DWORD y = rh.ackSeq;
	if (y > base) {
		//RTT sample only if base not retx
		if (base_retx == 0) {
			double sample = elapsed() - pending_pkts[(y - 1) % sender_window].tx_time;
			est_rtt = (1 - ALPHA) * est_rtt + ALPHA * sample;
			dev_rtt = (1 - BETA) * dev_rtt + BETA * fabs(sample - est_rtt);
			rto = est_rtt + 4 * max(dev_rtt, 0.010);
		}
		base = y;
		base_retx = 0;
		dup_acks = 0;
		last_ack_time = elapsed();
		timer_expire = last_ack_time + rto;
		effective_window = min(sender_window, (int)rh.recvWnd);
		// how much we can advance the semaphore
		int new_released = (int)(base + effective_window - last_released);
		if (new_released > 0) {
			ReleaseSemaphore(empty, new_released, NULL);
			last_released += new_released;
		}
	}
	else if (y == base && base < next_to_send) {
		dup_acks++;
		//fast retx
		if (dup_acks == 3) {
			int status = send_pkt(base);
			if (status != STATUS_OK) {
				return status;
			}
			base_retx++;
			fast_retx++;
			timer_expire = elapsed() + rto;
		}
	}
	return STATUS_OK;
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
			pending_pkts = new Packet[sender_window];
			empty = CreateSemaphore(NULL, 0, sender_window, NULL);
			full = CreateSemaphore(NULL, 0, sender_window, NULL);
			socket_ready = CreateEvent(NULL, FALSE, FALSE, NULL);
			quit_event = CreateEvent(NULL, TRUE, FALSE, NULL);
			last_released = effective_window;
			ReleaseSemaphore(empty, last_released, NULL);
			WSAEventSelect(sock, socket_ready, FD_READ);
			worker_thread = CreateThread(NULL, 0, worker_run, this, 0, NULL);
			stats_thread = CreateThread(NULL, 0, stats_run, this, 0, NULL);
			return STATUS_OK;
		}
	}
	return TIMEOUT;
}

int SenderSocket::Send(char* buf, int bytes) {
	if (!connected) {
		return NOT_CONNECTED;
	}
	// wait for a free slot or quit
	HANDLE events[] = {quit_event, empty};
	if (WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0) {
		return worker_status;
	}
	Packet* p = pending_pkts + seq % sender_window;
	SenderDataHeader* hdr = (SenderDataHeader*)p->pkt;
	hdr->flags = Flags();
	hdr->seq = seq;
	memcpy(p->pkt + sizeof(SenderDataHeader), buf, bytes);
	p->size = sizeof(SenderDataHeader) + bytes;
	seq++; // receiver ACKs with the next sequence number
	ReleaseSemaphore(full, 1, NULL);
	return STATUS_OK;
}

int SenderSocket::Close(double* elapsed_time) {
	if (!connected) {
		return NOT_CONNECTED;
	}
	closing = true;
	SetEvent(socket_ready);
	WaitForSingleObject(worker_thread, INFINITE);
	CloseHandle(worker_thread);
	worker_thread = NULL;
	WaitForSingleObject(stats_thread, INFINITE);
	CloseHandle(stats_thread);
	stats_thread = NULL;
	if (worker_status != STATUS_OK) {
		return worker_status;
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
