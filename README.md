# Reliable UDP Transport

A reliable transport protocol built on top of UDP in C++ with Winsock. It sends a buffer to a receiver using a sliding window and makes sure every packet arrives in order, even when the link drops packets.

## Features

- SYN handshake to open the connection and FIN to close it
- Sliding window with the window size picked by the user and limited by the receiver window
- Timeout retransmission with an RTO computed from the estimated RTT and its deviation
- Fast retransmit after 3 duplicate ACKs
- Separate worker thread for sending and handling ACKs, and a stats thread that prints progress every 2 seconds
- CRC32 checksum of the sent data to compare with the receiver

## Building

Open `reliable_udp.sln` in Visual Studio and build for x64, or run:

```
msbuild reliable_udp.sln /p:Configuration=Release /p:Platform=x64
```

## Usage

```
reliable_udp.exe <host> <power> <window> <rtt> <fwd loss> <rtn loss> <speed Mbps>
```

- `host` receiver hostname or IP
- `power` sends 2^power DWORDs
- `window` sender window in packets
- `rtt` round trip time in seconds for the receiver to emulate
- `fwd loss`, `rtn loss` loss rate of data packets and ACKs, from 0 to 1
- `speed Mbps` link speed for the receiver to emulate

## Running with the receiver

Building the solution also builds `receiver.exe`, which emulates the link using the RTT, loss and speed the sender asks for in the SYN.

1. Start the receiver in one window. It takes no arguments and listens on UDP port 22345.

   ```
   receiver.exe
   ```

2. Run the sender in a second window and point it at the receiver.

   ```
   reliable_udp.exe localhost 20 50 0.1 0.01 0 100
   ```

3. When the transfer is done, both sides print the same checksum. Press Ctrl+C to stop the receiver.

To run across two machines, start the receiver on one and use its hostname or IP as the sender's host. The receiver's UDP port 22345 has to be allowed through the firewall.

Example:

```
> reliable_udp.exe localhost 16 50 0.1 0 0 100
Main:   sender W = 50, RTT 0.100 sec, loss 0 / 0, link 100 Mbps
Main:   initializing DWORD array with 2^16 elements... done in 1 ms
Main:   connected to localhost in 0.122 sec, pkt size 1472 bytes
[ 1.239] <-- FIN-ACK 180 window D761C955
Main:   transfer finished in 1.016 sec, 2064.27 Kbps, checksum D761C955
Main:   estRTT 0.101, ideal rate 5814.81 Kbps
```
