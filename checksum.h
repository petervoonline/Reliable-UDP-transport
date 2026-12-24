/* Peter Vo
 * CSCE 612
 * Fall 2026
 */

#ifndef CHECKSUM_H
#define CHECKSUM_H

#include "pch.h"

// CRC-32 checksum of a buffer
class Checksum {
public:
	Checksum();
	DWORD CRC32(unsigned char* buf, size_t len);

private:
	DWORD crc_table[256]; // CRC value for every byte
};

#endif // CHECKSUM_H
