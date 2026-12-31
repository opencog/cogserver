/*
 * opencog/network/EvalProvider.h
 *
 * Copyright (C) 2026 Linas Vepstas
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef _OPENCOG_EVAL_PROVIDER_H
#define _OPENCOG_EVAL_PROVIDER_H

#include <string>

namespace opencog
{
/** \addtogroup grp_server
 *  @{
 */

class GenericEval;

/**
 * Pure interface for getting an evaluator.
 */
class EvalProvider
{
public:
	virtual ~EvalProvider() {}

	/// Return the evaluator for this provider.
	virtual GenericEval* get_evaluator(void) = 0;

	/// A short name for this provider — the command it serves.
	virtual std::string get_name() const { return ""; }

	/// The Content-Type carried by this provider's replies.
	virtual std::string get_content_type() const { return "text/plain"; }

	/// The HTTP status for this result. Providers with protocol
	/// rules override this; for example, an empty MCP result is a
	/// JSON-RPC notification acknowledgement: 202 Accepted, no body.
	virtual int get_status(const std::string& result) const { return 200; }
};

/** @}*/
}  // namespace opencog

#endif // _OPENCOG_EVAL_PROVIDER_H
