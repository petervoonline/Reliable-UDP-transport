#include "../SenderSocket.h"
#include <queue>

#define RECV_WINDOW 8000 //packets that can be buffered out of order

//reply waiting for its emulated delay
class PendingAck {
public:
	double send_time;
	ReceiverHeader rh;
	struct sockaddr_in to;
};

//receiver side of the protocol, emulates the link from the SYN settings
class Receiver {
public:
	Receiver();
	~Receiver();
	bool open(int port);
	void run();
private:
	SOCKET sock;
	LARGE_INTEGER start_time;
	LARGE_INTEGER freq;
	LinkProperties lp;
	struct sockaddr_in sender;
	bool connected;
	bool finished; //FIN received
	DWORD next_seq; //next in order packet
	DWORD crc; //running crc of in order data
	DWORD crc_table[256];
	double link_free; //time the emulated link is free
	char* slots; //payloads of buffered packets
	int* slot_size;
	bool* have;
	std::queue<PendingAck> pending;
	double elapsed();
	bool lost(int path);
	bool pass_link(int bytes, double now, double* arrive);
	void schedule(ReceiverHeader& rh, double arrive);
	void start_conn(SenderSynHeader* syn, struct sockaddr_in& from, double now);
	void handle(char* buf, int bytes, struct sockaddr_in& from);
	void store(DWORD seq, char* data, int size);
};

Receiver::Receiver() {
	QueryPerformanceFrequency(&freq);
	QueryPerformanceCounter(&start_time);
	sock = INVALID_SOCKET;
	memset(&sender, 0, sizeof(sender));
	connected = false;
	finished = false;
	next_seq = 0;
	crc = 0xFFFFFFFF;
	link_free = 0;
	slots = new char[(size_t)RECV_WINDOW * MAX_PKT_SIZE];
	slot_size = new int[RECV_WINDOW];
	have = new bool[RECV_WINDOW];
	memset(have, 0, RECV_WINDOW * sizeof(bool));
	//same table as the sender checksum
	for (DWORD i = 0; i < 256; i++) {
		DWORD c = i;
		for (int j = 0; j < 8; j++) {
			c = (c & 1) ? (0xEDB88320 ^ (c >> 1)) : (c >> 1);
		}
		crc_table[i] = c;
	}
}

Receiver::~Receiver() {
	if (sock != INVALID_SOCKET) {
		closesocket(sock);
	}
	delete[] slots;
	delete[] slot_size;
	delete[] have;
}

double Receiver::elapsed() {
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	return (double)(now.QuadPart - start_time.QuadPart) / freq.QuadPart;
}

bool Receiver::open(int port) {
	sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sock == INVALID_SOCKET) {
		printf("failed socket with %d\n", WSAGetLastError());
		return false;
	}
	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_addr.s_addr = INADDR_ANY;
	local.sin_port = htons(port);
	if (bind(sock, (struct sockaddr*)&local, sizeof(local)) == SOCKET_ERROR) {
		printf("failed bind on port %d with %d\n", port, WSAGetLastError());
		return false;
	}
	int kernel_buffer = 20000000; //20 meg
	if (setsockopt(sock, SOL_SOCKET, SO_RCVBUF, (char*)&kernel_buffer, sizeof(int)) == SOCKET_ERROR) {
		printf("failed setsockopt with %d\n", WSAGetLastError());
		return false;
	}
	return true;
}

//random drop with the loss rate of the path
bool Receiver::lost(int path) {
	return (double)rand() / RAND_MAX < lp.pLoss[path];
}

//emulate the bottleneck link, false if the router queue is full
bool Receiver::pass_link(int bytes, double now, double* arrive) {
	double tx = 0;
	if (lp.speed > 0) {
		tx = bytes * 8 / lp.speed;
	}
	if (link_free < now) {
		link_free = now;
	}
	if (tx > 0 && (link_free - now) / tx >= lp.bufferSize) {
		return false;
	}
	link_free += tx;
	*arrive = link_free;
	return true;
}

//reply goes out one RTT after the packet leaves the link
void Receiver::schedule(ReceiverHeader& rh, double arrive) {
	if (lost(RETURN_PATH)) {
		return;
	}
	PendingAck p;
	p.send_time = arrive + lp.RTT;
	p.rh = rh;
	p.to = sender;
	pending.push(p);
}

void Receiver::start_conn(SenderSynHeader* syn, struct sockaddr_in& from, double now) {
	lp = syn->lp;
	sender = from;
	connected = true;
	finished = false;
	next_seq = 0;
	crc = 0xFFFFFFFF;
	link_free = now;
	memset(have, 0, RECV_WINDOW * sizeof(bool));
	while (!pending.empty()) {
		pending.pop();
	}
	printf("[%7.3f] SYN from %s:%d, RTT %.3f, loss %g / %g, link %.0f Mbps, buffer %d\n", now,
		inet_ntoa(from.sin_addr), ntohs(from.sin_port), lp.RTT, lp.pLoss[FORWARD_PATH],
		lp.pLoss[RETURN_PATH], lp.speed / 1e6, lp.bufferSize);
}

void Receiver::store(DWORD seq, char* data, int size) {
	if (seq >= next_seq && seq < next_seq + RECV_WINDOW && !have[seq % RECV_WINDOW]) {
		int slot = seq % RECV_WINDOW;
		memcpy(slots + (size_t)slot * MAX_PKT_SIZE, data, size);
		slot_size[slot] = size;
		have[slot] = true;
	}
	//move up past the in order packets
	while (have[next_seq % RECV_WINDOW]) {
		int slot = next_seq % RECV_WINDOW;
		unsigned char* p = (unsigned char*)slots + (size_t)slot * MAX_PKT_SIZE;
		for (int i = 0; i < slot_size[slot]; i++) {
			crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
		}
		have[slot] = false;
		next_seq++;
	}
}

void Receiver::handle(char* buf, int bytes, struct sockaddr_in& from) {
	if (bytes < (int)sizeof(SenderDataHeader)) {
		return;
	}
	SenderDataHeader* sdh = (SenderDataHeader*)buf;
	if (sdh->flags.magic != MAGIC_PROTOCOL) {
		return;
	}
	double now = elapsed();
	bool same_sender = connected && from.sin_addr.s_addr == sender.sin_addr.s_addr && from.sin_port == sender.sin_port;
	ReceiverHeader rh;
	rh.recvWnd = RECV_WINDOW;
	if (sdh->flags.SYN) {
		if (bytes < (int)sizeof(SenderSynHeader)) {
			return;
		}
		//a repeated SYN keeps the connection, anything else starts over
		if (!same_sender || finished) {
			start_conn((SenderSynHeader*)buf, from, now);
		}
		double arrive;
		if (lost(FORWARD_PATH) || !pass_link(bytes, now, &arrive)) {
			return;
		}
		rh.flags.SYN = 1;
		rh.flags.ACK = 1;
		rh.ackSeq = 0;
		schedule(rh, arrive);
		return;
	}
	if (!same_sender) {
		return;
	}
	double arrive;
	if (lost(FORWARD_PATH) || !pass_link(bytes, now, &arrive)) {
		return;
	}
	if (sdh->flags.FIN) {
		//FIN only counts if all data is in
		if (sdh->seq != next_seq) {
			return;
		}
		if (!finished) {
			printf("[%7.3f] FIN after %u packets, checksum %X\n", now, next_seq, crc ^ 0xFFFFFFFF);
			finished = true;
		}
		//window field carries the checksum back
		rh.flags.FIN = 1;
		rh.flags.ACK = 1;
		rh.recvWnd = crc ^ 0xFFFFFFFF;
		rh.ackSeq = next_seq;
		schedule(rh, arrive);
		return;
	}
	store(sdh->seq, buf + sizeof(SenderDataHeader), bytes - sizeof(SenderDataHeader));
	rh.flags.ACK = 1;
	rh.ackSeq = next_seq;
	schedule(rh, arrive);
}

void Receiver::run() {
	char buf[MAX_PKT_SIZE];
	while (true) {
		double now = elapsed();
		while (!pending.empty() && pending.front().send_time <= now) {
			PendingAck& p = pending.front();
			sendto(sock, (char*)&p.rh, sizeof(p.rh), 0, (struct sockaddr*)&p.to, sizeof(p.to));
			pending.pop();
		}
		//sleep until the next reply is due or a packet comes in
		double wait = 1.0;
		if (!pending.empty()) {
			wait = max(0.0, pending.front().send_time - now);
		}
		fd_set fd;
		FD_ZERO(&fd);
		FD_SET(sock, &fd);
		struct timeval timeout;
		timeout.tv_sec = (long)wait;
		timeout.tv_usec = (long)((wait - timeout.tv_sec) * 1e6);
		int ret = select(0, &fd, NULL, NULL, &timeout);
		if (ret == SOCKET_ERROR) {
			printf("failed select with %d\n", WSAGetLastError());
			return;
		}
		if (ret == 0) {
			continue;
		}
		struct sockaddr_in from;
		int from_len = sizeof(from);
		int bytes = recvfrom(sock, buf, MAX_PKT_SIZE, 0, (struct sockaddr*)&from, &from_len);
		if (bytes == SOCKET_ERROR) {
			continue;
		}
		handle(buf, bytes, from);
	}
}

int main(int argc, char* argv[]) {
	if (argc != 1) {
		printf("Usage: receiver.exe\n");
		printf("Takes no arguments. Start it first, then run the sender in another window\n");
		printf("    reliable_udp.exe <receiver host> <power> <window> <rtt> <fwd loss> <rtn loss> <speed Mbps>\n");
		return 1;
	}
	WSADATA wsa_data;
	if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
		printf("Failed to start Winsock\n");
		return 1;
	}
	srand((unsigned)time(NULL));
	Receiver r;
	if (!r.open(MAGIC_PORT)) {
		WSACleanup();
		return 1;
	}
	printf("Receiver listening on UDP port %d, press Ctrl+C to stop\n", MAGIC_PORT);
	printf("Run the sender in another window, for example\n");
	printf("    reliable_udp.exe localhost 20 50 0.1 0.01 0 100\n");
	r.run();
	WSACleanup();
	return 0;
}
