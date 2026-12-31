/*
 * opencog/cogserver/server/NineServer.cc
 *
 * Copyright (c) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <sys/prctl.h>
#include <unistd.h>

#include <map>
#include <mutex>
#include <cstdint>
#include <time.h>

#include <opencog/util/exceptions.h>
#include <opencog/util/Logger.h>

#include <opencog/cogserver/server/NineServer.h>

using namespace opencog;

// Each AtomSpace gets exactly one AtomFsIndex, shared by every
// *live* connection serving that AtomSpace, so that the same atom
// always maps to the same NineNode (and thus the same Qid)
// regardless of which connection is asking. The map holds weak
// references: when the last connection for an AtomSpace closes, its
// index (and its grip on the AtomSpace) is released rather than
// pinned forever. Qids are deterministic, so a rebuilt index serves
// identical Qids.
static plan9::AtomFsIndexPtr get_index(const AtomSpacePtr& as)
{
	static std::mutex mtx;
	static std::map<AtomSpace*, std::weak_ptr<plan9::AtomFsIndex>> indexes;

	std::lock_guard<std::mutex> lock(mtx);
	for (auto it = indexes.begin(); it != indexes.end(); )
		it = it->second.expired() ? indexes.erase(it) : std::next(it);

	plan9::AtomFsIndexPtr idx = indexes[as.get()].lock();
	if (nullptr == idx)
	{
		idx = std::make_shared<plan9::AtomFsIndex>(as);
		indexes[as.get()] = idx;
	}
	return idx;
}

NineServer::NineServer(const Handle& hcsn, SocketManager* mgr) :
	ServerSocket(mgr),
	_hcsn(hcsn)
{
}

NineServer::~NineServer()
{
	logger().info("9P client disconnected");
}

// ==================================================================

// Called before any data is sent/received.
void NineServer::OnConnection(void)
{
	logger().info("9P client connected");

	// Hold the index for the lifetime of the connection: it must
	// outlive the session (and every node the session's fids hold).
	_index = get_index(AtomSpaceCast(_hcsn->getAtomSpace()));
	_session.reset(new plan9::NineSession(_index->root()));
}

// Called for each complete 9P frame received (the socket is in
// act_as_9p() framing mode, so `line` is one raw message, size
// prefix included).
void NineServer::OnLine(const std::string& line)
{
	try
	{
		Send(_session->handle_message(line));
	}
	catch (const std::exception& e)
	{
		// A frame that cannot even be decoded means the peer is not
		// speaking 9P; drop the connection, per common practice.
		logger().warn("9P: dropping connection: %s", e.what());
		throw SilentException();
	}
}

// ==================================================================

// The 9P read loop, running in its own thread. 9P is port-determined:
// every connection on the 9P port is 9P from the first byte, so this
// class overrides handle_connection(), and ServerSocket's loop never
// sees a 9P socket. Complete 9P frames are handed to OnLine() as-is;
// no text-based line discipline is applied.
void NineServer::handle_connection(void)
{
	prctl(PR_SET_NAME, "cogserv:connect", 0, 0, 0);
	_tid = gettid();
	_pth = pthread_self();
	logger().debug("NineServer::handle_connection()");

	OnConnection();
	asio::streambuf b;
	while (true)
	{
		try
		{
			_status = IWAIT;
			std::string line = get_9p_message(b);

			_last_activity = time(nullptr);
			_line_count++;
			total_line_count++;
			_status = QUING;

			// 9P messages are framed, complete and binary. Hand them
			// off as-is, bypassing all text-based line discipline.
			OnLine(line);
		}
		catch (const std::system_error& e)
		{
			if (e.code() == asio::error::eof) {
				// EOF received, but there may still be data in the
				// socket buffer. Try to drain it before breaking; a
				// leftover partial frame cannot be processed, and
				// will be rejected by get_9p_message().
				try {
					std::error_code ec;
					size_t avail = _socket->available(ec);
					if (not ec and 0 < avail) {
						asio::read(*_socket, b,
							asio::transfer_exactly(avail), ec);
						// If we successfully read more data, continue
						// the loop to process it. Otherwise, break.
						if (not ec) continue;
					}
				} catch (...) {}
				break;
			} else if (e.code() == asio::error::connection_reset) {
				break;
			} else if (e.code() == asio::error::not_connected) {
				break;
			} else if (e.code() == asio::error::bad_descriptor) {
				// We hit this during cogserver shutdown.
				break;
			} else {
				logger().error("NineServer::handle_connection(): Error reading data. Message: %s", e.what());
			}
		}
		catch (const SilentException& e)
		{
			break;
		}
	}

	_last_activity = time(nullptr);
	_status = CLOSE;

	logger().debug("NineServer::exiting handle_connection()");

	delete this;
}

// ==================================================================

// Maximum allowed 9P message size. The actual working message size
// is negotiated by Tversion/Rversion in some higher layer; this is
// only a sanity check, protecting against malformed junk arriving
// on the socket.
#define MAX_9P_MSIZE (16*1024*1024)

/// Read a single 9P2000 message from the socket. All 9P messages
/// are binary, and are length-prefixed: `size[4] type[1] tag[2] ...`
/// where size is a little-endian byte count that includes the four
/// size bytes themselves. The complete message, including the size
/// prefix, is returned, so that upper layers can decode it.
std::string NineServer::get_9p_message(asio::streambuf& b)
{
	if (b.size() < 4)
		asio::read(*_socket, b,
			asio::transfer_at_least(4 - b.size()));

	std::istream is(&b);
	std::string msg;
	msg.resize(4);
	is.read(&msg[0], 4);

	uint32_t msize =
		((uint32_t)(unsigned char)msg[0]) |
		((uint32_t)(unsigned char)msg[1] << 8) |
		((uint32_t)(unsigned char)msg[2] << 16) |
		((uint32_t)(unsigned char)msg[3] << 24);

	// The smallest valid 9P message is size[4] type[1] tag[2].
	if (msize < 7 or MAX_9P_MSIZE < msize)
	{
		logger().warn("NineServer: insane 9P message size %u", msize);
		throw SilentException();
	}

	size_t rest = msize - 4;
	if (b.size() < rest)
		asio::read(*_socket, b,
			asio::transfer_at_least(rest - b.size()));

	msg.resize(msize);
	is.read(&msg[4], rest);
	return msg;
}

// ==================================================================
