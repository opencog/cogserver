/*
 * opencog/network/WebSocket.cc
 *
 * Copyright (C) 2022 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <string>

#include <opencog/util/exceptions.h>
#include <opencog/util/Logger.h>

#include "ServerSocket.h"

using namespace opencog;

// ==================================================================

/// Read from the websocket, decoding all framing and control bits,
/// and return the text data as a string. This returns one frame
/// at a time. No attempt is made to consolidate fragments.
std::string ServerSocket::get_websocket_line()
{
	// If we are here, then we are expecting a frame header.
	// Get frame and opcode
	unsigned char fop;
	asio::read(*_socket, asio::buffer(&fop, 1));

	// bool finbit = fop & 0x80;
	unsigned char opcode = fop & 0xf;

	// Handle pings
	while (9 == opcode or 0xa == opcode)
	{
		std::string pingd = get_websocket_data();

		// If ping, send a pong, copying the data.
		if (9 == opcode)
		{
			size_t paylen = pingd.size();
			char header[2];
			header[0] = 0x8a;
			header[1] = (char) paylen;
			Send(asio::const_buffer(header, 2));
			if (0 < paylen)
				Send(asio::const_buffer(pingd.data(), paylen));
		}

		// And wait for the next frame...
		asio::read(*_socket, asio::buffer(&fop, 1));
		// finbit = fop & 0x80;
		opcode = fop & 0xf;
	}

	// Socket close message .. just quit.
	if (8 == opcode)
	{
		logger().info("Received WebSocket close");
		throw SilentException();
	}

	// We only support text data.
	if (1 != opcode)
	{
		logger().warn("Not expecting binary websocket data; opcode=%d",
			opcode);
		throw SilentException();
	}

	return get_websocket_data();
}

/// Read from the websocket, decoding the length and data.
/// Assumes the opcode has already been read.
/// Return the text data as a string. This returns one frame
/// at a time. No attempt is made to consolidate fragments.
std::string ServerSocket::get_websocket_data(void)
{
	// Mask and payload length
	unsigned char mpay;
	asio::read(*_socket, asio::buffer(&mpay, 1));
	bool maskbit = mpay & 0x80;
	int8_t paybyte = mpay & 0x7f;
	int64_t paylen = paybyte;

	if (126 == paybyte)
	{
		uint16_t shore;
		asio::read(*_socket, asio::buffer(&shore, 2));
		paylen = ntohs(shore);
	}
	else if (127 == paybyte)
	{
		uint32_t lunglo, lunghi;
		asio::read(*_socket, asio::buffer(&lunghi, 4));
		asio::read(*_socket, asio::buffer(&lunglo, 4));
		uint64_t lung = ntohl(lunghi);
		lung = lung << 32 | ntohl(lunglo);
		if ((1UL << 40) < lung)
		{
			logger().warn("Websocket insane length %lu\n", lung);
			throw SilentException();
		}
		paylen = lung;
	}

	// It is an error if the maskbit is not set. Bail out.
	if (not maskbit)
	{
		logger().warn("WebSocket received unmasked data!");
		throw SilentException();
	}

	uint32_t mask;
	asio::read(*_socket, asio::buffer(&mask, 4));

	// Use malloc inside of std::string to get a buffer.
	std::string blob;
	blob.resize(paylen);
	char* data = blob.data();
	asio::read(*_socket, asio::buffer(data, paylen));

	// Bulk unmask the data, using XOR.
	uint32_t *dp = (uint32_t *) data;
	int64_t i=0;
	while (i <= paylen-4)
	{
		*dp = *dp ^ mask;
		++dp;
		i += 4;
	}

	// Unmask any remaining bytes.
	for (unsigned int j=0; j<paylen%4; j++)
		data[i+j] = data[i+j] ^ ((mask >> (8*j)) & 0xff);

	// We're not actually going to use a line protocol, when we're
	// using websockets. If the user wants to search for newline
	// chars in the datastream, they are welcome to. We're not
	// going to futz with that.
	return blob;
}

/// Send a WebSocket pong message.
void ServerSocket::send_websocket_pong()
{
	char header[2];
	header[0] = 0x8a;
	header[1] = 0;
	Send(asio::const_buffer(header, 2));
}

/// Send string via websocket, performing framing.
void ServerSocket::send_websocket(const std::string& cmd)
{
    // Send only one packet, and indicate it's length.
    size_t paylen = cmd.size();
    char header[10];
    header[0] = 0x81;
    if (paylen < 126)
    {
        header[1] = (char) paylen;
        Send(asio::const_buffer(header, 2));
    }
    else if (paylen < 65536)
    {
        header[1] = 126;
        header[2] = (paylen >> 8) & 0xff;
        header[3] = paylen & 0xff;
        Send(asio::const_buffer(header, 4));
    }
    else
    {
        header[1] = 127;
        header[2] = (paylen >> 56) & 0xff;
        header[3] = (paylen >> 48) & 0xff;
        header[4] = (paylen >> 40) & 0xff;
        header[5] = (paylen >> 32) & 0xff;
        header[6] = (paylen >> 24) & 0xff;
        header[7] = (paylen >> 16) & 0xff;
        header[8] = (paylen >> 8) & 0xff;
        header[9] = paylen & 0xff;
        Send(asio::const_buffer(header, 10));
    }

    // Send the actual data.
    Send(asio::const_buffer(cmd.c_str(), paylen));
}

// ==================================================================
