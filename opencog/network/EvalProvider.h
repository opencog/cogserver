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
};

/** @}*/
}  // namespace opencog

#endif // _OPENCOG_EVAL_PROVIDER_H
