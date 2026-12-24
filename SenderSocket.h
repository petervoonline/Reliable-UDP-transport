/* Peter Vo
 * CSCE 612
 * Fall 2026
 */

#ifndef SENDERSOCK_H
#define SENDERSOCK_H

#include "pch.h"

#define MAGIC_PORT 22345 // port the receiver listens on
#define MAX_PKT_SIZE (1500 - 28) // maximum UDP packet size accepted by receiver
#define MAGIC_PROTOCOL 0x8311AA
#define FORWARD_PATH 0
#define RETURN_PATH 1
#define MAX_SYN_ATTEMPTS 50 //SYN, maximum 50 tries
#define MAX_ATTEMPTS 50 //FIN and data, maximum 50 tries
#define ALPHA 0.125 // weight of a new sample in est_rtt, 1/8
#define BETA 0.25 // weight of a new sample in dev_rtt, 1/4

/* possible status codes from ss.Open, ss.Send, ss.Close */
#define STATUS_OK 0 // no error
#define ALREADY_CONNECTED 1 // second call to ss.Open() without closing connection
#define NOT_CONNECTED 2 // call to ss.Send()/Close() without ss.Open()
#define INVALID_NAME 3 // ss.Open() with targetHost that has no DNS entry
#define FAILED_SEND 4 // sendto() failed in kernel
#define TIMEOUT 5 // timeout after all retx attempts are exhausted
#define FAILED_RECV 6 // recvfrom() failed in kernel

/* header structs */
#pragma pack(push,1) // sets struct padding/alignment to 1 byte
// 4 bytes, first field of all packet
class Flags {
public:
	DWORD reserved : 5; // must be 0
	DWORD SYN : 1;
	DWORD ACK : 1;
	DWORD FIN : 1;
	DWORD magic : 24;
	Flags() { memset(this, 0, sizeof(*this)); magic = MAGIC_PROTOCOL; }
};

// 8 bytes, data and FIN header
class SenderDataHeader {
public:
	Flags flags;
	DWORD seq; // sequence number, starts at 0
};

// 20 bytes, router settings for the receiver to emulate
class LinkProperties {
public:
	float RTT;
	float speed;
	float pLoss[2];
	DWORD bufferSize; // router queue size
	LinkProperties() { memset(this, 0, sizeof(*this)); }
};

// 28 bytes, SYN packet
class SenderSynHeader {
public:
	SenderDataHeader sdh;
	LinkProperties lp;
};

// 12 bytes, reply from receiver
class ReceiverHeader {
public:
	Flags flags;
	DWORD recvWnd; //recvr window for flow control
	DWORD ackSeq; //next sequence receiver expects
};
#pragma pack(pop) //restores old packing

// one slot of the send buffer
class Packet {
public:
	int size; // bytes in pkt, header included
	double tx_time; // when the packet was last sent
	char pkt[MAX_PKT_SIZE];
};

//transport layer over UDP, provides Open, Send, and Close
class SenderSocket {
public:
	SenderSocket();
	~SenderSocket();
	int Open(const char* target_host, int port, int sender_window, LinkProperties* lp);
	int Send(char* buf, int bytes);
	int Close(double* elapsed_time);
	double get_est_rtt() { return est_rtt; }

private:
	SOCKET sock; //udp socket
	struct sockaddr_in remote; //receiver address and port
	LARGE_INTEGER start_time;
	double rto;
	double est_rtt; // estimated RTT
	double dev_rtt; // RTT deviation
	bool connected;
	DWORD seq; // next sequence number to send
	DWORD base; //oldest unacked packet
	int sender_window;
	int effective_window; // min of sender and receiver window
	int timeouts;
	int fast_retx;
	double data_start_time;
	double last_ack_time;
	HANDLE stats_thread;
	HANDLE quit_event; // stops the worker and stats threads
	Packet* pending_pkts; // shared buffer of pending packets
	HANDLE empty; // empty buffer slots
	HANDLE full; // packets to be sent
	HANDLE socket_ready; // flag when socket has data
	HANDLE worker_thread;
	int worker_status;
	DWORD next_to_send; //next packet to send
	DWORD last_released; //total empty slots released
	int base_retx; //retx count of base
	int dup_acks;
	double timer_expire; //base timeout
	static DWORD WINAPI worker_run(LPVOID param); //sends packets and handles ACKs
	void worker();
	int send_pkt(DWORD n);
	int receive_ack();
	volatile bool closing; //waiting for final ACKs
	double elapsed();
	static DWORD WINAPI stats_run(LPVOID param); // prints stats every 2s
};

#endif // SENDERSOCK_H
