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
