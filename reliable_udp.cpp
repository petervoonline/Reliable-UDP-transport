/* Peter Vo
 * CSCE 612
 * Fall 2026
 */

#include "SenderSocket.h"
#include "checksum.h"
#include "pch.h"

int main(int argc, char* argv[]) {
	if (argc != 8) {
		printf("Failed to run. Usage: reliable_udp.exe <host> <power> <window> <rtt> <fwd loss> <rtn loss> <speed Mbps>\n");
		return 1;
	}
	const char* target_host = argv[1];
	int power = atoi(argv[2]);
	int sender_window = atoi(argv[3]);
	double rtt = atof(argv[4]);
	double fwd_loss = atof(argv[5]);
	double rtn_loss = atof(argv[6]);
	double speed_mbps = atof(argv[7]);

	if (power <= 0 || sender_window <= 0 || rtt < 0 || rtt >= 30
		|| fwd_loss < 0 || fwd_loss >= 1 || rtn_loss < 0
		|| rtn_loss >= 1 || speed_mbps <= 0 || speed_mbps > 10000) {
		printf("Failed to run. Usage: reliable_udp.exe <host> <power> <window> <rtt> <fwd loss> <rtn loss> <speed Mbps>\n");
		return 1;
	}
	printf("Main:\tsender W = %d, RTT %.3f sec, loss %g / %g, link %.0f Mbps\n", sender_window, rtt, fwd_loss, rtn_loss, speed_mbps);

	//initialize DWORDs array
	printf("Main:\tinitializing DWORD array with 2^%d elements... ", power);
	clock_t start = clock();
	UINT64 dword_buf_size = (UINT64)1 << power;
	DWORD* dword_buf = new DWORD[dword_buf_size];
	for (UINT64 i = 0; i < dword_buf_size; i++) {
		dword_buf[i] = (DWORD)i;
	}
	printf("done in %d ms\n", (int)((clock() - start) * 1000 / CLOCKS_PER_SEC));

	//initilaize LinkProperties
	LinkProperties lp;
	lp.RTT = rtt;
	lp.speed = (1e6 * speed_mbps); //convert mbps to bits/sec
	lp.pLoss[FORWARD_PATH] = fwd_loss;
	lp.pLoss[RETURN_PATH] = rtn_loss;

	// Start Winsock
	WSADATA wsa_data;
	if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
		printf("Failed to initialzie Winsock\n");
		delete[] dword_buf;
		return 1;
	}

	SenderSocket ss;
	// connect to receiver
	clock_t open_start = clock();
	int status = ss.Open(target_host, MAGIC_PORT, sender_window, &lp);
	if (status != STATUS_OK) {
		printf("Main:\tconnect failed with status %d\n", status);
		delete[] dword_buf;
		WSACleanup();
		return 1;
	}
	printf("Main:\tconnected to %s in %.3f sec, pkt size %d bytes\n", target_host, (double)(clock() - open_start) / CLOCKS_PER_SEC, MAX_PKT_SIZE);

	// close connection
	double elapsed_time;
	status = ss.Close(&elapsed_time);
	if (status != STATUS_OK) {
		printf("Main:\tclose failed with status %d\n", status);
		delete[] dword_buf;
		WSACleanup();
		return 1;
	}

	delete[] dword_buf;
	WSACleanup();
	return 0;
}
