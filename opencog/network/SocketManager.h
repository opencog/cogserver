/*
 * opencog/network/SocketManager.h
 *
 * Copyright (C) 2025 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_SOCKET_MANAGER_H
#define _OPENCOG_SOCKET_MANAGER_H

#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace opencog
{

class ServerSocket;
class ConsoleSocket;
class GenericShell;

/**
 * SocketManager manages all active socket connections.
 * Tracks open sockets, enforces connection limits, and provides
 * synchronization primitives like barrier for coordinating
 * across multiple socket connections.
 */
class SocketManager
{
	friend class ServerSocket;
	friend class GenericShell;   // Calls block_on_bar()

private:
	// Socket registry
	std::mutex _sock_lock;
	std::set<ServerSocket*> _sock_list;

	// Connection limiting
	unsigned int _max_open_sockets;
	volatile unsigned int _num_open_sockets;
	std::mutex _max_mtx;
	std::condition_variable _max_cv;
	size_t _num_open_stalls;

	// Barrier synchronization (for global_barrier)
	std::mutex _global_barrier_mtx;
	std::condition_variable _global_barrier_cv;
	bool _global_barrier_active;

	// UUID-based barrier tracking (for recv_barrier)
	struct BarrierState {
		uint8_t remaining;    // Counts down as sockets arrive
		uint8_t to_exit;      // Counts down as sockets exit (for cleanup)
		bool complete;
		std::condition_variable cv;
		BarrierState(uint8_t r, uint8_t e) : remaining(r), to_exit(e), complete(false) {}
	};
	std::unordered_map<std::string, BarrierState> _recv_barriers;
	std::mutex _recv_barrier_mtx;

	// Global flags
	bool _network_gone;

	// Internal helper methods
	void half_ping();
	std::string display_stats(int nlines);

protected:
	// Methods for ServerSocket (friend class) to manage its lifecycle
	void add_sock(ServerSocket*);
	void rem_sock(ServerSocket*);
	void wait_available_slot();
	bool try_claim_slot();
	void release_slot();
	bool is_network_gone() const { return _network_gone; }

	// Bar shells from enqueueing new work.
	void block_on_bar();

public:
	SocketManager();
	~SocketManager();

	// Configuration
	void set_max_open_sockets(unsigned int m) { _max_open_sockets = m; }

	// Network status control - closes all sockets so handler threads can exit
	void network_gone();

	// Public socket operations
	std::string display_stats_full(const char* title, time_t start_time, int nlines = -1);
	bool kill(pid_t tid);

	/**
	 * Global synchronization point. Barrier-fence. Force shells to drain
	 * their pending-work queues. Shell sockets will not be able to enqueue
	 * new work, until after all work queues have drained.
	 *
	 * This is a "global" sync point, synchronizing all shells from all
	 * clients. Calling this will block until all shells have drained.
	 * The block_on_bar() below prevents shells from enqueueing new work
	 * until all of them have drained.
	 */
	void global_barrier();

	/**
	 * UUID-based barrier for multi-socket clients. Each client sends
	 * (cog-barrier N "uuid") on all N of its sockets. This method
	 * blocks until all N arrivals for the given UUID are received,
	 * then returns. No work queue draining needed since callers are
	 * on their eval threads (prior queued work already completed).
	 */
	void recv_barrier(uint8_t n, const std::string& uuid);
};

} // namespace

#endif // _OPENCOG_SOCKET_MANAGER_H
